/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 编码布局的常量与纯函数（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 能力查询的 ENCODER_HEAP_SIZE 与 RESOURCE_REQUIREMENTS 按本头计算，编码实现
 * 模块共用同一份定义：
 *   - 编码器堆的 L0 字节数（MemoryPoolL0Size）：堆内包含四部分驱动自有内存，
 *     不含应用的压缩码流缓冲与输出重建帧纹理。第一块为输入副本面（伴随队列将
 *     应用 NV12 拷入，编码核从中读取，行距取 256 的倍数，容量按 4096 取整）；
 *     H.264 另含第二块 POC 类型 2 暂存（两半分别存放编码核写出的片与工作线程
 *     改写后的片，每半与输入副本面同大）；第三块为元数据暂存与临时重建帧区
 *     （前 16 槽每槽 4096 字节存放不透明元数据，其后紧接一份 recon.total_bytes
 *     的临时重建帧区，供未置 USED_AS_REFERENCE_PICTURE 且未传入重建帧资源的帧
 *     写出 FBC 与缩略帧）；第四块为 ROI 配置块（两槽，每槽的基础块与 QP 块各按
 *     4096 取整，编码核按每 16×16 一块的 QP 图读它）。
 *   - 重建帧一片内的四块：FBC 头、FBC 体、缩略帧、HEVC 的同位运动矢量。体紧接
 *     头之后（编码库按头地址加头大小计算体地址），缩略帧与同位运动矢量的起点按
 *     4096 取整。VIDEO_ENCODE_REFERENCE_ONLY 资源的每片按该合计预留。
 *   - 一帧的不透明元数据布局：前 96 字节与可读布局（D3D12DDI_VIDEO_ENCODER_
 *     OUTPUT_METADATA_0083_0 加一项子区域元数据）逐字节相同，其后为诊断字段
 *     （结果判定的结论、原因码、0xE0A 的九个原值与用户序号）。解析入口因此仅
 *     做一次 96 字节的拷贝。
 *   - 码流缓冲与元数据缓冲的访问对齐（RESOURCE_REQUIREMENTS 的两项）。
 *
 * 编码标准的取值（D3D12DDI_VIDEO_ENCODER_CODEC_0080）在本头定义，与
 * d3d12_video_caps.c 中对 DDI 枚举的编译期断言互为印证。
 *
 * 本头仅含静态内联函数与结构定义，C 与 C++ 均可包含。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_ENC_LAYOUT_H
#define D3D12_VIDEO_ENC_LAYOUT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 编码库的布局函数（rkvenc 的包含目录）与本前端的 D3D12 取值常量。 */
#include "venc_h264.h"
#include "venc_h265.h"
#include "d3d12_video_enc_map.h"
#include "venc_roi.h"

/* 编码标准（D3D12DDI_VIDEO_ENCODER_CODEC_0080 的 H264 与 HEVC）。 */
#define D3D12_VIDEO_ENC_CODEC_H264 0u
#define D3D12_VIDEO_ENC_CODEC_HEVC 1u

/* 编码标准与换算头的 D3D12 profile/level 常量同源（d3d12_video_enc_map.h 的注释：由使用方
 * 在 D3D12 前端编译期断言与 WDK 头相等，断言在 d3d12_video_caps.c）。 */
#define D3D12_VIDEO_ENC_H264_LEVEL_MAX VENC_D3D12_H264_LEVEL_52
#define D3D12_VIDEO_ENC_HEVC_LEVEL_MAX VENC_D3D12_HEVC_LEVEL_6

/* ---- 编码器堆的块大小 --------------------------------------------------------- */

/* 输入副本面的行距对齐：与公共层给 D3D12 NV12 的行距同一取法（不小于宽、按 256
 * 取整），通常可以把应用的一行整行拷进副本面。编码库另要求行距是 16 的倍数，
 * 256 是 16 的倍数。 */
#define D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN 256u

/* 堆里的块与重建帧一片内的各块按 4 KiB 向上取整（与公共层的层大小同一对齐，
 * VideoFormatLayout.h 的 vfmtFillLayout 把层按 4096 取整）。 */
