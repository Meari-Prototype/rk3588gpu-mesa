/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoVp9State_test.cpp --
 *    VideoVp9State.h 纯逻辑的 PC 单测。
 *      1. 真实输入（
 *         rockchip/vcodec/vcodec_vp9_vectors_data.h 的三段一致性码流
 *         （vp9-conf-lf-deltas、vp9-conf-size-66x66、vp9-conf-10bit-yuv420）
 *         的逐帧 DXVA 图像参数与片控制原样输入：取帧、表面号表记入、组库的
 *         128 项表面表，当前帧核对地址与布局（行距、对齐高度、位深与宽高），
 *         参考只核对 YAddress 与 ColmvAddress 两种地址；四类块的大小与数据
 *         文件的常数逐项相同。
 *      2. SDK 的"未定/未指定"取值：CurrPic.bPicEntry = 0xFF（拒绝）；
 *         ref_frame_map[i].bPicEntry = 0xFF（跳过）；frame_refs[k].Index7Bits
 *         = 127（无效参考）；Reserved8Bits、Reserved16Bits、Reserved32Bits 与
 *         StatusReportFeedbackNumber 取 0 与非 0（输出不变）；pred_probs 全
 *         255（输出不变）；wBadSliceChopping 0～3（1～3 拒绝）；片控制 0、1、2
 *         项；BSNALunitDataLocation 0 与非 0。
 *      3. 尺寸与对齐高度的手算例子：64×64、65×64、352×240、66×66、160×90、
 *         8192×4352 的上下文块、段图两块、每帧块与行缓冲块；布局层的七种拒绝
 *         （宽 63、高 4353、位深 9、行距不是 16 的倍数、对齐高度不是 64 的倍数、
 *         对齐高度小于 align(高, 64)、10 位的行距小于按 ceil(宽 × 10 / 8) 取
 *         64 对齐的下界）。
 *      4. 表面号表：同号换表面、清项、纹理数组与单层纹理在表里等价；
 *         当前帧不在表里拒绝；被 frame_refs 引用而表里没有的号填当前帧，
 *         只被 ref_frame_map 点名的号不填地址。
 *      5. "等关键帧"的状态迁移：初始放行、失败后置位、等待中非关键帧拒绝、
 *         关键帧到来时清除并要求重写缺省表与状态清初值、再次失败再置位。
 *      6. profile 2：10 位一段（vp9-conf-10bit-yuv420，VP9 寄存器库 profile 2
 *         单测的同一份数据）逐帧位深为 10；按 D3D11 一侧的布局算出的 P010 解码
 *         纹理紧凑区（行距、对齐高度、色度起点）与数据文件的输出布局相同，
 *         结束帧组用这份布局重放出的写表因而就是 D3D11 一侧的写表；NV12 输出收
 *         10 位帧拒绝、紧凑区收 8 位与 10 位。
 *      7. 结束帧组出的库输入（PrepareFrame）用同一份三段向量与假地址，
 *         逐帧调 vcodec_vp9_build，写表与差分表与数据文件逐字节相同（差分表
 *         同）；缓冲集合、等关键帧、取帧与表面号表的拒绝各自带出原因，失败
 *         时等待状态与表面号表都保持原样（提交失败后的"等关键帧"收尾）。
 *      8. 结束帧的编码尺寸核对：三段逐帧的图像参数原样输入；恰好等于按 64
 *         取整的界、宽或高多 1；1920×1080 的解码器收 1920×1088；profile 2；
 *         全 0 的图像参数。
 *
 *    运行时还没有调过这些视频入口，没有开发板的参数原文；真实输入取向量
 *    数据头，其余按 SDK 枚举的边界逐值。
 *
 *    构建：src/rockchip/vcore/meson.build 的 d3d10umd_video_vp9_state
 *    （仅 x64 host，同 d3d10umd_video_caps）。各块大小调 vcodec_vp9_layout、
 *    结束帧的组输入逐字节核对调 vcodec_vp9_build，故链 idep_rkvcodec。
 *    -I 指向主仓库 driver/（契约头）。
 * 文档：VID-D11V-DEC
 */
#include <windows.h>

#include "VideoVp9State.h"
#include "VideoB10State.h" /* P010 解码纹理的布局与紧凑区（profile 2 的输出目标） */
#include "VideoFormatLayout.h"

/* 真实输入：三段一致性码流的逐帧图像参数、片控制与块大小常数（生成物，不改）。 */
#include "vcodec_vp9_vectors_data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace d3d10umd_vidvp9;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* DXVA 的 VP9 结构按 1 字节对齐（SDK 的 #pragma pack(1)），本单测锁住字节数。 */
static_assert(sizeof(DXVA_PicParams_VP9) == 208, "DXVA_PicParams_VP9 的字节数变了");
static_assert(sizeof(DXVA_Slice_VPx_Short) == 10, "DXVA_Slice_VPx_Short 的字节数变了");

/* 一段向量的常数与逐帧数组：逐帧数组来自生成的数据文件；尺寸与布局常数
 * 数值与数据文件相同。 */
struct Segment {
   const char *name;
   uint32_t    width;
   uint32_t    height;
   uint32_t    bitDepth;
   uint32_t    stride;
   uint32_t    heightAligned;
   size_t      frameCount;
   const uint8_t (*pic)[sizeof(DXVA_PicParams_VP9)];
   const uint8_t (*slice)[sizeof(DXVA_Slice_VPx_Short)];
   const uint32_t *streamBytes;
   const uint32_t *lumaGpu;
   const uint32_t *colmvGpu;
   uint32_t    ctxSize;
   uint32_t    segMapSize;
   uint32_t    rcbSize;
   uint32_t    perFrameSize;
   /* 结束帧组库输入要的假地址与生成端数组。 */
   uint32_t    streamGpu;
   uint32_t    ctxGpu;
   uint32_t    segMapGpu;
   uint32_t    rcbGpu;
   uint32_t    perFrameGpu;
   uint32_t    streamSize;
   const uint32_t *streamOff;
   const uint8_t  *streamData;
   const uint8_t (*delta)[VCODEC_VP9_DELTA_SIZE];
   const uint8_t (*table)[RKG_VID_SUB_PRIV_SIZE];
   const uint32_t *outCtx;
   const uint32_t *outValid;
   const uint32_t *outRotate;
   const uint32_t *outMissing;
};

