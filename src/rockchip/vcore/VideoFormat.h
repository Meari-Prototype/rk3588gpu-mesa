/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoFormat.h --
 *    D3D11 与 D3D9 视频格式资源的纯逻辑：四种视频格式（NV12、P010、YUY2、
 *    AYUV）的平面构成、视图格式兼容、布局公式、映射起点、像素框到平面纹素框
 *    的换算、拷贝框拆分、建资源的尺寸约束、共享打开的分配大小核对与
 *    CheckFormatSupport 位。建资源、视图、映射、拷贝、
 *    上传、清除、解码、视频处理器与共享打开都从本头取布局与框换算，本头之外
 *    不另算行距、平面偏移与平面坐标。
 *
 *    依赖：标准头。DXGI 格式值与 DDI 的格式支持位按原值写出并注明出处，单测
 *    （VideoFormat_test.cpp）逐个与 SDK 的 dxgiformat.h 核对。不引 WDK 的
 *    d3d10umddi.h。
 */
// 文档：VID-D11V-FMT
#pragma once

#include <stdint.h>
#include <stddef.h>

/* DXGI_FORMAT 枚举中视频相关值 [SDK: shared/dxgiformat.h]。 */
enum VfmtDxgi {
   DXGIF_R8G8_B8G8_UNORM    =  68,
   DXGIF_R8G8B8A8_UNORM     =  28,
   DXGIF_R8G8B8A8_UINT      =  30,
   DXGIF_R32_UINT           =  42,
   DXGIF_R8_UNORM           =  61,
   DXGIF_R8_UINT            =  62,
   DXGIF_R8G8_UNORM         =  49,
   DXGIF_R8G8_UINT          =  50,
   DXGIF_R16_UNORM          =  56,
   DXGIF_R16_UINT           =  57,
   DXGIF_R16G16_UNORM       =  35,
   DXGIF_R16G16_UINT        =  36,
   DXGIF_NV12               = 103,
   DXGIF_P010               = 104,
   DXGIF_YUY2               = 107,
   DXGIF_AYUV               = 100
};

/* DDI 格式支持位 [SDK: um/d3d10umddi.h]。 */
enum VfmtSupportBits {
   VID_FMT_SUPPORT_DECODER_OUTPUT      = 0x20u,
   VID_FMT_SUPPORT_VP_OUTPUT           = 0x40u,
   VID_FMT_SUPPORT_VP_INPUT            = 0x80u
};

/* 子采样类型 */
enum VfmtSubsample {
   VSUB_420,
   VSUB_422,
   VSUB_444
};

/* 平面描述 */
struct VfmtPlane {
   uint32_t view_format;
   uint32_t bytes_per_pixel;
   uint32_t width_div;
   uint32_t height_div;
};

/* 视频格式元信息 */
struct VfmtInfo {
   uint32_t   dxgi_format;
   enum VfmtSubsample subsample;
   uint32_t   num_planes;
   struct VfmtPlane planes[2];
   uint32_t   format_support_bits;
};

/* 查询格式元信息；未知格式返回 NULL。 */
static inline const struct VfmtInfo *vfmtGetInfo(uint32_t dxgi_format)
{
   static const struct VfmtInfo info_nv12 = {
      DXGIF_NV12, VSUB_420, 2,
      { {DXGIF_R8_UNORM, 1, 1, 1}, {DXGIF_R8G8_UNORM, 2, 2, 2} },
      VID_FMT_SUPPORT_DECODER_OUTPUT | VID_FMT_SUPPORT_VP_OUTPUT |
      VID_FMT_SUPPORT_VP_INPUT
   };
   static const struct VfmtInfo info_p010 = {
      DXGIF_P010, VSUB_420, 2,
      { {DXGIF_R16_UNORM, 2, 1, 1}, {DXGIF_R16G16_UNORM, 4, 2, 2} },
      VID_FMT_SUPPORT_DECODER_OUTPUT | VID_FMT_SUPPORT_VP_INPUT
   };
   static const struct VfmtInfo info_yuy2 = {
      DXGIF_YUY2, VSUB_422, 1,
      { {DXGIF_R8G8B8A8_UNORM, 4, 2, 1}, {0,0,0,0} },
      VID_FMT_SUPPORT_DECODER_OUTPUT | VID_FMT_SUPPORT_VP_OUTPUT |
      VID_FMT_SUPPORT_VP_INPUT
   };
   static const struct VfmtInfo info_ayuv = {
      DXGIF_AYUV, VSUB_444, 1,
      { {DXGIF_R8G8B8A8_UNORM, 4, 1, 1}, {0,0,0,0} },
      VID_FMT_SUPPORT_VP_INPUT
   };
   switch (dxgi_format) {
   case DXGIF_NV12: return &info_nv12;
   case DXGIF_P010: return &info_p010;
   case DXGIF_YUY2: return &info_yuy2;
   case DXGIF_AYUV: return &info_ayuv;
   default:         return NULL;
   }
}