#define D3D12_VIDEO_ENC_HEAP_ALIGN 4096u

/* 元数据暂存块的槽数与每槽字节数。主上下文对每一延后段等待 X >= k，元数据伴随段
 * 等待本段的 P，而该 P 排在上一延后段等待 X 之后，因此同一槽上一次的伴随拷贝必在
 * 工作线程再次写入该槽之前完成。槽数取 16 为录制与执行之间预留余量；每槽 4096 字节
 * 按页对齐，容纳单帧不透明元数据 [推断]。 */
#define D3D12_VIDEO_ENC_META_SLOTS      16u
#define D3D12_VIDEO_ENC_META_SLOT_BYTES 4096u

/* 一份输入副本面的布局。stride 是亮度与色度共用的行距（256 的倍数）；
 * aligned_height 是按库的要求对齐后的行数；chroma_start 是色度平面的起点；
 * input_bytes 是库算出的 NV12 输入最小大小；face_bytes 是它在堆里占的字节数
 * （按 D3D12_VIDEO_ENC_HEAP_ALIGN 取整）。 */
struct d3d12_video_enc_input_layout {
   uint32_t     stride;
   uint32_t     aligned_height;
   uint64_t     chroma_start;
   uint64_t     input_bytes;
   uint64_t     face_bytes;
};

/* 编码器堆的一块内部块（输入副本面，或 H.264 POC 类型 2 暂存的一半）的三个视图
 * 由同一块驱动内部堆交出，结构定义在 d3d12_video_enc.h（cpu 是保持到拆堆的 CPU
 * 映射，va32 是写表里用的 32 位视频地址，buffer 是伴随段拷贝用的整块 VkBuffer）。 */

/*
 * 输入副本面的布局。codec 取 D3D12_VIDEO_ENC_CODEC_*，profile 取 D3D12 的
 * profile 枚举值（H.264 MAIN=0、HIGH=1，HEVC MAIN=0），width、height 是图像的
 * 像素尺寸。行距取不小于宽且按 D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN 取整的最小值，
 * 宽度与高度的合法性由库的布局函数判。成功返回 0 并写 *out；布局函数拒绝（尺寸
 * 界、profile、行距）时回它的原因码，不写 *out。
 */
static inline int
d3d12_video_enc_input_layout(unsigned codec, unsigned profile, unsigned width,
                             unsigned height,
                             struct d3d12_video_enc_input_layout *out)
{
   uint32_t stride;

   if (out == NULL)
      return (int)VENC_H264_LAYOUT_REJ_STRIDE_MIN;
   stride = (uint32_t)width;
   stride = (stride + D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN - 1u) /
            D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN *
            D3D12_VIDEO_ENC_INPUT_STRIDE_ALIGN;
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      struct VENC_H264_LAYOUT h264;
      uint32_t profile_idc;
      uint32_t code;

      switch (profile) {
      case VENC_D3D12_H264_PROFILE_MAIN:
         profile_idc = VENC_H264_PROFILE_MAIN;
         break;
      case VENC_D3D12_H264_PROFILE_HIGH:
         profile_idc = VENC_H264_PROFILE_HIGH;
         break;
      default:
         return (int)VENC_H264_CFG_REJ_PROFILE;
      }
      code = venc_h264_layout((uint32_t)width, (uint32_t)height, profile_idc,
                              stride, &h264, NULL);
      if (code != VENC_H264_LAYOUT_OK)
         return (int)code;
      out->stride = h264.StrideY;
      out->aligned_height = h264.AlignH;
      out->chroma_start = h264.ChromaStart;
      out->input_bytes = h264.InputSize;
      out->face_bytes = (h264.InputSize + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) /
                        D3D12_VIDEO_ENC_HEAP_ALIGN * D3D12_VIDEO_ENC_HEAP_ALIGN;
      return 0;
   }
   if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      struct VENC_H265_LAYOUT h265;
      uint32_t code;

      if (profile != VENC_D3D12_HEVC_PROFILE_MAIN)
         return (int)VENC_H265_CFG_REJ_PROFILE;
      code = venc_h265_layout((uint32_t)width, (uint32_t)height,
                              VENC_H265_PROFILE_MAIN, stride, &h265, NULL);
      if (code != VENC_H265_LAYOUT_OK)
         return (int)code;
      out->stride = h265.StrideY;
      out->aligned_height = h265.AlignH;
      out->chroma_start = h265.ChromaStart;
      out->input_bytes = h265.InputSize;
      out->face_bytes = (h265.InputSize + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) /
                        D3D12_VIDEO_ENC_HEAP_ALIGN * D3D12_VIDEO_ENC_HEAP_ALIGN;
      return 0;
   }
   return (int)VENC_H264_CFG_REJ_PROFILE;
}