static const Segment SEGMENTS[] = {
   { "vp9-conf-lf-deltas", 352, 240, 8u, 768u, 256u,
     sizeof(k_dump_vp9_conf_lf_deltas_pic) / sizeof(k_dump_vp9_conf_lf_deltas_pic[0]),
     k_dump_vp9_conf_lf_deltas_pic, k_dump_vp9_conf_lf_deltas_slice,
     k_dump_vp9_conf_lf_deltas_stream_bytes,
     k_dump_vp9_conf_lf_deltas_luma_gpu, k_dump_vp9_conf_lf_deltas_colmv_gpu,
     k_dump_vp9_conf_lf_deltas_ctx_size, k_dump_vp9_conf_lf_deltas_segmap_size,
     k_dump_vp9_conf_lf_deltas_rcb_size, k_dump_vp9_conf_lf_deltas_perframe_size,
     k_dump_vp9_conf_lf_deltas_stream_gpu, k_dump_vp9_conf_lf_deltas_ctx_gpu,
     k_dump_vp9_conf_lf_deltas_segmap_gpu, k_dump_vp9_conf_lf_deltas_rcb_gpu,
     k_dump_vp9_conf_lf_deltas_perframe_gpu, k_dump_vp9_conf_lf_deltas_stream_size,
     k_dump_vp9_conf_lf_deltas_stream_off, k_dump_vp9_conf_lf_deltas_stream_data,
     k_dump_vp9_conf_lf_deltas_delta, k_dump_vp9_conf_lf_deltas_table,
     k_dump_vp9_conf_lf_deltas_out_ctx, k_dump_vp9_conf_lf_deltas_out_ctx_valid,
     k_dump_vp9_conf_lf_deltas_out_seg_rotate,
     k_dump_vp9_conf_lf_deltas_out_missing_mask },
   { "vp9-conf-size-66x66", 66, 66, 8u, 256u, 128u,
     sizeof(k_dump_vp9_conf_size_66x66_pic) / sizeof(k_dump_vp9_conf_size_66x66_pic[0]),
     k_dump_vp9_conf_size_66x66_pic, k_dump_vp9_conf_size_66x66_slice,
     k_dump_vp9_conf_size_66x66_stream_bytes,
     k_dump_vp9_conf_size_66x66_luma_gpu, k_dump_vp9_conf_size_66x66_colmv_gpu,
     k_dump_vp9_conf_size_66x66_ctx_size, k_dump_vp9_conf_size_66x66_segmap_size,
     k_dump_vp9_conf_size_66x66_rcb_size, k_dump_vp9_conf_size_66x66_perframe_size,
     k_dump_vp9_conf_size_66x66_stream_gpu, k_dump_vp9_conf_size_66x66_ctx_gpu,
     k_dump_vp9_conf_size_66x66_segmap_gpu, k_dump_vp9_conf_size_66x66_rcb_gpu,
     k_dump_vp9_conf_size_66x66_perframe_gpu, k_dump_vp9_conf_size_66x66_stream_size,
     k_dump_vp9_conf_size_66x66_stream_off, k_dump_vp9_conf_size_66x66_stream_data,
     k_dump_vp9_conf_size_66x66_delta, k_dump_vp9_conf_size_66x66_table,
     k_dump_vp9_conf_size_66x66_out_ctx, k_dump_vp9_conf_size_66x66_out_ctx_valid,
     k_dump_vp9_conf_size_66x66_out_seg_rotate,
     k_dump_vp9_conf_size_66x66_out_missing_mask },
   { "vp9-conf-10bit-yuv420", 160, 90, 10u, 256u, 128u,
     sizeof(k_dump_vp9_conf_10bit_yuv420_pic) / sizeof(k_dump_vp9_conf_10bit_yuv420_pic[0]),
     k_dump_vp9_conf_10bit_yuv420_pic, k_dump_vp9_conf_10bit_yuv420_slice,
     k_dump_vp9_conf_10bit_yuv420_stream_bytes,
     k_dump_vp9_conf_10bit_yuv420_luma_gpu, k_dump_vp9_conf_10bit_yuv420_colmv_gpu,
     k_dump_vp9_conf_10bit_yuv420_ctx_size, k_dump_vp9_conf_10bit_yuv420_segmap_size,
     k_dump_vp9_conf_10bit_yuv420_rcb_size, k_dump_vp9_conf_10bit_yuv420_perframe_size,
     k_dump_vp9_conf_10bit_yuv420_stream_gpu, k_dump_vp9_conf_10bit_yuv420_ctx_gpu,
     k_dump_vp9_conf_10bit_yuv420_segmap_gpu, k_dump_vp9_conf_10bit_yuv420_rcb_gpu,
     k_dump_vp9_conf_10bit_yuv420_perframe_gpu, k_dump_vp9_conf_10bit_yuv420_stream_size,
     k_dump_vp9_conf_10bit_yuv420_stream_off, k_dump_vp9_conf_10bit_yuv420_stream_data,
     k_dump_vp9_conf_10bit_yuv420_delta, k_dump_vp9_conf_10bit_yuv420_table,
     k_dump_vp9_conf_10bit_yuv420_out_ctx, k_dump_vp9_conf_10bit_yuv420_out_ctx_valid,
     k_dump_vp9_conf_10bit_yuv420_out_seg_rotate,
     k_dump_vp9_conf_10bit_yuv420_out_missing_mask },
};

/* 一帧合成的图像参数：CurrPic 与尺寸给定，参考数组全部填无效号（0x7F =
 * Index7Bits 127，标志位 0），内部包含宏只带解码段。 */
static DXVA_PicParams_VP9
MakePic(uint32_t cur, uint32_t width, uint32_t height, bool keyframe)
{
   DXVA_PicParams_VP9 pic;
   memset(&pic, 0, sizeof(pic));
   pic.CurrPic.bPicEntry = (UCHAR)cur;
   pic.width = width;
   pic.height = height;
   pic.profile = 0;
   pic.frame_type = keyframe ? 0 : 1;
   for (uint32_t j = 0; j < REF_FRAME_MAP_COUNT; ++j)
      pic.ref_frame_map[j].bPicEntry = 0x7Fu;
   for (uint32_t k = 0; k < FRAME_REFS_COUNT; ++k)
      pic.frame_refs[k].bPicEntry = 0x7Fu;
   return pic;
}

/* 表面表只记当前帧的号：亮度地址与 colmv 地址取给定的两个值（表里别的号不会
 * 被引用时不必记）。 */
static void
RecordOnlyCurrent(SurfaceTable &t, const DXVA_PicParams_VP9 &pic,
                  uint32_t lumaGpu, uint32_t colmvGpu, uint32_t stride,
                  uint32_t heightAligned, uint32_t bitDepth)
{
   const SurfaceRecord r = RecordCurrentSurface(t, pic, lumaGpu, colmvGpu,
                                                stride, heightAligned, bitDepth);
   CHECK(r.result == SURFACE_RECORD_OK);
}

/* ---- 1. 真实输入：三段向量逐帧 ---- */
static void
test_vector_segments()
{
   for (const Segment &seg : SEGMENTS) {
      SurfaceTable table;
      SurfaceTableInit(table);

      for (size_t f = 0; f < seg.frameCount; ++f) {
         DXVA_PicParams_VP9 pic;
         DXVA_Slice_VPx_Short slice;
         memcpy(&pic, seg.pic[f], sizeof(pic));
         memcpy(&slice, seg.slice[f], sizeof(slice));

         /* 取帧：片的位置为 0、字节数等于数据文件的帧长。 */
         const FrameRange range = TakeFrame(slice, (uint64_t)seg.streamBytes[f]);
         CHECK(range.status == FRAME_RANGE_OK);
         CHECK(range.offset == 0u);
         CHECK(range.bytes == seg.streamBytes[f]);
         CHECK(range.bytes == slice.SliceBytesInBuffer);

         /* 记入当前帧：表面池号 0～9（生成端每段十块表面）。 */
         const uint32_t cur = PicEntryIndex(pic.CurrPic);
         CHECK(cur < 10u);
         CHECK(pic.width == seg.width && pic.height == seg.height);
         const SurfaceRecord rec = RecordCurrentSurface(
            table, pic, seg.lumaGpu[cur], seg.colmvGpu[cur], seg.stride,
            seg.heightAligned, seg.bitDepth);
         CHECK(rec.result == SURFACE_RECORD_OK);
         CHECK(rec.index == cur);

         const LibSurfaceBuild b = BuildLibrarySurfaces(table, pic);
         CHECK(b.ok);
         CHECK(b.missingCount == 0u);
         CHECK(b.missingRefCount == 0u);
         CHECK(b.surfaces[cur].YAddress == (uint64_t)seg.lumaGpu[cur]);
         CHECK(b.surfaces[cur].ColmvAddress == (uint64_t)seg.colmvGpu[cur]);
         CHECK(b.surfaces[cur].Stride == seg.stride);
         CHECK(b.surfaces[cur].HeightAligned == seg.heightAligned);
         CHECK(b.surfaces[cur].BitDepth == seg.bitDepth);
         CHECK(b.surfaces[cur].Width == seg.width);
         CHECK(b.surfaces[cur].Height == seg.height);

         /* 有效参考的地址取自各自的表面（生成端保证参考都先解过）。 */
         for (uint32_t k = 0; k < FRAME_REFS_COUNT; ++k) {
            if (PicEntryInvalid(pic.frame_refs[k]))
               continue;
            const uint32_t ref = PicEntryIndex(pic.frame_refs[k]);
            CHECK(b.surfaces[ref].YAddress == (uint64_t)seg.lumaGpu[ref]);
            CHECK(b.surfaces[ref].ColmvAddress == (uint64_t)seg.colmvGpu[ref]);
         }

         /* 四类块：与数据文件的常数逐项相同。 */
         const BlockSizesResult bs = ComputeBlockSizes(
            pic.width, pic.height, seg.bitDepth, seg.stride, seg.heightAligned);
         CHECK(bs.status == BLOCKS_OK);
         CHECK(bs.sizes.ctxSize == seg.ctxSize);
         CHECK(bs.sizes.segMapSize == seg.segMapSize);
         CHECK(bs.sizes.segMapBlockSize == seg.segMapSize / 2u);
         CHECK(bs.sizes.perFrameSize == seg.perFrameSize);
         CHECK(bs.sizes.rcbSize == seg.rcbSize);
      }
   }
}

