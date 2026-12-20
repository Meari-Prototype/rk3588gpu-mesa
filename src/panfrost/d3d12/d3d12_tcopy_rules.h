/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-DRAW-TCOPY
 */

/*
 * 纹理拷贝的足迹换算（模块文档 rk3588gpu-win/docs/d3d12/draw/texture-copy/）。
 *
 * 本文件是 header-only 的纯函数：把 D3D12DDIARG_PLACED_RESOURCE 的三种布局解成
 * 格式、物理与虚拟尺寸、行距、片距与起点；把子资源下标拆成平面、mip 与层；
 * 把方框按块对齐并裁到 mip 或足迹的边缘；按行距与块字节数算 bufferRowLength，
 * 不能整除时给出按块行拆段的段数；算缓冲一侧的末字节；给出图像之间一次拷贝的
 * 两端偏移与大小。函数不分配内存、不写日志、不加锁。
 *
 * CopyTextureRegion 的三个方向各有一个计划函数，坐标系按 vkd3d-proton：
 * - 图像到缓冲（vk_image_buffer_copy_from_d3d12
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:9581-9613]）：源方框只决定
 *   图像偏移与大小；目的坐标 DstX、DstY、DstZ 是足迹内按纹素计的位置，缓冲偏移
 *   = 足迹起点 + DstZ × 片距 + (DstY ÷ 块高) × 行距 + (DstX ÷ 块宽) × 块字节数
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d/vkd3d_private.h:6639-6646]。
 * - 缓冲到图像（vk_buffer_image_copy_from_d3d12
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:9508-9579]）：源方框是足迹
 *   内按纹素计的区域，决定缓冲偏移；目的坐标是图像偏移。
 * - 图像之间（vk_image_copy_from_d3d12
 *   [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:9622-9713]）：按块换算两端
 *   偏移与大小，两端块字节数不同且 aspect 相同时不拷；深度或模板平面与颜色之间
 *   只在内部设备启用 maintenance8、且两端格式在 Vulkan 的相容名单里时拷。
 * DDI 把 API 的三个目的坐标原样转交 [SDK: um/d3d12umddi.h]。
 *
 * 片步长只用 DDI 足迹的 SlicePitch：整段拷贝的 bufferImageHeight 取
 * SlicePitch ÷ 行距 × 块高，使 Vulkan 推出的片步长等于 SlicePitch；SlicePitch
 * 不能被行距整除时按片拆段，每段一片。按块行拆段、缓冲偏移与末字节的核对用
 * 同一个片距。API 的足迹没有片距，vkd3d-proton 的片步长是行距 × 块行数；DDI
 * 的两种足迹另给 SlicePitch [SDK: um/d3d12umddi.h]，两者相等时结果
 * 与 vkd3d-proton 相同。
 *
 * 足迹的 PhysicalWidth 与 PhysicalHeight 按纹素读（按块对齐后的纹素数），块数
 * 是它们向上取整除以块宽、块高；PhysicalDepth 是片数（块深为 1）。DDI 头把这三个
 * 字段注释为 "Block dimensions" [SDK: um/d3d12umddi.h]，字面可理解为
 * "以块为单位"，但开发板实测运行时交的是纹素数：
 * - BC1 64×64 单级纹理，应用的 GetCopyableFootprints 给出 Width=64、Height=64、
 *   RowPitch=256、16 个块行；运行时交给驱动的物理足迹是 physical=64x64x1、
 *   pitch=256、slice=4096。4096 = 16 个块行 × 256，按块数解释则是 64 个块行。
 * - BC1 62×62 单级纹理同样交 physical=64x64x1（应用足迹 Width=64、Height=64），
 *   即按块对齐后的纹素数，不是 62，也不是 16。
 * - BC1 60×60 的 mip 1（30×30）交 physical=32x32x1、pitch=256、slice=2048。
 * 按块数解释时 64 个 8 字节的块一行 512 字节，大于行距 256，拷贝会被当作行距
 * 不足跳过。虚拟布局的 Virtual* 按纹素计 [SDK: um/d3d12umddi.h]，
 * 其 Physical* 不为 0 时与物理布局同一口径（按纹素），为 0 时块数按 Virtual*
 * 换算；虚拟布局没有开发板实收值，这一口径是按物理布局的实收值推断的。解析后的 physical[] 存块数、virtual[] 存纹素，layout_physical[] 存原值
 * 供日志写出。
 *
 * 行距不能整除块字节数时按块行拆段：例如 12 字节纹素的 R32G32B32_FLOAT，一行
 * 65 纹素是 780 字节，按 256 字节对齐后行距 1024，1024 不能被 12 整除，一个
 * bufferRowLength 表达不了。每段一行（块行）、行距与图像高度写 0（紧凑）、缓冲
 * 偏移按行距递增。三维纹理按（片, 行）展开：段数是方框深度乘每片行数，每段一
 * 片一行，图像 z 是方框 z 加片号、深度为 1，缓冲偏移再加片号乘片距。依据是
 * D3D12 的足迹只有行距与图像高度两个步长 [SDK: um/d3d12umddi.h]；
 * PanVK 的 CmdCopyImageToBuffer2 是否接受每段一行的区域还没有开发板实测，上板
 * 时核对。块高大于 1 的压缩格式行距必须能整除块字节数（一行是整数个块），不
 * 能整除时写原因拒绝，不按块行拆。
 *
 * 缓冲一侧的对齐：后端的 cmd_copy_image_to_buffer 与 cmd_copy_buffer_to_image
 * 在 PanVK 中经 CmdCopyImageToBuffer2 与 CmdCopyBufferToImage2 走 vk_meta 的拷贝
 * 着色器：缓冲地址是 bufferOffset
 * 直接相加，图像到缓冲的着色器按分量宽度写每个纹素，缓冲到图像的着色器按
 * align_mul = 块字节数的最低置位读（mesa src/vulkan/runtime/
 * vk_meta_copy_fill_update.c 的 build_image_to_buffer_shader、
 * build_buffer_to_image_fs 与 build_buffer_to_image_cs）。计划取两者中较严
 * 的一个：缓冲偏移、按段递增的行距与片距是块字节数最低置位的倍数（12 字节的
 * 纹素是 4，2 的幂的块就是块字节数本身）；深度与模板面另按 Vulkan 的要求至少
 * 4 字节
 * [参考: ext-src/vulkan-docs/chapters/commonvalidity/copy_bufferimage_to_imagebuffer_buffer_alignment_common.adoc:12-29]。
 * 12 字节纹素的偏移按 4 字节对齐而不按 12 字节，不满足 Vulkan 的
 * VUID-07975（偏移是纹素块大小的倍数），只在本入口只经 vk_meta 这一前提下成
 * 立；D3D12 的足迹起点按 512、行距按 256 对齐，DstX × 12 也是 4 的倍数，合法
 * 的足迹都满足这一对齐。
 *
 * 块几何取 d3d12_texture_rules_block_geometry：BC1～BC7 是 4×4 的块，其余格式
 * 是 1×1。方框按块对齐：起点向下取整到块边界，终点向上取整后裁到 mip 尺寸；
 * BC 格式在 mip 边缘可以不满一块。
 */

#ifndef D3D12_TCOPY_RULES_H
#define D3D12_TCOPY_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_layout_rules.h"
#include "d3d12_texture_rules.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 与 d3d12_device.h 的 D3D12_IMAGE_ASPECT_* 同值（Vulkan 的 aspect 位）。本头
 * 文件不引设备头；d3d12_cmd_tcopy.c 用编译期断言核对这几对取值。两个平面位与
 * d3d12_texture_view_rules.h 的定义相同：两个平面的视频格式（NV12、P010）的拷贝
 * 按平面取 aspect，后端按 Vulkan 的平面位收。 */
#define D3D12_TCOPY_ASPECT_COLOR 0x1u
#define D3D12_TCOPY_ASPECT_DEPTH 0x2u
#define D3D12_TCOPY_ASPECT_STENCIL 0x4u
#define D3D12_TCOPY_ASPECT_PLANE_0 0x10u
#define D3D12_TCOPY_ASPECT_PLANE_1 0x20u

/* 足迹换算的错误。调用方按类别写原因，不把本枚举直接交给运行时。 */
enum d3d12_tcopy_error {
   D3D12_TCOPY_OK = 0,
   D3D12_TCOPY_ERR_NULL_ARGUMENT,
   D3D12_TCOPY_ERR_LAYOUT,
   D3D12_TCOPY_ERR_LAYOUT_DATA,
   D3D12_TCOPY_ERR_FORMAT,
   D3D12_TCOPY_ERR_DIMENSION,
   D3D12_TCOPY_ERR_PITCH,
   D3D12_TCOPY_ERR_SUBRESOURCE,
   D3D12_TCOPY_ERR_BOX_EMPTY,
   D3D12_TCOPY_ERR_BOX_RANGE,
   D3D12_TCOPY_ERR_OVERFLOW,
   D3D12_TCOPY_ERR_ALIGNMENT,
   D3D12_TCOPY_ERR_FORMAT_MISMATCH,
   D3D12_TCOPY_ERR_ASPECT_MISMATCH,
};