/* ---- 只供参考资源的重建帧 ----------------------------------------------------- */

/* 一层的重建帧字节数按 4 KiB 向上取整，与公共层的层大小同一对齐（VideoFormatLayout.h
 * 的 vfmtFillLayout 把层按 4096 取整）。 */
#define D3D12_VIDEO_ENC_RECON_ALIGN D3D12_VIDEO_ENC_HEAP_ALIGN

/*
 * 只供参考资源（D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY）每片
 * 内四块的布局：一片里依次是 FBC 头、FBC 体、缩略帧与 HEVC 的同位运动矢量。
 * FBC 体必须紧跟 FBC 头：编码库按"头的地址加 FbcHdrSize"算体的地址（venc_h264_
 * frame.c 的 RecnBodyWrite），因此体的偏移就是 FbcHdrSize，不另加对齐（头的大小
 * 本身按 8 KiB 对齐，已是 4096 的倍数）。缩略帧与同位运动矢量的起点按
 * D3D12_VIDEO_ENC_RECON_ALIGN 取整，末尾按同一对齐补到 total_bytes。H.264 没有
 * 同位运动矢量块（大小为 0，colocated_mv_offset 等于 total_bytes）。各块的字节
 * 数一并交出，供写表时算四块的地址。
 */
struct d3d12_video_enc_recon_layout {
   uint64_t     fbc_header_offset;
   uint64_t     fbc_body_offset;
   uint64_t     thumbnail_offset;
   uint64_t     colocated_mv_offset;
   uint64_t     total_bytes;
   uint64_t     fbc_header_bytes;
   uint64_t     fbc_body_bytes;
   uint64_t     thumbnail_bytes;
   uint64_t     colocated_mv_bytes;
};

/*
 * 重建帧一片的布局。codec 与 profile 同上（H.264 只收 MAIN、HIGH，HEVC 只收
 * MAIN），width、height 是图像的像素尺寸；行距取不小于宽且按库的行距对齐（16
 * 字节）的最小值，与 d3d12_video_enc_input_layout 的副本面不同源。成功返回 0 并
 * 写 *out；库拒绝时回它的原因码，不写 *out。
 */
static inline int
d3d12_video_enc_recon_layout(unsigned codec, unsigned profile, unsigned width,
                             unsigned height,
                             struct d3d12_video_enc_recon_layout *out)
{
   struct d3d12_video_enc_recon_layout layout;
   uint32_t stride;
   uint32_t code;

   if (out == NULL)
      return (int)VENC_H264_LAYOUT_REJ_STRIDE_MIN;
   stride = (uint32_t)width;
   stride = (stride + VENC_H264_STRIDE_ALIGN - 1u) / VENC_H264_STRIDE_ALIGN *
            VENC_H264_STRIDE_ALIGN;