/* 对齐宏 */
static inline uint64_t vfmtAlignUp(uint64_t val, uint64_t alignment)
{
   return (val + alignment - 1) & ~(alignment - 1);
}

/* 布局结果 */
struct VfmtLayout {
   uint64_t row_pitch;
   uint32_t aligned_height;
   uint64_t slice_size;
   uint64_t plane_offset[2];
   uint64_t array_stride;
   uint64_t total_size;
   /* 紧凑区（只有带 BIND_DECODER 的 P010 有，其余格式三项都是 0）：解码单元把
    * 10 位结果按 RK 紧凑 10 位写在这里，每帧解完再由 3D 上下文转成 P010 写进
    * 上面两个平面。行距是两个紧凑平面共用的行距，两个偏移是层内的起点（与
    * plane_offset 一样从层起点算）。 */
   uint64_t compact_pitch;
   uint64_t compact_offset[2];
};

/* 是否带紧凑区：VDPU381 的 10 位输出只有 RK 紧凑 10 位（每 4 个样本 5 字节，
 * 中间没有空隙），写不出 P010，所以带 BIND_DECODER 的 P010 纹理每层另留一块
 * 紧凑区给解码单元写。NV12 解码纹理由解码单元直接写，不需要。 */
static inline int vfmtHasCompact(uint32_t dxgi_format, int is_decoder)
{
   return is_decoder && dxgi_format == DXGIF_P010;
}

/* 是否按解码布局排（vfmtComputeLayout 的 is_decoder：对齐高度取
 * align(Height, 64)，P010 另带紧凑区）。只有带 BIND_DECODER 且 CPU 映射不到的
 * 纹理按解码布局排；能被 CPU 映射的纹理（D3D11 的 DYNAMIC、STAGING 用法，或带
 * CPU 访问位）即使带 BIND_DECODER 也按 Height 排。
 * 原因：D3D11 的 Map 只交出 pData 与 RowPitch，不交平面偏移，应用按
 * pData + RowPitch × Height 写 NV12 的色度。色度若在 行距 × 对齐高度，应用写进的
 * 色度整体错开（对齐高度 − Height）/ 2 行，最后几行色度读到 0，转成 RGB 是绿色。
 * 浏览器把软件解码的帧写进可写、带 BIND_DECODER 的 NV12，再交给视频处理器，走的
 * 正是这条路。解码单元要求色度起点按 64 行对齐，因此这种纹理不能作解码输出，
 * 建解码输出视图时按 is_decoder 为假拒绝。 */
static inline int vfmtDecoderLayout(int bind_decoder, int cpu_mappable)
{
   return bind_decoder && !cpu_mappable;
}

/* 紧凑区一行的有效字节数：一行 width 个 10 位样本 = ceil(width × 10 / 8)。
 * 色度平面一行是 width / 2 对交错的 Cb、Cr，同样是 width 个样本，字节数相同。
 * 解码单元收到 8 位码流时按 NV12 写这块区域（一行 width 字节），不超过这个值。 */
static inline uint64_t vfmtCompactRowBytes(uint32_t width)
{
   return ((uint64_t)width * 10u + 7u) / 8u;
}

/* 计算布局。
 * is_decoder: 按解码布局排时为 true（判定见 vfmtDecoderLayout），对齐高度取
 *             align(Height, 64)；
 *             否则对齐高度 = Height。64 行对齐是 VDPU381 的色度起点与 VP9
 *             输出表面的共同要求（H.264 同样适用，见
 *             rk3588gpu-win/docs/video/d3d11-video/formats/reference.md）。
 * 行距 = align(平面宽 × bpp, 256)。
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
 * 的行距重排（vfmtLayoutWithPitch）都调它，两者只在行距的来源上不同。 */

/* 按给定的行距、对齐高度与紧凑行距填平面偏移、紧凑区偏移、层大小、层距与总
 * 大小。compact_pitch 为 0 表示没有紧凑区。 */