/* ---- 2. 尺寸与对齐高度的手算例子 ---- */
static void
test_block_sizes_hand()
{
   /* 64×64：段图每个超块一块共 32 字节，按 4 KiB 取整。 */
   {
      BlockSizesResult r = ComputeBlockSizes(64, 64, 8u, 64u, 64u);
      CHECK(r.status == BLOCKS_OK);
      CHECK(r.sizes.ctxSize == VCODEC_VP9_CTX_SIZE);
      CHECK(r.sizes.segMapBlockSize == 4096u);
      CHECK(r.sizes.segMapSize == 8192u);
      CHECK(r.sizes.perFrameSize == 24576u);
      /* 行缓冲：宽高各 64 对齐后十类相加（系数 22、6、1、3、6、6、11、1、3、67）。 */
      CHECK(r.sizes.rcbSize == 8064u);
   }
   /* 65×64：宽按 64 对齐成 128，段图两列一超块。 */
   {
      BlockSizesResult r = ComputeBlockSizes(65, 64, 8u, 128u, 64u);
      CHECK(r.status == BLOCKS_OK);
      CHECK(r.sizes.segMapBlockSize == 4096u);
      CHECK(r.sizes.segMapSize == 8192u);
      CHECK(r.sizes.rcbSize == 11584u);
   }
   /* 352×240：宽 384、高 256（数据文件的 stride 768、对齐高度 256）。 */
   {
      BlockSizesResult r = ComputeBlockSizes(352, 240, 8u, 768u, 256u);
      CHECK(r.status == BLOCKS_OK);
      CHECK(r.sizes.ctxSize == VCODEC_VP9_CTX_SIZE);
      CHECK(r.sizes.segMapBlockSize == 4096u);
      CHECK(r.sizes.segMapSize == 8192u);
      CHECK(r.sizes.perFrameSize == 24576u);
      CHECK(r.sizes.rcbSize == 39296u);
   }
   /* 8192×4352（库的上限）：段图每块 align(128 × 68 × 32, 4096) = 278528。 */
   {
      BlockSizesResult r = ComputeBlockSizes(8192, 4352, 8u, 8192u, 4352u);
      CHECK(r.status == BLOCKS_OK);
      CHECK(r.sizes.segMapBlockSize == 278528u);
      CHECK(r.sizes.segMapSize == 557056u);
      CHECK(r.sizes.rcbSize == 759552u);
   }
   /* 布局层的五种拒绝：码、字段名与取值原样透传。 */
   {
      BlockSizesResult r = ComputeBlockSizes(63, 240, 8u, 768u, 256u);
      CHECK(r.status == BLOCKS_LAYOUT_REJECTED);
      CHECK(r.layoutCode == VCODEC_VP9_LAYOUT_REJ_SIZE_MIN);
      CHECK(strcmp(r.field, "width") == 0 && r.value == 63u);

      r = ComputeBlockSizes(352, 4353, 8u, 768u, 4352u);
      CHECK(r.status == BLOCKS_LAYOUT_REJECTED);
      CHECK(r.layoutCode == VCODEC_VP9_LAYOUT_REJ_SIZE_MAX);
      CHECK(strcmp(r.field, "height") == 0 && r.value == 4353u);

      r = ComputeBlockSizes(352, 240, 9u, 768u, 256u);
      CHECK(r.status == BLOCKS_LAYOUT_REJECTED);
      CHECK(r.layoutCode == VCODEC_VP9_LAYOUT_REJ_BIT_DEPTH);
      CHECK(strcmp(r.field, "bit_depth") == 0 && r.value == 9u);

      r = ComputeBlockSizes(352, 240, 8u, 770u, 256u);
      CHECK(r.status == BLOCKS_LAYOUT_REJECTED);
      CHECK(r.layoutCode == VCODEC_VP9_LAYOUT_REJ_STRIDE);
      CHECK(strcmp(r.field, "stride") == 0 && r.value == 770u);

      r = ComputeBlockSizes(352, 240, 8u, 768u, 48u);
      CHECK(r.status == BLOCKS_LAYOUT_REJECTED);
      CHECK(r.layoutCode == VCODEC_VP9_LAYOUT_REJ_HEIGHT_ALIGN);
      CHECK(strcmp(r.field, "aligned_height") == 0 && r.value == 48u);

      /* 64 行对齐的整倍数但比 align(高, 64) 小。 */
      r = ComputeBlockSizes(66, 66, 8u, 256u, 64u);
      CHECK(r.status == BLOCKS_LAYOUT_REJECTED);
      CHECK(r.layoutCode == VCODEC_VP9_LAYOUT_REJ_HEIGHT_SMALL);
      CHECK(strcmp(r.field, "aligned_height") == 0 && r.value == 64u);
   }
   /* 10 位的行距下界按 ceil(宽 × 10 / 8) 取 64 对齐：160 宽是 200 → 256。 */
   {
      BlockSizesResult r = ComputeBlockSizes(160, 90, 10u, 192u, 128u);
      CHECK(r.status == BLOCKS_LAYOUT_REJECTED);
      CHECK(r.layoutCode == VCODEC_VP9_LAYOUT_REJ_STRIDE_SMALL);
      CHECK(r.value == 192u);

      r = ComputeBlockSizes(160, 90, 10u, 256u, 128u);
      CHECK(r.status == BLOCKS_OK);
      CHECK(r.sizes.rcbSize == 19648u);
   }
}

/* ---- 3. 一帧的缓冲集合核对 ---- */
static void
test_buffer_set()
{
   const uint32_t picSize = (uint32_t)sizeof(DXVA_PicParams_VP9);
   const uint32_t sliceSize = (uint32_t)sizeof(DXVA_Slice_VPx_Short);

   /* 三段真实向量的三类缓冲各一份：通过。 */
   {
      BufferItem items[3] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_SLICE_CONTROL, sliceSize },
         { BUFFER_BITSTREAM, 432u },
      };
      BufferSetCheck c = CheckVp9BufferSet(items, 3u);
      CHECK(c.status == BUFFERSET_OK);
      CHECK(c.sliceCount == 1u);
   }
   /* 量化矩阵：VP9 没有这一类缓冲，单独的原因。 */
   {
      BufferItem items[2] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_INVERSE_QUANTIZATION_MATRIX, 224u },
      };
      BufferSetCheck c = CheckVp9BufferSet(items, 2u);
      CHECK(c.status == BUFFERSET_QUANT_MATRIX);
      CHECK(c.offendingType == BUFFER_INVERSE_QUANTIZATION_MATRIX);
      CHECK(c.offendingSize == 224u);
      CHECK(strcmp(BufferSetFieldText(c.status), "quantMatrix") == 0);
   }
   /* 其余类型逐个传入：0 与 2、3、4、8、9、10。 */
   {
      const uint32_t types[] = { 0u, 2u, 3u, 4u, 8u, 9u, 10u, 0xFFFFFFFFu };
      for (uint32_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
         BufferItem items[2] = {
            { BUFFER_PICTURE_PARAMETERS, picSize },
            { types[i], 16u },
         };
         BufferSetCheck c = CheckVp9BufferSet(items, 2u);
         CHECK(c.status == BUFFERSET_TYPE_UNSUPPORTED);
         CHECK(c.offendingType == types[i]);
         CHECK(strcmp(BufferSetFieldText(c.status), "bufferType") == 0);
      }
   }
   /* 图像参数：0 份、2 份、大小不对。 */
   {
      BufferItem items[1] = { { BUFFER_SLICE_CONTROL, sliceSize } };
      BufferSetCheck c = CheckVp9BufferSet(items, 1u);
      CHECK(c.status == BUFFERSET_PIC_PARAMS_MISSING);

      BufferItem two[4] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_SLICE_CONTROL, sliceSize },
         { BUFFER_BITSTREAM, 16u },
      };
      c = CheckVp9BufferSet(two, 4u);
      CHECK(c.status == BUFFERSET_PIC_PARAMS_MISSING);

      BufferItem wrong[3] = {
         { BUFFER_PICTURE_PARAMETERS, picSize - 4u },
         { BUFFER_SLICE_CONTROL, sliceSize },
         { BUFFER_BITSTREAM, 16u },
      };
      c = CheckVp9BufferSet(wrong, 3u);
      CHECK(c.status == BUFFERSET_PIC_PARAMS_SIZE);
      CHECK(c.offendingSize == picSize - 4u);
   }
   /* 片控制：0 份、2 份、一份 2 项、一份不是整项、一份 0 字节。 */
   {
      BufferItem none[2] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_BITSTREAM, 16u },
      };
      BufferSetCheck c = CheckVp9BufferSet(none, 2u);
      CHECK(c.status == BUFFERSET_SLICE_CONTROL_MISSING);

      BufferItem two[4] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_SLICE_CONTROL, sliceSize },
         { BUFFER_SLICE_CONTROL, sliceSize },
         { BUFFER_BITSTREAM, 16u },
      };
      c = CheckVp9BufferSet(two, 4u);
      CHECK(c.status == BUFFERSET_SLICE_CONTROL_COUNT);

      BufferItem twoInOne[3] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_SLICE_CONTROL, sliceSize * 2u },
         { BUFFER_BITSTREAM, 16u },
      };
      c = CheckVp9BufferSet(twoInOne, 3u);
      CHECK(c.status == BUFFERSET_SLICE_CONTROL_COUNT);
      CHECK(c.offendingSize == sliceSize * 2u);

      BufferItem partial[3] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_SLICE_CONTROL, sliceSize - 1u },
         { BUFFER_BITSTREAM, 16u },
      };
      c = CheckVp9BufferSet(partial, 3u);
      CHECK(c.status == BUFFERSET_SLICE_CONTROL_SIZE);

      BufferItem zero[3] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_SLICE_CONTROL, 0u },
         { BUFFER_BITSTREAM, 16u },
      };
      c = CheckVp9BufferSet(zero, 3u);
      CHECK(c.status == BUFFERSET_SLICE_CONTROL_SIZE);
      CHECK(c.offendingSize == 0u);
   }
   /* 码流：0 份、2 份、0 字节。 */
   {
      BufferItem none[2] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_SLICE_CONTROL, sliceSize },
      };
      BufferSetCheck c = CheckVp9BufferSet(none, 2u);
      CHECK(c.status == BUFFERSET_BITSTREAM_MISSING);

      BufferItem two[4] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_SLICE_CONTROL, sliceSize },
         { BUFFER_BITSTREAM, 16u },
         { BUFFER_BITSTREAM, 16u },
      };
      c = CheckVp9BufferSet(two, 4u);
      CHECK(c.status == BUFFERSET_BITSTREAM_MISSING);

      BufferItem empty[3] = {
         { BUFFER_PICTURE_PARAMETERS, picSize },
         { BUFFER_SLICE_CONTROL, sliceSize },
         { BUFFER_BITSTREAM, 0u },
      };
      c = CheckVp9BufferSet(empty, 3u);
      CHECK(c.status == BUFFERSET_BITSTREAM_EMPTY);
   }
}