   memset(&layout, 0, sizeof layout);
   if (codec == D3D12_VIDEO_ENC_CODEC_H264) {
      struct VENC_H264_LAYOUT h264;
      uint32_t profile_idc;

      switch (profile) {
      case VENC_D3D12_H264_PROFILE_MAIN:
         profile_idc = VENC_H264_PROFILE_MAIN;
         break;
      case VENC_D3D12_H264_PROFILE_HIGH:
         profile_idc = VENC_H264_PROFILE_HIGH;
         break;
      default:
         return (int)VENC_H264_CFG_REJ_PROFILE;
      }
      code = venc_h264_layout((uint32_t)width, (uint32_t)height, profile_idc,
                              stride, &h264, NULL);
      if (code != VENC_H264_LAYOUT_OK)
         return (int)code;
      layout.fbc_header_bytes = h264.FbcHdrSize;
      layout.fbc_body_bytes = h264.FbcBdySize;
      layout.thumbnail_bytes = h264.ThumbSize;
      layout.colocated_mv_bytes = 0;
   } else if (codec == D3D12_VIDEO_ENC_CODEC_HEVC) {
      struct VENC_H265_LAYOUT h265;

      if (profile != VENC_D3D12_HEVC_PROFILE_MAIN)
         return (int)VENC_H265_CFG_REJ_PROFILE;
      code = venc_h265_layout((uint32_t)width, (uint32_t)height,
                              VENC_H265_PROFILE_MAIN, stride, &h265, NULL);
      if (code != VENC_H265_LAYOUT_OK)
         return (int)code;
      layout.fbc_header_bytes = h265.FbcHdrSize;
      layout.fbc_body_bytes = h265.FbcBdySize;
      layout.thumbnail_bytes = h265.ThumbSize;
      layout.colocated_mv_bytes = h265.CmvSize;
   } else {
      return (int)VENC_H264_CFG_REJ_PROFILE;
   }

   layout.fbc_header_offset = 0;
   layout.fbc_body_offset = layout.fbc_header_bytes;
   layout.thumbnail_offset = (layout.fbc_body_offset + layout.fbc_body_bytes +
                              D3D12_VIDEO_ENC_RECON_ALIGN - 1u) /
                             D3D12_VIDEO_ENC_RECON_ALIGN *
                             D3D12_VIDEO_ENC_RECON_ALIGN;
   layout.colocated_mv_offset = (layout.thumbnail_offset + layout.thumbnail_bytes +
                                 D3D12_VIDEO_ENC_RECON_ALIGN - 1u) /
                                D3D12_VIDEO_ENC_RECON_ALIGN *
                                D3D12_VIDEO_ENC_RECON_ALIGN;
   layout.total_bytes = (layout.colocated_mv_offset + layout.colocated_mv_bytes +
                         D3D12_VIDEO_ENC_RECON_ALIGN - 1u) /
                        D3D12_VIDEO_ENC_RECON_ALIGN *
                        D3D12_VIDEO_ENC_RECON_ALIGN;
   *out = layout;
   return 0;
}

/* ---- ROI 配置块（QP 图的硬件格式） ------------------------------------------- */

/* 堆里 ROI 配置块的槽数：两条编码队列共用一个堆时各占一槽（工作线程等本帧的
 * 结果才返回，同一队列同一时间只占一槽）。 */
#define D3D12_VIDEO_ENC_ROI_SLOTS 2u

/* 一槽 ROI 配置块在堆里的布局：基础块与 QP 块各按 4 KiB 取整后依次相邻，槽从
 * 页边界开始，第二槽的起点是第一槽的起点加 slot_bytes。map_w、map_h 是 16×16
 * 图块的列数与行数（图的项数就是两者相乘）；base_bytes、qp_bytes 是两块的实际
 * 字节数（编码库 venc_roi_size 的原值，写入时不得越界）；base_offset、qp_offset
 * 是两块在槽内的偏移。 */
struct d3d12_video_enc_roi_layout {
   uint32_t     map_w;
   uint32_t     map_h;
   uint32_t     base_bytes;
   uint32_t     qp_bytes;
   uint32_t     base_offset;
   uint32_t     qp_offset;
   uint64_t     slot_bytes;
};

/* 一槽 ROI 配置块的大小与内部偏移。codec 取 D3D12_VIDEO_ENC_CODEC_*，width、
 * height 是堆的分辨率清单里最大一项的像素尺寸；图块数与两块字节数由编码库的
 * venc_roi_size 算，格式只在编码库写一次（D3D12 层不出现位偏移）。成功返回 0 并
 * 写 *out；编码标准不在两种里或编码库拒绝尺寸时回原因码（venc_roi.h 的
 * VENC_ROI_REJ_*），不写 *out。 */