/* 一侧的足迹：布局原值、格式、块几何、物理与虚拟尺寸、行距、片距与起点。
 * layout_physical[] 是 DDI 交来的 Physical* 原值（宽高按纹素，虚拟布局可为 0）；
 * physical[] 存块数（由按纹素给出的 Physical* 换算，第三维是片数）；virtual[]
 * 存纹素。SELECT_SUBRESOURCE 的尺寸取纹理描述，这里留 0，由计划函数按子资源
 * 的 mip 填进计划。 */
struct d3d12_tcopy_footprint {
   uint32_t layout;
   DXGI_FORMAT format;
   uint32_t block_width;
   uint32_t block_height;
   uint32_t block_bytes;
   uint32_t layout_physical[3];
   uint32_t physical[3];
   uint32_t virtual[3];
   uint32_t row_pitch;
   uint32_t slice_pitch;
   uint64_t start;
};

/* 方框按块对齐并裁到 mip 边缘后的取值：起点按纹素计，宽高深按纹素计。 */
struct d3d12_tcopy_box {
   uint32_t x;
   uint32_t y;
   uint32_t z;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
};

/* 行距的换算：row_length 与 image_height 是 VkBufferImageCopy 的两个步长（按
 * 纹素与行计，0 表示紧凑）；split 为真时按块行拆成 segment_count 段。 */
struct d3d12_tcopy_row_plan {
   uint32_t row_length;
   uint32_t image_height;
   uint32_t segment_count;
   bool split;
};

/* 一次图像到缓冲拷贝的计划：公共的子资源与方框、缓冲一侧的步长与起点，以及
 * 段数。split_rows 为真时每段一片一行（二维纹理只有一片）；split_slices 为真
 * 时每段一片、片内按 bufferRowLength 整拷；两者都为假时只有一段。段由
 * d3d12_tcopy_plan_segment 展开。buffer_alignment 是缓冲偏移须满足的对齐
 * （文件头"缓冲一侧的对齐"），调用方把资源在堆的 VkBuffer 里的起点加到偏移上
 * 时按它再核一次。 */
struct d3d12_tcopy_plan {
   uint32_t aspects;
   uint32_t mip_level;
   uint32_t base_array_layer;
   uint32_t layer_count;
   uint32_t image_offset[3];
   uint32_t image_extent[3];
   uint32_t block_width;
   uint32_t block_height;
   uint32_t block_bytes;
   uint32_t row_pitch;
   uint32_t slice_pitch;
   uint32_t buffer_row_length;
   uint32_t buffer_image_height;
   uint64_t buffer_offset;
   uint32_t buffer_alignment;
   uint32_t segment_count;
   uint32_t rows_per_slice;
   bool split_rows;
   bool split_slices;
};

/* 展开后的一段区域：字段与后端表的 struct d3d12_draw_image_copy_region 一一
 * 对应，调用方逐字段复制。 */
struct d3d12_tcopy_region {
   uint64_t buffer_offset;
   uint32_t buffer_row_length;
   uint32_t buffer_image_height;
   uint32_t aspects;
   uint32_t mip_level;
   uint32_t base_array_layer;
   uint32_t layer_count;
   uint32_t image_offset[3];
   uint32_t image_extent[3];
};

static inline uint64_t
d3d12_tcopy_align_up(uint64_t value, uint32_t alignment)
{
   return (value + alignment - 1) / alignment * alignment;
}

/* 按纹素给出的尺寸换成块数（向上取整）。 */
static inline uint32_t
d3d12_tcopy_texels_to_blocks(uint32_t texels, uint32_t block_size)
{
   return (uint32_t)(((uint64_t)texels + block_size - 1) / block_size);
}

/* 解一侧的布局。layout 取 D3D12DDI_RESOURCE_LAYOUT 的原值；layout_data 是
 * pLayout（布局 1、2 必须非空，0x40 不看）；start 是 BaseAddress.UMD.Offset
 * （缓冲偏移或子资源下标）；texture_format 与 texture_depth_stencil 只在 0x40
 * 时用（格式取纹理描述，块几何按深度模板标志回答）。
 *
 * 两种足迹的 PhysicalWidth、PhysicalHeight 按纹素读（文件头"足迹的
 * PhysicalWidth"一段）：physical[0..1] = 向上取整（Physical ÷ 块宽或块高），
 * PhysicalDepth 原样是片数。布局 1 的 virtual[] 取 Physical* 原值；布局 2 的
 * virtual[] 取 Virtual*，Physical* 为 0 的维按 Virtual* 换算块数。0x40 只回答
 * 格式与块几何，物理与虚拟尺寸留 0。行距至少容纳一行块（块数 × 块字节数），
 * 片距至少容纳一层的块行（深度为 1 时不看片距）。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_footprint_parse(uint32_t layout, const void *layout_data,
                            uint64_t start, DXGI_FORMAT texture_format,
                            bool texture_depth_stencil,
                            struct d3d12_tcopy_footprint *out)
{
   struct d3d12_texture_rules_block block;
   DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
   uint64_t row_bytes, slice_bytes;

   if (out == NULL)
      return D3D12_TCOPY_ERR_NULL_ARGUMENT;
   memset(out, 0, sizeof(*out));
   out->layout = layout;
   out->start = start;

   switch (layout) {
   case D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED: {
      const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *p =
         (const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *)layout_data;

      if (p == NULL)
         return D3D12_TCOPY_ERR_LAYOUT_DATA;
      format = p->Format;
      d3d12_texture_rules_block_geometry(format, texture_depth_stencil, &block);
      out->format = format;
      out->block_width = block.width;
      out->block_height = block.height;
      out->block_bytes = block.bytes;
      if (block.bytes == 0)
         return D3D12_TCOPY_ERR_FORMAT;
      out->layout_physical[0] = p->PhysicalWidth;
      out->layout_physical[1] = p->PhysicalHeight;
      out->layout_physical[2] = p->PhysicalDepth;
      if (p->PhysicalWidth == 0 || p->PhysicalHeight == 0 ||
          p->PhysicalDepth == 0)
         return D3D12_TCOPY_ERR_DIMENSION;
      out->virtual[0] = p->PhysicalWidth;
      out->virtual[1] = p->PhysicalHeight;
      out->virtual[2] = p->PhysicalDepth;
      out->physical[0] =
         d3d12_tcopy_texels_to_blocks(p->PhysicalWidth, block.width);
      out->physical[1] =
         d3d12_tcopy_texels_to_blocks(p->PhysicalHeight, block.height);
      out->physical[2] = p->PhysicalDepth;
      out->row_pitch = p->Pitch;
      out->slice_pitch = p->SlicePitch;
      break;
   }
   case D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED: {
      const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *p =
         (const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *)layout_data;

      if (p == NULL)
         return D3D12_TCOPY_ERR_LAYOUT_DATA;
      format = p->Format;
      d3d12_texture_rules_block_geometry(format, texture_depth_stencil, &block);
      out->format = format;
      out->block_width = block.width;
      out->block_height = block.height;
      out->block_bytes = block.bytes;
      if (block.bytes == 0)
         return D3D12_TCOPY_ERR_FORMAT;
      out->layout_physical[0] = p->PhysicalWidth;
      out->layout_physical[1] = p->PhysicalHeight;
      out->layout_physical[2] = p->PhysicalDepth;
      out->virtual[0] = p->VirtualWidth;
      out->virtual[1] = p->VirtualHeight;
      out->virtual[2] = p->VirtualDepth;
      if (out->virtual[0] == 0 || out->virtual[1] == 0 ||
          out->virtual[2] == 0)
         return D3D12_TCOPY_ERR_DIMENSION;
      /* Physical* 为 0 的维按 Virtual* 换算，非 0 时与布局 1 同一口径。这一种
       * 足迹没有开发板实收值（开发板上运行时只交过 PLACED_PHYSICAL），Physical*
       * 按纹素读是按 PLACED_PHYSICAL 的实收值同口径推断的。 */
      out->physical[0] = d3d12_tcopy_texels_to_blocks(
         p->PhysicalWidth != 0 ? p->PhysicalWidth : p->VirtualWidth,
         block.width);
      out->physical[1] = d3d12_tcopy_texels_to_blocks(
         p->PhysicalHeight != 0 ? p->PhysicalHeight : p->VirtualHeight,
         block.height);
      out->physical[2] =
         p->PhysicalDepth != 0 ? p->PhysicalDepth : p->VirtualDepth;
      out->row_pitch = p->Pitch;
      out->slice_pitch = p->SlicePitch;
      break;
   }
   case D3D12DDI_RL_SELECT_SUBRESOURCE:
      /* 格式取纹理描述；尺寸由计划函数按子资源的 mip 填。 */
      format = texture_format;
      d3d12_texture_rules_block_geometry(format, texture_depth_stencil, &block);
      out->format = format;
      out->block_width = block.width;
      out->block_height = block.height;
      out->block_bytes = block.bytes;
      if (block.bytes == 0)
         return D3D12_TCOPY_ERR_FORMAT;
      return D3D12_TCOPY_OK;
   default:
      return D3D12_TCOPY_ERR_LAYOUT;
   }

   /* 行距与片距的核对：physical[] 此时是块数；行距至少容纳一行块，片距至少
    * 容纳一层的块行。 */
   row_bytes = (uint64_t)out->physical[0] * out->block_bytes;
   slice_bytes = (uint64_t)out->row_pitch * out->physical[1];
   if (out->row_pitch == 0 || (uint64_t)out->row_pitch < row_bytes)
      return D3D12_TCOPY_ERR_PITCH;
   if (out->physical[2] > 1 && (uint64_t)out->slice_pitch < slice_bytes)
      return D3D12_TCOPY_ERR_PITCH;
   return D3D12_TCOPY_OK;
}