/* ---- 4. 取帧 ---- */
static void
test_frame_range()
{
   DXVA_Slice_VPx_Short slice;
   memset(&slice, 0, sizeof(slice));

   /* 真实码流的片：位置 0、字节数取数据文件的帧长。 */
   slice.SliceBytesInBuffer = 12432u;
   FrameRange r = TakeFrame(slice, 12432u);
   CHECK(r.status == FRAME_RANGE_OK);
   CHECK(r.offset == 0u && r.bytes == 12432u);

   /* 位置非 0 但在缓冲内：区间整体后移，复制到偏移 0 由调用方负责。 */
   slice.BSNALunitDataLocation = 100u;
   slice.SliceBytesInBuffer = 20u;
   r = TakeFrame(slice, 4096u);
   CHECK(r.status == FRAME_RANGE_OK);
   CHECK(r.offset == 100u && r.bytes == 20u);
   CHECK(r.value == 120u);

   /* 位置加字节数越过缓冲：原因带字段名与两个值之和。 */
   slice.BSNALunitDataLocation = 4000u;
   slice.SliceBytesInBuffer = 200u;
   r = TakeFrame(slice, 4096u);
   CHECK(r.status == FRAME_RANGE_OUT_OF_BUFFER);
   CHECK(r.value == 4200u);
   CHECK(strcmp(FrameRangeFieldText(r.status),
                "BSNALunitDataLocation + SliceBytesInBuffer") == 0);

   /* 空区间落在缓冲末尾：允许（帧长为 0 的拒绝由寄存器库按两个头大小做）。 */
   slice.BSNALunitDataLocation = 4096u;
   slice.SliceBytesInBuffer = 0u;
   r = TakeFrame(slice, 4096u);
   CHECK(r.status == FRAME_RANGE_OK);

   /* wBadSliceChopping 0～3：1～3 拒绝，原因带字段名与取值。 */
   slice.BSNALunitDataLocation = 0u;
   slice.SliceBytesInBuffer = 64u;
   for (uint32_t chop = 0u; chop <= 3u; ++chop) {
      slice.wBadSliceChopping = (USHORT)chop;
      r = TakeFrame(slice, 4096u);
      if (chop == 0u) {
         CHECK(r.status == FRAME_RANGE_OK);
      } else {
         CHECK(r.status == FRAME_RANGE_CHOP);
         CHECK(r.value == chop);
         CHECK(strcmp(FrameRangeFieldText(r.status), "wBadSliceChopping") == 0);
      }
   }
   slice.wBadSliceChopping = 0u;
}