static inline void vfmtFillLayout(const struct VfmtInfo *info, uint64_t row_pitch,
                                  uint32_t aligned_height, uint64_t compact_pitch,
                                  uint32_t array_size, struct VfmtLayout *out)
{
   out->row_pitch = row_pitch;
   out->aligned_height = aligned_height;

   const uint64_t luma_bytes = row_pitch * aligned_height;
   uint64_t slice_raw = info->num_planes == 2
      ? luma_bytes + row_pitch * (aligned_height / 2)
      : luma_bytes;
   out->plane_offset[0] = 0;
   out->plane_offset[1] = info->num_planes == 2 ? luma_bytes : 0;

   /* 紧凑区：接在 P010 色度之后，两个紧凑平面共用一个行距。 */
   out->compact_pitch = compact_pitch;
   out->compact_offset[0] = 0;
   out->compact_offset[1] = 0;
   if (compact_pitch != 0) {
      const uint64_t compact_luma = compact_pitch * aligned_height;
      out->compact_offset[0] = slice_raw;
      out->compact_offset[1] = slice_raw + compact_luma;
      slice_raw += compact_luma + compact_pitch * (aligned_height / 2);
   }
   out->slice_size = vfmtAlignUp(slice_raw, 4096);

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
         info->planes[0].bytes_per_pixel, 256);
   const uint32_t aligned_height =
      is_decoder ? (uint32_t)vfmtAlignUp(height, 64) : height;
   const uint64_t compact_pitch =
      vfmtHasCompact(info->dxgi_format, is_decoder)
         ? vfmtAlignUp(vfmtCompactRowBytes(width), 256) : 0;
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
         info->planes[0].bytes_per_pixel, 256);
   const uint32_t aligned_height = (uint32_t)vfmtAlignUp(height, 64);

   vfmtFillLayout(info, row_pitch, aligned_height, 0, array_size, out);
}

/* 一个平面的逻辑尺寸：平面别名（pipe 资源）的 width0 与 height0。
 * height 传资源的 Height（应用给的高度），不传对齐高度。对齐高度只决定布局
 * （色度偏移、层大小、分配大小），由 vfmtComputeLayout 给出，经行距、平面偏移
 * 与层距交给导入方。原因：拷贝、清除与视频处理器把别名的 height0 当作资源的
 * 高度，整份拷贝要求两边的 height0 相同；带 BIND_DECODER 的纹理与同尺寸的暂存
 * 纹理的对齐高度不同，别名取对齐高度时两边对不上。
 * 平面号不小于格式的平面数时返回 0，出参写 0。 */
static inline int vfmtPlaneExtent(const struct VfmtInfo *info,
                                  uint32_t width, uint32_t height,
                                  uint32_t plane,
                                  uint32_t *out_width, uint32_t *out_height)
{
   if (plane >= info->num_planes) {
      *out_width = 0;
      *out_height = 0;
      return 0;
   }
   *out_width = width / info->planes[plane].width_div;
   *out_height = height / info->planes[plane].height_div;
   return 1;
}

/* 视图格式兼容条目 */
struct VfmtViewEntry {
   uint32_t view_format;
   uint32_t plane_index;
   int      srv;
   int      rtv;
   int      uav;
};

/* 视图兼容表：按 (资源格式, 视图格式) 查找；返回条目或 NULL。 */
static inline const struct VfmtViewEntry *vfmtFindView(uint32_t resource_format,
                                                        uint32_t view_format)
{
   /* NV12：亮度 R8_{UNORM,UINT} 作 SRV/RTV/UAV；色度 R8G8_{UNORM,UINT} 作 SRV/RTV/UAV */
   static const struct VfmtViewEntry tbl_nv12[] = {
      {DXGIF_R8_UNORM,     0, 1,1,1},
      {DXGIF_R8_UINT,      0, 1,1,1},
      {DXGIF_R8G8_UNORM,   1, 1,1,1},
      {DXGIF_R8G8_UINT,    1, 1,1,1},
   };
   /* P010：亮度 R16_{UNORM,UINT} 作 SRV/RTV/UAV；色度 R16G16_{UNORM,UINT} 作 SRV/RTV/UAV；色度 UAV 另有 R32_UINT */
   static const struct VfmtViewEntry tbl_p010[] = {
      {DXGIF_R16_UNORM,    0, 1,1,1},
      {DXGIF_R16_UINT,     0, 1,1,1},
      {DXGIF_R16G16_UNORM, 1, 1,1,1},
      {DXGIF_R16G16_UINT,  1, 1,1,1},
      {DXGIF_R32_UINT,     1, 0,0,1},
   };
   /* YUY2：R8G8B8A8_{UNORM,UINT} 作 SRV/UAV（视图宽为一半）；R8G8_B8G8_UNORM 作 SRV；UAV 另有 R32_UINT */
   static const struct VfmtViewEntry tbl_yuy2[] = {
      {DXGIF_R8G8B8A8_UNORM,  0, 1,0,1},
      {DXGIF_R8G8B8A8_UINT,   0, 1,0,1},
      {DXGIF_R32_UINT,        0, 0,0,1},
      {DXGIF_R8G8_B8G8_UNORM, 0, 1,0,0},
   };
   /* AYUV：R8G8B8A8_{UNORM,UINT} 作 SRV/RTV/UAV；UAV 另有 R32_UINT */
   static const struct VfmtViewEntry tbl_ayuv[] = {
      {DXGIF_R8G8B8A8_UNORM,  0, 1,1,1},
      {DXGIF_R8G8B8A8_UINT,   0, 1,1,1},
      {DXGIF_R32_UINT,        0, 0,0,1},
   };
   const struct VfmtViewEntry *tbl;
   size_t n;
   switch (resource_format) {
   case DXGIF_NV12: tbl = tbl_nv12; n = 4; break;
   case DXGIF_P010: tbl = tbl_p010; n = 5; break;
   case DXGIF_YUY2: tbl = tbl_yuy2; n = 4; break;
   case DXGIF_AYUV: tbl = tbl_ayuv; n = 3; break;
   default: return NULL;
   }
   for (size_t i = 0; i < n; i++) {
      if (tbl[i].view_format == view_format)
         return &tbl[i];
   }
   return NULL;
}