/* 子资源下标的分解（Subresource = mip + 层 × MipLevels + 平面 × MipLevels ×
 * 层数）：平面 1 是带模板深度格式的模板平面。与 d3d12_layout_rules.h 的同一
 * 规则，这里只换参数次序，供本模块的单测直接调用。 */
static inline void
d3d12_tcopy_subresource_split(uint64_t index, unsigned mip_levels,
                              unsigned layer_count, unsigned *plane,
                              unsigned *mip, unsigned *layer)
{
   d3d12_layout_rules_subresource_split(index, mip_levels, layer_count, mip,
                                        layer, plane);
}

/* 第 mip 级的宽、高、深（纹素），写进 out[0..2]：逐级右移、最少为 1；一维
 * 纹理的高与非三维纹理的深为 1。mip 级数取 d3d12_texture_rules_mip_levels。 */
static inline void
d3d12_tcopy_mip_extent(const D3D12DDIARG_CREATERESOURCE_0109 *texture,
                       unsigned mip, uint32_t out[3])
{
   uint64_t width = texture->Width >> mip;
   uint32_t height = (uint32_t)texture->Height >> mip;
   uint32_t depth = (uint32_t)texture->DepthOrArraySize >> mip;

   out[0] = width != 0 ? (uint32_t)width : 1u;
   out[1] = texture->ResourceType == D3D12DDI_RT_TEXTURE1D ? 1u
            : height != 0                                  ? height
                                                           : 1u;
   out[2] = texture->ResourceType != D3D12DDI_RT_TEXTURE3D ? 1u
            : depth != 0                                   ? depth
                                                           : 1u;
}

/* 第 mip 级在一个平面里的宽、高、深（纹素）：四种视频格式（NV12、P010、YUY2、
 * AYUV）的平面尺寸取公共层的 vfmtPlaneExtent（两平面格式的色度平面按 4:2:0
 * 半宽半高，YUY2 的平面 0 取样别名半宽全高，AYUV 全宽全高），与建图像参数的
 * 图像尺寸同一来源；其余格式就是 mip 的尺寸。方框、足迹与整资源拷贝的范围都按
 * 平面自己的尺寸裁。纹理拷贝的子资源计划（d3d12_tcopy_subresource_plan）与
 * CopyResource 的两个纹理整拷（d3d12_cmd_copy.c）共用。 */
static inline void
d3d12_tcopy_plane_mip_extent(const D3D12DDIARG_CREATERESOURCE_0109 *texture,
                              unsigned plane, unsigned mip, uint32_t out[3])
{
   d3d12_tcopy_mip_extent(texture, mip, out);
   if (d3d12_format_is_video(texture->Format)) {
      const struct VfmtInfo *info = vfmtGetInfo((uint32_t)texture->Format);
      uint32_t width, height;

      vfmtPlaneExtent(info, out[0], out[1], plane, &width, &height);
      out[0] = width;
      out[1] = height;
   }
}

/* 平面的 aspect（D3D12_TCOPY_ASPECT_*）：两个平面的深度模板族平面 0 取深度、
 * 平面 1 取模板；两个平面的视频格式（NV12、P010）平面 0 取 PLANE_0、平面 1 取
 * PLANE_1；单平面时带深度模板标志的取深度，其余取颜色。plane_count 是纹理格式
 * 的平面数（d3d12_format_plane_count）。共用者同上。 */
static inline uint32_t
d3d12_tcopy_plane_aspect(const D3D12DDIARG_CREATERESOURCE_0109 *texture,
                         unsigned plane_count, unsigned plane)
{
   if (d3d12_format_is_video_planar(texture->Format))
      return plane == 0 ? D3D12_TCOPY_ASPECT_PLANE_0
                        : D3D12_TCOPY_ASPECT_PLANE_1;
   if (plane_count == 2)
      return plane == 0 ? D3D12_TCOPY_ASPECT_DEPTH : D3D12_TCOPY_ASPECT_STENCIL;
   if (((unsigned)texture->Flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0)
      return D3D12_TCOPY_ASPECT_DEPTH;
   return D3D12_TCOPY_ASPECT_COLOR;
}

/* 视频平面格式的一个平面在放置足迹里的格式（拷贝足迹），取自 vkd3d-proton 的
 * nv12_copy_footprints 与 p016_copy_footprints
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/utils.c:36-46]：NV12 的平面 0 是
 * R8_TYPELESS、平面 1 是 R8G8_TYPELESS，P010 的两个平面是 R16_TYPELESS 与
 * R16G16_TYPELESS。aspects 不是平面位、或资源的格式不是视频平面格式时回资源的
 * 格式本身。 */
static inline DXGI_FORMAT
d3d12_tcopy_plane_format(DXGI_FORMAT format, uint32_t aspects)
{
   if (aspects != D3D12_TCOPY_ASPECT_PLANE_0 &&
       aspects != D3D12_TCOPY_ASPECT_PLANE_1)
      return format;
   switch (format) {
   case DXGI_FORMAT_NV12:
      return aspects == D3D12_TCOPY_ASPECT_PLANE_1 ? DXGI_FORMAT_R8G8_TYPELESS
                                                   : DXGI_FORMAT_R8_TYPELESS;
   case DXGI_FORMAT_P010:
      return aspects == D3D12_TCOPY_ASPECT_PLANE_1
                ? DXGI_FORMAT_R16G16_TYPELESS
                : DXGI_FORMAT_R16_TYPELESS;
   default:
      return format;
   }
}

/* 放置足迹的格式对不对：视频平面格式的足迹按该平面的拷贝足迹格式描述缓冲
 * （d3d12_tcopy_plane_format），与它同族的其余有类型格式（R8_UNORM、R8_UINT、
 * R8G8_UNORM 一类）块几何相同，一并收；其余资源不看足迹格式，回真。族不同时
 * 回假：NV12 色度平面的足迹配 R8_TYPELESS、亮度平面的足迹配 R8G8_TYPELESS 都
 * 是这条。 */
static inline bool
d3d12_tcopy_footprint_format_valid(DXGI_FORMAT texture_format, uint32_t aspects,
                                   DXGI_FORMAT footprint_format)
{
   const DXGI_FORMAT plane_format =
      d3d12_tcopy_plane_format(texture_format, aspects);
   struct d3d12_format_family_info plane_family, footprint_family;

   if (plane_format == texture_format)
      return true;
   d3d12_format_family(plane_format, &plane_family);
   d3d12_format_family(footprint_format, &footprint_family);
   return plane_family.id != D3D12_FORMAT_FAMILY_NONE &&
          plane_family.id == footprint_family.id;
}

/* 一侧的块几何：带深度模板标志的取深度模板口径；视频平面格式按 aspects 的
 * 平面取拷贝足迹格式（d3d12_tcopy_plane_format），纹理格式本身没有块几何。 */
static inline void
d3d12_tcopy_texture_block(const D3D12DDIARG_CREATERESOURCE_0109 *texture,
                          uint32_t aspects,
                          struct d3d12_texture_rules_block *out)
{
   d3d12_texture_rules_block_geometry(
      d3d12_tcopy_plane_format(texture->Format, aspects),
      ((unsigned)texture->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0,
      out);
}

/* 方框按块对齐并裁到 mip 边缘。box 为空表示整个 mip；方框为空（右不大于左、
 * 下不大于上或后不大于前）返回 ERR_BOX_EMPTY；负坐标或超出 mip 回
 * ERR_BOX_RANGE。起点向下取整到块边界，终点向上取整后裁到 mip 尺寸，因此 BC
 * 格式在 mip 边缘可以不满一块。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_box_plan(const D3D12DDI_BOX *box, uint32_t mip_width,
                     uint32_t mip_height, uint32_t mip_depth,
                     uint32_t block_width, uint32_t block_height,
                     struct d3d12_tcopy_box *out)
{
   uint64_t left, top, front, right, bottom, back;
   uint64_t aligned_right, aligned_bottom;

   if (out == NULL)
      return D3D12_TCOPY_ERR_NULL_ARGUMENT;
   memset(out, 0, sizeof(*out));
   if (mip_width == 0 || mip_height == 0 || mip_depth == 0 ||
       block_width == 0 || block_height == 0)
      return D3D12_TCOPY_ERR_DIMENSION;

   if (box == NULL) {
      out->width = mip_width;
      out->height = mip_height;
      out->depth = mip_depth;
      return D3D12_TCOPY_OK;
   }

   if (box->Right <= box->Left || box->Bottom <= box->Top ||
       box->Back <= box->Front)
      return D3D12_TCOPY_ERR_BOX_EMPTY;
   if (box->Left < 0 || box->Top < 0 || box->Front < 0)
      return D3D12_TCOPY_ERR_BOX_RANGE;

   left = (uint64_t)box->Left;
   top = (uint64_t)box->Top;
   front = (uint64_t)box->Front;
   right = (uint64_t)box->Right;
   bottom = (uint64_t)box->Bottom;
   back = (uint64_t)box->Back;
   if (left >= mip_width || top >= mip_height || front >= mip_depth ||
       right > mip_width || bottom > mip_height || back > mip_depth)
      return D3D12_TCOPY_ERR_BOX_RANGE;

   out->x = (uint32_t)(left / block_width * block_width);
   out->y = (uint32_t)(top / block_height * block_height);
   out->z = (uint32_t)front;
   aligned_right = d3d12_tcopy_align_up(right, block_width);
   aligned_bottom = d3d12_tcopy_align_up(bottom, block_height);
   if (aligned_right > mip_width)
      aligned_right = mip_width;
   if (aligned_bottom > mip_height)
      aligned_bottom = mip_height;
   out->width = (uint32_t)(aligned_right - out->x);
   out->height = (uint32_t)(aligned_bottom - out->y);
   out->depth = (uint32_t)(back - front);
   if (out->width == 0 || out->height == 0 || out->depth == 0)
      return D3D12_TCOPY_ERR_BOX_EMPTY;
   return D3D12_TCOPY_OK;
}

/* 行距的换算。row_pitch 能被 block_bytes 整除时：
 *   bufferRowLength = row_pitch / block_bytes * block_width（按纹素计），
 *   bufferImageHeight = 足迹高度按块高向上取整（按行计）。
 * 不能整除时按块行拆段：每段一行、两个步长写 0、缓冲偏移按行距递增。段数是
 * 方框高度按块高向上取整；三维纹理再乘方框深度，由计划函数展开成（片, 行）。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_row_plan(uint32_t row_pitch, uint32_t block_bytes,
                     uint32_t block_width, uint32_t block_height,
                     uint32_t footprint_height, uint32_t box_height,
                     struct d3d12_tcopy_row_plan *out)
{
   uint64_t row_length, image_height, segments;

   if (out == NULL)
      return D3D12_TCOPY_ERR_NULL_ARGUMENT;
   memset(out, 0, sizeof(*out));
   if (block_bytes == 0 || block_width == 0 || block_height == 0 ||
       footprint_height == 0 || box_height == 0)
      return D3D12_TCOPY_ERR_DIMENSION;
   if (row_pitch == 0)
      return D3D12_TCOPY_ERR_PITCH;

   if (row_pitch % block_bytes == 0) {
      row_length = (uint64_t)(row_pitch / block_bytes) * block_width;
      image_height = d3d12_tcopy_align_up(footprint_height, block_height);
      if (row_length > UINT32_MAX || image_height > UINT32_MAX)
         return D3D12_TCOPY_ERR_OVERFLOW;
      out->row_length = (uint32_t)row_length;
      out->image_height = (uint32_t)image_height;
      out->segment_count = 1;
      out->split = false;
   } else {
      /* 块高大于 1 的压缩格式，一行是整数个块；行距不能整除块字节数说明
       * 足迹本身不合法，按块行拆段会读错行，写原因拒绝。 */
      if (block_height != 1)
         return D3D12_TCOPY_ERR_PITCH;
      segments = ((uint64_t)box_height + block_height - 1) / block_height;
      if (segments > UINT32_MAX)
         return D3D12_TCOPY_ERR_OVERFLOW;
      out->row_length = 0;
      out->image_height = 0;
      out->segment_count = (uint32_t)segments;
      out->split = true;
   }
   return D3D12_TCOPY_OK;
}