static inline int
d3d12_video_enc_roi_layout(unsigned codec, unsigned width, unsigned height,
                           struct d3d12_video_enc_roi_layout *out)
{
   VENC_ROI_SIZE size;
   uint32_t roi_codec;
   uint32_t code;

   if (out == NULL)
      return (int)VENC_ROI_REJ_POINTER;
   if (codec == D3D12_VIDEO_ENC_CODEC_H264)
      roi_codec = VENC_ROI_CODEC_H264;
   else if (codec == D3D12_VIDEO_ENC_CODEC_HEVC)
      roi_codec = VENC_ROI_CODEC_HEVC;
   else
      return (int)VENC_ROI_REJ_CODEC;
   code = venc_roi_size(roi_codec, width, height, &size, NULL);
   if (code != VENC_ROI_OK)
      return (int)code;

   memset(out, 0, sizeof(*out));
   out->map_w = size.MapW;
   out->map_h = size.MapH;
   out->base_bytes = size.BaseBytes;
   out->qp_bytes = size.QpBytes;
   out->base_offset = 0;
   out->qp_offset = (size.BaseBytes + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) /
                    D3D12_VIDEO_ENC_HEAP_ALIGN * D3D12_VIDEO_ENC_HEAP_ALIGN;
   out->slot_bytes =
      (uint64_t)out->qp_offset +
      (uint64_t)((size.QpBytes + D3D12_VIDEO_ENC_HEAP_ALIGN - 1u) /
                 D3D12_VIDEO_ENC_HEAP_ALIGN * D3D12_VIDEO_ENC_HEAP_ALIGN);
   return 0;
}

/*
 * 编码器堆占用的 L0 字节数（39 号能力查询 ENCODER_HEAP_SIZE 的 MemoryPoolL0Size，
 * 与 pfnCreateVideoEncoderHeap 创建的内部块总容量一致）。codec 取
 * D3D12_VIDEO_ENC_CODEC_*，profile 取 D3D12 的 profile 枚举值，width、height
 * 为堆分辨率清单唯一一项的像素尺寸（清单项数由 d3d12_video_enc_rule_heap 核为
 * 1）。堆包含四部分 L0 内存：
 *   - 输入副本面一块（input.face_bytes）；
 *   - H.264 另含 POC 类型 2 暂存一块（2 * input.face_bytes，前半由编码核写入，
 *     后半存放工作线程改写后的片），HEVC 无此块；
 *   - 元数据暂存与临时重建帧区一块（D3D12_VIDEO_ENC_META_SLOTS *
 *     D3D12_VIDEO_ENC_META_SLOT_BYTES + recon.total_bytes）；
 *   - ROI 配置块一块（D3D12_VIDEO_ENC_ROI_SLOTS * roi.slot_bytes），每槽的基础块
 *     与 QP 块各按 4 KiB 取整（d3d12_video_enc_roi_layout）。
 *
 * 成功返回 0 并写入 *out_bytes；布局函数拒绝时返回其原因码，不修改 *out_bytes。
 */
static inline int
d3d12_video_enc_heap_bytes(unsigned codec, unsigned profile, unsigned width,
                           unsigned height, uint64_t *out_bytes)
{
   struct d3d12_video_enc_input_layout input;
   struct d3d12_video_enc_recon_layout recon;
   struct d3d12_video_enc_roi_layout roi;
   uint64_t bytes;
   int code;

   if (out_bytes == NULL)
      return (int)VENC_H264_LAYOUT_REJ_STRIDE_MIN;
   code = d3d12_video_enc_input_layout(codec, profile, width, height, &input);
   if (code != 0)
      return code;
   code = d3d12_video_enc_recon_layout(codec, profile, width, height, &recon);
   if (code != 0)
      return code;
   code = d3d12_video_enc_roi_layout(codec, width, height, &roi);
   if (code != 0)
      return code;
   bytes = input.face_bytes;
   if (codec == D3D12_VIDEO_ENC_CODEC_H264)
      bytes += input.face_bytes * 2u;
   bytes += (uint64_t)D3D12_VIDEO_ENC_META_SLOTS *
               D3D12_VIDEO_ENC_META_SLOT_BYTES +
            recon.total_bytes +
            (uint64_t)D3D12_VIDEO_ENC_ROI_SLOTS * roi.slot_bytes;
   *out_bytes = bytes;
   return 0;
}