/* 映射信息（暂存资源的 pData / RowPitch / DepthPitch） */
struct VfmtMapInfo {
   uint64_t data_offset;
   uint64_t row_pitch;
   uint64_t uv_offset;
   uint64_t depth_pitch;
};

/* 按布局计算映射参数。子资源号 = 层号。
 * 对 planar 4:2:0 的 NV12/P010：pData 指层起点，
 * RowPitch = 行距，UV 在 pData + RowPitch × Height（无 DECODER 时
 * aligned_height = Height，所以 uv_offset = plane_offset[1]），
 * DepthPitch = 层大小。 */
static inline void vfmtGetMapInfo(const struct VfmtInfo *info,
                                   const struct VfmtLayout *layout,
                                   uint32_t slice_index,
                                   struct VfmtMapInfo *out)
{
   uint64_t base = (layout->array_stride > 0)
      ? layout->array_stride * slice_index
      : 0;
   out->data_offset = base + layout->plane_offset[0];
   out->row_pitch   = layout->row_pitch;
   out->uv_offset   = base + layout->plane_offset[1];
   out->depth_pitch = layout->slice_size;
}

/* 初始数据里一个平面的排法：平面在调用方缓冲里的起点、行数与每行的有效字节数。
 * 相邻两行的间隔是调用方给的 SysMemPitch，不在本结构里重复。 */
struct VfmtInitPlane {
   uint64_t offset;
   uint32_t rows;
   uint64_t row_bytes;
};

/* 初始数据的核对结果：0 为接受，其余指出不成立的字段。 */
enum VfmtInitVerdict {
   VFMT_INIT_OK = 0,
   VFMT_INIT_BAD_PLANE,   /* 平面号不小于格式的平面数 */
   VFMT_INIT_BAD_PITCH    /* SysMemPitch 为 0 或小于平面 0 每行的有效字节数 */
};

/* 核对结果对应的字段名，供拒绝日志写出。 */
static inline const char *vfmtInitVerdictField(enum VfmtInitVerdict verdict)
{
   switch (verdict) {
   case VFMT_INIT_BAD_PLANE: return "plane";
   case VFMT_INIT_BAD_PITCH: return "SysMemPitch";
   default:                  return "none";
   }
}

/* 建资源的初始数据里，一个平面在调用方缓冲中的排法。
 * 源的排法由调用方的 SysMemPitch 与资源的 Height 决定，与分配的布局无关：
 * 分配的行距按 256 取整，带 BIND_DECODER 时高度按 64 取整，调用方的缓冲两者
 * 都不取整。按分配的布局读源会读到缓冲之外。
 *   - 平面 0 从偏移 0 起，共 Height 行。
 *   - 4:2:0 的平面 1 从 SysMemPitch × Height 起，共 Height / 2 行，行间隔同为
 *     SysMemPitch；UpdateSubresourceUP 的源按同样的排法读。
 *   - 打包格式只有平面 0。
 *   - 每行的有效字节数 = 平面宽 × 每像素字节数。4:2:0 的两个平面每行字节数
 *     相同，SysMemPitch 只须不小于平面 0 的这个值。
 * 这是初始数据的源排法的唯一出处；height 传资源的 Height，不传对齐高度。 */
static inline enum VfmtInitVerdict
vfmtInitialDataPlane(const struct VfmtInfo *info, uint32_t width,
                     uint32_t height, uint32_t src_pitch, uint32_t plane,
                     struct VfmtInitPlane *out)
{
   out->offset = 0;
   out->rows = 0;
   out->row_bytes = 0;

   if (plane >= info->num_planes)
      return VFMT_INIT_BAD_PLANE;

   const uint64_t luma_row_bytes =
      (uint64_t)(width / info->planes[0].width_div) *
      info->planes[0].bytes_per_pixel;
   if (src_pitch == 0 || src_pitch < luma_row_bytes)
      return VFMT_INIT_BAD_PITCH;