/* 纹理一侧的子资源：下标拆成平面、mip 与层，给出第 mip 级在该平面里的尺寸
 * （纹素）与平面的 aspect。mip 级数取 d3d12_texture_rules_mip_levels。下标越界回
 * ERR_SUBRESOURCE，描述的 mip 级数、层数或平面数为 0 返回 ERR_DIMENSION。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_subresource_plan(const D3D12DDIARG_CREATERESOURCE_0109 *texture,
                             uint32_t subresource, unsigned *out_mip,
                             unsigned *out_layer, uint32_t extent[3],
                             uint32_t *out_aspects)
{
   unsigned mip_levels, layer_count, plane_count;
   unsigned plane, mip, layer;
   uint64_t subresource_count;

   mip_levels = d3d12_texture_rules_mip_levels(texture);
   layer_count = d3d12_texture_rules_layer_count(texture);
   plane_count = d3d12_format_plane_count(texture->Format);
   if (mip_levels == 0 || layer_count == 0 || plane_count == 0)
      return D3D12_TCOPY_ERR_DIMENSION;
   subresource_count = (uint64_t)mip_levels * layer_count * plane_count;
   if ((uint64_t)subresource >= subresource_count)
      return D3D12_TCOPY_ERR_SUBRESOURCE;
   d3d12_tcopy_subresource_split(subresource, mip_levels, layer_count, &plane,
                                 &mip, &layer);
   d3d12_tcopy_plane_mip_extent(texture, plane, mip, extent);
   *out_mip = mip;
   *out_layer = layer;
   *out_aspects = d3d12_tcopy_plane_aspect(texture, plane_count, plane);
   return D3D12_TCOPY_OK;
}

/* 足迹内按纹素计的一点 (x, y, z) 在缓冲里的偏移（相对资源）：足迹起点 + z ×
 * 片距 + (y ÷ 块高) × 行距 + (x ÷ 块宽) × 块字节数
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/vkd3d_private.h:6639-6646]。三项乘积
 * 都在 64 位之内，逐项判加法回绕，回绕时返回 ERR_OVERFLOW。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_footprint_offset(const struct d3d12_tcopy_footprint *fp, uint32_t x,
                             uint32_t y, uint32_t z, uint64_t *out)
{
   uint64_t offset = fp->start;
   uint64_t term;

   term = (uint64_t)z * fp->slice_pitch;
   if (offset > UINT64_MAX - term)
      return D3D12_TCOPY_ERR_OVERFLOW;
   offset += term;
   term = (uint64_t)(y / fp->block_height) * fp->row_pitch;
   if (offset > UINT64_MAX - term)
      return D3D12_TCOPY_ERR_OVERFLOW;
   offset += term;
   term = (uint64_t)(x / fp->block_width) * fp->block_bytes;
   if (offset > UINT64_MAX - term)
      return D3D12_TCOPY_ERR_OVERFLOW;
   offset += term;
   *out = offset;
   return D3D12_TCOPY_OK;
}

/* 缓冲一侧的步长、拆段与对齐，两个方向共用：fp 是缓冲一侧的足迹，extent 是
 * 这次拷贝的图像一侧大小（纹素），buffer_offset 是起点在足迹里的偏移（相对
 * 资源），aspects 决定对齐下限。行距按块字节数换算，不能整除时按块行拆段；
 * 深度大于 1 时片步长只用 SlicePitch：片距至少容纳足迹的块行，整段拷贝时
 * SlicePitch 能被行距整除则 bufferImageHeight = SlicePitch ÷ 行距 × 块高，不能
 * 整除则按片拆段（文件头"片步长"一段）。缓冲偏移与按段递增的步长不满足
 * buffer_alignment 时返回 ERR_ALIGNMENT。填 out 的缓冲字段、块几何与段数，不动
 * 图像一侧的字段。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_plan_buffer_side(const struct d3d12_tcopy_footprint *fp,
                             const uint32_t extent[3], uint64_t buffer_offset,
                             uint32_t aspects, struct d3d12_tcopy_plan *out)
{
   uint32_t footprint_height;
   uint32_t alignment;
   struct d3d12_tcopy_row_plan row_plan;
   bool split_slices = false;
   enum d3d12_tcopy_error err;

   footprint_height = fp->virtual[1];
   if (footprint_height == 0)
      footprint_height =
         (uint32_t)((uint64_t)fp->physical[1] * fp->block_height);
   err = d3d12_tcopy_row_plan(fp->row_pitch, fp->block_bytes, fp->block_width,
                              fp->block_height, footprint_height, extent[1],
                              &row_plan);
   if (err != D3D12_TCOPY_OK)
      return err;

   if (extent[2] > 1) {
      uint64_t footprint_rows =
         ((uint64_t)footprint_height + fp->block_height - 1) /
         fp->block_height;

      if ((uint64_t)fp->slice_pitch < footprint_rows * fp->row_pitch)
         return D3D12_TCOPY_ERR_PITCH;
      if (!row_plan.split) {
         if (fp->slice_pitch % fp->row_pitch == 0) {
            uint64_t image_height =
               (uint64_t)(fp->slice_pitch / fp->row_pitch) * fp->block_height;

            if (image_height > UINT32_MAX)
               return D3D12_TCOPY_ERR_OVERFLOW;
            row_plan.image_height = (uint32_t)image_height;
         } else {
            split_slices = true;
         }
      }
   }

   /* 对齐取块字节数的最低置位，深度与模板面至少 4（文件头"缓冲一侧的对
    * 齐"）；两个平面的视频格式按平面自己的块字节数对齐（亮度平面 1 字节），
    * 没有另加的下限。整段拷贝的行距是块字节数的倍数、片步长是行距的倍数，只核偏移；
    * 拆段时每段的偏移再加行距或片距的倍数，一并核对。 */
   alignment = fp->block_bytes & (~fp->block_bytes + 1u);
   if ((aspects == D3D12_TCOPY_ASPECT_DEPTH ||
        aspects == D3D12_TCOPY_ASPECT_STENCIL) &&
       alignment < 4)
      alignment = 4;
   if (buffer_offset % alignment != 0)
      return D3D12_TCOPY_ERR_ALIGNMENT;
   if (row_plan.split && fp->row_pitch % alignment != 0)
      return D3D12_TCOPY_ERR_ALIGNMENT;
   if ((row_plan.split || split_slices) && extent[2] > 1 &&
       fp->slice_pitch % alignment != 0)
      return D3D12_TCOPY_ERR_ALIGNMENT;

   out->block_width = fp->block_width;
   out->block_height = fp->block_height;
   out->block_bytes = fp->block_bytes;
   out->row_pitch = fp->row_pitch;
   out->slice_pitch = fp->slice_pitch;
   out->buffer_row_length = row_plan.row_length;
   out->buffer_image_height = row_plan.image_height;
   out->buffer_offset = buffer_offset;
   out->buffer_alignment = alignment;
   out->rows_per_slice = row_plan.segment_count;
   out->segment_count = row_plan.segment_count;
   out->split_rows = row_plan.split;
   out->split_slices = split_slices;
   if (row_plan.split) {
      uint64_t segments = (uint64_t)row_plan.segment_count * extent[2];

      if (segments > UINT32_MAX)
         return D3D12_TCOPY_ERR_OVERFLOW;
      out->segment_count = (uint32_t)segments;
   } else if (split_slices) {
      out->segment_count = extent[2];
   }
   return D3D12_TCOPY_OK;
}

