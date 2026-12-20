/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoDecoderState_test.cpp --
 *    VideoDecoderState.h 纯逻辑的 PC 单测。
 *      1. 真实输入（
 *         vcodec_h264_vectors_data.h 的四段 MF 向量（baseline、main、high、
 *         main_b）与两种 I_PCM（176x144、1920x1080）的逐帧图像参数驱动
 *         表面号表与参考解析：每帧按表更新（开始帧记 CurrPic）、记提交
 *         （结束帧）、再组库的 128 项表面表，逐值核对当前帧与参考的地址、
 *         FieldCoded、ColmvValid 与缺项数。片数同样取自向量数据
 *         （k_dump_*_slice_count），传入进缓冲集合核对。
 *      2. 边界逐值：表面号 0、1、126、127；
 *         bPicEntry = 0xFF 空项；同一个号换了表面；纹理数组与单层纹理两种
 *         组织；表里没有的号（含被本帧当参考的号填当前帧）。
 *      3. 作业槽：四槽都忙时选栅栏最小的一槽并要求等待；栅栏值 0、1、
 *         UINT64_MAX；环形游标轮转；回收与饱和值。
 *      4. 一帧缓冲集合：图像参数、片控制、码流各一份；片控制大小
 *         n × sizeof(DXVA_Slice_H264_Short) 与片数上限；量化矩阵可缺；
 *         其它类型逐个传入 0 与 1～10（SDK 枚举 D3D11_1DDI_VIDEO_DECODER_BUFFER_TYPE）。
 *         按格式开关的两项（霍夫曼表、本格式没有片控制）各一组：规则打开时收
 *         类型 10、不收片控制，关着时相反。
 *      5. 常量锁：LibSurfaceEntry 与库的 VCODEC_H264_SURFACE 逐字段对齐
 *         （与 vcore_decode.cpp 的 static_assert 同一组镜像核对），DXVA 结构的
 *         字节大小与字段偏移。
 *      6. 提交缓冲的描述归一与核对：明文四类合格；类型按 SDK 枚举逐个传入
 *         （0 与 1～11、0xFFFFFFFF）；IV、子样本映射、部分加密三处来源各自
 *         拒并带出取值；数据大小 0；三种来源归一后语义相同。
 *      7. 越界核对与每类缓冲的落点容量：真实码流字节数对码流块的两端；
 *         32 位偏移与大小相加不溢出；片控制上限截到 4096。
 *      8. 一帧各类缓冲的记账：六段首帧的真实大小与片数、量化矩阵可缺、
 *         缺项与重复、大小与片数越界、非上面几类的类型不记账（霍夫曼表记一类）。
 *      9. 结束帧的库输入布局项：行距与对齐高度的六条边界，预留区两项恒为 0。
 *     10. 结束帧的写表：六段 17 帧按向量数据重建同一份库输入（同样的 DXVA、
 *         假地址、码流排法与私有表初写），vcodec_h264_build 出的写表与
 *         SPS/PPS 格与数据文件逐字节相同。
 *     11. SDK 的"未定/未指定"取值：全 0 的图像参数、AssociatedFlag 单独置位
 *         的号、表里没有的 127 号当无效参考。
 *     12. 三个方向的同步判定：3D → 视频（没有待等的值、已到点、点在前
 *         方、饱和值）、视频 → 3D（0、正常值、饱和值）、视频 → CPU（没有写过、
 *         已到点、落后、饱和值）。
 *     13. 码流块里片数据的改排：直接调用 D3D11 视频接口的排法（各片首尾
 *         相接）与系统 H.264 解码器的排法（每片各自补零到 128 字节的倍数）
 *         各一组，片长取向量数据的片表；改排后两组逐字节相同。另有四字节
 *         起始码、片表之外的字节、对齐尾部的清零与不能改排的几种片表。
 *     14. 结束帧的编码尺寸核对：六段逐帧的图像参数原样输入；恰好等于按 64
 *         取整的界、多一个宏块的宽或高；1920×1080 的解码器收 1920×1088；场图
 *         的高按整帧算；解码器每号 colmv 块取帧编码与场编码中较大的一份，
 *         frame_mbs_only_flag 为 0 的 1920×1088 在 1920×1080 的解码器上收、
 *         超出解码器尺寸仍拒，colmv 字节数的最后一道比较；全 0 的图像参数。
 *
 *    运行时还没有调过这些视频入口，没有开发板的参数原文；真实输入取向量
 *    数据头，其余按 SDK 枚举的边界逐值。
 *
 *    构建：src/rockchip/vcore/meson.build 的 d3d10umd_video_decoder_state
 *    （仅 x64 host，同 d3d10umd_video_caps）。结束帧的写表核对要调寄存器库，
 *    故链 idep_rkvcodec；-I 指向主仓库 driver/（契约头）。
 *    dxva.h 需要 <windows.h> 的基本类型，故先包含 <windows.h>。
 * 文档：VID-D11V-DEC
 */
#include <windows.h>

#include "VideoDecoderState.h"
#include "VideoCaps.h"

/* 寄存器库是纯 C：C++ 直接 include 它的头会按 C++ 名修饰声明，与库里的 C
 * 符号不符。先让契约头按 C++ 处理（契约结构不影响），再把库的头包进
 * extern "C"。dxva.h 已由上面的头带进来（跳过了本单元用不到的三段），这里
 * 第二次包含是空操作。 */
#include "rk3588gpu_wddm.h"
extern "C" {
#include "vcodec_h264.h"
}

/* 真实输入：六段的逐帧图像参数、表面地址与片数（生成物，不改）。 */
#include "../../../rockchip/vcodec/vcodec_h264_vectors_data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace d3d10umd_viddec;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* ---- 5. 常量锁（先做，后面的逐值建立在同一份布局上） ---- */
static void
test_constants(void)
{
   /* 库的 128 项表面表项镜像：四字段同序同宽（驱动侧 vcore_decode.cpp 的
    * static_assert 核同一组）。 */
   CHECK(sizeof(LibSurfaceEntry) == sizeof(VCODEC_H264_SURFACE));
   CHECK(offsetof(LibSurfaceEntry, lumaGpu) == offsetof(VCODEC_H264_SURFACE, LumaGpu));
   CHECK(offsetof(LibSurfaceEntry, colmvGpu) == offsetof(VCODEC_H264_SURFACE, ColmvGpu));
   CHECK(offsetof(LibSurfaceEntry, fieldCoded) == offsetof(VCODEC_H264_SURFACE, FieldCoded));
   CHECK(offsetof(LibSurfaceEntry, colmvValid) == offsetof(VCODEC_H264_SURFACE, ColmvValid));
   CHECK((uint32_t)SURFACE_COUNT == VCODEC_H264_SURFACE_COUNT);

   /* DXVA 结构（um\dxva.h，pack=1）：图像参数 1040、量化矩阵 224、短片控制 10。 */
   CHECK(sizeof(DXVA_PicParams_H264) == 1040u);
   CHECK(sizeof(DXVA_Qmatrix_H264) == 224u);
   CHECK(sizeof(DXVA_Slice_H264_Short) == 10u);
   CHECK(sizeof(DXVA_PicEntry_H264) == 1u);
   /* 本头按偏移读的字段位置。 */
   CHECK(offsetof(DXVA_PicParams_H264, CurrPic) == 4u);
   CHECK(offsetof(DXVA_PicParams_H264, RefFrameList) == 16u);
   CHECK(offsetof(DXVA_PicParams_H264, wBitFields) == 6u);

   /* 空项与号：0xFF 整字节空；0x7F 是合法的 127 号（AssociatedFlag = 0）。 */
   CHECK(PicEntryEmpty(0xFFu));
   CHECK(!PicEntryEmpty(0x7Fu));
   CHECK(PicEntryIndex(0x7Fu) == 127u);
   CHECK(PicEntryIndex(0x00u) == 0u);
   CHECK(PicEntryIndex(0x7Eu) == 126u);
}

/* 构造一份合成图像参数：只填本头用到的字段，其余清零。 */
static void
MakePic(DXVA_PicParams_H264 *pic, uint8_t curr, uint32_t widthMbsMinus1,
        uint32_t heightMbsMinus1, uint8_t fieldPicFlag)
{
   memset(pic, 0, sizeof(*pic));
   pic->wFrameWidthInMbsMinus1 = (USHORT)widthMbsMinus1;
   pic->wFrameHeightInMbsMinus1 = (USHORT)heightMbsMinus1;
   pic->CurrPic.bPicEntry = curr;
   pic->wBitFields = (USHORT)fieldPicFlag; /* bit0 = field_pic_flag */
   for (int i = 0; i < 16; ++i)
      pic->RefFrameList[i].bPicEntry = 0xFFu;
}

/* ---- 1. 真实输入：六段逐帧驱动表面号表、提交与组库表 ---- */
typedef struct {
   const char *name;
   uint32_t    frames;
   uint32_t    surfaceCount;
   const uint8_t (*pic)[sizeof(DXVA_PicParams_H264)];
   const uint32_t *lumaGpu;
   const uint32_t *colmvGpu;
   const uint16_t *sliceCount;
} Segment;

static const Segment SEGMENTS[] = {
   { "pcm-176x144",   2u, k_dump_pcm_176x144_surface_count,
     k_dump_pcm_176x144_pic, k_dump_pcm_176x144_luma_gpu,
     k_dump_pcm_176x144_colmv_gpu, k_dump_pcm_176x144_slice_count },
   { "pcm-1920x1080", 2u, k_dump_pcm_1920x1080_surface_count,
     k_dump_pcm_1920x1080_pic, k_dump_pcm_1920x1080_luma_gpu,
     k_dump_pcm_1920x1080_colmv_gpu, k_dump_pcm_1920x1080_slice_count },
   { "h264-baseline", 3u, k_dump_h264_baseline_surface_count,
     k_dump_h264_baseline_pic, k_dump_h264_baseline_luma_gpu,
     k_dump_h264_baseline_colmv_gpu, k_dump_h264_baseline_slice_count },
   { "h264-main",     3u, k_dump_h264_main_surface_count,
     k_dump_h264_main_pic, k_dump_h264_main_luma_gpu,
     k_dump_h264_main_colmv_gpu, k_dump_h264_main_slice_count },
   { "h264-high",     3u, k_dump_h264_high_surface_count,
     k_dump_h264_high_pic, k_dump_h264_high_luma_gpu,
     k_dump_h264_high_colmv_gpu, k_dump_h264_high_slice_count },
   { "h264-main-b",   4u, k_dump_h264_main_b_surface_count,
     k_dump_h264_main_b_pic, k_dump_h264_main_b_luma_gpu,
     k_dump_h264_main_b_colmv_gpu, k_dump_h264_main_b_slice_count },
};

static void
test_vector_segments(void)
{
   for (uint32_t s = 0; s < sizeof(SEGMENTS) / sizeof(SEGMENTS[0]); ++s) {
      const Segment *g = &SEGMENTS[s];
      SurfaceTable table;
      SurfaceTableInit(table);

      for (uint32_t f = 0; f < g->frames; ++f) {
         /* 按原样取该帧的 DXVA 图像参数（向量数据的逐帧字节）。 */
         DXVA_PicParams_H264 pic;
         memcpy(&pic, g->pic[f], sizeof(pic));

         const uint32_t cur = PicEntryIndex(pic.CurrPic.bPicEntry);
         CHECK(!PicEntryEmpty(pic.CurrPic.bPicEntry));
         CHECK(cur == f); /* 六段的 CurrPic 就是 0、1、2、3 */

         /* 开始帧：把该帧输出（探针给的本帧表面地址）记到 CurrPic 的号。 */
         SurfaceUpdate up = SurfaceUpdateCurrent(table, pic,
                                                 g->lumaGpu[f], g->colmvGpu[f]);
         CHECK(up.result == SURFACE_UPDATE_OK);
         CHECK(up.index == cur);
         CHECK(!up.replaced); /* 这些段的 CurrPic 逐帧递增，不覆盖旧号 */
         CHECK(up.keptColmvGpu == g->colmvGpu[f]);

         LibSurfaceBuild b = BuildLibrarySurfaces(table, pic);
         CHECK(b.ok);

         /* 当前帧：地址是本帧的；刚记入还没提交 → colmvValid 0；
          * FieldCoded 取本帧 field_pic_flag（六段都是帧编码，读数 0）。 */
         CHECK(b.surfaces[cur].lumaGpu == g->lumaGpu[f]);
         CHECK(b.surfaces[cur].colmvGpu == g->colmvGpu[f]);
         CHECK(b.surfaces[cur].colmvValid == 0u);
         CHECK(b.surfaces[cur].fieldCoded == PictureFieldPicFlag(pic));

         /* 已记入并已提交的号：地址与 colmv 逐一对上；段内帧尺寸相同 →
          * colmvValid 1。 */
         for (uint32_t r = 0; r < cur; ++r) {
            CHECK(b.surfaces[r].lumaGpu == g->lumaGpu[r]);
            CHECK(b.surfaces[r].colmvGpu == g->colmvGpu[r]);
            CHECK(b.surfaces[r].colmvValid == 1u);
         }

         /* 参考解析：这些段的非空参考项都指向更早的、已记入的号，
          * 没有"表里没有的号"被引用。 */
         unsigned nonEmpty = 0;
         for (uint32_t i = 0; i < 16u; ++i) {
            const uint8_t be = pic.RefFrameList[i].bPicEntry;
            if (PicEntryEmpty(be))
               continue;
            ++nonEmpty;
            const uint32_t r = PicEntryIndex(be);
            CHECK(r < cur); /* 参考都是更早的帧 */
            CHECK(b.surfaces[r].lumaGpu == g->lumaGpu[r]);
         }
         CHECK(nonEmpty <= (unsigned)pic.num_ref_frames);
         CHECK(b.missingRefCount == 0u);

         /* 缺项数：表里已有 cur + 1 项；升序，第一项是最早的空号。 */
         CHECK(b.missingCount == SURFACE_COUNT - (cur + 1u));
         CHECK(b.missing[0] == cur + 1u);
         if (cur + 1u < SURFACE_COUNT)
            CHECK(b.missing[b.missingCount - 1u] == SURFACE_COUNT - 1u);

         /* 结束帧提交。 */
         CHECK(SurfaceMarkCommitted(table, cur));

         /* 片数与缓冲集合：真实片数来自向量数据（high 每帧 4 片，其余 1 片）。 */
         const uint32_t width = (uint32_t)(pic.wFrameWidthInMbsMinus1 + 1u) * 16u;
         const uint32_t height = (uint32_t)(pic.wFrameHeightInMbsMinus1 + 1u) * 16u;
         BufferItem items[4];
         uint32_t n = 0u;
         items[n].type = BUFFER_PICTURE_PARAMETERS;
         items[n++].size = (uint32_t)sizeof(DXVA_PicParams_H264);
         items[n].type = BUFFER_INVERSE_QUANTIZATION_MATRIX;
         items[n++].size = (uint32_t)sizeof(DXVA_Qmatrix_H264);
         items[n].type = BUFFER_SLICE_CONTROL;
         items[n++].size = (uint32_t)g->sliceCount[f] * (uint32_t)sizeof(DXVA_Slice_H264_Short);
         items[n].type = BUFFER_BITSTREAM;
         items[n++].size = 65536u;
         BufferSetCheck c = CheckBufferSet(items, n, H264BufferSetRule(d3d10umd_vidcaps::SliceControlCap(width, height)));
         CHECK(c.status == BUFFERSET_OK);
         CHECK(c.sliceCount == (uint32_t)g->sliceCount[f]);
      }

      /* 段末：本段用到的号都在表里，其余不在。 */
      unsigned used = 0;
      for (uint32_t i = 0; i < SURFACE_COUNT; ++i)
         if (SurfaceFind(table, i) != 0)
            ++used;
      CHECK(used == g->surfaceCount);
   }
}