   const struct VfmtPlane *pl = &info->planes[plane];
   out->offset = (plane == 0) ? 0 : (uint64_t)src_pitch * height;
   out->rows = height / pl->height_div;
   out->row_bytes = (uint64_t)(width / pl->width_div) * pl->bytes_per_pixel;
   return VFMT_INIT_OK;
}

/* 拷贝框 */
struct VfmtCopyBox {
   uint32_t x, y, w, h;
};

/* 拒绝原因 */
struct VfmtReject {
   int      rejected;
   uint32_t bad_field;   /* 0=x 1=y 2=w 3=h */
};

/* 像素框换成一个平面别名上的纹素框：x 与宽除以平面的 width_div，y 与高除以
 * height_div。平面别名按纹素建（NV12 的色度平面半宽半高；YUY2 的平面一个纹素
 * 装一对像素，半宽），拷贝、上传与清除都在别名上按纹素寻址。调用方先经
 * vfmtSplitCopyBox 核过偶数约束，这里整除没有余数；清除的矩形不核偶数，由
 * vfmtPlaneBoxOutward 向外取整。 */
static inline struct VfmtCopyBox vfmtPlaneBox(const struct VfmtInfo *info,
                                              uint32_t plane,
                                              const struct VfmtCopyBox *pixels)
{
   const struct VfmtPlane *pl = &info->planes[plane];
   struct VfmtCopyBox out;
   out.x = pixels->x / pl->width_div;
   out.y = pixels->y / pl->height_div;
   out.w = pixels->w / pl->width_div;
   out.h = pixels->h / pl->height_div;
   return out;
}

/* 同上，边界向外取整：框的两端落在一对像素中间时取整个像素对。ClearView 的
 * 矩形不要求对齐到子采样（D3D11.3 §5.2.3.3 把这种矩形的结果定为未定义），
 * 驱动按整个像素对写同一个值。 */
static inline struct VfmtCopyBox vfmtPlaneBoxOutward(const struct VfmtInfo *info,
                                                     uint32_t plane,
                                                     const struct VfmtCopyBox *pixels)
{
   const struct VfmtPlane *pl = &info->planes[plane];
   const uint64_t x1 = (uint64_t)pixels->x + pixels->w;
   const uint64_t y1 = (uint64_t)pixels->y + pixels->h;
   struct VfmtCopyBox out;
   out.x = pixels->x / pl->width_div;
   out.y = pixels->y / pl->height_div;
   out.w = (uint32_t)((x1 + pl->width_div - 1) / pl->width_div) - out.x;
   out.h = (uint32_t)((y1 + pl->height_div - 1) / pl->height_div) - out.y;
   return out;
}

/* 按平面拆拷贝框，结果是各平面别名上的纹素框（vfmtPlaneBox）。
 * 4:2:0: x, y, w, h 须为偶数；色度框减半。
 * 4:2:2: x, w 须为偶数；打包平面一个纹素是一对像素，框的 x 与宽减半。
 * 4:4:4: 无偶数约束。
 * 越界也拒绝（按像素核）。返回平面数（写入 planes[]）。 */
static inline uint32_t vfmtSplitCopyBox(const struct VfmtInfo *info,
                                         const struct VfmtCopyBox *src,
                                         uint32_t resource_width,
                                         uint32_t resource_height,
                                         struct VfmtCopyBox planes[2],
                                         struct VfmtReject *rej)
{
   rej->rejected = 0;
   rej->bad_field = 0;

   /* 越界检查 */
   if ((uint64_t)src->x + src->w > resource_width ||
       (uint64_t)src->y + src->h > resource_height) {
      rej->rejected = 1;
      rej->bad_field = ((uint64_t)src->x + src->w > resource_width) ? 2 : 3;
      return 0;
   }

   switch (info->subsample) {
   case VSUB_420:
      if (src->x & 1)      { rej->rejected = 1; rej->bad_field = 0; return 0; }
      if (src->y & 1)      { rej->rejected = 1; rej->bad_field = 1; return 0; }
      if (src->w & 1)      { rej->rejected = 1; rej->bad_field = 2; return 0; }
      if (src->h & 1)      { rej->rejected = 1; rej->bad_field = 3; return 0; }
      break;
   case VSUB_422:
      if (src->x & 1)      { rej->rejected = 1; rej->bad_field = 0; return 0; }
      if (src->w & 1)      { rej->rejected = 1; rej->bad_field = 2; return 0; }
      break;
   case VSUB_444:
   default:
      break;
   }
   for (uint32_t p = 0; p < info->num_planes; p++)
      planes[p] = vfmtPlaneBox(info, p, src);
   return info->num_planes;
}