/* ---- 5. 表面号表与库的表面表 ---- */
static void
test_surface_table()
{
   /* 同号换表面：地址与布局按新表面覆盖，colmv 不给新块时沿用旧块。 */
   {
      SurfaceTable t;
      SurfaceTableInit(t);
      const DXVA_PicParams_VP9 pic = MakePic(0u, 352u, 240u, true);
      RecordOnlyCurrent(t, pic, 0x1000u, 0x2000u, 768u, 256u, 8u);

      DXVA_PicParams_VP9 pic2 = pic;
      pic2.width = 320u;
      pic2.height = 240u;
      const SurfaceRecord r = RecordCurrentSurface(t, pic2, 0x3000u, 0u,
                                                   768u, 256u, 8u);
      CHECK(r.result == SURFACE_RECORD_OK);
      CHECK(r.replaced);
      const SurfaceEntry *e = SurfaceFind(t, 0u);
      CHECK(e != 0);
      CHECK(e->surface.YAddress == 0x3000u);
      CHECK(e->surface.ColmvAddress == 0x2000u); /* 沿用旧块 */
      CHECK(e->surface.Width == 320u);

      /* 清项：清过之后按缺项处理，再清一次回 false。 */
      CHECK(SurfaceClear(t, 0u));
      CHECK(SurfaceFind(t, 0u) == 0);
      CHECK(!SurfaceClear(t, 0u));
   }

   /* CurrPic 无效（0xFF）与 127 号（0x7F）：记入拒绝，组表带出 127。 */
   {
      SurfaceTable t;
      SurfaceTableInit(t);
      DXVA_PicParams_VP9 pic = MakePic(0u, 64u, 64u, true);
      pic.CurrPic.bPicEntry = 0xFFu;
      const SurfaceRecord r = RecordCurrentSurface(t, pic, 0x1000u, 0x2000u,
                                                   64u, 64u, 8u);
      CHECK(r.result == SURFACE_RECORD_INVALID_CURRPIC);
      CHECK(!t.entry[0].used);

      const LibSurfaceBuild b = BuildLibrarySurfaces(t, pic);
      CHECK(!b.ok);
      CHECK(b.badIndex == 127u);

      /* 0x7F（标志位 0）同样是无效号。 */
      pic.CurrPic.bPicEntry = 0x7Fu;
      const SurfaceRecord r2 = RecordCurrentSurface(t, pic, 0x1000u, 0x2000u,
                                                    64u, 64u, 8u);
      CHECK(r2.result == SURFACE_RECORD_INVALID_CURRPIC);
      CHECK(!BuildLibrarySurfaces(t, pic).ok);
   }

   /* 当前帧的号不在表里：组表拒绝并带出那个号。 */
   {
      SurfaceTable t;
      SurfaceTableInit(t);
      const DXVA_PicParams_VP9 pic = MakePic(3u, 64u, 64u, true);
      const LibSurfaceBuild b = BuildLibrarySurfaces(t, pic);
      CHECK(!b.ok);
      CHECK(b.badIndex == 3u);
   }

   /* ref_frame_map 的无效项（0xFF 与 0x7F）不算引用；有效但表里没有的号列进
    * missing，不填地址（库只用它们匹配参考槽的编码宽高）。 */
   {
      SurfaceTable t;
      SurfaceTableInit(t);
      DXVA_PicParams_VP9 pic = MakePic(0u, 64u, 64u, true);
      RecordOnlyCurrent(t, pic, 0x1000u, 0x2000u, 64u, 64u, 8u);

      for (uint32_t j = 0; j < REF_FRAME_MAP_COUNT; ++j)
         pic.ref_frame_map[j].bPicEntry = 0xFFu;
      LibSurfaceBuild b = BuildLibrarySurfaces(t, pic);
      CHECK(b.ok);
      CHECK(b.missingCount == 0u && b.missingRefCount == 0u);

      pic.ref_frame_map[2].bPicEntry = 0x05u;
      pic.ref_frame_map[5].bPicEntry = 0x7Fu; /* 无效，跳过 */
      b = BuildLibrarySurfaces(t, pic);
      CHECK(b.ok);
      CHECK(b.missingCount == 1u && b.missing[0] == 5u);
      CHECK(b.missingRefCount == 0u);
      CHECK(b.surfaces[5].YAddress == 0u); /* 只点名的号不填地址 */

      /* frame_refs 引用表里没有的号（6）：按无效参考填当前帧，单列在
       * missingRef。 */
      pic.frame_refs[0].bPicEntry = 0x06u;
      b = BuildLibrarySurfaces(t, pic);
      CHECK(b.ok);
      CHECK(b.missingCount == 2u && b.missing[0] == 5u && b.missing[1] == 6u);
      CHECK(b.missingRefCount == 1u && b.missingRef[0] == 6u);
      CHECK(b.surfaces[6].YAddress == 0x1000u);
      CHECK(b.surfaces[6].ColmvAddress == 0x2000u);
      CHECK(strcmp(LibSurfaceMissingText(true), "missing-ref-current-frame") == 0);
      CHECK(strcmp(LibSurfaceMissingText(false), "missing-not-in-table") == 0);

      /* frame_refs 的无效号（127）被跳过，不进缺项表。 */
      pic.frame_refs[0].bPicEntry = 0x7Fu;
      pic.ref_frame_map[2].bPicEntry = 0xFFu;
      b = BuildLibrarySurfaces(t, pic);
      CHECK(b.ok);
      CHECK(b.missingCount == 0u && b.missingRefCount == 0u);
   }

   /* 两个纹理组织在表里等价：记入的都是折算后的亮度与 colmv 地址。 */
   {
      SurfaceTable array;
      SurfaceTableInit(array);
      const DXVA_PicParams_VP9 pic = MakePic(1u, 352u, 240u, true);
      RecordOnlyCurrent(array, pic, 0x2A000u, 0x2B000u, 768u, 256u, 8u);

      SurfaceTable separate;
      SurfaceTableInit(separate);
      RecordOnlyCurrent(separate, pic, 0x2A000u, 0x2B000u, 768u, 256u, 8u);

      const LibSurfaceBuild a = BuildLibrarySurfaces(array, pic);
      const LibSurfaceBuild s = BuildLibrarySurfaces(separate, pic);
      CHECK(a.ok && s.ok);
      CHECK(memcmp(a.surfaces, s.surfaces, sizeof(a.surfaces)) == 0);
   }
}

/* ---- 6. SDK 的"未定/未指定"取值 ---- */
static void
test_unspecified_values()
{
   const Segment &seg = SEGMENTS[0];
   DXVA_PicParams_VP9 pic;
   DXVA_Slice_VPx_Short slice;
   memcpy(&pic, seg.pic[1], sizeof(pic));
   memcpy(&slice, seg.slice[1], sizeof(slice));

   SurfaceTable table;
   SurfaceTableInit(table);
   const uint32_t cur = PicEntryIndex(pic.CurrPic);
   RecordOnlyCurrent(table, pic, seg.lumaGpu[cur], seg.colmvGpu[cur], seg.stride,
                     seg.heightAligned, seg.bitDepth);
   const LibSurfaceBuild base = BuildLibrarySurfaces(table, pic);
   CHECK(base.ok);

   /* 保留字段与反馈号取 0 与非 0：输出不变。 */
   {
      DXVA_PicParams_VP9 p = pic;
      p.Reserved8Bits = 0u;
      p.Reserved16Bits = 0u;
      p.Reserved32Bits = 0u;
      p.StatusReportFeedbackNumber = 0u;
      const LibSurfaceBuild a = BuildLibrarySurfaces(table, p);
      CHECK(a.ok);
      CHECK(memcmp(a.surfaces, base.surfaces, sizeof(base.surfaces)) == 0);

      p.Reserved8Bits = 0xA5u;
      p.Reserved16Bits = 0xBEEFu;
      p.Reserved32Bits = 0xDEADBEEFu;
      p.StatusReportFeedbackNumber = 0x12345678u;
      const LibSurfaceBuild b = BuildLibrarySurfaces(table, p);
      CHECK(b.ok);
      CHECK(memcmp(b.surfaces, base.surfaces, sizeof(base.surfaces)) == 0);
      CHECK(b.missingCount == base.missingCount);
   }

   /* pred_probs 全 255：本层不读段概率，输出不变（段概率由寄存器库按帧写）。 */
   {
      DXVA_PicParams_VP9 p = pic;
      for (uint32_t j = 0; j < 3u; ++j)
         p.stVP9Segments.pred_probs[j] = 255u;
      const LibSurfaceBuild b = BuildLibrarySurfaces(table, p);
      CHECK(b.ok);
      CHECK(memcmp(b.surfaces, base.surfaces, sizeof(base.surfaces)) == 0);

      /* 片内容与保留字段无关：取帧只看位置、字节数与 chopping。 */
      DXVA_Slice_VPx_Short s = slice;
      s.wBadSliceChopping = 0u;
      const uint64_t bytes = (uint64_t)seg.streamBytes[1];
      const FrameRange r = TakeFrame(s, bytes);
      CHECK(r.status == FRAME_RANGE_OK);
      CHECK(r.offset == 0u && r.bytes == seg.streamBytes[1]);
   }

   /* 参考数组的四种未定写法逐项传入：0xFF（无效）、0x7F（无效号）、表外号、
    * 127 号。 */
   {
      DXVA_PicParams_VP9 p = MakePic(cur, pic.width, pic.height, true);
      for (uint32_t j = 0; j < REF_FRAME_MAP_COUNT; ++j)
         p.ref_frame_map[j].bPicEntry = (j & 1u) ? 0xFFu : 0x7Fu;
      for (uint32_t k = 0; k < FRAME_REFS_COUNT; ++k)
         p.frame_refs[k].bPicEntry = (k & 1u) ? 0xFFu : 0x7Fu;
      const LibSurfaceBuild b = BuildLibrarySurfaces(table, p);
      CHECK(b.ok);
      CHECK(b.missingCount == 0u && b.missingRefCount == 0u);
   }
}