/* ---- 2a. 表面号边界：0、1、126、127 与空项 ---- */
static void
test_surface_numbers(void)
{
   SurfaceTable table;
   SurfaceTableInit(table);
   DXVA_PicParams_H264 pic;

   /* 号 0、1、126、127 逐个记入并查回。127 号用 bPicEntry = 0x7F
    * （Index7Bits = 127、AssociatedFlag = 0），与空项 0xFF 区分。 */
   const uint8_t numbers[4] = { 0x00u, 0x01u, 0x7Eu, 0x7Fu };
   for (uint32_t i = 0; i < 4u; ++i) {
      MakePic(&pic, numbers[i], 19u, 14u, 0u);
      SurfaceUpdate up = SurfaceUpdateCurrent(table, pic, 0x10000000u + i * 0x1000u,
                                              0x10010000u + i * 0x1000u);
      CHECK(up.result == SURFACE_UPDATE_OK);
      CHECK(up.index == PicEntryIndex(numbers[i]));
      const SurfaceEntry *e = SurfaceFind(table, up.index);
      CHECK(e != 0);
      if (e != 0) {
         CHECK(e->lumaGpu == 0x10000000u + i * 0x1000u);
         CHECK(e->widthMbs == 20u && e->heightMbs == 15u);
         CHECK(!e->committed);
      }
      CHECK(SurfaceMarkCommitted(table, up.index));
   }
   CHECK(SurfaceFind(table, 127u) != 0);
   CHECK(SurfaceFind(table, 128u) == 0); /* 越界的号查不到 */

   /* bPicEntry = 0xFF：空项，没有号可记，表不动。 */
   MakePic(&pic, 0xFFu, 19u, 14u, 0u);
   SurfaceUpdate up = SurfaceUpdateCurrent(table, pic, 0x20000000u, 0x20010000u);
   CHECK(up.result == SURFACE_UPDATE_EMPTY_CURRPIC);
   CHECK(SurfaceFind(table, 127u) != 0); /* 上一轮的 127 号还在 */

   /* 表里没有的号：列为缺项；其中被本帧当参考的号填当前帧、去重只列一次。 */
   SurfaceTable t2;
   SurfaceTableInit(t2);
   MakePic(&pic, 0x00u, 19u, 14u, 0u);
   SurfaceUpdateCurrent(t2, pic, 0x30000000u, 0x30010000u); /* 0 号入表 */
   CHECK(SurfaceMarkCommitted(t2, 0u));
   MakePic(&pic, 0x00u, 19u, 14u, 0u);
   pic.RefFrameList[0].bPicEntry = 0x07u; /* 引用没记过的 7 号 */
   pic.RefFrameList[1].bPicEntry = 0x07u; /* 重复引用同一空号：只列一次 */
   pic.RefFrameList[2].bPicEntry = 0xFFu; /* 空项不算缺项 */
   LibSurfaceBuild b = BuildLibrarySurfaces(t2, pic);
   CHECK(b.ok);
   CHECK(b.missingCount == 127u);
   CHECK(b.missingRefCount == 1u);
   CHECK(b.missingRef[0] == 7u);
   /* 7 号按库的规则当无效参考：填当前帧（0 号）的地址。 */
   CHECK(b.surfaces[7u].lumaGpu == b.surfaces[0u].lumaGpu);
   CHECK(b.surfaces[7u].colmvGpu == b.surfaces[0u].colmvGpu);
   CHECK(b.surfaces[7u].colmvValid == 1u); /* 继承当前帧那一项 */

   /* 当前帧自己不在表里：组表回 ok = false 并带出号。 */
   SurfaceTable t3;
   SurfaceTableInit(t3);
   MakePic(&pic, 0x05u, 19u, 14u, 0u);
   LibSurfaceBuild bad = BuildLibrarySurfaces(t3, pic);
   CHECK(!bad.ok);
   CHECK(bad.badIndex == 5u);
   CHECK(bad.missingCount == 0u);
}

/* ---- 2b. 同号换表面、清项、两种纹理组织、帧尺寸不同的 colmv ---- */
static void
test_surface_replace_and_org(void)
{
   SurfaceTable table;
   SurfaceTableInit(table);
   DXVA_PicParams_H264 pic;

   /* 单层纹理组织：应用把 7 号给了独立纹理 A。 */
   MakePic(&pic, 0x07u, 19u, 14u, 0u);
   SurfaceUpdate up = SurfaceUpdateCurrent(table, pic, 0x40000000u, 0x40010000u);
   CHECK(up.result == SURFACE_UPDATE_OK);
   CHECK(up.index == 7u);
   CHECK(!up.replaced);
   CHECK(SurfaceMarkCommitted(table, 7u));

   /* 同一个号换了表面：输出视图改指独立纹理 B，号不变、地址变、提交状态
    * 清零；colmv 没给新块则沿用该号的原块（colmv 每号一块）。 */
   up = SurfaceUpdateCurrent(table, pic, 0x50000000u, 0u);
   CHECK(up.result == SURFACE_UPDATE_OK);
   CHECK(up.replaced);
   CHECK(up.keptColmvGpu == 0x40010000u);
   SurfaceEntry *e = SurfaceFind(table, 7u);
   CHECK(e != 0);
   if (e != 0) {
      CHECK(e->lumaGpu == 0x50000000u);
      CHECK(!e->committed);
   }
   CHECK(SurfaceMarkCommitted(table, 7u));

   /* 数组组织与单层组织在表里等价：号与层号无关。
    * 数组：基址 + 层 × 层大小；这里 3 号指第 5 层、10 号指第 2 层。 */
   const uint32_t arrayBase = 0x60000000u;
   const uint32_t layerSize = 0x00200000u; /* 320x240 NV12 一层（示意值） */
   MakePic(&pic, 0x03u, 19u, 14u, 0u);
   SurfaceUpdateCurrent(table, pic, arrayBase + 5u * layerSize,
                        arrayBase + 0x10000u + 5u * layerSize);
   MakePic(&pic, 0x0Au, 19u, 14u, 0u);
   SurfaceUpdateCurrent(table, pic, arrayBase + 2u * layerSize,
                        arrayBase + 0x10000u + 2u * layerSize);
   CHECK(SurfaceMarkCommitted(table, 3u));
   CHECK(SurfaceMarkCommitted(table, 10u));
   MakePic(&pic, 0x0Au, 19u, 14u, 0u);
   pic.RefFrameList[0].bPicEntry = 0x03u;
   pic.RefFrameList[1].bPicEntry = 0x07u;
   LibSurfaceBuild b = BuildLibrarySurfaces(table, pic);
   CHECK(b.ok);
   CHECK(b.surfaces[3u].lumaGpu == arrayBase + 5u * layerSize);  /* 号 3 → 层 5 */
   CHECK(b.surfaces[10u].lumaGpu == arrayBase + 2u * layerSize); /* 号 10 → 层 2 */
   CHECK(b.surfaces[7u].lumaGpu == 0x50000000u);                 /* 单层 → 资源起点 */
   CHECK(b.surfaces[3u].colmvValid == 1u);
   CHECK(b.surfaces[7u].colmvValid == 1u);

   /* 帧尺寸不同则 colmv 不可用：号 4 记在 176x144（11x9）并被 320x240
    * 的本帧引用 → 尺寸不同，colmvValid 0；号 3 同尺寸、已提交 → 1。 */
   MakePic(&pic, 0x04u, 10u, 8u, 0u);
   SurfaceUpdateCurrent(table, pic, 0x70000000u, 0x70010000u);
   CHECK(SurfaceMarkCommitted(table, 4u));
   MakePic(&pic, 0x0Au, 19u, 14u, 0u);
   pic.RefFrameList[0].bPicEntry = 0x03u;
   pic.RefFrameList[1].bPicEntry = 0x04u;
   LibSurfaceBuild b2 = BuildLibrarySurfaces(table, pic);
   CHECK(b2.surfaces[3u].colmvValid == 1u);
   CHECK(b2.surfaces[4u].colmvValid == 0u);

   /* field_pic_flag：记入时取本帧的 bit0，组表原样带出；当前帧那项取
    * 本帧图像参数的读数。 */
   MakePic(&pic, 0x03u, 19u, 14u, 1u);
   SurfaceUpdateCurrent(table, pic, arrayBase + 5u * layerSize, 0u);
   MakePic(&pic, 0x0Bu, 19u, 14u, 1u); /* 11 号本场编码，作为当前帧 */
   SurfaceUpdateCurrent(table, pic, 0x80000000u, 0x80010000u);
   MakePic(&pic, 0x0Bu, 19u, 14u, 1u);
   pic.RefFrameList[0].bPicEntry = 0x03u;
   LibSurfaceBuild b3 = BuildLibrarySurfaces(table, pic);
   CHECK(b3.surfaces[3u].fieldCoded == 1u);
   CHECK(b3.surfaces[11u].fieldCoded == 1u);
   MakePic(&pic, 0x0Au, 19u, 14u, 0u);
   LibSurfaceBuild b3c = BuildLibrarySurfaces(table, pic);
   CHECK(b3c.surfaces[10u].fieldCoded == 0u);

   /* 清项：资源销毁后号从表里去掉；再引用它就走"表里没有的号"。 */
   CHECK(SurfaceClear(table, 7u));
   CHECK(!SurfaceClear(table, 7u)); /* 二次清是空操作 */
   CHECK(SurfaceFind(table, 7u) == 0);
   MakePic(&pic, 0x0Au, 19u, 14u, 0u);
   pic.RefFrameList[0].bPicEntry = 0x07u;
   LibSurfaceBuild b4 = BuildLibrarySurfaces(table, pic);
   CHECK(b4.ok);
   CHECK(b4.missingRefCount == 1u);
   CHECK(b4.missingRef[0] == 7u);
   CHECK(b4.surfaces[7u].lumaGpu == b4.surfaces[10u].lumaGpu);
   CHECK(SurfaceClear(table, 3u));
   CHECK(!SurfaceClear(table, 128u)); /* 越界号清不动 */
}