/* 图像到缓冲的计划：源是纹理描述里的一个子资源，目的是两种足迹之一的缓冲。
 * 方框按块对齐并裁到 mip 边缘，只进图像偏移与大小；目的坐标加大小越出足迹的
 * 虚拟尺寸时返回 ERR_BOX_RANGE；缓冲起点是足迹内目的坐标
 * (dst_x, dst_y, dst_z) 的偏移（d3d12_tcopy_footprint_offset），按
 * vkd3d-proton 的 vk_image_buffer_copy_from_d3d12
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:9581-9613]。缓冲一侧的步长
 * 与拆段见 d3d12_tcopy_plan_buffer_side。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_plan_image_to_buffer(
   const D3D12DDIARG_CREATERESOURCE_0109 *texture, uint32_t subresource,
   const struct d3d12_tcopy_footprint *dst, uint32_t dst_x, uint32_t dst_y,
   uint32_t dst_z, const D3D12DDI_BOX *box, struct d3d12_tcopy_plan *out)
{
   unsigned mip, layer;
   uint32_t extent[3];
   uint32_t aspects;
   uint32_t box_extent[3];
   struct d3d12_tcopy_box box_plan;
   uint64_t buffer_offset;
   enum d3d12_tcopy_error err;

   if (texture == NULL || dst == NULL || out == NULL)
      return D3D12_TCOPY_ERR_NULL_ARGUMENT;
   memset(out, 0, sizeof(*out));
   if (dst->layout != D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED &&
       dst->layout != D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED)
      return D3D12_TCOPY_ERR_LAYOUT;

   err = d3d12_tcopy_subresource_plan(texture, subresource, &mip, &layer,
                                      extent, &aspects);
   if (err != D3D12_TCOPY_OK)
      return err;
   err = d3d12_tcopy_box_plan(box, extent[0], extent[1], extent[2],
                              dst->block_width, dst->block_height, &box_plan);
   if (err != D3D12_TCOPY_OK)
      return err;
   /* 目的区域（目的坐标加拷贝大小）须落在足迹的虚拟尺寸之内，与缓冲到图像按
    * 足迹尺寸核源方框同一口径；越出时会写进下一行或下一片。 */
   if ((uint64_t)dst_x + box_plan.width > dst->virtual[0] ||
       (uint64_t)dst_y + box_plan.height > dst->virtual[1] ||
       (uint64_t)dst_z + box_plan.depth > dst->virtual[2])
      return D3D12_TCOPY_ERR_BOX_RANGE;
   err = d3d12_tcopy_footprint_offset(dst, dst_x, dst_y, dst_z, &buffer_offset);
   if (err != D3D12_TCOPY_OK)
      return err;

   box_extent[0] = box_plan.width;
   box_extent[1] = box_plan.height;
   box_extent[2] = box_plan.depth;
   err = d3d12_tcopy_plan_buffer_side(dst, box_extent, buffer_offset, aspects,
                                      out);
   if (err != D3D12_TCOPY_OK)
      return err;

   out->aspects = aspects;
   out->mip_level = mip;
   out->base_array_layer = layer;
   out->layer_count = 1;
   out->image_offset[0] = box_plan.x;
   out->image_offset[1] = box_plan.y;
   out->image_offset[2] = box_plan.z;
   memcpy(out->image_extent, box_extent, sizeof(out->image_extent));
   return D3D12_TCOPY_OK;
}

/* 缓冲到图像的计划：源是两种足迹之一的缓冲，目的是纹理描述里的一个子资源。
 * 按 vkd3d-proton 的 vk_buffer_image_copy_from_d3d12
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:9508-9579]：源方框是足迹内
 * 按纹素计的区域（为空表示整个足迹），按块对齐后决定缓冲起点（方框起点在足迹
 * 里的偏移）与大小；目的坐标 (dst_x, dst_y, dst_z) 是图像偏移；图像一侧的大小
 * 取方框大小与 mip 尺寸减目的坐标两者的较小者，因此块压缩格式在 mip 边缘可以
 * 不满一块。目的坐标须是纹理格式块宽、块高的倍数（Vulkan 的 imageOffset 要求），
 * 越出 mip 或不对齐时返回 ERR_BOX_RANGE。缓冲一侧的步长与拆段见
 * d3d12_tcopy_plan_buffer_side。
 *
 * 块几何的换算（vkd3d-proton 的 convert_block_geometry）：D3D12 按足迹格式的纹素
 * 描述缓冲，Vulkan 按目的图像的纹素描述。两者块字节数相同而块宽高不同时（例如
 * R32G32_UINT 足迹到 BC1 纹理），按块换算：缓冲一侧的足迹换成纹理格式的块宽高
 * （块数与行距、片距不变），源方框的大小按块数乘纹理格式的块宽高。块字节数不同
 * 时不换算，与参考相同。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_plan_buffer_to_image(
   const D3D12DDIARG_CREATERESOURCE_0109 *texture, uint32_t subresource,
   const struct d3d12_tcopy_footprint *src, uint32_t dst_x, uint32_t dst_y,
   uint32_t dst_z, const D3D12DDI_BOX *box, struct d3d12_tcopy_plan *out)
{
   unsigned mip, layer;
   uint32_t extent[3];
   uint32_t copy_extent[3];
   uint32_t box_texels[2];
   uint32_t aspects;
   struct d3d12_tcopy_box box_plan;
   struct d3d12_tcopy_footprint image_fp;
   struct d3d12_texture_rules_block tex_block;
   uint64_t buffer_offset;
   enum d3d12_tcopy_error err;

   if (texture == NULL || src == NULL || out == NULL)
      return D3D12_TCOPY_ERR_NULL_ARGUMENT;
   memset(out, 0, sizeof(*out));
   if (src->layout != D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED &&
       src->layout != D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED)
      return D3D12_TCOPY_ERR_LAYOUT;

   err = d3d12_tcopy_subresource_plan(texture, subresource, &mip, &layer,
                                      extent, &aspects);
   if (err != D3D12_TCOPY_OK)
      return err;
   d3d12_tcopy_texture_block(texture, aspects, &tex_block);
   if (tex_block.bytes == 0)
      return D3D12_TCOPY_ERR_FORMAT;
   /* 源方框裁在足迹的虚拟尺寸（纹素）之内，按足迹格式的块对齐。 */
   err = d3d12_tcopy_box_plan(box, src->virtual[0], src->virtual[1],
                              src->virtual[2], src->block_width,
                              src->block_height, &box_plan);
   if (err != D3D12_TCOPY_OK)
      return err;
   err = d3d12_tcopy_footprint_offset(src, box_plan.x, box_plan.y, box_plan.z,
                                      &buffer_offset);
   if (err != D3D12_TCOPY_OK)
      return err;

   image_fp = *src;
   box_texels[0] = box_plan.width;
   box_texels[1] = box_plan.height;
   if (tex_block.bytes == src->block_bytes &&
       (tex_block.width != src->block_width ||
        tex_block.height != src->block_height)) {
      uint64_t w = ((uint64_t)box_plan.width + src->block_width - 1) /
                   src->block_width * tex_block.width;
      uint64_t h = ((uint64_t)box_plan.height + src->block_height - 1) /
                   src->block_height * tex_block.height;
      uint64_t vw = ((uint64_t)src->virtual[0] + src->block_width - 1) /
                    src->block_width * tex_block.width;
      uint64_t vh = ((uint64_t)src->virtual[1] + src->block_height - 1) /
                    src->block_height * tex_block.height;

      if (w > UINT32_MAX || h > UINT32_MAX || vw > UINT32_MAX ||
          vh > UINT32_MAX)
         return D3D12_TCOPY_ERR_OVERFLOW;
      box_texels[0] = (uint32_t)w;
      box_texels[1] = (uint32_t)h;
      image_fp.block_width = tex_block.width;
      image_fp.block_height = tex_block.height;
      image_fp.virtual[0] = (uint32_t)vw;
      image_fp.virtual[1] = (uint32_t)vh;
   }

   if (dst_x >= extent[0] || dst_y >= extent[1] || dst_z >= extent[2] ||
       dst_x % tex_block.width != 0 || dst_y % tex_block.height != 0)
      return D3D12_TCOPY_ERR_BOX_RANGE;

   copy_extent[0] = box_texels[0] < extent[0] - dst_x ? box_texels[0]
                                                      : extent[0] - dst_x;
   copy_extent[1] = box_texels[1] < extent[1] - dst_y ? box_texels[1]
                                                      : extent[1] - dst_y;
   copy_extent[2] = box_plan.depth < extent[2] - dst_z ? box_plan.depth
                                                       : extent[2] - dst_z;

   err = d3d12_tcopy_plan_buffer_side(&image_fp, copy_extent, buffer_offset,
                                      aspects, out);
   if (err != D3D12_TCOPY_OK)
      return err;

   out->aspects = aspects;
   out->mip_level = mip;
   out->base_array_layer = layer;
   out->layer_count = 1;
   out->image_offset[0] = dst_x;
   out->image_offset[1] = dst_y;
   out->image_offset[2] = dst_z;
   memcpy(out->image_extent, copy_extent, sizeof(out->image_extent));
   return D3D12_TCOPY_OK;
}