/* ---- 7. 等关键帧 ---- */
static void
test_keyframe_wait()
{
   RecoveryWait w;
   RecoveryWaitInit(w);
   CHECK(!w.waiting);

   DXVA_PicParams_VP9 key = MakePic(0u, 64u, 64u, true);
   DXVA_PicParams_VP9 inter = MakePic(1u, 64u, 64u, false);
   CHECK(FrameIsKeyframe(key));
   CHECK(!FrameIsKeyframe(inter));

   /* 未等待：帧间帧照收，不带恢复动作。 */
   {
      FrameAdmit a = AdmitFrame(w, inter);
      CHECK(a.status == FRAME_ADMIT_OK);
      CHECK(!a.rewriteDefaults && !a.resetState);
   }

   /* 提交失败或设备丢失后置位：帧间帧拒绝，写 frame_type 的取值。 */
   RecoveryWaitMarkFailed(w);
   CHECK(w.waiting);
   {
      FrameAdmit a = AdmitFrame(w, inter);
      CHECK(a.status == FRAME_ADMIT_NOT_KEYFRAME);
      CHECK(!a.rewriteDefaults && !a.resetState);
      CHECK(w.waiting); /* 等待状态保持 */
      CHECK(strcmp(FrameAdmitFieldText(a.status), "frame_type") == 0);
   }

   /* 关键帧到来：清除等待，要求重写缺省表与状态清初值。 */
   {
      FrameAdmit a = AdmitFrame(w, key);
      CHECK(a.status == FRAME_ADMIT_KEYFRAME_RECOVER);
      CHECK(a.rewriteDefaults && a.resetState);
      CHECK(!w.waiting);
   }

   /* 恢复之后的下一帧照收（关键帧自己的提交失败会再置位）。 */
   {
      FrameAdmit a = AdmitFrame(w, inter);
      CHECK(a.status == FRAME_ADMIT_OK);
      CHECK(!a.rewriteDefaults && !a.resetState);
   }

   /* 再次失败（设备丢失走同一入口）再置位，关键帧同样恢复。 */
   RecoveryWaitMarkFailed(w);
   CHECK(w.waiting);
   {
      FrameAdmit a = AdmitFrame(w, key);
      CHECK(a.status == FRAME_ADMIT_KEYFRAME_RECOVER);
      CHECK(a.rewriteDefaults && a.resetState);
      CHECK(!w.waiting);
   }

   /* 未等待时的关键帧不带恢复动作。 */
   {
      FrameAdmit a = AdmitFrame(w, key);
      CHECK(a.status == FRAME_ADMIT_OK);
      CHECK(!a.rewriteDefaults && !a.resetState);
   }
   CHECK(strcmp(FrameAdmitFieldText(FRAME_ADMIT_OK), "recovery") == 0);
}

/* ---- 8. 结束帧组出的库输入与数据文件逐字节相同 ---- */

/* 生成端每段十块表面全部先解过：表里十项都记上（行距、对齐高度、位深与尺寸
 * 取该段的常数），组出的 128 项表面表因此与生成时的那张相同。 */
static void
FillSurfacePool(SurfaceTable &t, const Segment &seg)
{
   for (uint32_t f = 0; f < 10u; ++f) {
      t.entry[f].used = true;
      t.entry[f].surface.YAddress = (uint64_t)seg.lumaGpu[f];
      t.entry[f].surface.ColmvAddress = (uint64_t)seg.colmvGpu[f];
      t.entry[f].surface.Stride = seg.stride;
      t.entry[f].surface.HeightAligned = seg.heightAligned;
      t.entry[f].surface.BitDepth = seg.bitDepth;
      t.entry[f].surface.Width = seg.width;
      t.entry[f].surface.Height = seg.height;
   }
}

/* 三段向量逐帧过 PrepareFrame（真的与运行时同一条组输入路径，不是另写一份），
 * 再把 prep.in 交给 vcodec_vp9_build，写表与差分表与数据文件逐字节核对。表面
 * 号表按提交成功写回（prep.tableAfter），与运行时的提交次序相同。 */
static void
test_end_frame_input_vectors()
{
   uint32_t frames = 0u;

   for (const Segment &seg : SEGMENTS) {
      SurfaceTable table;
      SurfaceTableInit(table);
      FillSurfacePool(table, seg);

      RecoveryWait wait;
      RecoveryWaitInit(wait);

      VCODEC_VP9_STATE state;
      CHECK(vcodec_vp9_state_init(&state) == VCODEC_VP9_STATE_OK);

      uint8_t *stream = (uint8_t *)malloc(seg.streamSize);
      uint8_t *perFrame = (uint8_t *)malloc(seg.perFrameSize);
      CHECK(stream != NULL && perFrame != NULL);
      if (stream == NULL || perFrame == NULL) {
         free(stream);
         free(perFrame);
         continue;
      }

      for (size_t f = 0; f < seg.frameCount; ++f) {
         DXVA_PicParams_VP9 pic;
         DXVA_Slice_VPx_Short slice;
         memcpy(&pic, seg.pic[f], sizeof(pic));
         memcpy(&slice, seg.slice[f], sizeof(slice));

         const uint32_t bytes = seg.streamBytes[f];
         CHECK(seg.streamOff[f + 1u] - seg.streamOff[f] == bytes);
         CHECK(slice.BSNALunitDataLocation == 0u);
         CHECK(slice.SliceBytesInBuffer == bytes);

         memset(stream, 0, seg.streamSize);
         memcpy(stream, seg.streamData + seg.streamOff[f], bytes);
         memset(perFrame, 0, seg.perFrameSize);

         FrameBufferTotals totals;
         memset(&totals, 0, sizeof(totals));
         totals.count[0] = 1u;
         totals.size[0] = (uint32_t)sizeof(DXVA_PicParams_VP9);
         totals.count[2] = 1u;
         totals.size[2] = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
         totals.count[3] = 1u;
         totals.size[3] = bytes;

         BuildResources r;
         memset(&r, 0, sizeof(r));
         r.streamCpu = stream;
         r.streamGpu = seg.streamGpu;
         r.streamCapacity = seg.streamSize;
         r.perFrameCpu = perFrame;
         r.perFrameGpu = seg.perFrameGpu;
         r.ctxGpu = seg.ctxGpu;
         r.segMapGpu = seg.segMapGpu;
         r.rcbGpu = seg.rcbGpu;
         r.outputStride = seg.stride;
         r.outputHeight = seg.heightAligned;

         const uint32_t cur = PicEntryIndex(pic.CurrPic);
         CHECK(cur < 10u);
         FramePrepare prep;
         const FramePrepareStatus ps = PrepareFrame(
            wait, table, pic, slice, totals, bytes, r, seg.lumaGpu[cur],
            seg.colmvGpu[cur], seg.stride, seg.heightAligned, seg.bitDepth,
            &prep);
         CHECK(ps == FRAME_PREPARE_OK);
         if (ps != FRAME_PREPARE_OK)
            continue;
         CHECK(prep.frameOffset == 0u);
         CHECK(prep.frameBytes == bytes);
         CHECK(!prep.recovered && !prep.rewriteDefaults && !prep.resetState);

         RKG_VID_SUB_PRIV writeTable;
         VCODEC_VP9_BUILD_OUT out;
         VCODEC_VP9_ERROR err;
         memset(&writeTable, 0, sizeof(writeTable));
         memset(&out, 0, sizeof(out));
         memset(&err, 0, sizeof(err));
         const uint32_t ret =
            vcodec_vp9_build(&prep.in, &state, &writeTable, &out, &err);
         CHECK(ret == VCODEC_VP9_OK);
         if (ret != VCODEC_VP9_OK)
            continue;
         CHECK(memcmp(&writeTable, seg.table[f], RKG_VID_SUB_PRIV_SIZE) == 0);
         CHECK(memcmp(perFrame, seg.delta[f], VCODEC_VP9_DELTA_SIZE) == 0);
         CHECK(out.Ctx == seg.outCtx[f]);
         CHECK(out.CtxValid == seg.outValid[f]);
         CHECK(out.SegRotate == seg.outRotate[f]);
         CHECK(out.MissingMask == seg.outMissing[f]);

         /* 提交成功：表面号表按本帧的记入写回（运行时在提交成功之后做）。 */
         table = prep.tableAfter;
         ++frames;
      }

      free(stream);
      free(perFrame);
   }

   printf("end frame inputs: %u frames, write tables and delta tables "
          "byte-identical to the data file\n", frames);
}

/* ---- 9. 组输入的拒绝与"等关键帧"的失败收尾 ---- */

static FrameBufferTotals
GoodTotals(uint32_t streamBytes)
{
   FrameBufferTotals t;
   memset(&t, 0, sizeof(t));
   t.count[0] = 1u;
   t.size[0] = (uint32_t)sizeof(DXVA_PicParams_VP9);
   t.count[2] = 1u;
   t.size[2] = (uint32_t)sizeof(DXVA_Slice_VPx_Short);
   t.count[3] = 1u;
   t.size[3] = streamBytes;
   return t;
}