/* ---- 3. 作业槽环 ---- */
static void
test_job_slots(void)
{
   JobSlotRing r;
   JobSlotRingInit(r);

   /* 全空闲：游标起第一个空闲槽。 */
   JobSlotPick p = JobSlotSelect(r);
   CHECK(p.slot == 0);
   CHECK(!p.needWait);
   CHECK(p.waitFence == 0u);

   /* 提交四槽（栅栏信号值从 1 起单调递增；kmod 的 signal_value_next）。 */
   for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i) {
      JobSlotPick q = JobSlotSelect(r);
      CHECK(q.slot == (int)i); /* 游标轮转：依次给 0、1、2、3 */
      CHECK(!q.needWait);
      CHECK(JobSlotCommit(r, (uint32_t)q.slot, 1u + i));
   }
   CHECK(r.next == 0u);

   /* 四槽都忙：选栅栏值最小（最早完成）的一槽并要求 CPU 等它；
    * Select 是纯判定，两次结果相同。 */
   p = JobSlotSelect(r);
   CHECK(p.needWait);
   CHECK(p.slot == 0);
   CHECK(p.waitFence == 1u);
   p = JobSlotSelect(r);
   CHECK(p.needWait && p.slot == 0 && p.waitFence == 1u);

   /* 回收边界：doneFence = 0 一个不收（栅栏值从 1 起，0 是没有作业）；
    * = 1 收第 0 槽。 */
   CHECK(JobSlotRetire(r, 0u) == 0u);
   CHECK(JobSlotRetire(r, 1u) == 1u);
   p = JobSlotSelect(r);
   CHECK(!p.needWait);
   CHECK(p.slot == 0);

   /* 复用第 0 槽（fence 5）、游标推进到 1；此时 1、2、3 忙（2、3、4）。
    * 全忙 → 最早是槽 1。 */
   CHECK(JobSlotCommit(r, 0u, 5u));
   CHECK(r.next == 1u);
   p = JobSlotSelect(r);
   CHECK(p.needWait && p.slot == 1 && p.waitFence == 2u);

   /* doneFence = 4 收 1、2、3 槽；doneFence = UINT64_MAX（饱和值）收剩
    * 下的第 0 槽（fence 5）。 */
   CHECK(JobSlotRetire(r, 4u) == 3u);
   p = JobSlotSelect(r);
   CHECK(!p.needWait && p.slot == 1);
   CHECK(JobSlotRetire(r, UINT64_MAX) == 1u);
   for (uint32_t i = 0; i < JOB_SLOT_COUNT; ++i)
      CHECK(!r.slot[i].busy && r.slot[i].fence == 0u);

   /* 栅栏值边界：0 不作作业号；UINT64_MAX 是设备丢失哨兵，同样拒；
    * 正常的 1 收下。 */
   CHECK(!JobSlotCommit(r, 0u, 0u));
   CHECK(!JobSlotCommit(r, 0u, UINT64_MAX));
   CHECK(!r.slot[0].busy);
   CHECK(JobSlotCommit(r, 0u, 1u));
   CHECK(r.slot[0].busy && r.slot[0].fence == 1u);
   CHECK(JobSlotRetire(r, 1u) == 1u);

   /* 都忙且栅栏同值：取槽号最小的一槽。 */
   JobSlotRingInit(r);
   CHECK(JobSlotCommit(r, 2u, 7u));
   CHECK(JobSlotCommit(r, 3u, 7u));
   CHECK(JobSlotCommit(r, 0u, 7u));
   CHECK(JobSlotCommit(r, 1u, 7u));
   p = JobSlotSelect(r);
   CHECK(p.needWait && p.slot == 0 && p.waitFence == 7u);

   /* 槽号越界拒绝。 */
   JobSlotRingInit(r);
   CHECK(!JobSlotCommit(r, 4u, 1u));
}

/* ---- 4. 一帧缓冲集合的核对 ---- */
static void
test_buffer_set(void)
{
   const uint32_t picSize = (uint32_t)sizeof(DXVA_PicParams_H264);
   const uint32_t qmSize = (uint32_t)sizeof(DXVA_Qmatrix_H264);
   const uint32_t sliceUnit = (uint32_t)sizeof(DXVA_Slice_H264_Short);
   CHECK(sliceUnit == 10u);

   /* 合格集：图像参数、量化矩阵、片控制（n = 4）、码流各一份。 */
   BufferItem picItem = { BUFFER_PICTURE_PARAMETERS, picSize };
   BufferItem qmItem = { BUFFER_INVERSE_QUANTIZATION_MATRIX, qmSize };
   BufferItem sliceItem = { BUFFER_SLICE_CONTROL, 4u * sliceUnit };
   BufferItem streamItem = { BUFFER_BITSTREAM, 65536u };
   BufferItem ok[4] = { picItem, qmItem, sliceItem, streamItem };
   BufferSetCheck c = CheckBufferSet(ok, 4u, H264BufferSetRule(300u));
   CHECK(c.status == BUFFERSET_OK);
   CHECK(c.sliceCount == 4u);

   /* 量化矩阵可缺：三份也合格。 */
   BufferItem noQm[3] = { picItem, sliceItem, streamItem };
   BufferSetCheck c2 = CheckBufferSet(noQm, 3u, H264BufferSetRule(300u));
   CHECK(c2.status == BUFFERSET_OK);
   CHECK(c2.sliceCount == 4u);

   /* 片控制边界：n = 1 与 n = sliceMax 合格；n = sliceMax + 1 拒并带出
    * 给定大小；0 字节与不是 10 的整倍数按尺寸拒。 */
   BufferItem sliceOnly[3] = { picItem, sliceItem, streamItem };
   sliceOnly[1].size = 1u * sliceUnit;
   {
      BufferSetCheck r = CheckBufferSet(sliceOnly, 3u, H264BufferSetRule(300u));
      CHECK(r.status == BUFFERSET_OK);
      CHECK(r.sliceCount == 1u);
   }
   sliceOnly[1].size = 300u * sliceUnit;
   CHECK(CheckBufferSet(sliceOnly, 3u, H264BufferSetRule(300u)).sliceCount == 300u);
   sliceOnly[1].size = 301u * sliceUnit;
   {
      BufferSetCheck r = CheckBufferSet(sliceOnly, 3u, H264BufferSetRule(300u));
      CHECK(r.status == BUFFERSET_SLICE_CONTROL_COUNT);
      CHECK(r.offendingSize == 301u * sliceUnit);
   }
   sliceOnly[1].size = 0u;
   CHECK(CheckBufferSet(sliceOnly, 3u, H264BufferSetRule(300u)).status == BUFFERSET_SLICE_CONTROL_SIZE);
   sliceOnly[1].size = 15u; /* 不是 10 的整倍数 */
   {
      BufferSetCheck r = CheckBufferSet(sliceOnly, 3u, H264BufferSetRule(300u));
      CHECK(r.status == BUFFERSET_SLICE_CONTROL_SIZE);
      CHECK(r.offendingSize == 15u);
   }

   /* 份数：图像参数、片控制、码流各多出一份都拒；缺任何一份都拒；
    * 空集按缺图像参数拒。 */
   BufferItem twoPic[4] = { picItem, picItem, sliceItem, streamItem };
   CHECK(CheckBufferSet(twoPic, 4u, H264BufferSetRule(300u)).status == BUFFERSET_PIC_PARAMS_MISSING);
   BufferItem twoSlice[4] = { picItem, sliceItem, sliceItem, streamItem };
   CHECK(CheckBufferSet(twoSlice, 4u, H264BufferSetRule(300u)).status == BUFFERSET_SLICE_CONTROL_MISSING);
   BufferItem twoStream[4] = { picItem, sliceItem, streamItem, streamItem };
   CHECK(CheckBufferSet(twoStream, 4u, H264BufferSetRule(300u)).status == BUFFERSET_BITSTREAM_MISSING);
   BufferItem noPic[2] = { sliceItem, streamItem };
   CHECK(CheckBufferSet(noPic, 2u, H264BufferSetRule(300u)).status == BUFFERSET_PIC_PARAMS_MISSING);
   BufferItem noSlice[2] = { picItem, streamItem };
   CHECK(CheckBufferSet(noSlice, 2u, H264BufferSetRule(300u)).status == BUFFERSET_SLICE_CONTROL_MISSING);
   BufferItem noStream[2] = { picItem, sliceItem };
   CHECK(CheckBufferSet(noStream, 2u, H264BufferSetRule(300u)).status == BUFFERSET_BITSTREAM_MISSING);
   BufferItem emptyStream[3] = { picItem, sliceItem, { BUFFER_BITSTREAM, 0u } };
   CHECK(CheckBufferSet(emptyStream, 3u, H264BufferSetRule(300u)).status == BUFFERSET_BITSTREAM_EMPTY);
   CHECK(CheckBufferSet(ok, 0u, H264BufferSetRule(300u)).status == BUFFERSET_PIC_PARAMS_MISSING);

   /* 大小：图像参数少一字节、量化矩阵大小不符都拒并带出给定大小；
    * 量化矩阵两份拒。 */
   BufferItem badPic[3] = { { BUFFER_PICTURE_PARAMETERS, picSize - 1u }, sliceItem, streamItem };
   {
      BufferSetCheck r = CheckBufferSet(badPic, 3u, H264BufferSetRule(300u));
      CHECK(r.status == BUFFERSET_PIC_PARAMS_SIZE);
      CHECK(r.offendingSize == picSize - 1u);
   }
   BufferItem badQm[4] = { picItem, { BUFFER_INVERSE_QUANTIZATION_MATRIX, qmSize - 2u },
                           sliceItem, streamItem };
   {
      BufferSetCheck r = CheckBufferSet(badQm, 4u, H264BufferSetRule(300u));
      CHECK(r.status == BUFFERSET_QUANT_MATRIX_SIZE);
      CHECK(r.offendingSize == qmSize - 2u);
   }
   BufferItem twoQm[5] = { picItem, qmItem, qmItem, sliceItem, streamItem };
   {
      BufferSetCheck r = CheckBufferSet(twoQm, 5u, H264BufferSetRule(300u));
      CHECK(r.status == BUFFERSET_QUANT_MATRIX_MANY);
   }

   /* 其它类型逐个传入 SDK 枚举：UNKNOWN（0）与 2、3、4、8、9、10 拒并带出
    * 类型值（1、5、6、7 是本模块认的四类，上面已判）；枚举之外的 11 同拒。 */
   const uint32_t unsupported[] = { 0u, 2u, 3u, 4u, 8u, 9u, 10u, 11u };
   for (uint32_t i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); ++i) {
      BufferItem withBad[4] = { picItem, sliceItem, streamItem, { unsupported[i], 16u } };
      BufferSetCheck b = CheckBufferSet(withBad, 4u, H264BufferSetRule(300u));
      CHECK(b.status == BUFFERSET_TYPE_UNSUPPORTED);
      CHECK(b.offendingType == unsupported[i]);
      /* 坏类型在前面也一样拒。 */
      BufferItem withBadFirst[2] = { { unsupported[i], 16u }, picItem };
      CHECK(CheckBufferSet(withBadFirst, 2u, H264BufferSetRule(300u)).status == BUFFERSET_TYPE_UNSUPPORTED);
   }

   /* 原因字段名（日志按"对象、字段、取值"写）。 */
   CHECK(strcmp(BufferSetFieldText(BUFFERSET_SLICE_CONTROL_SIZE), "sliceControl.size") == 0);
   CHECK(strcmp(BufferSetFieldText(BUFFERSET_TYPE_UNSUPPORTED), "bufferType") == 0);
   CHECK(strcmp(LibSurfaceMissingText(true), "missing-ref-current-frame") == 0);
   CHECK(strcmp(LibSurfaceMissingText(false), "missing-not-in-table") == 0);

   /* 按格式开关的两项。规则里给霍夫曼表的大小、并说明本格式没有片控制：收了
    * 类型 10，片控制按不收的类型拒、也不要求片控制。 */
   {
      BufferSetRule jr = H264BufferSetRule(300u);
      jr.huffSize = 2176u;
      jr.noSlice = true;
      jr.sliceUnit = 0u;
      jr.sliceMax = 0u;
      BufferItem huff[3] = { picItem, { BUFFER_HUFFMAN_TABLE, 2176u }, streamItem };
      CHECK(CheckBufferSet(huff, 3u, jr).status == BUFFERSET_OK);
      CHECK(CheckBufferSet(huff, 3u, jr).sliceCount == 0u);
      BufferItem picStream[2] = { picItem, streamItem };
      CHECK(CheckBufferSet(picStream, 2u, jr).status == BUFFERSET_OK);
      BufferItem withSlice[3] = { picItem, { BUFFER_SLICE_CONTROL, sliceUnit }, streamItem };
      const BufferSetCheck sc = CheckBufferSet(withSlice, 3u, jr);
      CHECK(sc.status == BUFFERSET_TYPE_UNSUPPORTED);
      CHECK(sc.offendingType == BUFFER_SLICE_CONTROL);
      /* 霍夫曼表两份与大小不符：新原因与其他可缺的类同一口径。 */
      BufferItem twoHuff[4] = { picItem, { BUFFER_HUFFMAN_TABLE, 2176u },
                                { BUFFER_HUFFMAN_TABLE, 2176u }, streamItem };
      CHECK(CheckBufferSet(twoHuff, 4u, jr).status == BUFFERSET_HUFFMAN_MANY);
      BufferItem badHuff[3] = { picItem, { BUFFER_HUFFMAN_TABLE, 2175u }, streamItem };
      const BufferSetCheck hc = CheckBufferSet(badHuff, 3u, jr);
      CHECK(hc.status == BUFFERSET_HUFFMAN_SIZE);
      CHECK(hc.offendingSize == 2175u);
      CHECK(strcmp(BufferSetFieldText(BUFFERSET_HUFFMAN_MANY), "huffmanTable.count") == 0);
      CHECK(strcmp(BufferSetFieldText(BUFFERSET_HUFFMAN_SIZE), "huffmanTable.size") == 0);

      /* 规则关着时（H.264 的缺省）：类型 10 与片控制照原样判。 */
      const BufferSetRule hr = H264BufferSetRule(300u);
      CHECK(hr.huffSize == 0u && !hr.noSlice);
      BufferItem huffOnly[3] = { picItem, { BUFFER_HUFFMAN_TABLE, 2176u }, streamItem };
      const BufferSetCheck hb = CheckBufferSet(huffOnly, 3u, hr);
      CHECK(hb.status == BUFFERSET_TYPE_UNSUPPORTED);
      CHECK(hb.offendingType == BUFFER_HUFFMAN_TABLE);
   }
}