/* 图像之间的一次拷贝区域：两端的子资源与偏移（纹素），加按源纹素计的大小。
 * 字段与后端表的 struct d3d12_draw_image_copy 一一对应，调用方逐字段复制。 */
struct d3d12_tcopy_image_copy {
   uint32_t src_aspects;
   uint32_t src_mip_level;
   uint32_t src_array_layer;
   uint32_t src_offset[3];
   uint32_t dst_aspects;
   uint32_t dst_mip_level;
   uint32_t dst_array_layer;
   uint32_t dst_offset[3];
   uint32_t extent[3];
};


/* 深度或模板平面与颜色之间能否按位拷贝：启用 maintenance8 之后，Vulkan 的
 * formats-compatible-zs-color 名单 [参考: ext-src/vulkan-docs/chapters/formats.adoc:1546-1573]
 * 规定 vkCmdCopyImage2 两端 aspect 不同时可用的格式对
 * （VUID-vkCmdCopyImage2-srcSubresource-10211 与 -10212，
 * [参考: ext-src/vulkan-docs/chapters/commonvalidity/copy_image_common.adoc:138-151]）。
 * 深度与模板平面之间仍要求两端 aspect 相同（VUID-vkCmdCopyImage2-pRegions-12201），
 * 调用方只在一端是颜色时调用本函数：
 * - 32 位深度（D32_SFLOAT、D32_SFLOAT_S8_UINT）与 24 位深度（X8_D24_UNORM_PACK32、
 *   D24_UNORM_S8_UINT）的深度平面对 R32_SFLOAT、R32_SINT、R32_UINT；
 * - 16 位深度（D16_UNORM）的深度平面对 R16_SFLOAT、R16_UNORM、R16_SNORM、
 *   R16_UINT、R16_SINT；
 * - 带模板的格式的模板平面对 R8_UINT、R8_SINT、R8_UNORM、R8_SNORM。
 * 名单按图像的格式判，两端都取建图像用的资源格式（d3d12_format_resource_pipe，
 * 深度一侧带深度模板标志、颜色一侧不带）：R32_TYPELESS 这类颜色资源按族内代表
 * R32_FLOAT 建图像，同样在名单里。24 位深度的位布局：PanVK 在 v9 起把 D24S8 分成
 * 深度与模板两个平面，深度平面是 Z24X8（AFBC 时是紧排的 Z24），拷贝经 vk_meta 按
 * 深度平面的三个字节读写（panvk_meta.h 的 panvk_meta_copy_get_image_properties），
 * 拷到 R32 时深度落在低 24 位，与 Vulkan 对 D24 深度数据"低 24 位是深度、高 8 位
 * 未定义"的约定相同。
 * ds_aspect 是深度一侧的 D3D12_TCOPY_ASPECT_DEPTH 或 _STENCIL。 */
static inline bool
d3d12_tcopy_zs_color_compatible(const D3D12DDIARG_CREATERESOURCE_0109 *ds_texture,
                                uint32_t ds_aspect,
                                const D3D12DDIARG_CREATERESOURCE_0109 *color_texture)
{
   const enum pipe_format ds = d3d12_format_resource_pipe(ds_texture->Format, true);
   const enum pipe_format color =
      d3d12_format_resource_pipe(color_texture->Format, false);

   if (ds_aspect == D3D12_TCOPY_ASPECT_STENCIL) {
      if (ds != PIPE_FORMAT_Z24_UNORM_S8_UINT &&
          ds != PIPE_FORMAT_Z32_FLOAT_S8X24_UINT)
         return false;
      return color == PIPE_FORMAT_R8_UINT || color == PIPE_FORMAT_R8_SINT ||
             color == PIPE_FORMAT_R8_UNORM || color == PIPE_FORMAT_R8_SNORM;
   }
   if (ds_aspect != D3D12_TCOPY_ASPECT_DEPTH)
      return false;
   switch (ds) {
   case PIPE_FORMAT_Z32_FLOAT:
   case PIPE_FORMAT_Z32_FLOAT_S8X24_UINT:
   case PIPE_FORMAT_Z24_UNORM_S8_UINT:
      return color == PIPE_FORMAT_R32_FLOAT || color == PIPE_FORMAT_R32_UINT ||
             color == PIPE_FORMAT_R32_SINT;
   case PIPE_FORMAT_Z16_UNORM:
      return color == PIPE_FORMAT_R16_FLOAT || color == PIPE_FORMAT_R16_UNORM ||
             color == PIPE_FORMAT_R16_SNORM || color == PIPE_FORMAT_R16_UINT ||
             color == PIPE_FORMAT_R16_SINT;
   default:
      return false;
   }
}