static void
test_end_frame_rejections()
{
   enum { STREAM_BYTES = 4096u };
   static uint8_t stream[STREAM_BYTES];
   static uint8_t perFrame[VCODEC_VP9_PERFRAME_SIZE];

   memset(stream, 0, sizeof(stream));
   memset(perFrame, 0, sizeof(perFrame));

   BuildResources r;
   memset(&r, 0, sizeof(r));
   r.streamCpu = stream;
   r.streamGpu = 0x20000000u;
   r.streamCapacity = STREAM_BYTES;
   r.perFrameCpu = perFrame;
   r.perFrameGpu = 0x20001000u;
   r.ctxGpu = 0x20002000u;
   r.segMapGpu = 0x2000B000u;
   r.rcbGpu = 0x2000D000u;
   r.outputStride = 64u;
   r.outputHeight = 64u;

   const DXVA_PicParams_VP9 key = MakePic(0u, 64u, 64u, true);
   const DXVA_PicParams_VP9 inter = MakePic(1u, 64u, 64u, false);

   SurfaceTable table;
   SurfaceTableInit(table);
   RecordOnlyCurrent(table, key, 0x1000u, 0x2000u, 64u, 64u, 8u);

   DXVA_Slice_VPx_Short slice;
   memset(&slice, 0, sizeof(slice));
   slice.SliceBytesInBuffer = 64u;

   RecoveryWait wait;
   RecoveryWaitInit(wait);
   FramePrepare prep;

   /* 三种"缺份数"的原因：CheckVp9BufferSet 本身不带份数，本层按类的份数写进
    * value，日志与用例都带出对象、字段与取值。 */
   {
      FrameBufferTotals t = GoodTotals(64u);
      t.count[0] = 0u;
      const FramePrepareStatus s = PrepareFrame(wait, table, key, slice, t, 64u, r,
                                                0x1000u, 0x2000u, 64u, 64u, 8u,
                                                &prep);
      CHECK(s == FRAME_PREPARE_BUFFERS);
      CHECK(strcmp(prep.field, "pictureParameters.count") == 0);
      CHECK(prep.value == 0u);
      CHECK(!wait.waiting);
   }
   {
      FrameBufferTotals t = GoodTotals(64u);
      t.count[2] = 0u;
      const FramePrepareStatus s = PrepareFrame(wait, table, key, slice, t, 64u, r,
                                                0x1000u, 0x2000u, 64u, 64u, 8u,
                                                &prep);
      CHECK(s == FRAME_PREPARE_BUFFERS);
      CHECK(strcmp(prep.field, "sliceControl.count") == 0);
      CHECK(prep.value == 0u);
   }
   {
      FrameBufferTotals t = GoodTotals(64u);
      t.count[3] = 0u;
      const FramePrepareStatus s = PrepareFrame(wait, table, key, slice, t, 64u, r,
                                                0x1000u, 0x2000u, 64u, 64u, 8u,
                                                &prep);
      CHECK(s == FRAME_PREPARE_BUFFERS);
      CHECK(strcmp(prep.field, "bitstream.count") == 0);
      CHECK(prep.value == 0u);
   }

   /* 量化矩阵（VP9 没有这一类）与片控制两项（一个描述里两项）。 */
   {
      FrameBufferTotals t = GoodTotals(64u);
      t.count[1] = 1u;
      t.size[1] = 224u; /* sizeof(DXVA_Qmatrix_H264)：VP9 没有这一类缓冲 */
      const FramePrepareStatus s = PrepareFrame(wait, table, key, slice, t, 64u, r,
                                                0x1000u, 0x2000u, 64u, 64u, 8u,
                                                &prep);
      CHECK(s == FRAME_PREPARE_BUFFERS);
      CHECK(strcmp(prep.field, "quantMatrix") == 0);
      CHECK(prep.value == (uint32_t)BUFFER_INVERSE_QUANTIZATION_MATRIX);

      FrameBufferTotals t2 = GoodTotals(64u);
      t2.size[2] = (uint32_t)sizeof(DXVA_Slice_VPx_Short) * 2u;
      const FramePrepareStatus s2 = PrepareFrame(wait, table, key, slice, t2, 64u, r,
                                                 0x1000u, 0x2000u, 64u, 64u, 8u,
                                                 &prep);
      CHECK(s2 == FRAME_PREPARE_BUFFERS);
      CHECK(strcmp(prep.field, "sliceControl.sliceCount") == 0);
      CHECK(prep.value == (uint32_t)sizeof(DXVA_Slice_VPx_Short) * 2u);
   }

   /* 本帧字节数超过作业槽码流块的容量。 */
   {
      const FramePrepareStatus s = PrepareFrame(wait, table, key, slice,
                                                GoodTotals(8192u), 8192u, r, 0x1000u,
                                                0x2000u, 64u, 64u, 8u, &prep);
      CHECK(s == FRAME_PREPARE_STREAM);
      CHECK(strcmp(prep.field, "stream.bytes") == 0);
      CHECK(prep.value == 8192u);
   }

   /* 等待关键帧时收到帧间帧：拒绝并写 frame_type 的取值，等待状态保持。 */
   RecoveryWaitMarkFailed(wait);
   CHECK(wait.waiting);
   {
      const FramePrepareStatus s = PrepareFrame(wait, table, inter, slice,
                                                GoodTotals(64u), 64u, r, 0x1000u,
                                                0x2000u, 64u, 64u, 8u, &prep);
      CHECK(s == FRAME_PREPARE_NOT_KEYFRAME);
      CHECK(strcmp(prep.field, "frame_type") == 0);
      CHECK(prep.value == inter.frame_type);
      CHECK(wait.waiting);
      CHECK(!prep.tableAfter.entry[0].used);
   }

   /* 关键帧本身在取帧/表面两步失败时，等关键帧的状态必须恢复（否则恢复动作
    * 没做、等待却已清掉）。 */
   {
      DXVA_Slice_VPx_Short chop = slice;
      chop.wBadSliceChopping = 1u;
      const FramePrepareStatus s = PrepareFrame(wait, table, key, chop,
                                                GoodTotals(64u), 64u, r, 0x1000u,
                                                0x2000u, 64u, 64u, 8u, &prep);
      CHECK(s == FRAME_PREPARE_RANGE);
      CHECK(strcmp(prep.field, "wBadSliceChopping") == 0);
      CHECK(prep.value == 1u);
      CHECK(wait.waiting);
   }
   {
      DXVA_PicParams_VP9 bad = key;
      bad.CurrPic.bPicEntry = 0xFFu;
      const FramePrepareStatus s = PrepareFrame(wait, table, bad, slice,
                                                GoodTotals(64u), 64u, r, 0x1000u,
                                                0x2000u, 64u, 64u, 8u, &prep);
      CHECK(s == FRAME_PREPARE_SURFACE);
      CHECK(strcmp(prep.field, "CurrPic.bPicEntry") == 0);
      CHECK(prep.value == 0xFFu);
      CHECK(wait.waiting);
   }
   {
      /* CurrPic 是有效的号（3）、表里还没有：记入之后这一帧能组出表（新号的
       * 表面在提交路径由开始帧的输出视图折算，本层只按记入的地址填）。 */
      DXVA_PicParams_VP9 fresh = key;
      fresh.CurrPic.bPicEntry = 0x03u;
      const FramePrepareStatus s = PrepareFrame(wait, table, fresh, slice,
                                                GoodTotals(64u), 64u, r, 0x1000u,
                                                0x2000u, 64u, 64u, 8u, &prep);
      CHECK(s == FRAME_PREPARE_OK);
      CHECK(prep.recovered && prep.rewriteDefaults && prep.resetState);
      CHECK(!wait.waiting);
      CHECK(prep.surfaceIndex == 3u);
      CHECK(prep.tableAfter.entry[3].used);
      CHECK(prep.lib.surfaces[3].YAddress == 0x1000u);
   }

   /* 恢复后的关键帧提交再次失败：置位；此后的帧间帧拒绝，下一次关键帧再恢复。 */
   RecoveryWaitMarkFailed(wait);
   CHECK(wait.waiting);
   {
      const FramePrepareStatus s = PrepareFrame(wait, table, inter, slice,
                                                GoodTotals(64u), 64u, r, 0x1000u,
                                                0x2000u, 64u, 64u, 8u, &prep);
      CHECK(s == FRAME_PREPARE_NOT_KEYFRAME);
      CHECK(wait.waiting);
   }
   {
      const FramePrepareStatus s = PrepareFrame(wait, table, key, slice,
                                                GoodTotals(64u), 64u, r, 0x1000u,
                                                0x2000u, 64u, 64u, 8u, &prep);
      CHECK(s == FRAME_PREPARE_OK);
      CHECK(prep.recovered && prep.rewriteDefaults && prep.resetState);
      CHECK(!wait.waiting);
   }
}