/* ---- 6. 提交缓冲的描述归一与核对 ---- */
static void
test_submit_desc(void)
{
   /* 明文四类各一份，字段取运行时给的形状（偏移 0、大小为结构字节数或
    * 真实码流字节数）：全部合格。 */
   SubmitDesc d;
   memset(&d, 0, sizeof d);
   d.bufferType = BUFFER_PICTURE_PARAMETERS;
   d.dataSize = (uint32_t)sizeof(DXVA_PicParams_H264);
   CHECK(CheckSubmitDesc(d).status == SUBMITDESC_OK);

   d.bufferType = BUFFER_INVERSE_QUANTIZATION_MATRIX;
   d.dataSize = (uint32_t)sizeof(DXVA_Qmatrix_H264);
   CHECK(CheckSubmitDesc(d).status == SUBMITDESC_OK);

   d.bufferType = BUFFER_SLICE_CONTROL;
   d.dataSize = (uint32_t)sizeof(DXVA_Slice_H264_Short);
   CHECK(CheckSubmitDesc(d).status == SUBMITDESC_OK);

   /* 真实输入：h264-main 首帧的码流字节数。 */
   d.bufferType = BUFFER_BITSTREAM;
   d.dataSize = k_dump_h264_main_stream_bytes[0];
   CHECK(CheckSubmitDesc(d).status == SUBMITDESC_OK);
   d.dataSize = k_dump_pcm_1920x1080_stream_bytes[0];
   CHECK(CheckSubmitDesc(d).status == SUBMITDESC_OK);

   /* 类型：SDK 枚举逐个传入（UNKNOWN 0 与 1～11，再到 0xFFFFFFFF）。四类合格，
    * 其余拒并带出类型值。 */
   for (uint32_t t = 0; t <= 11; ++t) {
      SubmitDesc x = d;
      x.bufferType = t;
      const SubmitDescCheck c = CheckSubmitDesc(x);
      if (SubmitBufferTypeAccepted(t)) {
         CHECK(c.status == SUBMITDESC_OK);
      } else {
         CHECK(c.status == SUBMITDESC_TYPE_UNSUPPORTED);
         CHECK(c.offendingValue == t);
      }
   }
   {
      SubmitDesc x = d;
      x.bufferType = 0xFFFFFFFFu;
      const SubmitDescCheck c = CheckSubmitDesc(x);
      CHECK(c.status == SUBMITDESC_TYPE_UNSUPPORTED);
      CHECK(c.offendingValue == 0xFFFFFFFFu);
   }

   /* 加密通路：pIV 非空与 IVSize 非 0 各自拒；子样本映射（2.0 起）拒；
    * 部分加密三处来源（11.1 的布尔位、加密块信息、2.4 的两个条带块计数）都拒。 */
   {
      SubmitDesc x = d; x.hasIV = 1u;
      const SubmitDescCheck c = CheckSubmitDesc(x);
      CHECK(c.status == SUBMITDESC_IV);
      CHECK(c.offendingValue == 0u);
   }
   {
      SubmitDesc x = d; x.ivSize = 16u;
      const SubmitDescCheck c = CheckSubmitDesc(x);
      CHECK(c.status == SUBMITDESC_IV);
      CHECK(c.offendingValue == 16u);
   }
   for (uint32_t n = 1u; n <= 3u; ++n) {
      SubmitDesc x = d; x.subSampleCount = n;
      const SubmitDescCheck c = CheckSubmitDesc(x);
      CHECK(c.status == SUBMITDESC_SUBSAMPLE);
      CHECK(c.offendingValue == n);
   }
   {
      SubmitDesc x = d; x.subSampleCount = 0xFFFFFFFFu;
      CHECK(CheckSubmitDesc(x).status == SUBMITDESC_SUBSAMPLE);
   }
   {
      SubmitDesc x = d; x.partialEncryption = 1u;
      CHECK(CheckSubmitDesc(x).status == SUBMITDESC_PARTIAL_ENCRYPTION);
   }
   {
      SubmitDesc x = d; x.stripeEncrypted = 1u;
      CHECK(CheckSubmitDesc(x).status == SUBMITDESC_PARTIAL_ENCRYPTION);
   }
   {
      SubmitDesc x = d; x.stripeClear = 4096u;
      const SubmitDescCheck c = CheckSubmitDesc(x);
      CHECK(c.status == SUBMITDESC_PARTIAL_ENCRYPTION);
      CHECK(c.offendingValue == 4096u);
   }

   /* 数据大小 0 拒；类型不在四类时先按类型拒。 */
   {
      SubmitDesc x = d; x.dataSize = 0u;
      const SubmitDescCheck c = CheckSubmitDesc(x);
      CHECK(c.status == SUBMITDESC_SIZE_ZERO);
      CHECK(c.offendingValue == 0u);
   }
   {
      SubmitDesc x = d; x.bufferType = 0u; x.dataSize = 0u;
      CHECK(CheckSubmitDesc(x).status == SUBMITDESC_TYPE_UNSUPPORTED);
   }

   /* 三种描述归一后语义相同：同一份明文描述从三个来源来（11.1 没有子样本
    * 映射、DESC1 与 DESC2 没有部分加密位），归一的字段相同、判定相同。 */
   SubmitDesc from11 = d;
   from11.bufferType = BUFFER_BITSTREAM;
   from11.dataSize = k_dump_h264_high_stream_bytes[0];
   SubmitDesc fromDesc1 = from11;
   SubmitDesc fromDesc2 = from11;
   fromDesc1.subSampleCount = 0u;
   fromDesc2.subSampleCount = 0u;
   fromDesc2.stripeEncrypted = 0u;
   fromDesc2.stripeClear = 0u;
   CHECK(CheckSubmitDesc(from11).status == SUBMITDESC_OK);
   CHECK(CheckSubmitDesc(fromDesc1).status == SUBMITDESC_OK);
   CHECK(CheckSubmitDesc(fromDesc2).status == SUBMITDESC_OK);

   /* 原因字段名（日志按"对象、字段、取值"写）。 */
   CHECK(strcmp(SubmitDescFieldText(SUBMITDESC_TYPE_UNSUPPORTED), "BufferType") == 0);
   CHECK(strcmp(SubmitDescFieldText(SUBMITDESC_IV), "pIV") == 0);
   CHECK(strcmp(SubmitDescFieldText(SUBMITDESC_SUBSAMPLE), "pSubSampleMappingBlock") == 0);
   CHECK(strcmp(SubmitDescFieldText(SUBMITDESC_PARTIAL_ENCRYPTION), "PartialEncryption") == 0);
   CHECK(strcmp(SubmitDescFieldText(SUBMITDESC_SIZE_ZERO), "DataSize") == 0);
}

/* ---- 7. 越界核对与每类缓冲的落点容量 ---- */
static void
test_submit_range(void)
{
   /* 精确落在缓冲末尾合格，多一字节溢出；偏移取开发板上真实出现的位置
    * （码流块整块 3,145,728 字节、1920×1080 的 I_PCM 码流 3,150,276 字节——
    * 后者比块大，说明这一类的容量必须按块算，见下面的容量项）。 */
   CHECK(CheckBufferRange(0u, 0u, 0u).status == BUFFER_RANGE_OK);
   CHECK(CheckBufferRange(0u, 0u, 0u).end == 0u);
   CHECK(CheckBufferRange(0u, 65536u, 65536u).status == BUFFER_RANGE_OK);
   CHECK(CheckBufferRange(0u, 65537u, 65536u).status == BUFFER_RANGE_OVERFLOW);
   CHECK(CheckBufferRange(65535u, 1u, 65536u).status == BUFFER_RANGE_OK);
   CHECK(CheckBufferRange(65536u, 1u, 65536u).status == BUFFER_RANGE_OVERFLOW);
   {
      const BufferRangeCheck r = CheckBufferRange(65535u, 2u, 65536u);
      CHECK(r.status == BUFFER_RANGE_OVERFLOW);
      CHECK(r.end == 65537u);
   }
   /* 两个 32 位值相加不溢出：0xFFFFFFFF + 1 = 0x100000000 > 任意缓冲大小。 */
   {
      const BufferRangeCheck r = CheckBufferRange(0xFFFFFFFFu, 1u, 0xFFFFFFFFull);
      CHECK(r.status == BUFFER_RANGE_OVERFLOW);
      CHECK(r.end == 0x100000000ull);
   }
   CHECK(CheckBufferRange(0xFFFFFFFFu, 1u, 0x100000000ull).status == BUFFER_RANGE_OK);

   /* 真实码流字节数落在码流块（按 VideoCaps.h 的公式）里的读数。h264-main
    * 三帧、h264-high 三帧、h264-main_b 四帧、pcm-176x144 两帧都放得下；
    * 1920×1080 的 I_PCM 码流比同尺寸的码流块少 60,988 字节（I_PCM 是码流的
    * 峰值，公式按它定容量）。读数锁在这里，公式改动时这一项先失败。 */
   const uint64_t cap_320x240 = d3d10umd_vidcaps::BitstreamBufferSize(320, 240);
   for (uint32_t i = 0; i < 3u; ++i) {
      CHECK(CheckBufferRange(0u, k_dump_h264_main_stream_bytes[i], cap_320x240).status
            == BUFFER_RANGE_OK);
      CHECK(CheckBufferRange(0u, k_dump_h264_high_stream_bytes[i], cap_320x240).status
            == BUFFER_RANGE_OK);
   }
   for (uint32_t i = 0; i < 4u; ++i)
      CHECK(CheckBufferRange(0u, k_dump_h264_main_b_stream_bytes[i], cap_320x240).status
            == BUFFER_RANGE_OK);
   for (uint32_t i = 0; i < 2u; ++i)
      CHECK(CheckBufferRange(0u, k_dump_pcm_176x144_stream_bytes[i], cap_320x240).status
            == BUFFER_RANGE_OK);

   {
      const uint64_t cap_1080 = d3d10umd_vidcaps::BitstreamBufferSize(1920, 1080);
      CHECK(cap_1080 == 3211264ull);
      CHECK(k_dump_pcm_1920x1080_stream_bytes[0] == 3150276u);
      CHECK(cap_1080 - k_dump_pcm_1920x1080_stream_bytes[0] == 60988ull);
   }

   /* 落点容量：两类结构按字节数；片控制按片数上限（超过 4096 截到 4096）；
    * 码流取调用方给的块大小；不在四类里回 0。 */
   CHECK(SubmitBufferCapacity(BUFFER_PICTURE_PARAMETERS, 300u, 0u) ==
         (uint64_t)sizeof(DXVA_PicParams_H264));
   CHECK(SubmitBufferCapacity(BUFFER_INVERSE_QUANTIZATION_MATRIX, 300u, 0u) ==
         (uint64_t)sizeof(DXVA_Qmatrix_H264));
   CHECK(SubmitBufferCapacity(BUFFER_SLICE_CONTROL, 300u, 0u) ==
         300ull * (uint64_t)sizeof(DXVA_Slice_H264_Short));
   CHECK(SubmitBufferCapacity(BUFFER_SLICE_CONTROL, 4096u, 0u) ==
         4096ull * (uint64_t)sizeof(DXVA_Slice_H264_Short));
   CHECK(SubmitBufferCapacity(BUFFER_SLICE_CONTROL, 10000u, 0u) ==
         4096ull * (uint64_t)sizeof(DXVA_Slice_H264_Short));
   CHECK(SubmitBufferCapacity(BUFFER_SLICE_CONTROL, 0u, 0u) == 0u);
   CHECK(SubmitBufferCapacity(BUFFER_BITSTREAM, 300u, 2097152ull) == 2097152ull);
   CHECK(SubmitBufferCapacity(0u, 300u, 2097152ull) == 0u);
   CHECK(SubmitBufferCapacity(2u, 300u, 2097152ull) == 0u);
   CHECK(SubmitBufferCapacity(10u, 300u, 2097152ull) == 0u);

   /* 容量与越界连起来：容量按类型分，同一个字节数对一类合格、对另一类超限
    * （h264-high 首帧 1,806 字节超过图像参数结构的 1,040 字节）。 */
   CHECK((uint64_t)k_dump_h264_high_stream_bytes[0] >
         SubmitBufferCapacity(BUFFER_PICTURE_PARAMETERS, 300u, 0u));
   CHECK(CheckBufferRange(0u, k_dump_h264_high_stream_bytes[0], 4096u).status
         == BUFFER_RANGE_OK);
}