/* 系统内存上传（UpdateSubresourceUP）的源里一个平面的排法。pSysMemUP 指向框的
 * 第一个像素，源只含框内的数据（与通用路径同一口径）：平面 0 从偏移 0 起；
 * 4:2:0 的平面 1 从 RowPitch × 框高起，共框高 / 2 行；每行的有效字节数是平面
 * 纹素框的宽 × 每纹素字节数。与初始数据同一条源排法（vfmtInitialDataPlane），
 * 只是宽高取框的宽高。D3D11.3 规范没有写平面格式的源排法，色度起点按
 * "RowPitch × 高度"与初始数据一致 [推断]。 */
static inline enum VfmtInitVerdict
vfmtUploadPlane(const struct VfmtInfo *info, const struct VfmtCopyBox *box,
                uint32_t row_pitch, uint32_t plane, struct VfmtInitPlane *out)
{
   return vfmtInitialDataPlane(info, box->w, box->h, row_pitch, plane, out);
}

/* 视频处理器取样坐标的夹取范围：源矩形内缩半个纹素。四个值都是纹理坐标（0～1，
 * 分母取被采样纹理第一个平面这一级的宽高，与 VideoProcessorState.h 的
 * NormalizeSourceRect 同一口径）。
 *
 * 解码表面的纹理按对齐高度多排几行（1080 行的内容放在 1088 行的纹理里），源矩形
 * 贴着内容的下沿或右沿又放大时，最后一个输出像素的取样坐标落在内容最后一行（列）
 * 与对齐行（列）之间，双线性过滤把解码器决定内容的对齐行掺进最后一行，权重最多
 * 一半。着色器把取样坐标夹到这个范围内，最后一行只取到内容最后一行的纹素中心
 * （1:1 拷贝的取样本来就在纹素中心上，不受影响）。
 *
 * 源矩形不足一个纹素时上下界会交叉：退回源矩形中心的一个点。纹理宽高为 0（分量
 * 视图还没建成）时给不打夹的整个纹理范围。纯函数。 */
struct VfmtSampleClamp {
   float u_lo, v_lo, u_hi, v_hi;
};

static inline struct VfmtSampleClamp
vfmtSampleClampOf(float left, float top, float right, float bottom,
                  uint32_t tex_width, uint32_t tex_height)
{
   struct VfmtSampleClamp c = { 0.0f, 0.0f, 1.0f, 1.0f };

   if (tex_width == 0 || tex_height == 0)
      return c;

   const float hu = 0.5f / (float)tex_width;
   const float hv = 0.5f / (float)tex_height;

   c.u_lo = left + hu;
   c.u_hi = right - hu;
   c.v_lo = top + hv;
   c.v_hi = bottom - hv;
   if (c.u_hi < c.u_lo) {
      c.u_lo = c.u_hi = 0.5f * (left + right);
   }
   if (c.v_hi < c.v_lo) {
      c.v_lo = c.v_hi = 0.5f * (top + bottom);
   }
   return c;
}

/* CheckFormatSupport 位：按 DDI 格式返回。未知视频格式返回 0。 */
static inline uint32_t vfmtCheckFormatSupport(uint32_t dxgi_format)
{
   const struct VfmtInfo *info = vfmtGetInfo(dxgi_format);
   return info ? info->format_support_bits : 0;
}