/* 两个纹理的一对平面能否交给 vkCmdCopyImage2 按位拷贝。CopyTextureRegion
 * （d3d12_tcopy_plan_image_to_image）与 CopyResource（d3d12_cmd_copy.c）都按本函数
 * 判，同 vkd3d-proton 两个入口共用 d3d12_command_list_copy_image_barrier_flags
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:9781-9836]。
 * - 两端 aspect 相同：块字节数（d3d12_tcopy_texture_block，按平面的拷贝足迹格式
 *   计）相同时可拷，不同时返回 ERR_FORMAT_MISMATCH。
 * - 两端 aspect 不同：vkCmdCopyImage2 要求两端 aspect 相同
 *   （VUID-vkCmdCopyImage2-srcImage-01551），启用 maintenance8 之后放宽到
 *   formats-compatible-zs-color 名单里的组合（d3d12_tcopy_zs_color_compatible）。
 *   maintenance8 为真、一端是颜色、且两端格式在名单里时可拷，不再比块字节数
 *   （名单只列大小相同的组合）；其余情况（未启用、深度与模板之间、名单外的格式）
 *   返回 ERR_ASPECT_MISMATCH。maintenance8 为真表示内部设备启用了它（后端表
 *   gfx_caps 的同名项）。
 * D3D12 允许的深度模板与颜色互拷组合都在名单里；名单外的组合跨了 D3D12 的
 * 格式组，是应用的错误。vkd3d-proton 也只在 maintenance8 启用时对这类组合录
 * 拷贝命令，未启用时改用着色器拷贝 [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:9833-9836]；
 * PanVK 报告 maintenance8，内部设备照报告启用（panvk_d3d12_device.c），未启用
 * 的一支现在走不到，走到时由调用方写原因跳过。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_formats_copyable(const D3D12DDIARG_CREATERESOURCE_0109 *src_texture,
                             uint32_t src_aspects,
                             const D3D12DDIARG_CREATERESOURCE_0109 *dst_texture,
                             uint32_t dst_aspects, bool maintenance8)
{
   struct d3d12_texture_rules_block src_block, dst_block;
   bool src_color, dst_color, listed;

   if (src_aspects == dst_aspects) {
      d3d12_tcopy_texture_block(src_texture, src_aspects, &src_block);
      d3d12_tcopy_texture_block(dst_texture, dst_aspects, &dst_block);
      return src_block.bytes == dst_block.bytes
                ? D3D12_TCOPY_OK
                : D3D12_TCOPY_ERR_FORMAT_MISMATCH;
   }
   src_color = src_aspects == D3D12_TCOPY_ASPECT_COLOR;
   dst_color = dst_aspects == D3D12_TCOPY_ASPECT_COLOR;
   listed = maintenance8 && src_color != dst_color &&
            (src_color ? d3d12_tcopy_zs_color_compatible(dst_texture,
                                                         dst_aspects,
                                                         src_texture)
                       : d3d12_tcopy_zs_color_compatible(src_texture,
                                                         src_aspects,
                                                         dst_texture));
   return listed ? D3D12_TCOPY_OK : D3D12_TCOPY_ERR_ASPECT_MISMATCH;
}

/* 图像之间的计划，按 vkd3d-proton 的 d3d12_command_list_init_copy_texture_region
 * 与 vk_image_copy_from_d3d12
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:10328-10350]、
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:9622-9713]：
 * - 格式相容按 d3d12_tcopy_formats_copyable 判（CopyResource 用同一个函数）。
 *   两端 aspect 不同而不相容时返回 ERR_ASPECT_MISMATCH，out 的两个 aspect 已填好
 *   供原因行写出；aspect 相同而块字节数不同时返回 ERR_FORMAT_MISMATCH。
 * - 全部换算按块计：目的坐标与源方框起点除以各自的块宽高；源一侧的块数取
 *   mip 尺寸（向上取整到块）减源起点与方框块数两者的较小者，再与目的一侧
 *   mip 的块数减目的起点取较小者；任一维为 0（裁空）返回 ERR_BOX_EMPTY。
 * - 交出的偏移是块数乘各自的块宽高，大小是块数乘源的块宽高、再裁到源 mip 尺寸
 *   减源偏移（Vulkan 的大小按源纹素计，块压缩与非压缩之间按块对应）。
 * 方框为空表示整个源子资源；右不大于左、下不大于上或后不大于前回
 * ERR_BOX_EMPTY；负坐标返回 ERR_BOX_RANGE。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_plan_image_to_image(
   const D3D12DDIARG_CREATERESOURCE_0109 *src_texture, uint32_t src_subresource,
   const D3D12DDIARG_CREATERESOURCE_0109 *dst_texture, uint32_t dst_subresource,
   uint32_t dst_x, uint32_t dst_y, uint32_t dst_z, const D3D12DDI_BOX *box,
   bool maintenance8, struct d3d12_tcopy_image_copy *out)
{
   struct d3d12_texture_rules_block src_block, dst_block;
   uint32_t src_mip_extent[3], dst_mip_extent[3];
   uint64_t src_blocks[3], dst_blocks[3], src_start[3], dst_start[3];
   uint64_t copy_blocks[3];
   unsigned src_mip, src_layer, dst_mip, dst_layer;
   uint32_t src_aspects, dst_aspects;
   uint32_t src_bw[3], dst_bw[3];
   enum d3d12_tcopy_error err;
   unsigned k;

   if (src_texture == NULL || dst_texture == NULL || out == NULL)
      return D3D12_TCOPY_ERR_NULL_ARGUMENT;
   memset(out, 0, sizeof(*out));

   err = d3d12_tcopy_subresource_plan(src_texture, src_subresource, &src_mip,
                                      &src_layer, src_mip_extent, &src_aspects);
   if (err != D3D12_TCOPY_OK)
      return err;
   err = d3d12_tcopy_subresource_plan(dst_texture, dst_subresource, &dst_mip,
                                      &dst_layer, dst_mip_extent, &dst_aspects);
   if (err != D3D12_TCOPY_OK)
      return err;

   d3d12_tcopy_texture_block(src_texture, src_aspects, &src_block);
   d3d12_tcopy_texture_block(dst_texture, dst_aspects, &dst_block);
   if (src_block.bytes == 0 || dst_block.bytes == 0)
      return D3D12_TCOPY_ERR_FORMAT;
   out->src_aspects = src_aspects;
   out->dst_aspects = dst_aspects;
   err = d3d12_tcopy_formats_copyable(src_texture, src_aspects, dst_texture,
                                      dst_aspects, maintenance8);
   if (err != D3D12_TCOPY_OK)
      return err;

   if (box != NULL) {
      if (box->Right <= box->Left || box->Bottom <= box->Top ||
          box->Back <= box->Front)
         return D3D12_TCOPY_ERR_BOX_EMPTY;
      if (box->Left < 0 || box->Top < 0 || box->Front < 0)
         return D3D12_TCOPY_ERR_BOX_RANGE;
   }

   src_bw[0] = src_block.width;
   src_bw[1] = src_block.height;
   src_bw[2] = 1;
   dst_bw[0] = dst_block.width;
   dst_bw[1] = dst_block.height;
   dst_bw[2] = 1;
   dst_start[0] = dst_x;
   dst_start[1] = dst_y;
   dst_start[2] = dst_z;
   for (k = 0; k < 3; k++) {
      uint64_t src_full =
         ((uint64_t)src_mip_extent[k] + src_bw[k] - 1) / src_bw[k];
      uint64_t dst_full =
         ((uint64_t)dst_mip_extent[k] + dst_bw[k] - 1) / dst_bw[k];

      dst_start[k] /= dst_bw[k];
      dst_blocks[k] = dst_start[k] < dst_full ? dst_full - dst_start[k] : 0;
      src_start[k] = 0;
      src_blocks[k] = src_full;
      if (box != NULL) {
         const int32_t lo[3] = { box->Left, box->Top, box->Front };
         const int32_t hi[3] = { box->Right, box->Bottom, box->Back };
         uint64_t box_blocks =
            ((uint64_t)(hi[k] - lo[k]) + src_bw[k] - 1) / src_bw[k];

         src_start[k] = (uint64_t)lo[k] / src_bw[k];
         if (src_start[k] > src_full)
            src_start[k] = src_full;
         src_blocks[k] = src_full - src_start[k];
         if (box_blocks < src_blocks[k])
            src_blocks[k] = box_blocks;
      }
      copy_blocks[k] = src_blocks[k] < dst_blocks[k] ? src_blocks[k]
                                                     : dst_blocks[k];
      if (copy_blocks[k] == 0)
         return D3D12_TCOPY_ERR_BOX_EMPTY;
   }

   out->src_aspects = src_aspects;
   out->src_mip_level = src_mip;
   out->src_array_layer = src_layer;
   out->dst_aspects = dst_aspects;
   out->dst_mip_level = dst_mip;
   out->dst_array_layer = dst_layer;
   for (k = 0; k < 3; k++) {
      uint64_t extent = copy_blocks[k] * src_bw[k];
      uint64_t src_room;

      out->src_offset[k] = (uint32_t)(src_start[k] * src_bw[k]);
      out->dst_offset[k] = (uint32_t)(dst_start[k] * dst_bw[k]);
      src_room = (uint64_t)src_mip_extent[k] - out->src_offset[k];
      out->extent[k] = (uint32_t)(extent < src_room ? extent : src_room);
   }
   return D3D12_TCOPY_OK;
}

/* 缓冲一侧的末字节（不含，两个方向相同）：缓冲偏移 + (深度 − 1) × 片距 + (块行数 − 1) ×
 * 行距 + 一行块的字节数。块行数是图像高度按块高向上取整，块高为 4 的 BC 格
 * 式一行块覆盖 4 行纹素。三种展开方式（整段、按片、按块行）的片步长都是
 * SlicePitch、行步长都是行距，末字节相同。与 vkd3d-proton 计算足迹大小的
 * 块行数口径相同 [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:9611-9613]。
 * 64 位加法回绕时回假。 */
static inline bool
d3d12_tcopy_plan_buffer_end(const struct d3d12_tcopy_plan *plan,
                            uint64_t *out_end)
{
   uint64_t end, rows, term;

   if (plan == NULL || out_end == NULL || plan->block_width == 0 ||
       plan->block_height == 0 || plan->image_extent[0] == 0 ||
       plan->image_extent[1] == 0 || plan->image_extent[2] == 0)
      return false;
   end = plan->buffer_offset;
   *out_end = end;
   term = (uint64_t)(plan->image_extent[2] - 1) * plan->slice_pitch;
   if (end > UINT64_MAX - term)
      return false;
   end += term;
   rows = ((uint64_t)plan->image_extent[1] + plan->block_height - 1) /
          plan->block_height;
   term = (rows - 1) * plan->row_pitch;
   if (end > UINT64_MAX - term)
      return false;
   end += term;
   term = (((uint64_t)plan->image_extent[0] + plan->block_width - 1) /
           plan->block_width) *
          plan->block_bytes;
   if (end > UINT64_MAX - term)
      return false;
   end += term;
   *out_end = end;
   return true;
}

/* 展开计划里的第 index 段。整段拷贝只有一段，字段照计划复制。按片拆段
 * （split_slices）时第 index 段是第 index 片：缓冲偏移加片号 × 片距，图像 z
 * 是方框 z 加片号、深度为 1，两个步长照计划。按块行拆段（split_rows）时按
 * （片, 行）展开：片号是 index ÷ 每片行数、行号是余数，缓冲偏移加片号 × 片距
 * 与行号 × 行距，图像 y 加行号 × 块高、z 是方框 z 加片号、深度为 1，高度取剩
 * 余行数与块高的较小者，两个步长写 0。index 越界时输出清零。 */
static inline void
d3d12_tcopy_plan_segment(const struct d3d12_tcopy_plan *plan, uint32_t index,
                         struct d3d12_tcopy_region *out)
{
   uint32_t slice, row, remaining;

   if (out == NULL)
      return;
   memset(out, 0, sizeof(*out));
   if (plan == NULL || index >= plan->segment_count)
      return;

   out->aspects = plan->aspects;
   out->mip_level = plan->mip_level;
   out->base_array_layer = plan->base_array_layer;
   out->layer_count = plan->layer_count;
   memcpy(out->image_offset, plan->image_offset, sizeof(out->image_offset));
   memcpy(out->image_extent, plan->image_extent, sizeof(out->image_extent));
   if (!plan->split_rows) {
      out->buffer_offset = plan->buffer_offset;
      out->buffer_row_length = plan->buffer_row_length;
      out->buffer_image_height = plan->buffer_image_height;
      if (plan->split_slices) {
         out->buffer_offset += (uint64_t)index * plan->slice_pitch;
         out->image_offset[2] = plan->image_offset[2] + index;
         out->image_extent[2] = 1;
      }
      return;
   }