/* ---- 8. 一帧已收到的四类缓冲的记账 ---- */
static void
test_frame_buffers(void)
{
   /* 真实输入：六段的首帧各传入一次（图像参数与量化矩阵取结构字节数，片控制
    * 取片数 × 10，码流取该帧的字节数），按该段尺寸的片数上限复核。 */
   struct RealFrame {
      const char *name;
      uint32_t    streamBytes;
      uint32_t    slices;
      uint32_t    sliceMax;
   };
   const RealFrame real[] = {
      { "pcm-176x144",   k_dump_pcm_176x144_stream_bytes[0],
        k_dump_pcm_176x144_slice_count[0],
        d3d10umd_vidcaps::SliceControlCap(176u, 144u) },
      { "pcm-1920x1080", k_dump_pcm_1920x1080_stream_bytes[0],
        k_dump_pcm_1920x1080_slice_count[0],
        d3d10umd_vidcaps::SliceControlCap(1920u, 1080u) },
      { "h264-baseline", k_dump_h264_baseline_stream_bytes[0],
        k_dump_h264_baseline_slice_count[0],
        d3d10umd_vidcaps::SliceControlCap(320u, 240u) },
      { "h264-main",     k_dump_h264_main_stream_bytes[0],
        k_dump_h264_main_slice_count[0],
        d3d10umd_vidcaps::SliceControlCap(320u, 240u) },
      { "h264-high",     k_dump_h264_high_stream_bytes[0],
        k_dump_h264_high_slice_count[0],
        d3d10umd_vidcaps::SliceControlCap(320u, 240u) },
      { "h264-main-b",   k_dump_h264_main_b_stream_bytes[0],
        k_dump_h264_main_b_slice_count[0],
        d3d10umd_vidcaps::SliceControlCap(320u, 240u) },
   };
   for (uint32_t i = 0; i < sizeof(real) / sizeof(real[0]); ++i) {
      FrameBuffers f;
      FrameBuffersInit(f);
      CHECK(FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS,
                               (uint32_t)sizeof(DXVA_PicParams_H264)));
      CHECK(FrameBuffersRecord(f, BUFFER_INVERSE_QUANTIZATION_MATRIX,
                               (uint32_t)sizeof(DXVA_Qmatrix_H264)));
      CHECK(FrameBuffersRecord(f, BUFFER_SLICE_CONTROL,
                               real[i].slices * (uint32_t)sizeof(DXVA_Slice_H264_Short)));
      CHECK(FrameBuffersRecord(f, BUFFER_BITSTREAM, real[i].streamBytes));
      const BufferSetCheck c = CheckFrameBuffersFor(f, H264BufferSetRule(real[i].sliceMax)).check;
      CHECK(c.status == BUFFERSET_OK);
      CHECK(c.sliceCount == real[i].slices);
   }

   /* 量化矩阵可缺；缺图像参数、片控制、码流各拒；空集按缺图像参数拒。 */
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1040u);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 10u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_OK);
   }
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 10u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_PIC_PARAMS_MISSING);
   }
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1040u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_SLICE_CONTROL_MISSING);
   }
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1040u);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 10u);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_BITSTREAM_MISSING);
   }
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_PIC_PARAMS_MISSING);
   }

   /* 同一类交两次：份数按"不止一份"拒（图像参数与码流）；片数与大小沿用
    * 第 5 节的规则。 */
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1040u);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1040u);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 10u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_PIC_PARAMS_MISSING);
   }
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1040u);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 10u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_BITSTREAM_MISSING);
   }
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1040u);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 10u);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 10u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_SLICE_CONTROL_MISSING);
   }

   /* 大小与片数：图像参数少一字节、片控制不是 10 的整倍数、片数超上限。 */
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1039u);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 10u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      const BufferSetCheck c = CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check;
      CHECK(c.status == BUFFERSET_PIC_PARAMS_SIZE);
      CHECK(c.offendingSize == 1039u);
   }
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1040u);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 15u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_SLICE_CONTROL_SIZE);
   }
   {
      FrameBuffers f;
      FrameBuffersInit(f);
      FrameBuffersRecord(f, BUFFER_PICTURE_PARAMETERS, 1040u);
      FrameBuffersRecord(f, BUFFER_SLICE_CONTROL, 301u * 10u);
      FrameBuffersRecord(f, BUFFER_BITSTREAM, 561u);
      CHECK(CheckFrameBuffersFor(f, H264BufferSetRule(300u)).check.status == BUFFERSET_SLICE_CONTROL_COUNT);
   }

   /* 类型到记账下标的换算：五类各有下标，其余回 -1 且不记账。霍夫曼表只有 rkjpegd
    * 的 JPEG 类格式收（VideoJpegState.h 的规则），记账下标照记；是否收由提交入口按
    * 解码器的格式先判。 */
   CHECK(FrameBufferKind(BUFFER_PICTURE_PARAMETERS) == FRAME_BUF_PICTURE_PARAMETERS);
   CHECK(FrameBufferKind(BUFFER_INVERSE_QUANTIZATION_MATRIX) == FRAME_BUF_QUANT_MATRIX);
   CHECK(FrameBufferKind(BUFFER_SLICE_CONTROL) == FRAME_BUF_SLICE_CONTROL);
   CHECK(FrameBufferKind(BUFFER_BITSTREAM) == FRAME_BUF_BITSTREAM);
   CHECK(FrameBufferKind(BUFFER_HUFFMAN_TABLE) == FRAME_BUF_HUFFMAN);
   for (uint32_t t = 0; t <= 11; ++t) {
      if (SubmitBufferTypeAccepted(t) || t == BUFFER_HUFFMAN_TABLE)
         continue;
      FrameBuffers f;
      FrameBuffersInit(f);
      CHECK(FrameBufferKind(t) == -1);
      CHECK(!FrameBuffersRecord(f, t, 16u));
      for (uint32_t k = 0; k < FRAME_BUF_KINDS; ++k) {
         CHECK(f.count[k] == 0u);
         CHECK(f.size[k] == 0u);
      }
   }
}

/* ---- 9. 结束帧的库输入布局项 ---- */
static void
test_library_layout(void)
{
   LibBuildLayout l;

   /* 解码表面的真实布局：NV12 176x144 行距 256、对齐高 144；1920x1080 行距
    * 1920、对齐高 1088。预留区两项固定为 0。 */
   CHECK(BuildLibraryLayout(256u, 144u, l) == LIBBUILD_OK);
   CHECK(l.output_stride == 256u && l.output_height == 144u);
   CHECK(l.resv_start == 0u && l.resv_size == 0u);
   CHECK(BuildLibraryLayout(1920u, 1088u, l) == LIBBUILD_OK);
   CHECK(l.output_stride == 1920u && l.output_height == 1088u);

   /* 行距：0 与 15 拒绝，16 通过；超过 32 位拒绝。 */
   CHECK(BuildLibraryLayout(0u, 144u, l) == LIBBUILD_STRIDE);
   CHECK(BuildLibraryLayout(15u, 144u, l) == LIBBUILD_STRIDE);
   CHECK(BuildLibraryLayout(16u, 144u, l) == LIBBUILD_OK);
   CHECK(BuildLibraryLayout((uint64_t)UINT32_MAX + 1u, 144u, l) == LIBBUILD_STRIDE);

   /* 对齐高度：0 与 15 拒绝，16 通过；非解码表面的 1080（不是 16 的倍数）
    * 拒绝——结束帧只用带 BIND_DECODER 的资源，其对齐高度已是 16 的倍数。 */
   CHECK(BuildLibraryLayout(1920u, 0u, l) == LIBBUILD_HEIGHT);
   CHECK(BuildLibraryLayout(1920u, 15u, l) == LIBBUILD_HEIGHT);
   CHECK(BuildLibraryLayout(1920u, 16u, l) == LIBBUILD_OK);
   CHECK(BuildLibraryLayout(1920u, 1080u, l) == LIBBUILD_HEIGHT);
   CHECK(strcmp(LibBuildLayoutFieldText(LIBBUILD_STRIDE), "OutputStride") == 0);
   CHECK(strcmp(LibBuildLayoutFieldText(LIBBUILD_HEIGHT), "OutputHeight") == 0);

   /* 拒绝时出参先清零，调用方不会拿半份布局去构造输入。 */
   CHECK(l.output_stride == 0u && l.output_height == 0u);
}

/* ---- 10. 结束帧的写表：按向量数据重建库输入，逐字节比对 ---- */

/* 六段的完整数据：库输入要的每一样都按原样取向量数据头。slices 是
 * [帧][每帧片数上限][10] 的三维数组，按首字节指针与步长索引。 */
typedef struct {
   const char     *name;
   uint32_t        frames;
   uint32_t        surfaceCount;
   uint32_t        stride;
   uint32_t        outputHeight;
   uint32_t        privSize;
   uint32_t        rcbSize;
   uint32_t        maxSlices;
   const uint8_t (*pic)[sizeof(DXVA_PicParams_H264)];
   const uint8_t (*qm)[sizeof(DXVA_Qmatrix_H264)];
   const uint8_t  *slices;
   const uint32_t *lumaGpu;
   const uint32_t *colmvGpu;
   const uint32_t *streamBytes;
   const uint16_t *sliceCount;
   uint32_t        streamGpu;
   uint32_t        privGpu;
   uint32_t        rcbGpu;
   const uint8_t  *table;
   const uint8_t  *spspps;
} VectorCase;

#define VEC_CASE(NAME, FRAMES, MAXSLICES)                                      \
   {                                                                           \
      #NAME, FRAMES, k_dump_##NAME##_surface_count, k_dump_##NAME##_stride,     \
      k_dump_##NAME##_output_height, k_dump_##NAME##_priv_size,                 \
      k_dump_##NAME##_rcb_size, MAXSLICES, k_dump_##NAME##_pic,                 \
      k_dump_##NAME##_qm, (const uint8_t *)k_dump_##NAME##_slices,              \
      k_dump_##NAME##_luma_gpu, k_dump_##NAME##_colmv_gpu,                      \
      k_dump_##NAME##_stream_bytes, k_dump_##NAME##_slice_count,                \
      k_dump_##NAME##_stream_gpu, k_dump_##NAME##_priv_gpu,                     \
      k_dump_##NAME##_rcb_gpu, (const uint8_t *)k_dump_##NAME##_table,          \
      (const uint8_t *)k_dump_##NAME##_spspps,                                  \
   }

static const VectorCase VECTOR_CASES[] = {
   VEC_CASE(pcm_176x144, 2u, 1u),
   VEC_CASE(pcm_1920x1080, 2u, 1u),
   VEC_CASE(h264_baseline, 3u, 1u),
   VEC_CASE(h264_main, 3u, 1u),
   VEC_CASE(h264_high, 3u, 4u),
   VEC_CASE(h264_main_b, 4u, 1u),
};

/* 逐字节比对失败时先印前几处不同，供判定差异来自输入构造还是库本身。 */
static void
report_bytes_differ(const char *name, uint32_t frame, const uint8_t *got,
                    const uint8_t *want, uint32_t bytes)
{
   uint32_t shown = 0u;
   for (uint32_t i = 0; i < bytes && shown < 8u; ++i) {
      if (got[i] != want[i]) {
         fprintf(stderr, "  %s frame %u offset %u: got 0x%02X want 0x%02X\n",
                 name, frame, i, got[i], want[i]);
         ++shown;
      }
   }
}