/* 本设备的视频格式支持位（不区分 YUY2 profile）：decode_profile_reported 为 0 时
 * 清除 DECODER_OUTPUT 位，其余位同 vfmtCheckFormatSupport。
 *
 * 当 info_yuy2 为 D3D11 rkjpegd 的 MJPEG/JPEG 4:2:2 解码输出包含 DECODER_OUTPUT 位时，
 * 本函数在 decode_profile_reported 非 0 时保留 YUY2 的该位。前端向运行时回答设备格式
 * 支持时应调用 vfmtCheckFormatSupportForDeviceWithYuy2 或 vfmtIsDecoderOutputForDevice，
 * 按实际报告的 profile 传入 yuy2_profile_reported。
 *
 * 应用经 D3D11 运行时读到的位不全取自这里：运行时的格式要求表将 NV12 在功能等级
 * 10_0～11_1 上的 DECODER_OUTPUT、VIDEO_PROCESSOR_INPUT、VIDEO_PROCESSOR_OUTPUT
 * 三位定为必需，硬件适配器上直接置位、不采用驱动的回答；P010、YUY2、AYUV 的可选位
 * 采用这里的回答（依据见 rk3588gpu-win/docs/video/d3d11-video/caps/reference.md 的
 * "CheckFormatSupport 的视频位"）。
 *
 * 当 IDXGIFactoryMedia::CreateSwapChainForCompositionSurfaceHandle 创建带
 * DXGI_SWAP_CHAIN_FLAG_YUV_VIDEO 与 DXGI_USAGE_RENDER_TARGET_OUTPUT 的 YUY2 合成
 * 交换链时，后备缓冲包含 D3D10_DDI_BIND_RENDER_TARGET，而 YUY2 的平面视图表无渲染
 * 目标视图；若 YUY2 缺少 VIDEO_PROCESSOR_OUTPUT（0x40），系统会在创建交换链资源前
 * 返回 E_INVALIDARG（0x80070057，开发板实测）。本函数不区分 YUY2；YUY2 的答复见
 * vfmtCheckFormatSupportForDeviceWithYuy2（未报告接受 YUY2 的解码 profile 时返回 0xC0，
 * 报告时返回 0xE0）。限制：视频处理器枚举与输出视图校验读取 VideoProcessorState.h 的
 * FormatSupportBits，D3D12 视频格式支持读取 vfmtIsDecoderOutputForDevice 与
 * vcore_c_vp_format_support_bits，两者均不以本字段开启 YUY2 视频处理输出。
 *
 * 这一位因此按"YUY2 合成交换链要它"读，不按"视频处理器输出能力"读（结论：保留这一
 * 位、把不一致写进模块限制；撤掉它合成交换链会在创建资源前回 E_INVALIDARG（板上
 * A/B 实测））。要真正一致只有实现 packed 4:2:2 的视频处理器输出：VideoProcessorState.h
 * 的格式表、绘制侧的打包写路径与 D3D12 一侧同改。单测 d3d10umd_video_format 的
 * test_vp_output_bit_consistency 把这一差异钉住（除 YUY2 外两处逐格式相同）。 */
static inline uint32_t vfmtCheckFormatSupportForDevice(uint32_t dxgi_format,
                                                       int decode_profile_reported)
{
   uint32_t bits = vfmtCheckFormatSupport(dxgi_format);
   if (!decode_profile_reported)
      bits &= ~(uint32_t)VID_FMT_SUPPORT_DECODER_OUTPUT;
   return bits;
}

/* 判定一种格式在本设备上是否报告 DECODER_OUTPUT 位。
 * 调用条件：任意上下文，纯函数。
 * 返回值：非 0 表示报告 DECODER_OUTPUT，0 表示不报告。
 * 当 info_yuy2 为 rkjpegd 的 MJPEG/JPEG 4:2:2 解码输出包含 DECODER_OUTPUT 位时，
 * 不区分是否报告该类 profile 的查询会将 YUY2 误报告为解码输出格式。
 * 因此，除 decode_profile_reported 外，YUY2 另须 yuy2_profile_reported 非 0：
 * D3D11 按设备实际报告的 profile 传入 Yuy2ProfileReported(plan)；D3D12 视频解码仅
 * 实现 VDPU381 与 VDPU981 上的两平面输出格式（NV12、P010），不实现 rkjpegd，固定传入 0。 */
static inline int
vfmtIsDecoderOutputForDevice(uint32_t dxgi_format,
                             int decode_profile_reported,
                             int yuy2_profile_reported)
{
   if (!decode_profile_reported)
      return 0;
   if (dxgi_format == DXGIF_YUY2 && !yuy2_profile_reported)
      return 0;
   return (vfmtCheckFormatSupport(dxgi_format) &
           (uint32_t)VID_FMT_SUPPORT_DECODER_OUTPUT) != 0u;
}

/* 区分 YUY2 profile 的本设备视频格式支持位：DECODER_OUTPUT 位经
 * vfmtIsDecoderOutputForDevice 统一判定，其余位同 vfmtCheckFormatSupport。
 * info_yuy2 与 info_nv12 按同一口径包含 VID_FMT_SUPPORT_VP_OUTPUT：未报告接受
 * YUY2 的解码 profile 时返回 0xC0，报告时返回 0xE0。 */
static inline uint32_t
vfmtCheckFormatSupportForDeviceWithYuy2(uint32_t dxgi_format,
                                        int decode_profile_reported,
                                        int yuy2_profile_reported)
{
   uint32_t bits = vfmtCheckFormatSupport(dxgi_format) &
                   ~(uint32_t)VID_FMT_SUPPORT_DECODER_OUTPUT;
   if (vfmtIsDecoderOutputForDevice(dxgi_format, decode_profile_reported,
                                    yuy2_profile_reported))
      bits |= (uint32_t)VID_FMT_SUPPORT_DECODER_OUTPUT;
   return bits;
}