/*
 * 编码只供参考资源（D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY）
 * 每片另留的重建帧字节数：FBC 头与体、缩略帧、HEVC 的同位运动矢量之和。两种
 * 编码标准各按自己的布局算一片（H.264 取 profile 100，HEVC 取 profile Main），
 * 取较大者，按 D3D12_VIDEO_ENC_RECON_ALIGN 向上取整。行距取不小于宽且按库的行
 * 距对齐（16 字节）的最小值；宽度与高度的合法性由库判。
 *
 * 成功返回 0 并写 *out_bytes；库拒绝（尺寸界、profile、行距）时回它的原因码，不写
 * *out_bytes。两个库的配置检查码相同（1～7 是宽、高与 profile），短名取 H.264
 * 一侧的 venc_h264_layout_reason_name。
 */
static inline int
d3d12_video_enc_recon_slice_bytes(unsigned width, unsigned height,
                                  uint64_t *out_bytes)
{
   struct d3d12_video_enc_recon_layout h264, h265;
   uint64_t bytes;
   int code;

   code = d3d12_video_enc_recon_layout(D3D12_VIDEO_ENC_CODEC_H264,
                                       VENC_D3D12_H264_PROFILE_HIGH, width,
                                       height, &h264);
   if (code != 0)
      return code;
   code = d3d12_video_enc_recon_layout(D3D12_VIDEO_ENC_CODEC_HEVC,
                                       VENC_D3D12_HEVC_PROFILE_MAIN, width,
                                       height, &h265);
   if (code != 0)
      return code;

   bytes = h264.total_bytes > h265.total_bytes ? h264.total_bytes
                                               : h265.total_bytes;
   *out_bytes = bytes;
   return 0;
}

/* ---- 一帧的不透明元数据 ------------------------------------------------------- */

/* 编码作业完成后内核按栅栏号取回的状态寄存器（vepu580_regs.h 的状态段）：
 * 0x02C 完成与错误位、0x4000 本帧写出的字节数、0x402C 码流写指针（bit0 溢
 * 出）、0x400C 各块 QP 之和。读法照编码库的结果判定（venc_h264_finish 与
 * venc_h265_finish 的 VENC_H264_STATUS / VENC_H265_STATUS 同一组）。 */
#define D3D12_VIDEO_ENC_REG_STATUS      0x02Cu
#define D3D12_VIDEO_ENC_REG_STREAM      0x4000u
#define D3D12_VIDEO_ENC_REG_QPSUM       0x400Cu
#define D3D12_VIDEO_ENC_REG_WRITEPTR    0x402Cu

/* 0x02C 的错误位（bit4～bit9，venc_h264_finish 判 VENC_H264_FINISH_REJ_ERROR
 * 的那几位），元数据的 EncodeErrorFlags 取这六位、其余位清零。 */
#define D3D12_VIDEO_ENC_ERROR_BITS      0x3F0u