static void
test_vector_write_tables(void)
{
   uint32_t frames_checked = 0u;

   for (uint32_t c = 0; c < sizeof(VECTOR_CASES) / sizeof(VECTOR_CASES[0]); ++c) {
      const VectorCase *g = &VECTOR_CASES[c];
      SurfaceTable table;
      SurfaceTableInit(table);

      for (uint32_t f = 0; f < g->frames; ++f) {
         DXVA_PicParams_H264 pic;
         DXVA_Qmatrix_H264 qm;
         memcpy(&pic, g->pic[f], sizeof(pic));
         memcpy(&qm, g->qm[f], sizeof(qm));

         const DXVA_Slice_H264_Short *slices =
            (const DXVA_Slice_H264_Short *)(g->slices +
               (size_t)f * g->maxSlices * sizeof(DXVA_Slice_H264_Short));
         const uint32_t sliceCount = (uint32_t)g->sliceCount[f];
         const uint32_t streamBytes = g->streamBytes[f];
         CHECK(sliceCount <= g->maxSlices);

         /* 码流缓冲按向量数据的排法重建：各片首尾相接，片偏移处放起始码与
          * NAL 头（第一段第一帧是 IDR，其余按非 IDR 片），其余字节为 0。 */
         uint8_t *stream = (uint8_t *)malloc(streamBytes);
         CHECK(stream != 0);
         if (!stream)
            return;
         memset(stream, 0, streamBytes);
         for (uint32_t i = 0; i < sliceCount; ++i) {
            const uint32_t off = slices[i].BSNALunitDataLocation;
            const uint8_t nal = (i == 0u && f == 0u) ? 0x65u : 0x41u;
            CHECK(off + 4u <= streamBytes);
            if (off + 4u > streamBytes)
               continue;
            stream[off] = 0u;
            stream[off + 1u] = 0u;
            stream[off + 2u] = 1u;
            stream[off + 3u] = nal;
         }

         const uint32_t width = (uint32_t)(pic.wFrameWidthInMbsMinus1 + 1u) * 16u;
         const uint32_t height = (uint32_t)(pic.wFrameHeightInMbsMinus1 + 1u) * 16u;
         VCODEC_LAYOUT layout;
         VCODEC_LAYOUT_ERROR lerr;
         memset(&lerr, 0, sizeof(lerr));
         const uint32_t lr = vcodec_layout(width, height, g->stride,
                                           pic.frame_mbs_only_flag, streamBytes,
                                           &layout, &lerr);
         CHECK(lr == VCODEC_LAYOUT_OK);
         if (lr != VCODEC_LAYOUT_OK) {
            fprintf(stderr, "  %s frame %u: layout refused %s = %u\n", g->name,
                    f, lerr.Field ? lerr.Field : "?", lerr.Value);
            free(stream);
            continue;
         }
         CHECK(layout.Surface.Stride == g->stride);
         CHECK(layout.Surface.Height == g->outputHeight);
         CHECK(layout.Priv.Size == g->privSize);
         CHECK(layout.RcbSize == g->rcbSize);

         /* 私有表按解码器建缓冲时的做法先写一次静态段。 */
         static uint8_t priv[VCODEC_H264_PRIV_SIZE];
         VCODEC_H264_ERROR err;
         memset(&err, 0, sizeof(err));
         CHECK(vcodec_h264_priv_init(priv, (uint32_t)VCODEC_H264_PRIV_SIZE,
                                     &err) == VCODEC_H264_OK);

         /* 表面号表：之前的帧已记入并提交；本帧按开始帧的做法记入
          * CurrPic 的号（地址取向量数据的假地址）。 */
         SurfaceTable t = table;
         const uint32_t cur = PicEntryIndex(pic.CurrPic.bPicEntry);
         CHECK(!PicEntryEmpty(pic.CurrPic.bPicEntry));
         CHECK(cur == f); /* 六段的 CurrPic 逐帧递增 */
         const SurfaceUpdate up =
            SurfaceUpdateCurrent(t, pic, g->lumaGpu[f], g->colmvGpu[f]);
         CHECK(up.result == SURFACE_UPDATE_OK);

         LibSurfaceBuild sb = BuildLibrarySurfaces(t, pic);
         CHECK(sb.ok);
         CHECK(sb.missingRefCount == 0u);
         if (sb.ok) {
            /* 已记入的号（0 到本帧）与向量数据的表面表逐项相同：地址取
             * 假地址；六段都是帧编码；更早的号已提交 → colmv 有效，本帧
             * 刚记入还没提交 → 无效。更晚的号本帧还没用过，表里没有。 */
            for (uint32_t i = 0; i <= f; ++i) {
               CHECK(sb.surfaces[i].lumaGpu == g->lumaGpu[i]);
               CHECK(sb.surfaces[i].colmvGpu == g->colmvGpu[i]);
               CHECK(sb.surfaces[i].fieldCoded == 0u);
               CHECK(sb.surfaces[i].colmvValid ==
                     (i == cur ? 0u : 1u));
            }
            CHECK(sb.surfaces[cur].lumaGpu == g->lumaGpu[f]);
            CHECK(sb.surfaces[cur].colmvGpu == g->colmvGpu[f]);
         }

         VCODEC_H264_BUILD_IN in;
         memset(&in, 0, sizeof(in));
         in.Pic = &pic;
         in.Qm = &qm;
         in.Slices = slices;
         in.SliceCount = sliceCount;
         in.StreamGpu = g->streamGpu;
         in.StreamCpu = stream;
         in.StreamLength = streamBytes;
         in.Surfaces = (const VCODEC_H264_SURFACE *)&sb.surfaces[0];
         in.OutputStride = (uint32_t)layout.Surface.Stride;
         in.OutputHeight = layout.Surface.Height;
         in.PrivGpu = g->privGpu;
         in.PrivCpu = priv;
         in.RcbGpu = g->rcbGpu;
         in.ResvStart = 0u;   /* 用户态读不到预留区：两项都为 0 */
         in.ResvSize = 0u;
         in.TimeoutThreshold = 0u;

         RKG_VID_SUB_PRIV out;
         memset(&out, 0, sizeof(out));
         memset(&err, 0, sizeof(err));
         const uint32_t br = vcodec_h264_build(&in, &out, NULL, &err);
         CHECK(br == VCODEC_H264_OK);
         if (br != VCODEC_H264_OK) {
            fprintf(stderr, "  %s frame %u: build refused %s = %u\n", g->name,
                    f, err.Field ? err.Field : "?", err.Value);
         } else {
            const uint8_t *wantTable = g->table + (size_t)f * RKG_VID_SUB_PRIV_SIZE;
            const uint8_t *wantSps =
               g->spspps + (size_t)f * VCODEC_H264_SPSPPS_CELL_SIZE;
            const bool tableOk =
               memcmp(&out, wantTable, RKG_VID_SUB_PRIV_SIZE) == 0;
            const bool spsOk =
               memcmp(priv + layout.Priv.SpsPpsOffset, wantSps,
                      VCODEC_H264_SPSPPS_CELL_SIZE) == 0;
            CHECK(tableOk);
            CHECK(spsOk);
            if (!tableOk)
               report_bytes_differ(g->name, f, (const uint8_t *)&out,
                                   wantTable, RKG_VID_SUB_PRIV_SIZE);
            if (!spsOk)
               report_bytes_differ(g->name, f, priv + layout.Priv.SpsPpsOffset,
                                   wantSps, VCODEC_H264_SPSPPS_CELL_SIZE);
            if (tableOk && spsOk)
               ++frames_checked;
         }

         /* 结束帧提交成功后的记账。 */
         CHECK(SurfaceMarkCommitted(t, cur));
         table = t;

         free(stream);
      }
   }

   printf("write tables: %u frames match the dump byte for byte\n",
          frames_checked);
   CHECK(frames_checked == 17u);
}

/* ---- 11. SDK 的"未定/未指定"取值：本单元能收到的 DXVA 与缓冲类型 ---- */
static void
test_unspecified_values(void)
{
   /* 全 0 的图像参数（各字段都取"未指定"的零值）：宏块数按减一值 0 解成 1x1，
    * CurrPic 是 0 号，参考表 16 项全为 0x00（0 号，不是空项 0xFF）。 */
   DXVA_PicParams_H264 zero;
   memset(&zero, 0, sizeof(zero));
   SurfaceTable t;
   SurfaceTableInit(t);
   SurfaceUpdate up = SurfaceUpdateCurrent(t, zero, 0x10000000u, 0x10010000u);
   CHECK(up.result == SURFACE_UPDATE_OK);
   CHECK(up.index == 0u);
   CHECK(SurfaceMarkCommitted(t, 0u));
   LibSurfaceBuild b = BuildLibrarySurfaces(t, zero);
   CHECK(b.ok);
   CHECK(b.surfaces[0].lumaGpu == 0x10000000u);
   CHECK(b.surfaces[0].colmvGpu == 0x10010000u);
   CHECK(b.surfaces[0].colmvValid == 1u);   /* 1x1、已提交 */
   CHECK(b.surfaces[0].fieldCoded == 0u);
   CHECK(b.missingRefCount == 0u);          /* 全 0 参考项指向已入表的 0 号 */

   /* AssociatedFlag 单独置位的号（0x80 = 0 号 + 标志）不按空项。
    * 参考表里的 127 号（0x7F）不在表里 → 当无效参考填当前帧。 */
   CHECK(!PicEntryEmpty(0x80u));
   CHECK(PicEntryIndex(0x80u) == 0u);
   DXVA_PicParams_H264 pic;
   SurfaceTable t2;
   SurfaceTableInit(t2);
   MakePic(&pic, 0x00u, 10u, 8u, 0u);
   CHECK(SurfaceUpdateCurrent(t2, pic, 0x20000000u, 0x20010000u).result ==
         SURFACE_UPDATE_OK);
   CHECK(SurfaceMarkCommitted(t2, 0u));
   MakePic(&pic, 0x80u, 10u, 8u, 0u);
   pic.RefFrameList[0].bPicEntry = 0x7Fu;
   pic.RefFrameList[1].bPicEntry = 0x80u;   /* 0 号 + 标志，表里有 */
   LibSurfaceBuild b2 = BuildLibrarySurfaces(t2, pic);
   CHECK(b2.ok);
   CHECK(b2.missingRefCount == 1u);
   CHECK(b2.missingRef[0] == 127u);
   CHECK(b2.surfaces[127].lumaGpu == b2.surfaces[0].lumaGpu);
}

/* ---- 14. 结束帧的编码尺寸核对 ---- */

/* 帧编码布局的 colmv 字节数（vcodec_layout，行距按 16 对齐、帧编码）。 */
static uint64_t
FrameColmvBytes(uint32_t width, uint32_t height)
{
   VCODEC_LAYOUT layout;
   VCODEC_LAYOUT_ERROR lerr;
   memset(&lerr, 0, sizeof(lerr));
   const uint32_t lr = vcodec_layout(width, height, (width + 15u) & ~15u, 1u,
                                     4096u, &layout, &lerr);
   CHECK(lr == VCODEC_LAYOUT_OK);
   return layout.ColmvSize;
}

/* 解码器每号 colmv 块的字节数（与 VideoDecoder.cpp 的 vd_build_buffers_h264
 * 同一算法：帧编码的 vcodec_layout 与场编码的 vcodec_layout_colmv_size 取较大
 * 的一份）。 */
static uint64_t
DecoderColmvBytes(uint32_t width, uint32_t height)
{
   return H264ColmvBlockBytes(FrameColmvBytes(width, height),
                              vcodec_layout_colmv_size(width, height, 16u, 0u));
}

/* 编码尺寸为 (宽, 高) 时场编码要的 colmv 字节数（与 VideoSubmit.cpp 同一算式）。 */
static uint64_t
FieldColmvBytes(uint32_t width, uint32_t height)
{
   return vcodec_layout_colmv_size(width, height, 16u, 0u);
}

static void
test_coded_size(void)
{
   /* 真实输入：六段逐帧的图像参数原样输入，解码器按本段的编码尺寸建时都收；
    * 宽或高多一个宏块越过按 64 取整的界时拒绝，带出字段、取值与界；恰好等于
    * 界时收。 */
   for (uint32_t s = 0; s < sizeof(SEGMENTS) / sizeof(SEGMENTS[0]); ++s) {
      const Segment *g = &SEGMENTS[s];
      for (uint32_t f = 0; f < g->frames; ++f) {
         DXVA_PicParams_H264 pic;
         memcpy(&pic, g->pic[f], sizeof(pic));
         CHECK(pic.frame_mbs_only_flag == 1u);
         const uint32_t w = ((uint32_t)pic.wFrameWidthInMbsMinus1 + 1u) * 16u;
         const uint32_t h = ((uint32_t)pic.wFrameHeightInMbsMinus1 + 1u) * 16u;
         const uint64_t blk = DecoderColmvBytes(w, h);
         CHECK(CheckCodedSize(pic, w, h, FieldColmvBytes(w, h), blk).ok);

         const uint32_t w64 = AlignUp64(w), h64 = AlignUp64(h);
         pic.wFrameWidthInMbsMinus1 = (USHORT)(w64 / 16u - 1u);
         pic.wFrameHeightInMbsMinus1 = (USHORT)(h64 / 16u - 1u);
         CHECK(CheckCodedSize(pic, w, h, 0u, blk).ok); /* 恰好等于界：收 */

         pic.wFrameWidthInMbsMinus1 = (USHORT)(w64 / 16u);
         CodedSizeCheck c = CheckCodedSize(pic, w, h, 0u, blk);
         CHECK(!c.ok && strcmp(c.field, "coded width") == 0 &&
               c.value == w64 + 16u && c.limit == w64);

         pic.wFrameWidthInMbsMinus1 = (USHORT)(w64 / 16u - 1u);
         pic.wFrameHeightInMbsMinus1 = (USHORT)(h64 / 16u);
         c = CheckCodedSize(pic, w, h, 0u, blk);
         CHECK(!c.ok && strcmp(c.field, "coded height") == 0 &&
               c.value == h64 + 16u && c.limit == h64);
      }
   }

   /* 1920×1080 的解码器收 1920×1088 的编码尺寸（pcm-1920x1080 段的第一帧：
    * 120×68 宏块）；多一行宏块（1104）拒绝。 */
   {
      DXVA_PicParams_H264 pic;
      memcpy(&pic, k_dump_pcm_1920x1080_pic[0], sizeof(pic));
      CHECK(pic.wFrameWidthInMbsMinus1 == 119u && pic.wFrameHeightInMbsMinus1 == 67u);
      const uint64_t blk = DecoderColmvBytes(1920u, 1080u);
      CHECK(CheckCodedSize(pic, 1920u, 1080u, FieldColmvBytes(1920u, 1088u), blk).ok);
      pic.wFrameHeightInMbsMinus1 = 68u;
      const CodedSizeCheck c = CheckCodedSize(pic, 1920u, 1080u, 0u, blk);
      CHECK(!c.ok && strcmp(c.field, "coded height") == 0 && c.value == 1104u &&
            c.limit == 1088u);
   }

   /* 场图的高按整帧算：field_pic_flag 为 1、整帧 68 行宏块的场图在 1920×1080
    * 的解码器上过尺寸一关，不按场减半、也不加倍。 */
   {
      DXVA_PicParams_H264 pic;
      MakePic(&pic, 0x00u, 119u, 67u, 1u);
      pic.frame_mbs_only_flag = 0u;
      CHECK(CheckCodedSize(pic, 1920u, 1080u, 0u, UINT64_MAX).ok);
      MakePic(&pic, 0x00u, 119u, 68u, 1u);
      pic.frame_mbs_only_flag = 0u;
      const CodedSizeCheck c = CheckCodedSize(pic, 1920u, 1080u, 0u, UINT64_MAX);
      CHECK(!c.ok && strcmp(c.field, "coded height") == 0 && c.value == 1104u);
   }

   /* 建块大小：解码器每号 colmv 块取帧编码与场编码两种布局中较大的一份。
    * 1920×1080 的解码器帧编码一份 2,091,136 字节、场编码一份 2,211,840 字节，
    * 块取 2,211,840，不小于场编码的 1920×1088（按 64 取整的界）所需。六段向量
    * 的解码器尺寸逐个核：块不小于界上的场编码所需，也不小于帧编码所需。 */
   {
      CHECK(FrameColmvBytes(1920u, 1080u) == 2091136u);
      CHECK(DecoderColmvBytes(1920u, 1080u) == 2211840u);
      CHECK(DecoderColmvBytes(1920u, 1080u) >= FieldColmvBytes(1920u, 1088u));
      CHECK(H264ColmvBlockBytes(5u, 3u) == 5u && H264ColmvBlockBytes(3u, 5u) == 5u);
      for (uint32_t s = 0; s < sizeof(SEGMENTS) / sizeof(SEGMENTS[0]); ++s) {
         DXVA_PicParams_H264 pic;
         memcpy(&pic, SEGMENTS[s].pic[0], sizeof(pic));
         const uint32_t w = ((uint32_t)pic.wFrameWidthInMbsMinus1 + 1u) * 16u;
         const uint32_t h = ((uint32_t)pic.wFrameHeightInMbsMinus1 + 1u) * 16u;
         const uint64_t blk = DecoderColmvBytes(w, h);
         CHECK(blk >= FieldColmvBytes(AlignUp64(w), AlignUp64(h)));
         CHECK(blk >= FrameColmvBytes(AlignUp64(w), AlignUp64(h)));
      }
   }

   /* 场编码与 MBAFF（frame_mbs_only_flag 为 0）：colmv 不压缩，1920×1088 要
    * 2,211,840 字节，1920×1080 的解码器块按较大的一份建，帧编码与场编码都收。
    * 超出解码器尺寸（1920×1104、1984×1088）仍按宽高拒绝。块小于场编码所需时
    * （例如只按帧编码的 2,091,136 字节）字节数的最后一道比较拒绝并带出两者。 */
   {
      const uint64_t blk = DecoderColmvBytes(1920u, 1080u);
      CHECK(FieldColmvBytes(1920u, 1088u) == 2211840u);
      DXVA_PicParams_H264 pic;
      MakePic(&pic, 0x00u, 119u, 67u, 0u);
      pic.frame_mbs_only_flag = 1u;
      CHECK(CheckCodedSize(pic, 1920u, 1080u, FieldColmvBytes(1920u, 1088u), blk).ok);
      pic.frame_mbs_only_flag = 0u;
      CHECK(CheckCodedSize(pic, 1920u, 1080u, FieldColmvBytes(1920u, 1088u), blk).ok);
      MakePic(&pic, 0x00u, 119u, 67u, 1u);   /* 场图，整帧 1920×1088 */
      pic.frame_mbs_only_flag = 0u;
      CHECK(CheckCodedSize(pic, 1920u, 1080u, FieldColmvBytes(1920u, 1088u), blk).ok);

      MakePic(&pic, 0x00u, 119u, 68u, 0u);   /* 1920×1104：高超界 */
      pic.frame_mbs_only_flag = 0u;
      CodedSizeCheck c =
         CheckCodedSize(pic, 1920u, 1080u, FieldColmvBytes(1920u, 1104u), blk);
      CHECK(!c.ok && strcmp(c.field, "coded height") == 0 && c.value == 1104u &&
            c.limit == 1088u);
      MakePic(&pic, 0x00u, 123u, 67u, 0u);   /* 1984×1088：宽超界 */
      pic.frame_mbs_only_flag = 0u;
      c = CheckCodedSize(pic, 1920u, 1080u, FieldColmvBytes(1984u, 1088u), blk);
      CHECK(!c.ok && strcmp(c.field, "coded width") == 0 && c.value == 1984u &&
            c.limit == 1920u);

      MakePic(&pic, 0x00u, 119u, 67u, 0u);   /* 块只有帧编码的一份 */
      pic.frame_mbs_only_flag = 0u;
      c = CheckCodedSize(pic, 1920u, 1080u, FieldColmvBytes(1920u, 1088u),
                         FrameColmvBytes(1920u, 1080u));
      CHECK(!c.ok && strcmp(c.field, "colmv bytes") == 0 && c.value == 2211840u &&
            c.limit == 2091136u);
   }

   /* SDK 的"未指定"取值：全 0 的图像参数解成 16×16、frame_mbs_only_flag 为 0
    * （场编码的 colmv 8,192 字节）；1920×1080 与 64×64 的解码器都收（64×64 的
    * 块取场编码的 8,192 字节，帧编码一份只有 4,224 字节）；块只有帧编码的一份
    * 时按 colmv 字节数拒绝。 */
   {
      DXVA_PicParams_H264 zero;
      memset(&zero, 0, sizeof(zero));
      CHECK(FieldColmvBytes(16u, 16u) == 8192u);
      CHECK(CheckCodedSize(zero, 1920u, 1080u, FieldColmvBytes(16u, 16u),
                           DecoderColmvBytes(1920u, 1080u)).ok);
      CHECK(FrameColmvBytes(64u, 64u) == 4224u);
      CHECK(DecoderColmvBytes(64u, 64u) == 8192u);
      CHECK(CheckCodedSize(zero, 64u, 64u, FieldColmvBytes(16u, 16u),
                           DecoderColmvBytes(64u, 64u)).ok);
      const CodedSizeCheck c = CheckCodedSize(zero, 64u, 64u, FieldColmvBytes(16u, 16u),
                                              FrameColmvBytes(64u, 64u));
      CHECK(!c.ok && strcmp(c.field, "colmv bytes") == 0 && c.value == 8192u &&
            c.limit == 4224u);
   }

   /* 公共函数：先比宽再比高；宽高都超时报宽。 */
   {
      CodedSizeCheck c = CheckCodedSize(129u, 129u, 128u, 128u);
      CHECK(!c.ok && strcmp(c.field, "coded width") == 0);
      CHECK(CheckCodedSize(128u, 128u, 65u, 65u).ok);
      CHECK(CheckCodedSize(0u, 0u, 64u, 64u).ok);
   }
}