/* 校验资源可否带 BIND_DECODER 创建（NV12、P010 或 YUY2；宽须为偶数，NV12 与 P010
 * 另要求高为偶数）。P010 的解码纹理带紧凑区（vfmtComputeLayout），由解码单元写
 * 紧凑区、3D 上下文转成 P010。YUY2 是 rkjpegd 的第二种解码输出（4:2:2，一个纹素
 * 是一对像素，只约束宽）。 */
struct VfmtDecoderReject {
   int      rejected;
   uint32_t reason;  /* 0=OK 1=format 2=odd_width 3=odd_height */
};

static inline struct VfmtDecoderReject vfmtCheckDecoder(uint32_t dxgi_format,
                                                        uint32_t width,
                                                        uint32_t height)
{
   struct VfmtDecoderReject r = {0, 0};
   if (dxgi_format != DXGIF_NV12 && dxgi_format != DXGIF_P010 &&
       dxgi_format != DXGIF_YUY2) {
      r.rejected = 1; r.reason = 1; return r;
   }
   if (width & 1)  { r.rejected = 1; r.reason = 2; return r; }
   if (dxgi_format != DXGIF_YUY2 && (height & 1)) {
      r.rejected = 1; r.reason = 3; return r;
   }
   return r;
}

/* 建资源的尺寸约束，按子采样定，与 vfmtSplitCopyBox 同一口径：
 *   4:2:0（NV12、P010）：宽与高须为偶数（色度平面半宽半高）；
 *   4:2:2（YUY2）：宽须为偶数（打包平面一个纹素是一对像素），高不约束；
 *   4:4:4（AYUV）：不约束。
 * 子采样的定义只约束被下采样的方向 [推断]；本机没有 D3D11.3 规范对视频格式尺寸
 * 的原文。回 0 表示受理，1 表示宽不合格，2 表示高不合格。 */
enum VfmtSizeVerdict {
   VFMT_SIZE_OK = 0,
   VFMT_SIZE_ODD_WIDTH,
   VFMT_SIZE_ODD_HEIGHT
};

static inline enum VfmtSizeVerdict vfmtCheckSize(const struct VfmtInfo *info,
                                                 uint32_t width, uint32_t height)
{
   switch (info->subsample) {
   case VSUB_420:
      if (width & 1u)
         return VFMT_SIZE_ODD_WIDTH;
      if (height & 1u)
         return VFMT_SIZE_ODD_HEIGHT;
      return VFMT_SIZE_OK;
   case VSUB_422:
      return (width & 1u) ? VFMT_SIZE_ODD_WIDTH : VFMT_SIZE_OK;
   case VSUB_444:
   default:
      return VFMT_SIZE_OK;
   }
}

/* 打开共享视频表面时的分配大小核对。has_priv2 为分配私有数据是否是完整的
 * RKG_ALLOC_PRIV2（大小够、魔数与版本对），由调用方按私有数据判定；alloc_size 取
 * 它的 Size（创建方请求的整份分配大小），layout_total 是按 RKG_SURF_PRIV 重算的
 * 布局总大小。本项目建共享分配的各组件（D3D10/11、D3D9、D3D12 与呈现）都写
 * RKG_ALLOC_PRIV2，缺它的分配无法得知大小，平面别名可能越出分配，拒绝打开。
 * 布局大于分配时同样拒绝。 */
enum VfmtOpenSizeVerdict {
   VFMT_OPEN_SIZE_OK = 0,
   VFMT_OPEN_SIZE_NO_PRIV2,
   VFMT_OPEN_SIZE_SHORT
};

static inline enum VfmtOpenSizeVerdict vfmtCheckOpenAllocSize(int has_priv2,
                                                              uint64_t alloc_size,
                                                              uint64_t layout_total)
{
   if (!has_priv2)
      return VFMT_OPEN_SIZE_NO_PRIV2;
   if (layout_total > alloc_size)
      return VFMT_OPEN_SIZE_SHORT;
   return VFMT_OPEN_SIZE_OK;
}

/* 共享打开时按创建方写进 RKG_SURF_PRIV.Pitch 的行距重排布局。
 * 两平面格式的色度起点 = 行距 × 对齐高度，打开方必须用创建方的行距，否则色度
 * 平面落在别处（颜色错乱、亮度正常）。本驱动建的视频格式资源写的行距就是
 * vfmtComputeLayout 的 row_pitch，此时布局不变；创建方的行距不同（别的组件按
 * 自己的规则建的共享表面）时按它重算平面偏移、层大小、层距与总大小，对齐高度
 * 不变。带 BIND_DECODER 的 P010 的紧凑区只由本驱动读写，紧凑行距不变，两个
 * 紧凑平面接在按新行距排好的色度平面之后。内核描述共享 NV12 与 P010 表面用同一
 * 条公式（driver/surfdesc.h 的 RkgSurfYuvLayout），两端的单测按同一组取值核对。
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