/* ---- 10. profile 2：位深、P010 紧凑区的布局与输出目标 ---- */
static void
test_profile2_output()
{
   const Segment &ten = SEGMENTS[2];
   CHECK(strcmp(ten.name, "vp9-conf-10bit-yuv420") == 0);
   for (size_t f = 0; f < ten.frameCount; ++f) {
      DXVA_PicParams_VP9 pic;
      memcpy(&pic, ten.pic[f], sizeof(pic));
      CHECK(pic.profile == 2u);
      CHECK(FrameBitDepth(pic) == 10u);
      CHECK(pic.BitDepthMinus8Chroma == 2u);
   }
   for (size_t k = 0; k < 2u; ++k) {
      const Segment &eight = SEGMENTS[k];
      for (size_t f = 0; f < eight.frameCount; ++f) {
         DXVA_PicParams_VP9 pic;
         memcpy(&pic, eight.pic[f], sizeof(pic));
         CHECK(pic.profile == 0u && FrameBitDepth(pic) == 8u);
      }
   }

   /* 160×90 的 P010 解码纹理（单层与 10 层）：解码单元的目标是紧凑区，行距
    * align(ceil(160 × 10 / 8), 256) = 256、对齐高度 align(90, 64) = 128，色度紧接
    * 亮度——与数据文件的输出布局相同，PrepareFrame 收到的就是这两个数。 */
   for (uint32_t layers = 1u; layers <= 10u; layers += 9u) {
      struct VfmtLayout L;
      vfmtComputeLayout(vfmtGetInfo(DXGIF_P010), ten.width, ten.height, layers, 1, &L);
      for (uint32_t layer = 0; layer < layers; ++layer) {
         struct B10DecodeTarget t;
         b10DecodeTarget(&L, layer, &t);
         CHECK(t.compact == 1);
         CHECK(t.stride == ten.stride && t.aligned_height == ten.heightAligned);
         CHECK(t.chroma_offset - t.luma_offset == t.stride * t.aligned_height);
      }
   }
   /* 8 位的 NV12 解码纹理不是紧凑区，行距与数据文件的 8 位段同一口径（按 256）。 */
   {
      struct VfmtLayout L;
      vfmtComputeLayout(vfmtGetInfo(DXGIF_NV12), 352u, 288u, 1u, 1, &L);
      struct B10DecodeTarget t;
      b10DecodeTarget(&L, 0u, &t);
      CHECK(t.compact == 0 && t.stride == 512u && t.aligned_height == 320u);
   }

   CHECK(OutputTargetAcceptsDepth(8u, false));
   CHECK(OutputTargetAcceptsDepth(8u, true));
   CHECK(OutputTargetAcceptsDepth(10u, true));
   CHECK(!OutputTargetAcceptsDepth(10u, false));
   CHECK(!OutputTargetAcceptsDepth(12u, false));
   /* 12 位放得进紧凑区的判定，但寄存器库按位深拒绝（布局层 bit_depth）。 */
   VCODEC_VP9_LAYOUT layout;
   VCODEC_LAYOUT_ERROR err;
   CHECK(vcodec_vp9_layout(160u, 90u, 12u, 256u, 128u, 0u, &layout, &err) ==
         VCODEC_VP9_LAYOUT_REJ_BIT_DEPTH);
   /* profile 2 的建块：位深 10、紧凑行距 256 的布局成立，块大小与数据文件相同。 */
   CHECK(vcodec_vp9_layout(160u, 90u, 10u, 256u, 128u, 0u, &layout, &err) ==
         VCODEC_VP9_LAYOUT_OK);
   CHECK(layout.CtxSize == ten.ctxSize && layout.SegMapSize == ten.segMapSize &&
         layout.RcbSize == ten.rcbSize && layout.PerFrameSize == ten.perFrameSize);
   /* 按 NV12 的行距 align(1280, 256) 给 10 位：小于 align(1600, 64)，布局拒绝——
    * profile 2 的建块因此取紧凑行距。 */
   CHECK(vcodec_vp9_layout(1280u, 720u, 10u, 1280u, 768u, 0u, &layout, &err) ==
         VCODEC_VP9_LAYOUT_REJ_STRIDE_SMALL);
   CHECK(vcodec_vp9_layout(1280u, 720u, 10u,
                           (uint32_t)vfmtAlignUp(vfmtCompactRowBytes(1280u), 256u), 768u,
                           0u, &layout, &err) == VCODEC_VP9_LAYOUT_OK);
}

/* ---- 结束帧的编码尺寸核对 ---- */
static void
test_coded_size()
{
   /* 真实输入：三段逐帧的图像参数原样输入，解码器按本段的尺寸建时都收；宽或高
    * 比按 64 取整的界多 1 拒绝，带出字段、取值与界；恰好等于界时收。 */
   for (const Segment &seg : SEGMENTS) {
      const uint32_t w64 = d3d10umd_viddec::AlignUp64(seg.width);
      const uint32_t h64 = d3d10umd_viddec::AlignUp64(seg.height);
      for (size_t f = 0; f < seg.frameCount; ++f) {
         DXVA_PicParams_VP9 pic;
         memcpy(&pic, seg.pic[f], sizeof(pic));
         CHECK(CheckCodedSize(pic, seg.width, seg.height).ok);
         pic.width = w64;
         pic.height = h64;
         CHECK(CheckCodedSize(pic, seg.width, seg.height).ok); /* 恰好等于界：收 */
         pic.width = w64 + 1u;
         CodedSizeCheck c = CheckCodedSize(pic, seg.width, seg.height);
         CHECK(!c.ok && strcmp(c.field, "coded width") == 0 &&
               c.value == w64 + 1u && c.limit == w64);
         pic.width = w64;
         pic.height = h64 + 1u;
         c = CheckCodedSize(pic, seg.width, seg.height);
         CHECK(!c.ok && strcmp(c.field, "coded height") == 0 &&
               c.value == h64 + 1u && c.limit == h64);
      }
   }
   /* 三段的界：352×240 → 384×256，66×66 → 128×128，160×90 → 192×128。 */
   CHECK(d3d10umd_viddec::AlignUp64(352u) == 384u && d3d10umd_viddec::AlignUp64(240u) == 256u);
   CHECK(d3d10umd_viddec::AlignUp64(66u) == 128u);
   CHECK(d3d10umd_viddec::AlignUp64(160u) == 192u && d3d10umd_viddec::AlignUp64(90u) == 128u);

   /* 1920×1080 的解码器收 1920×1088 的帧，1920×1089 拒绝；比解码器小的帧收。 */
   {
      DXVA_PicParams_VP9 pic = MakePic(0u, 1920u, 1088u, true);
      CHECK(CheckCodedSize(pic, 1920u, 1080u).ok);
      pic.height = 1089u;
      const CodedSizeCheck c = CheckCodedSize(pic, 1920u, 1080u);
      CHECK(!c.ok && strcmp(c.field, "coded height") == 0 && c.value == 1089u &&
            c.limit == 1088u);
      pic = MakePic(0u, 352u, 240u, false);
      CHECK(CheckCodedSize(pic, 1920u, 1080u).ok);
   }

   /* profile 2 的段（10 位）走同一个界：位深不改宽高的界。 */
   {
      DXVA_PicParams_VP9 pic;
      memcpy(&pic, SEGMENTS[2].pic[0], sizeof(pic));
      CHECK(pic.profile == 2u);
      pic.width = 193u;
      CHECK(!CheckCodedSize(pic, SEGMENTS[2].width, SEGMENTS[2].height).ok);
   }

   /* SDK 的"未指定"取值：全 0 的图像参数（宽高 0）过尺寸一关，由后面的判定处理。 */
   {
      DXVA_PicParams_VP9 zero;
      memset(&zero, 0, sizeof(zero));
      CHECK(CheckCodedSize(zero, 64u, 64u).ok);
   }
}

int
main(void)
{
   test_vector_segments();
   test_block_sizes_hand();
   test_buffer_set();
   test_frame_range();
   test_surface_table();
   test_unspecified_values();
   test_keyframe_wait();
   test_end_frame_input_vectors();
   test_end_frame_rejections();
   test_profile2_output();
   test_coded_size();

   if (g_failures != 0) {
      fprintf(stderr, "d3d10umd_video_vp9_state: %d FAILURE(S)\n", g_failures);
      return 1;
   }
   printf("d3d10umd_video_vp9_state: all checks passed\n");
   return 0;
}