/* ---- 12. 三个方向的同步判定 ---- */
static void
test_sync_directions(void)
{
   /* 3D → 视频：没有待等的值（点 0 / 已到点 / 已完成值更大）不等；点在前方时等；
    * UINT64_MAX 是 TDR 饱和值，按设备丢失处理且不等。 */
   VideoSyncStep s = VideoSyncBeforeDecode(0u, 0u);
   CHECK(!s.wait && !s.deviceLost);
   s = VideoSyncBeforeDecode(0u, 42u);
   CHECK(!s.wait && !s.deviceLost);
   s = VideoSyncBeforeDecode(7u, 7u);
   CHECK(!s.wait && !s.deviceLost);
   s = VideoSyncBeforeDecode(7u, 9u);
   CHECK(!s.wait && !s.deviceLost);
   s = VideoSyncBeforeDecode(7u, 6u);
   CHECK(s.wait && !s.deviceLost);
   s = VideoSyncBeforeDecode(7u, UINT64_MAX);
   CHECK(!s.wait && s.deviceLost);
   s = VideoSyncBeforeDecode(UINT64_MAX, 0u);
   CHECK(!s.wait && s.deviceLost);
   s = VideoSyncBeforeDecode(UINT64_MAX, UINT64_MAX);
   CHECK(!s.wait && s.deviceLost);

   /* 视频 → 3D：本帧没有信号值（0）不等；正常值等；饱和值设备丢失。 */
   s = VideoSyncAfterSubmit(0u);
   CHECK(!s.wait && !s.deviceLost);
   s = VideoSyncAfterSubmit(1u);
   CHECK(s.wait && !s.deviceLost);
   s = VideoSyncAfterSubmit(UINT64_MAX);
   CHECK(!s.wait && s.deviceLost);

   /* 视频 → CPU：没有写过（0）不等；已到点不等；落后时等；饱和值设备丢失。 */
   s = VideoSyncBeforeCpu(0u, 0u);
   CHECK(!s.wait && !s.deviceLost);
   s = VideoSyncBeforeCpu(0u, 3u);
   CHECK(!s.wait && !s.deviceLost);
   s = VideoSyncBeforeCpu(4u, 4u);
   CHECK(!s.wait && !s.deviceLost);
   s = VideoSyncBeforeCpu(4u, 6u);
   CHECK(!s.wait && !s.deviceLost);
   s = VideoSyncBeforeCpu(4u, 3u);
   CHECK(s.wait && !s.deviceLost);
   s = VideoSyncBeforeCpu(4u, UINT64_MAX);
   CHECK(!s.wait && s.deviceLost);
   s = VideoSyncBeforeCpu(UINT64_MAX, UINT64_MAX);
   CHECK(!s.wait && s.deviceLost);

   /* 提交的栅栏基值：还没提交过取已完成值；前一个作业（值 5）没完成、栅栏
    * 还停在 4 时取 5，下一个作业得到 6 而不是又一个 5；全部完成时两者相等。 */
   CHECK(VideoSubmitFenceBase(0u, 0u) == 0u);
   CHECK(VideoSubmitFenceBase(3u, 0u) == 3u);
   CHECK(VideoSubmitFenceBase(4u, 5u) == 5u);
   CHECK(VideoSubmitFenceBase(5u, 5u) == 5u);
   CHECK(VideoSubmitFenceBase(0u, 7u) == 7u);
}

/* ---- 13. 码流块里片数据的改排 ---- */

/* 一片的内容：三字节起始码、NAL 头、其后全是非零字节（末字节因此非零，
 * 与真实 NAL 相同）。bytes 含起始码。 */
static void
fill_slice(uint8_t *dst, uint32_t bytes, uint8_t nalHeader, uint32_t seed)
{
   dst[0] = 0u;
   dst[1] = 0u;
   dst[2] = 1u;
   dst[3] = nalHeader;
   for (uint32_t i = 4u; i < bytes; ++i)
      dst[i] = (uint8_t)(1u + (seed * 131u + i * 7u) % 255u);
}

static uint32_t
align128(uint32_t v)
{
   return (v + 127u) & ~127u;
}

/* 一帧按两种排法各建一份缓冲并改排。padCounted 为真时系统解码器一路的
 * SliceBytesInBuffer 把补的零计在内。返回系统解码器一路改排前的码流长度。 */
static uint32_t
slice_pack_two_paths(const DXVA_Slice_H264_Short *want, uint32_t count,
                     uint32_t streamBytes, bool idr, bool padCounted)
{
   enum { CAP = 4096 };
   static uint8_t direct[CAP], mf[CAP], expect[CAP];
   DXVA_Slice_H264_Short ds[4], ms[4];
   CHECK(count >= 1u && count <= 4u);
   CHECK(streamBytes + 16u <= (uint32_t)CAP);
   if (count < 1u || count > 4u || streamBytes + 16u > (uint32_t)CAP)
      return 0u;

   /* 缓冲先填非零值：改排之后新长度到 16 字节对齐处、到原长度都要是 0。 */
   memset(direct, 0xA5, sizeof(direct));
   memset(mf, 0xA5, sizeof(mf));
   memset(expect, 0, sizeof(expect));

   uint32_t mfBytes = 0u;
   for (uint32_t i = 0; i < count; ++i) {
      const uint32_t loc = want[i].BSNALunitDataLocation;
      const uint32_t bytes = want[i].SliceBytesInBuffer;
      const uint8_t nal = idr ? 0x65u : 0x41u;
      CHECK(bytes >= 5u && loc + bytes <= streamBytes);
      if (bytes < 5u || loc + bytes > streamBytes ||
          mfBytes + align128(bytes) > (uint32_t)CAP)
         return 0u;
      fill_slice(expect + loc, bytes, nal, i);

      /* 直接调用的一路：各片首尾相接，片表就是向量数据的片表。 */
      fill_slice(direct + loc, bytes, nal, i);
      ds[i] = want[i];

      /* 系统解码器的一路：每片从 128 字节的倍数处开始，片后补零。 */
      memset(mf + mfBytes, 0, align128(bytes));
      fill_slice(mf + mfBytes, bytes, nal, i);
      ms[i] = want[i];
      ms[i].BSNALunitDataLocation = mfBytes;
      ms[i].SliceBytesInBuffer = padCounted ? align128(bytes) : bytes;
      mfBytes += align128(bytes);
   }

   const uint32_t tail = (streamBytes + 15u) & ~15u;

   SlicePack r = PackSliceData(direct, streamBytes, CAP, ds, count);
   CHECK(r.status == SLICE_PACK_OK);
   CHECK(r.bytes == streamBytes);
   CHECK(memcmp(direct, expect, tail) == 0);
   CHECK(memcmp(ds, want, count * sizeof(ds[0])) == 0);
   CHECK(direct[tail] == 0xA5u); /* 对齐处之后不动 */

   r = PackSliceData(mf, mfBytes, CAP, ms, count);
   CHECK(r.status == SLICE_PACK_OK);
   CHECK(r.bytes == streamBytes);
   /* 新排法与直接调用的一路逐字节相同，其后直到原长度都是 0。 */
   const uint32_t zeroEnd = mfBytes > tail ? mfBytes : tail;
   CHECK(memcmp(mf, expect, zeroEnd) == 0);
   CHECK(memcmp(ms, want, count * sizeof(ms[0])) == 0);
   CHECK(zeroEnd == (uint32_t)CAP || mf[zeroEnd] == 0xA5u);

   return mfBytes;
}