   slice = index / plan->rows_per_slice;
   row = index % plan->rows_per_slice;
   out->buffer_offset = plan->buffer_offset +
                        (uint64_t)slice * plan->slice_pitch +
                        (uint64_t)row * plan->row_pitch;
   out->buffer_row_length = 0;
   out->buffer_image_height = 0;
   out->image_offset[1] += row * plan->block_height;
   out->image_offset[2] = plan->image_offset[2] + slice;
   out->image_extent[2] = 1;
   remaining = plan->image_extent[1] - row * plan->block_height;
   out->image_extent[1] =
      remaining < plan->block_height ? remaining : plan->block_height;
}

/* ---- 打包 4:2:2 视频格式（YUY2）的横向单位 --------------------------------
 * D3D12 一侧按像素描述 YUY2：运行时的格式表把 YUY2 记为每单位 16 位、宽按 2
 * 对齐的非块压缩格式（[参考: mesa/subprojects/DirectX-Headers-1.0/src/
 * d3dx12_property_format_table.cpp:777] 的 BitsPerUnit 16、WidthAlignment 2），
 * 放置足迹的 PhysicalWidth、方框与目的坐标都是像素；开发板实测运行时对
 * 1280×736 的 YUY2 纹理交 physical=1280x736x1、pitch=2560。驱动建的图像是平面 0
 * 的取样别名（R8G8B8A8_UNORM，一个纹素是一对像素 Y0 Cb Y1 Cr，宽为像素宽的一半，
 * 见 d3d12_layout_rules_video_params），块几何与平面尺寸都按这个别名回答。
 * 两侧不换算时，1280 个像素会被当作 1280 个 4 字节纹素，行距 2560 容不下一行，
 * 拷贝按行距不足跳过。
 *
 * 换算在解足迹与出计划之前做一次：足迹格式换成别名格式、宽除以每纹素的像素数
 * （向上取整），方框的左右与目的坐标的 x 同样相除；其余字段（行距、片距、高、
 * 深、起点）不变。别名格式的块是 1×1，足迹的 Physical* 按块读还是按纹素读结果
 * 相同。像素坐标不是每纹素像素数的倍数时返回 ERR_ALIGNMENT：D3D12 要求 YUY2 的
 * 拷贝坐标按宽度对齐值 2 对齐，半个纹素拷不出来。 */

/* 每个图像纹素的像素数：单平面打包的视频格式取公共层平面 0 的宽除数（YUY2 为
 * 2，AYUV 为 1），其余格式为 1。 */
static inline unsigned
d3d12_tcopy_pixels_per_texel(DXGI_FORMAT format)
{
   const struct VfmtInfo *info;

   if (!d3d12_format_is_video(format))
      return 1u;
   info = vfmtGetInfo((uint32_t)format);
   if (info == NULL || info->num_planes != 1u || info->planes[0].width_div < 2u)
      return 1u;
   return info->planes[0].width_div;
}

/* 换算的结果：layout_data 与 box 指向交给解足迹与计划函数的数据（无需换算时
 * 指向调用方的原数据），coords 是换算后的目的坐标。三个 *_converted 记下哪一
 * 项已换成图像纹素，拒绝行据此写各项的单位；footprint_raw_* 是换算前足迹的格
 * 式与宽（像素），只在 footprint_converted 为真时有意义。 */
struct d3d12_tcopy_packed {
   unsigned box_pixels;       /* 方框一侧每纹素的像素数 */
   unsigned coords_pixels;    /* 目的坐标一侧每纹素的像素数 */
   unsigned footprint_pixels; /* 足迹一侧每纹素的像素数（没有足迹时为 1） */
   bool coords_converted;
   bool box_converted;
   bool footprint_converted;
   DXGI_FORMAT footprint_raw_format;
   uint32_t footprint_raw_width;
   union {
      D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT physical;
      D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT virt;
   } layout;
   D3D12DDI_BOX box_storage;
   const void *layout_data;
   const D3D12DDI_BOX *box;
   uint32_t coords[3];
};

static inline uint32_t
d3d12_tcopy_pixels_to_texels(uint32_t pixels, unsigned per_texel)
{
   return (uint32_t)(((uint64_t)pixels + per_texel - 1u) / per_texel);
}

/* 换算一次拷贝的像素单位。box_format 是方框所在一侧的纹理格式（图像到缓冲与
 * 图像之间是源纹理，缓冲到图像是目的纹理：源方框在足迹里，按目的纹理的像素
 * 计）；coords_format 是目的坐标所在一侧的纹理格式；footprint_format 是缓冲
 * 一侧足迹描述的纹理格式，没有足迹（图像之间）时传 DXGI_FORMAT_UNKNOWN。
 * 足迹只换算布局 1、2，且足迹自身的格式等于该纹理格式时才换（其余照原样交给
 * 解足迹，由它按自己的规则判）。方框的左右有一边为负时方框与目的坐标都不换：
 * 这次拷贝由方框计划按负坐标拒绝，两者保持同一单位（像素），拒绝行写出的就是
 * 应用交来的值。 */
static inline enum d3d12_tcopy_error
d3d12_tcopy_packed_prepare(DXGI_FORMAT box_format, DXGI_FORMAT coords_format,
                           DXGI_FORMAT footprint_format, uint32_t layout,
                           const void *layout_data, const uint32_t coords[3],
                           const D3D12DDI_BOX *box,
                           struct d3d12_tcopy_packed *out)
{
   if (out == NULL || coords == NULL)
      return D3D12_TCOPY_ERR_NULL_ARGUMENT;
   memset(out, 0, sizeof(*out));
   out->box_pixels = d3d12_tcopy_pixels_per_texel(box_format);
   out->coords_pixels = d3d12_tcopy_pixels_per_texel(coords_format);
   out->footprint_pixels = footprint_format != DXGI_FORMAT_UNKNOWN
                              ? d3d12_tcopy_pixels_per_texel(footprint_format)
                              : 1u;
   out->layout_data = layout_data;
   out->box = box;
   memcpy(out->coords, coords, sizeof(out->coords));

   /* 负坐标留给方框计划判；这时目的坐标也不换，见函数说明。空方框（左右相
    * 等）仍然换算，由方框计划判空。 */
   const bool box_negative = box != NULL && (box->Left < 0 || box->Right < 0);

   if (out->coords_pixels > 1u && !box_negative) {
      if (coords[0] % out->coords_pixels != 0)
         return D3D12_TCOPY_ERR_ALIGNMENT;
      out->coords[0] = coords[0] / out->coords_pixels;
      out->coords_converted = true;
   }

   if (out->box_pixels > 1u && box != NULL && !box_negative) {
      if ((uint64_t)box->Left % out->box_pixels != 0 ||
          (uint64_t)box->Right % out->box_pixels != 0)
         return D3D12_TCOPY_ERR_ALIGNMENT;
      out->box_storage = *box;
      out->box_storage.Left = box->Left / (int)out->box_pixels;
      out->box_storage.Right = box->Right / (int)out->box_pixels;
      out->box = &out->box_storage;
      out->box_converted = true;
   }

   if (out->footprint_pixels > 1u && layout_data != NULL) {
      const struct VfmtInfo *info = vfmtGetInfo((uint32_t)footprint_format);
      const DXGI_FORMAT alias = (DXGI_FORMAT)info->planes[0].view_format;

      if (layout == D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED) {
         out->layout.physical =
            *(const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *)
               layout_data;
         if (out->layout.physical.Format == footprint_format) {
            out->footprint_raw_format = out->layout.physical.Format;
            out->footprint_raw_width = out->layout.physical.PhysicalWidth;
            out->footprint_converted = true;
            out->layout.physical.Format = alias;
            out->layout.physical.PhysicalWidth = d3d12_tcopy_pixels_to_texels(
               out->layout.physical.PhysicalWidth, out->footprint_pixels);
            out->layout_data = &out->layout.physical;
         }
      } else if (layout == D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED) {
         out->layout.virt =
            *(const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT *)
               layout_data;
         if (out->layout.virt.Format == footprint_format) {
            out->footprint_raw_format = out->layout.virt.Format;
            /* 虚拟布局的 PhysicalWidth 可以为 0，这时宽取 VirtualWidth。 */
            out->footprint_raw_width = out->layout.virt.PhysicalWidth != 0
                                          ? out->layout.virt.PhysicalWidth
                                          : out->layout.virt.VirtualWidth;
            out->footprint_converted = true;
            out->layout.virt.Format = alias;
            out->layout.virt.PhysicalWidth = d3d12_tcopy_pixels_to_texels(
               out->layout.virt.PhysicalWidth, out->footprint_pixels);
            out->layout.virt.VirtualWidth = d3d12_tcopy_pixels_to_texels(
               out->layout.virt.VirtualWidth, out->footprint_pixels);
            out->layout_data = &out->layout.virt;
         }
      }
   }
   return D3D12_TCOPY_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_TCOPY_RULES_H */