/*
 * 一帧编码的不透明元数据（编码作业完成后由编码实现包写给调用方的反馈缓冲，
 * 大小是 RESOURCE_REQUIREMENTS 的 MaxEncoderOutputMetadataBufferSize）。
 *
 * 前 96 字节与可读布局逐字节相同：D3D12DDI_VIDEO_ENCODER_OUTPUT_METADATA_0083_0
 * 的 72 字节（错误位、六项统计、码流字节数、子区域个数）之后紧跟一项
 * D3D12DDI_VIDEO_ENCODER_FRAME_SUBREGION_METADATA_0083_0 的 24 字节（本驱动一帧
 * 一片）。各字段的偏移在包含 WDK 头的 d3d12_video_enc.c 里用 _Static_assert 核
 * 对；本头因此不包含 WDK 头。解析入口（ResolveEncoderOutputMetadata）只把这
 * 96 字节拷进应用的可读布局缓冲。
 *
 * 之后是诊断字段，只进驱动日志与单测，不进可读布局：
 *   - Verdict：0xE0A 出参的判定（1 完成、2 失败、3 超时、4 页错误）；
 *   - Reason：结果判定的原因码（完成时为 0，否则是编码库的原因码或本模块的
 *     一个内部码，短名由日志写出）；
 *   - Raw：0xE0A 的九个寄存器原值，次序按驱动头的 RKGPU_VENC_RAW_*（0x02C、
 *     0x4000、0x4004、0x4008、0x400C、0x4020、0x402C、0x4030、0x4034）；
 *   - UserSeq：提交时写进 RKG_VID_SUB_ENC_PRIV 的用户序号。
 *
 * 统计：AverageQP（QP 和 ÷ 块数，四舍五入）、IntraCodingUnitsCount 与
 * InterCodingUnitsCount 有值；SkipCodingUnitsCount 与两个运动矢量均值写 0（状态段
 * 没有这两项）。帧内与帧间块数按 0xE0A 出参版本 3 的八个分块计数换算，内核只回版本 2
 * 时两项写 0。出错时字节数、AverageQP 与两项计数都写 0，mesa 对任一非 0 错误位或
 * 字节数为 0 都按失败处理。
 */
struct d3d12_video_enc_metadata {
   uint64_t     EncodeErrorFlags;
   uint64_t     AverageQP;
   uint64_t     IntraCodingUnitsCount;
   uint64_t     InterCodingUnitsCount;
   uint64_t     SkipCodingUnitsCount;
   uint64_t     AverageMotionEstimationXDirection;
   uint64_t     AverageMotionEstimationYDirection;
   uint64_t     EncodedBitstreamWrittenBytesCount;
   uint64_t     WrittenSubregionsCount;
   uint64_t     SubregionSize;
   uint64_t     SubregionStartOffset;
   uint64_t     SubregionHeaderSize;
   uint32_t     Verdict;
   uint32_t     Reason;
   uint32_t     Raw[9];
   uint64_t     UserSeq;
};

/* ---- 缓冲的访问对齐 ----------------------------------------------------------- */

/* 码流缓冲的访问对齐（RESOURCE_REQUIREMENTS 的
 * CompressedBitstreamBufferAccessAlignment）：VEPU580 的码流写指针 0x402C 的
 * 地址在 [30:3]，按 8 字节一档；VEPU121 的输出起点同样按 8 字节对齐
 * （vepu121_regs.h）。宿主把参数集写在码流缓冲开头并补零到该对齐的倍数。 */
#define D3D12_VIDEO_ENC_BITSTREAM_ALIGN 8u

/* 元数据缓冲的访问对齐（EncoderMetadataBufferAccessAlignment）：元数据由 CPU
 * 写（取回状态寄存器后按上面的结构填），没有硬件约束；取 8 是因为结构里有 64
 * 位字段，缓冲区起点按 8 对齐时它们不跨 8 字节边界。录制一帧的核对按同一个
 * 常量判 Offset。 */
#define D3D12_VIDEO_ENC_METADATA_ALIGN  8u

/* 两种编码标准的子区域块像素大小（ENCODER_SUPPORT 的
 * SubregionBlockPixelsSize）：调用方（mesa）写参数集的编码宽高按它向上对齐，
 * 报小了编码宽高与硬件编出的不一致。与布局函数的取整同一份：H.264 的宏块取
 * 整 16（VENC_H264_DIM_ALIGN），HEVC 的最小 CB 取整 8（VENC_H265_MIN_CB_SIZE）。 */
#define D3D12_VIDEO_ENC_SUBREGION_BLOCK_H264 VENC_H264_DIM_ALIGN
#define D3D12_VIDEO_ENC_SUBREGION_BLOCK_HEVC VENC_H265_MIN_CB_SIZE

#endif /* D3D12_VIDEO_ENC_LAYOUT_H */