static void
test_slice_pack(void)
{
   /* 真实输入：High 段三帧（每帧四片）与 Main 段第一帧（一片）的片表。
    * 开发板实测：系统解码器交来的第一帧码流，High 段是 2048 字节四片，
    * Main 段是 384 字节一片；直接调用时同两帧是 1806 与 298 字节。 */
   for (uint32_t f = 0; f < 3u; ++f) {
      DXVA_Slice_H264_Short want[4];
      memcpy(want, k_dump_h264_high_slices[f], sizeof(want));
      const uint32_t n = k_dump_h264_high_slice_count[f];
      const uint32_t bytes = k_dump_h264_high_stream_bytes[f];
      const uint32_t a = slice_pack_two_paths(want, n, bytes, f == 0u, false);
      const uint32_t b = slice_pack_two_paths(want, n, bytes, f == 0u, true);
      CHECK(a == b);
      if (f == 0u) {
         CHECK(n == 4u);
         CHECK(bytes == 1806u);
         CHECK(a == 2048u);
      }
   }
   {
      DXVA_Slice_H264_Short want[1];
      memcpy(want, k_dump_h264_main_slices[0], sizeof(want));
      const uint32_t bytes = k_dump_h264_main_stream_bytes[0];
      CHECK(k_dump_h264_main_slice_count[0] == 1u);
      CHECK(bytes == 298u);
      CHECK(slice_pack_two_paths(want, 1u, bytes, true, false) == 384u);
      CHECK(slice_pack_two_paths(want, 1u, bytes, true, true) == 384u);
   }

   /* 四字节起始码、第一片之前与两片之间有片表之外的字节（这里放一个 SEI
    * 与一个不在片表里的片）：写出的是三字节起始码，表外的字节不进新排法。 */
   {
      uint8_t buf[128];
      uint8_t expect[128];
      DXVA_Slice_H264_Short s[2];
      memset(buf, 0xA5, sizeof(buf));
      memset(expect, 0, sizeof(expect));
      memset(s, 0, sizeof(s));
      static const uint8_t sei[] = { 0u, 0u, 1u, 0x06u, 0x05u, 0x80u };
      static const uint8_t stray[] = { 0u, 0u, 1u, 0x41u, 0x9Au, 0x80u };
      static const uint8_t s0[] = { 0u, 0u, 0u, 1u, 0x65u, 0x88u, 0x84u };
      static const uint8_t s1[] = { 0u, 0u, 0u, 0u, 1u, 0x41u, 0x9Au, 0x02u };
      memcpy(buf, sei, sizeof(sei));
      memcpy(buf + 6, s0, sizeof(s0));
      memcpy(buf + 13, stray, sizeof(stray));
      memset(buf + 19, 0, 5u);
      memcpy(buf + 24, s1, sizeof(s1));
      memset(buf + 32, 0, 32u);
      s[0].BSNALunitDataLocation = 6u;
      s[0].SliceBytesInBuffer = (UINT)sizeof(s0);
      s[1].BSNALunitDataLocation = 24u;
      s[1].SliceBytesInBuffer = 40u; /* 末片把补的零计在内 */
      static const uint8_t packed[] = { 0u, 0u, 1u, 0x65u, 0x88u, 0x84u,
                                        0u, 0u, 1u, 0x41u, 0x9Au, 0x02u };
      memcpy(expect, packed, sizeof(packed));

      const SlicePack r = PackSliceData(buf, 64u, sizeof(buf), s, 2u);
      CHECK(r.status == SLICE_PACK_OK);
      CHECK(r.bytes == 12u);
      CHECK(memcmp(buf, expect, 64u) == 0);
      CHECK(buf[64] == 0xA5u);
      CHECK(s[0].BSNALunitDataLocation == 0u && s[0].SliceBytesInBuffer == 6u);
      CHECK(s[1].BSNALunitDataLocation == 6u && s[1].SliceBytesInBuffer == 6u);
   }

   /* 对齐尾部的清零以容量为限：码流占满容量时不越界写。 */
   {
      uint8_t buf[24];
      DXVA_Slice_H264_Short s[1];
      memset(buf, 0xA5, sizeof(buf));
      memset(s, 0, sizeof(s));
      fill_slice(buf, 18u, 0x65u, 3u);
      s[0].SliceBytesInBuffer = 18u;
      const SlicePack r = PackSliceData(buf, 18u, 18u, s, 1u);
      CHECK(r.status == SLICE_PACK_OK && r.bytes == 18u);
      CHECK(buf[17] != 0u && buf[18] == 0xA5u);
   }

   /* 不能改排的片表：缓冲与片表都不动，状态带出是哪一片与它的位置。 */
   {
      uint8_t buf[64], before[64];
      DXVA_Slice_H264_Short s[2], sb[2];
      memset(buf, 0, sizeof(buf));
      fill_slice(buf, 20u, 0x65u, 1u);
      fill_slice(buf + 32, 20u, 0x41u, 2u);
      memcpy(before, buf, sizeof(buf));
      memset(s, 0, sizeof(s));

      /* 没有片、码流长度为 0、长度超过容量。 */
      SlicePack r = PackSliceData(buf, 64u, 64u, s, 0u);
      CHECK(r.status == SLICE_PACK_EMPTY && r.bytes == 64u);
      r = PackSliceData(buf, 0u, 64u, s, 1u);
      CHECK(r.status == SLICE_PACK_EMPTY && r.bytes == 0u);
      r = PackSliceData(buf, 64u, 63u, s, 1u);
      CHECK(r.status == SLICE_PACK_EMPTY && r.bytes == 64u && r.value == 64u);

      /* 第二片的位置在码流之外。 */
      s[0].BSNALunitDataLocation = 0u;
      s[0].SliceBytesInBuffer = 20u;
      s[1].BSNALunitDataLocation = 64u;
      s[1].SliceBytesInBuffer = 20u;
      memcpy(sb, s, sizeof(s));
      r = PackSliceData(buf, 64u, 64u, s, 2u);
      CHECK(r.status == SLICE_PACK_RANGE && r.index == 1u && r.value == 64u);
      CHECK(r.bytes == 64u);
      CHECK(memcmp(s, sb, sizeof(s)) == 0);

      /* 片表的次序与缓冲里的次序相反。 */
      s[0].BSNALunitDataLocation = 32u;
      s[1].BSNALunitDataLocation = 0u;
      memcpy(sb, s, sizeof(s));
      r = PackSliceData(buf, 64u, 64u, s, 2u);
      CHECK(r.status == SLICE_PACK_ORDER && r.index == 1u && r.value == 0u);
      CHECK(memcmp(s, sb, sizeof(s)) == 0);

      /* 两片重叠：第二片的位置在第一片的终点之前。 */
      s[0].BSNALunitDataLocation = 0u;
      s[0].SliceBytesInBuffer = 40u;
      s[1].BSNALunitDataLocation = 32u;
      r = PackSliceData(buf, 64u, 64u, s, 2u);
      CHECK(r.status == SLICE_PACK_ORDER && r.index == 1u && r.value == 32u);

      /* 位置处不是起始码：指在 NAL 头上、起始码之前只有一个零、整片是零。 */
      s[0].BSNALunitDataLocation = 3u;
      s[0].SliceBytesInBuffer = 17u;
      s[1].BSNALunitDataLocation = 32u;
      r = PackSliceData(buf, 64u, 64u, s, 2u);
      CHECK(r.status == SLICE_PACK_START_CODE && r.index == 0u && r.value == 3u);
      s[0].BSNALunitDataLocation = 1u;
      s[0].SliceBytesInBuffer = 19u;
      r = PackSliceData(buf, 64u, 64u, s, 2u);
      CHECK(r.status == SLICE_PACK_START_CODE && r.index == 0u && r.value == 1u);
      s[0].BSNALunitDataLocation = 0u;
      s[0].SliceBytesInBuffer = 20u;
      s[1].BSNALunitDataLocation = 52u;
      s[1].SliceBytesInBuffer = 12u;
      r = PackSliceData(buf, 64u, 64u, s, 2u);
      CHECK(r.status == SLICE_PACK_START_CODE && r.index == 1u && r.value == 52u);
      /* 起始码之后没有 NAL：字节数只够起始码。 */
      s[1].BSNALunitDataLocation = 32u;
      s[1].SliceBytesInBuffer = 3u;
      r = PackSliceData(buf, 64u, 64u, s, 2u);
      CHECK(r.status == SLICE_PACK_START_CODE && r.index == 1u && r.value == 32u);

      CHECK(memcmp(buf, before, sizeof(buf)) == 0);

      /* 字段文本逐个不同。 */
      CHECK(strcmp(SlicePackFieldText(SLICE_PACK_EMPTY),
                   SlicePackFieldText(SLICE_PACK_RANGE)) != 0);
      CHECK(strcmp(SlicePackFieldText(SLICE_PACK_RANGE),
                   SlicePackFieldText(SLICE_PACK_ORDER)) != 0);
      CHECK(strcmp(SlicePackFieldText(SLICE_PACK_ORDER),
                   SlicePackFieldText(SLICE_PACK_START_CODE)) != 0);
   }

   /* 不能改排时原样交给库：码流内容与片表不动，码流之后到 16 字节对齐处的填充
    * 段清零（库按 StreamCapacity 核对它为 0，单元会读到这里），以容量为界。 */
   {
      uint8_t buf[80];
      uint8_t before[50];
      DXVA_Slice_H264_Short s[1];
      memset(buf, 0xA5, sizeof(buf));
      fill_slice(buf, 50u, 0x65u, 4u);
      memcpy(before, buf, sizeof(before));
      memset(s, 0, sizeof(s));
      s[0].BSNALunitDataLocation = 60u; /* 位置在码流之外 */
      s[0].SliceBytesInBuffer = 10u;
      SlicePack r = PackSliceData(buf, 50u, sizeof(buf), s, 1u);
      CHECK(r.status == SLICE_PACK_RANGE && r.bytes == 50u);
      CHECK(memcmp(buf, before, sizeof(before)) == 0);
      bool padZero = true;
      for (uint32_t i = 50u; i < 64u; ++i)
         padZero = padZero && buf[i] == 0u;
      CHECK(padZero);
      CHECK(buf[64] == 0xA5u);
      CHECK(s[0].BSNALunitDataLocation == 60u && s[0].SliceBytesInBuffer == 10u);

      /* 容量不到对齐处：只清到容量，不越过映射写。 */
      memset(buf + 50, 0xA5, sizeof(buf) - 50u);
      r = PackSliceData(buf, 50u, 56u, s, 1u);
      CHECK(r.status == SLICE_PACK_RANGE);
      CHECK(buf[50] == 0u && buf[55] == 0u && buf[56] == 0xA5u);
   }
}

/* H.264 的恢复点：nal_unit_type 取第一片的 NAL 头，失败之后只收 IDR。真实输入：
 * High 段第一帧（IDR，开发板实测四片 1806 字节）与第二帧（非 IDR）的片表，按直接
 * 调用与系统解码器两种排法放片（后者每片从 128 字节的倍数处开始、起始码之前多
 * 一个零）。NAL 头 0x65 是 nal_ref_idc 3、类型 5（IDR），0x41 是类型 1。 */
static void
test_h264_recovery_point(void)
{
   static uint8_t buf[4096];
   for (uint32_t f = 0; f < 2u; ++f) {
      DXVA_Slice_H264_Short s[4];
      memcpy(s, k_dump_h264_high_slices[f], sizeof(s));
      const uint8_t nal = f == 0u ? 0x65u : 0x41u;
      const uint32_t want = f == 0u ? (uint32_t)H264_NAL_UNIT_IDR : 1u;

      /* 直接调用的排法：片表就是向量数据的片表。 */
      memset(buf, 0xA5, sizeof(buf));
      const uint32_t bytes = k_dump_h264_high_stream_bytes[f];
      for (uint32_t i = 0; i < k_dump_h264_high_slice_count[f]; ++i)
         fill_slice(buf + s[i].BSNALunitDataLocation, s[i].SliceBytesInBuffer, nal, i);
      CHECK(H264FirstSliceNalType(buf, bytes, s[0]) == want);

      /* 系统解码器的排法：第一片的起始码之前多一个零。 */
      memset(buf, 0, sizeof(buf));
      fill_slice(buf + 1u, s[0].SliceBytesInBuffer, nal, 0u);
      DXVA_Slice_H264_Short m = s[0];
      m.BSNALunitDataLocation = 0u;
      m.SliceBytesInBuffer = s[0].SliceBytesInBuffer + 1u;
      CHECK(H264FirstSliceNalType(buf, 128u, m) == want);
   }

   /* 取不到 NAL 头：位置在码流之外、不是起始码、没有码流。 */
   {
      DXVA_Slice_H264_Short s;
      memset(&s, 0, sizeof(s));
      memset(buf, 0, 64u);
      fill_slice(buf, 20u, 0x65u, 1u);
      s.BSNALunitDataLocation = 64u;
      s.SliceBytesInBuffer = 20u;
      CHECK(H264FirstSliceNalType(buf, 64u, s) == 0u);
      s.BSNALunitDataLocation = 3u; /* 指在 NAL 头上 */
      s.SliceBytesInBuffer = 17u;
      CHECK(H264FirstSliceNalType(buf, 64u, s) == 0u);
      s.BSNALunitDataLocation = 0u;
      s.SliceBytesInBuffer = 20u;
      CHECK(H264FirstSliceNalType(NULL, 64u, s) == 0u);
      CHECK(H264FirstSliceNalType(buf, 64u, s) == (uint32_t)H264_NAL_UNIT_IDR);
   }

   /* 等 IDR 帧：失败之前照收；失败之后非 IDR 拒绝、IDR 恢复，恢复之后照收。 */
   RecoveryWait w;
   RecoveryWaitInit(w);
   CHECK(RecoveryWaitAdmit(w, false) == RECOVERY_ADMIT_OK);
   RecoveryWaitMarkFailed(w);
   CHECK(RecoveryWaitAdmit(w, 1u == (uint32_t)H264_NAL_UNIT_IDR) ==
         RECOVERY_ADMIT_REJECT);
   CHECK(RecoveryWaitAdmit(w, false) == RECOVERY_ADMIT_REJECT);
   CHECK(RecoveryWaitAdmit(w, true) == RECOVERY_ADMIT_RECOVER);
   CHECK(RecoveryWaitAdmit(w, false) == RECOVERY_ADMIT_OK);
}

int
main(void)
{
   test_constants();
   test_vector_segments();
   test_surface_numbers();
   test_surface_replace_and_org();
   test_job_slots();
   test_buffer_set();
   test_submit_desc();
   test_submit_range();
   test_frame_buffers();
   test_library_layout();
   test_vector_write_tables();
   test_unspecified_values();
   test_sync_directions();
   test_slice_pack();
   test_h264_recovery_point();
   test_coded_size();

   if (g_failures != 0) {
      fprintf(stderr, "d3d10umd_video_decoder_state: %d FAILURE(S)\n", g_failures);
      return 1;
   }
   printf("d3d10umd_video_decoder_state: all checks passed\n");
   return 0;
}
