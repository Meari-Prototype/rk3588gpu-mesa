/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoFormat_test.cpp --
 *    rk3588gpu-win 布局与换算的逐值单测。
 *    编译：仅标准头 + Windows SDK（DXGI_FORMAT 来自 <windows.h> 间接的
 *    <dxgiformat.h>）。meson test 名 d3d10umd_video_format。
 * 文档：VID-D11V-FMT
 */
#include <windows.h>
#include <dxgiformat.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "VideoFormat.h"
#include "VideoProcessorState.h"   /* 视频处理的格式表（kFormatOutput）：与 CheckFormatSupport 对照 */

static int g_fail = 0;
static int g_pass = 0;
#define CHECK(expr) do { if (expr) g_pass++; else { g_fail++; \
   printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); } } while(0)

/* 手算辅助 */
static uint64_t align256(uint64_t v) { return (v + 255) & ~255ULL; }
static uint64_t align4096(uint64_t v) { return (v + 4095) & ~4095ULL; }

static void test_nv12_decoder_176x144(void)
{
   /* NV12 176×144, BIND_DECODER, ArraySize=1 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   CHECK(info != NULL);
   CHECK(info->num_planes == 2);
   CHECK(info->subsample == VSUB_420);

   struct VfmtLayout L;
   vfmtComputeLayout(info, 176, 144, 1, 1, &L);

   /* 行距 = align(176*1, 256) = 256 */
   CHECK(L.row_pitch == 256);
   CHECK(L.row_pitch == align256(176));

   /* 对齐高 = align64(144) = 192（144 = 2 × 64 + 16 → 3 × 64） */
   CHECK(L.aligned_height == 192);

   /* 亮度面积 = 256 * 192 = 49152 */
   uint64_t luma = 256ULL * 192;
   CHECK(L.plane_offset[0] == 0);
   CHECK(L.plane_offset[1] == luma);  /* 色度在 行距×对齐高 */

   /* 色度面积 = 256 * (192/2) = 256*96 = 24576 */
   uint64_t chroma = 256ULL * 96;

   /* 层 raw = 49152 + 24576 = 73728 */
   uint64_t slice_raw = luma + chroma;
   CHECK(slice_raw == 73728);

   /* 层 = align4096(73728) = 73728（73728 = 18 × 4096，已对齐） */
   CHECK(L.slice_size == align4096(73728));
   CHECK(L.slice_size == 73728);

   /* 单层 array_stride = 0 */
   CHECK(L.array_stride == 0);
   CHECK(L.total_size == 73728);
}

static void test_nv12_staging_176x144(void)
{
   /* NV12 176×144, 无 BIND_DECODER, ArraySize=1 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout L;
   vfmtComputeLayout(info, 176, 144, 1, 0, &L);

   /* 行距同 256 */
   CHECK(L.row_pitch == 256);
   /* 对齐高 = Height = 144 */
   CHECK(L.aligned_height == 144);
   /* 层 raw = 256*144 + 256*72 = 55296 */
   CHECK(L.slice_size == align4096(55296));
   CHECK(L.slice_size == 57344);
   CHECK(L.total_size == 57344);

   /* 映射 */
   struct VfmtMapInfo M;
   vfmtGetMapInfo(info, &L, 0, &M);
   CHECK(M.data_offset == 0);
   CHECK(M.row_pitch == 256);
   CHECK(M.uv_offset == 256*144);  /* RowPitch × Height */
   CHECK(M.depth_pitch == 57344);
}

static void test_nv12_decoder_1920x1080(void)
{
   /* NV12 1920×1080, BIND_DECODER, ArraySize=1 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout L;
   vfmtComputeLayout(info, 1920, 1080, 1, 1, &L);

   /* 行距 = align(1920, 256) = 1920 (1920/256=7.5 → 8*256=2048) */
   CHECK(L.row_pitch == align256(1920));
   CHECK(L.row_pitch == 2048);

   /* 对齐高 = align64(1080) = 1088（1080 = 16 × 64 + 56 → 17 × 64） */
   CHECK(L.aligned_height == 1088);

   /* 亮度 = 2048 * 1088 = 2228224 */
   uint64_t luma = 2048ULL * 1088;
   CHECK(L.plane_offset[1] == luma);

   /* 色度 = 2048 * (1088/2) = 2048 * 544 = 1114112 */
   uint64_t chroma = 2048ULL * 544;

   /* 层 raw = 2228224 + 1114112 = 3342336 */
   uint64_t slice_raw = luma + chroma;
   CHECK(slice_raw == 3342336);

   /* 层 = align4096(3342336): 3342336/4096=816.0 → already aligned */
   CHECK(L.slice_size == 3342336);
   CHECK(L.slice_size == align4096(3342336));
   CHECK(L.total_size == 3342336);
}

static void test_nv12_staging_1920x1080(void)
{
   /* NV12 1920×1080, 无 BIND_DECODER, ArraySize=1 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout L;
   vfmtComputeLayout(info, 1920, 1080, 1, 0, &L);

   CHECK(L.row_pitch == 2048);
   CHECK(L.aligned_height == 1080);

   uint64_t luma = 2048ULL * 1080;
   uint64_t chroma = 2048ULL * 540;
   uint64_t raw = luma + chroma;

   CHECK(L.plane_offset[1] == luma);
   CHECK(L.slice_size == align4096(raw));

   struct VfmtMapInfo M;
   vfmtGetMapInfo(info, &L, 0, &M);
   CHECK(M.uv_offset == 2048*1080);  /* RowPitch × Height (not aligned_height) */
}

static void test_yuy2_layout(void)
{
   /* YUY2 1920×1080, no BIND_DECODER, ArraySize=1 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_YUY2);
   CHECK(info != NULL);
   CHECK(info->num_planes == 1);
   CHECK(info->subsample == VSUB_422);

   struct VfmtLayout L;
   vfmtComputeLayout(info, 1920, 1080, 1, 0, &L);

   /* plane width = 1920/2=960, bpp=4 → align(960*4,256)=align(3840,256)
    * 3840/256=15 exactly → 3840 */
   CHECK(L.row_pitch == align256((uint64_t)960 * 4));
   CHECK(L.row_pitch == 3840);
   CHECK(L.aligned_height == 1080);

   /* 层 = 3840*1080 = 4147200; align4096 = 4149248? */
   uint64_t raw = 3840ULL * 1080;
   CHECK(L.slice_size == align4096(raw));
   CHECK(L.plane_offset[1] == 0);  /* single plane */
}

static void test_ayuv_layout(void)
{
   /* AYUV 1920×1080, no BIND_DECODER, ArraySize=1 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_AYUV);
   CHECK(info->num_planes == 1);
   CHECK(info->subsample == VSUB_444);

   struct VfmtLayout L;
   vfmtComputeLayout(info, 1920, 1080, 1, 0, &L);

   /* plane width=1920, bpp=4 → align(1920*4,256)=align(7680,256)=7680 */
   CHECK(L.row_pitch == align256(1920ULL*4));
   CHECK(L.row_pitch == 7680);
   CHECK(L.aligned_height == 1080);

   uint64_t raw = 7680ULL * 1080;
   CHECK(L.slice_size == align4096(raw));
}

static void test_p010_layout(void)
{
   /* P010 1920×1080, no BIND_DECODER, ArraySize=1 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_P010);
   CHECK(info->num_planes == 2);
   CHECK(info->subsample == VSUB_420);

   struct VfmtLayout L;
   vfmtComputeLayout(info, 1920, 1080, 1, 0, &L);

   /* luma: width=1920, bpp=2 → align(1920*2, 256)=align(3840,256)=3840 */
   CHECK(L.row_pitch == align256(1920ULL*2));
   CHECK(L.row_pitch == 3840);
   CHECK(L.aligned_height == 1080);

   uint64_t luma = 3840ULL * 1080;
   uint64_t chroma = 3840ULL * 540;
   uint64_t raw = luma + chroma;
   CHECK(L.plane_offset[1] == luma);
   CHECK(L.slice_size == align4096(raw));
}

/* P010 带 BIND_DECODER：两个 P010 平面之后每层另有紧凑区（亮度、色度），对齐
 * 高度同为 64 行。手算见 rk3588gpu-win/docs/video/d3d11-video/formats/reference.md。 */
static void test_p010_decoder_layout(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_P010);
   struct VfmtLayout L;

   /* 1920×1080 单层：P010 行距 3,840、对齐高 1,088；紧凑一行 ceil(1920 × 10 / 8)
    * = 2,400 字节，行距 align(2400, 256) = 2,560。 */
   vfmtComputeLayout(info, 1920, 1080, 1, 1, &L);
   CHECK(L.row_pitch == 3840);
   CHECK(L.aligned_height == 1088);
   uint64_t luma = 3840ULL * 1088;            /* 4,177,920 */
   uint64_t chroma = 3840ULL * 544;           /* 2,088,960 */
   CHECK(L.plane_offset[0] == 0);
   CHECK(L.plane_offset[1] == luma);
   CHECK(vfmtCompactRowBytes(1920) == 2400);
   CHECK(L.compact_pitch == 2560);
   uint64_t cluma = 2560ULL * 1088;           /* 2,785,280 */
   uint64_t cchroma = 2560ULL * 544;          /* 1,392,640 */
   CHECK(L.compact_offset[0] == luma + chroma);            /* 6,266,880 */
   CHECK(L.compact_offset[0] == 6266880);
   CHECK(L.compact_offset[1] == luma + chroma + cluma);    /* 9,052,160 */
   CHECK(L.compact_offset[1] == 9052160);
   /* 层 raw = 10,444,800 = 2,550 × 4,096，已对齐 */
   CHECK(L.slice_size == align4096(luma + chroma + cluma + cchroma));
   CHECK(L.slice_size == 10444800);
   CHECK(L.array_stride == 0);
   CHECK(L.total_size == 10444800);

   /* 1920×1080 17 层：层距 = 层大小，总大小 = 17 × 10,444,800；层内偏移不变。 */
   vfmtComputeLayout(info, 1920, 1080, 17, 1, &L);
   CHECK(L.array_stride == 10444800);
   CHECK(L.total_size == 17ULL * 10444800);    /* 177,561,600 */
   CHECK(L.compact_offset[0] == 6266880);
   CHECK(L.compact_offset[1] == 9052160);

   /* 176×144 单层：P010 行距 align(352, 256) = 512、对齐高 192；紧凑一行
    * ceil(1760 / 8) = 220 字节，行距 256。 */
   vfmtComputeLayout(info, 176, 144, 1, 1, &L);
   CHECK(L.row_pitch == 512);
   CHECK(L.aligned_height == 192);
   luma = 512ULL * 192;                       /* 98,304 */
   chroma = 512ULL * 96;                      /* 49,152 */
   CHECK(L.plane_offset[1] == luma);
   CHECK(vfmtCompactRowBytes(176) == 220);
   CHECK(L.compact_pitch == 256);
   CHECK(L.compact_offset[0] == 147456);      /* 98,304 + 49,152 */
   CHECK(L.compact_offset[1] == 196608);      /* + 256 × 192 = 49,152 */
   /* 层 raw = 147,456 + 49,152 + 24,576 = 221,184 = 54 × 4,096 */
   CHECK(L.slice_size == 221184);
   CHECK(L.total_size == 221184);

   /* 176×144 17 层 */
   vfmtComputeLayout(info, 176, 144, 17, 1, &L);
   CHECK(L.array_stride == 221184);
   CHECK(L.total_size == 17ULL * 221184);     /* 3,760,128 */

   /* 宽除以 4 余 1～3 的紧凑行字节数（每 4 个样本 5 字节，零头向上取整）。 */
   CHECK(vfmtCompactRowBytes(64) == 80);
   CHECK(vfmtCompactRowBytes(66) == 83);      /* 660 位 = 82.5 字节 */
   CHECK(vfmtCompactRowBytes(68) == 85);
   CHECK(vfmtCompactRowBytes(70) == 88);      /* 700 位 = 87.5 字节 */

   /* 不带 BIND_DECODER 的 P010、带 BIND_DECODER 的 NV12 都没有紧凑区。 */
   vfmtComputeLayout(info, 1920, 1080, 1, 0, &L);
   CHECK(L.compact_pitch == 0 && L.compact_offset[0] == 0 &&
         L.compact_offset[1] == 0);
   vfmtComputeLayout(vfmtGetInfo(DXGIF_NV12), 1920, 1080, 1, 1, &L);
   CHECK(L.compact_pitch == 0 && L.compact_offset[0] == 0 &&
         L.compact_offset[1] == 0);
   CHECK(L.slice_size == 3342336);            /* NV12 解码纹理不变 */
   CHECK(vfmtHasCompact(DXGIF_P010, 1) == 1);
   CHECK(vfmtHasCompact(DXGIF_P010, 0) == 0);
   CHECK(vfmtHasCompact(DXGIF_NV12, 1) == 0);
}

static void test_odd_dimension_rejected(void)
{
   /* NV12 with odd width or height: decoder reject */
   struct VfmtDecoderReject r;
   r = vfmtCheckDecoder(DXGIF_NV12, 177, 144);
   CHECK(r.rejected == 1);
   CHECK(r.reason == 2);  /* odd_width */

   r = vfmtCheckDecoder(DXGIF_NV12, 176, 145);
   CHECK(r.rejected == 1);
   CHECK(r.reason == 3);  /* odd_height */

   r = vfmtCheckDecoder(DXGIF_NV12, 176, 144);
   CHECK(r.rejected == 0);

   /* P010 带 BIND_DECODER：受理；奇数宽高照样拒绝。 */
   r = vfmtCheckDecoder(DXGIF_P010, 1920, 1080);
   CHECK(r.rejected == 0);
   r = vfmtCheckDecoder(DXGIF_P010, 177, 144);
   CHECK(r.rejected == 1 && r.reason == 2);
   /* YUY2 带 BIND_DECODER：4:2:2 的第二种解码输出，偶数宽受理（4:2:2 不约束高）；
    * 奇数宽按 odd_width 拒。 */
   r = vfmtCheckDecoder(DXGIF_YUY2, 176, 145);
   CHECK(r.rejected == 0);
   r = vfmtCheckDecoder(DXGIF_YUY2, 177, 144);
   CHECK(r.rejected == 1 && r.reason == 2);
   /* 其余格式带 BIND_DECODER：格式拒绝。 */
   r = vfmtCheckDecoder(DXGIF_AYUV, 176, 144);
   CHECK(r.rejected == 1 && r.reason == 1);
}

/* 建资源的尺寸约束按子采样定（vfmtCheckSize）：4:2:0 核宽高、4:2:2 只核宽、
 * 4:4:4 不核；与拷贝框拆分（vfmtSplitCopyBox）的偶数约束逐格式一致。 */
static void test_size_by_subsample(void)
{
   const struct VfmtInfo *nv12 = vfmtGetInfo(DXGIF_NV12);
   const struct VfmtInfo *p010 = vfmtGetInfo(DXGIF_P010);
   const struct VfmtInfo *yuy2 = vfmtGetInfo(DXGIF_YUY2);
   const struct VfmtInfo *ayuv = vfmtGetInfo(DXGIF_AYUV);

   CHECK(vfmtCheckSize(nv12, 176, 144) == VFMT_SIZE_OK);
   CHECK(vfmtCheckSize(nv12, 177, 144) == VFMT_SIZE_ODD_WIDTH);
   CHECK(vfmtCheckSize(nv12, 176, 145) == VFMT_SIZE_ODD_HEIGHT);
   CHECK(vfmtCheckSize(nv12, 177, 145) == VFMT_SIZE_ODD_WIDTH);
   CHECK(vfmtCheckSize(p010, 1920, 1080) == VFMT_SIZE_OK);
   CHECK(vfmtCheckSize(p010, 1920, 1081) == VFMT_SIZE_ODD_HEIGHT);

   /* YUY2：奇数高受理，奇数宽拒绝。 */
   CHECK(vfmtCheckSize(yuy2, 176, 145) == VFMT_SIZE_OK);
   CHECK(vfmtCheckSize(yuy2, 177, 144) == VFMT_SIZE_ODD_WIDTH);

   /* AYUV：奇数宽高都受理。 */
   CHECK(vfmtCheckSize(ayuv, 177, 145) == VFMT_SIZE_OK);
   CHECK(vfmtCheckSize(ayuv, 1, 1) == VFMT_SIZE_OK);

   /* 与拷贝框拆分同一口径：受理的尺寸，整张资源作拷贝框也被受理。 */
   const struct { const struct VfmtInfo *info; uint32_t w, h; } ok[] = {
      { nv12, 176, 144 }, { yuy2, 176, 145 }, { ayuv, 177, 145 },
   };
   for (unsigned i = 0; i < sizeof ok / sizeof ok[0]; i++) {
      struct VfmtCopyBox box = { 0, 0, ok[i].w, ok[i].h };
      struct VfmtCopyBox planes[2];
      struct VfmtReject rej;
      CHECK(vfmtCheckSize(ok[i].info, ok[i].w, ok[i].h) == VFMT_SIZE_OK);
      CHECK(vfmtSplitCopyBox(ok[i].info, &box, ok[i].w, ok[i].h, planes, &rej) ==
            ok[i].info->num_planes);
      CHECK(rej.rejected == 0);
   }
}

/* 共享打开的分配大小核对（vfmtCheckOpenAllocSize）。开发板实测：320×240 单层
 * NV12 共享解码表面，打开方日志 fmt=103 320x240 array=1 pitch=512 size=196608，
 * 创建方的 RKG_ALLOC_PRIV2.Size 与按私有数据重算的布局总大小同为 196608。 */
static void test_open_alloc_size(void)
{
   const struct VfmtInfo *nv12 = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout L;
   vfmtComputeLayout(nv12, 320, 240, 1, 1, &L);
   CHECK(L.row_pitch == 512);
   CHECK(L.total_size == 196608);
   CHECK(vfmtCheckOpenAllocSize(1, 196608, L.total_size) == VFMT_OPEN_SIZE_OK);
   /* 分配大于布局（创建方按更大的对齐建）：受理。 */
   CHECK(vfmtCheckOpenAllocSize(1, 200704, L.total_size) == VFMT_OPEN_SIZE_OK);
   /* 分配小于布局：拒绝。 */
   CHECK(vfmtCheckOpenAllocSize(1, 196608 - 4096, L.total_size) ==
         VFMT_OPEN_SIZE_SHORT);
   /* 缺 RKG_ALLOC_PRIV2：不论大小都拒绝。 */
   CHECK(vfmtCheckOpenAllocSize(0, 0, L.total_size) == VFMT_OPEN_SIZE_NO_PRIV2);
   CHECK(vfmtCheckOpenAllocSize(0, 196608, L.total_size) ==
         VFMT_OPEN_SIZE_NO_PRIV2);
}

static void test_view_table(void)
{
   /* NV12 valid views */
   CHECK(vfmtFindView(DXGIF_NV12, DXGIF_R8_UNORM) != NULL);
   CHECK(vfmtFindView(DXGIF_NV12, DXGIF_R8_UINT) != NULL);
   CHECK(vfmtFindView(DXGIF_NV12, DXGIF_R8G8_UNORM) != NULL);
   CHECK(vfmtFindView(DXGIF_NV12, DXGIF_R8G8_UINT) != NULL);
   /* NV12 invalid view: R8G8B8A8_UNORM */
   CHECK(vfmtFindView(DXGIF_NV12, DXGIF_R8G8B8A8_UNORM) == NULL);

   /* P010 valid views */
   CHECK(vfmtFindView(DXGIF_P010, DXGIF_R16_UNORM) != NULL);
   CHECK(vfmtFindView(DXGIF_P010, DXGIF_R16_UINT) != NULL);
   CHECK(vfmtFindView(DXGIF_P010, DXGIF_R16G16_UNORM) != NULL);
   CHECK(vfmtFindView(DXGIF_P010, DXGIF_R16G16_UINT) != NULL);
   CHECK(vfmtFindView(DXGIF_P010, DXGIF_R32_UINT) != NULL);
   /* check R32_UINT on P010 is UAV only */
   const struct VfmtViewEntry *e = vfmtFindView(DXGIF_P010, DXGIF_R32_UINT);
   CHECK(e && e->srv == 0 && e->rtv == 0 && e->uav == 1);

   /* YUY2 valid views */
   CHECK(vfmtFindView(DXGIF_YUY2, DXGIF_R8G8B8A8_UNORM) != NULL);
   CHECK(vfmtFindView(DXGIF_YUY2, DXGIF_R8G8B8A8_UINT) != NULL);
   CHECK(vfmtFindView(DXGIF_YUY2, DXGIF_R8G8_B8G8_UNORM) != NULL);
   CHECK(vfmtFindView(DXGIF_YUY2, DXGIF_R32_UINT) != NULL);
   /* YUY2 R32_UINT: UAV only */
   e = vfmtFindView(DXGIF_YUY2, DXGIF_R32_UINT);
   CHECK(e && e->srv == 0 && e->rtv == 0 && e->uav == 1);
   /* YUY2 R8G8B8A8: SRV+UAV, no RTV */
   e = vfmtFindView(DXGIF_YUY2, DXGIF_R8G8B8A8_UNORM);
   CHECK(e && e->srv == 1 && e->rtv == 0 && e->uav == 1);
   /* R8G8_B8G8_UNORM: SRV only */
   e = vfmtFindView(DXGIF_YUY2, DXGIF_R8G8_B8G8_UNORM);
   CHECK(e && e->srv == 1 && e->rtv == 0 && e->uav == 0);

   /* AYUV valid views */
   CHECK(vfmtFindView(DXGIF_AYUV, DXGIF_R8G8B8A8_UNORM) != NULL);
   CHECK(vfmtFindView(DXGIF_AYUV, DXGIF_R8G8B8A8_UINT) != NULL);
   CHECK(vfmtFindView(DXGIF_AYUV, DXGIF_R32_UINT) != NULL);
   /* AYUV R32_UINT: UAV only */
   e = vfmtFindView(DXGIF_AYUV, DXGIF_R32_UINT);
   CHECK(e && e->srv == 0 && e->rtv == 0 && e->uav == 1);

   /* Unknown format: NULL */
   CHECK(vfmtFindView(DXGIF_NV12, 999) == NULL);
}

static void test_copy_box_nv12(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtCopyBox src = {10, 20, 100, 80};
   struct VfmtCopyBox planes[2];
   struct VfmtReject rej;

   /* valid: all even */
   uint32_t n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 0);
   CHECK(n == 2);
   CHECK(planes[0].x == 10 && planes[0].y == 20);
   CHECK(planes[1].x == 5 && planes[1].y == 10);
   CHECK(planes[1].w == 50 && planes[1].h == 40);

   /* odd x: reject */
   src.x = 11;
   n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 1);
   CHECK(rej.bad_field == 0);

   /* odd w: reject */
   src.x = 10; src.w = 101;
   n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 1);
   CHECK(rej.bad_field == 2);

   /* out of bounds: x+w > width */
   src.x = 1900; src.w = 100;  /* 1900+100=2000>1920 */
   n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 1);
   CHECK(rej.bad_field == 2);
}

static void test_copy_box_yuy2(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_YUY2);
   struct VfmtCopyBox src = {10, 0, 100, 50};
   struct VfmtCopyBox planes[2];
   struct VfmtReject rej;

   /* valid */
   uint32_t n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 0);
   CHECK(n == 1);

   /* odd x: reject */
   src.x = 11;
   n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 1);
   CHECK(rej.bad_field == 0);
}

static void test_copy_box_ayuv(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_AYUV);
   struct VfmtCopyBox src = {11, 0, 100, 50};
   struct VfmtCopyBox planes[2];
   struct VfmtReject rej;

   /* AYUV: odd x passes (4:4:4 no even constraint) */
   uint32_t n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 0);
   CHECK(n == 1);

   /* out of bounds still rejected */
   src.x = 1900; src.w = 100;
   n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 1);
}

static void test_format_support(void)
{
   /* NV12: DECODER_OUTPUT | VP_OUTPUT | VP_INPUT = 0x20|0x40|0x80 = 0xE0 */
   CHECK(vfmtCheckFormatSupport(DXGIF_NV12) == (0x20u | 0x40u | 0x80u));
   /* P010: DECODER_OUTPUT | VP_INPUT = 0x20|0x80 = 0xA0 */
   CHECK(vfmtCheckFormatSupport(DXGIF_P010) == (0x20u | 0x80u));
   /* YUY2: DECODER_OUTPUT | VP_OUTPUT | VP_INPUT = 0x20|0x40|0x80 = 0xE0
    * （MJPEG/JPEG 4:2:2 解码输出接受 YUY2，且 YUV 合成交换链要求 VP_OUTPUT） */
   CHECK(vfmtCheckFormatSupport(DXGIF_YUY2) == (0x20u | 0x40u | 0x80u));
   /* AYUV: VP_INPUT only = 0x80 */
   CHECK(vfmtCheckFormatSupport(DXGIF_AYUV) == 0x80u);
   /* Unknown: 0 */
   CHECK(vfmtCheckFormatSupport(0) == 0);
}

/* 本设备的 CheckFormatSupport：YUY2 的 DECODER_OUTPUT 位另要求设备已报告接受
 * YUY2 的解码 profile（MJPEG/JPEG 4:2:2 两行），VP_OUTPUT 与 VP_INPUT 保持置位；
 * 其余格式的返回结果与 vfmtCheckFormatSupportForDevice 相同。 */
static void test_yuy2_decoder_bit(void)
{
   /* 报告接受 YUY2 的 profile 时：YUY2 返回 0xE0（含 DECODER_OUTPUT、VP_OUTPUT、VP_INPUT）。 */
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_YUY2, 1, 1) ==
         (0x20u | 0x40u | 0x80u));
   /* 未报告任何解码 profile 时：清除 DECODER_OUTPUT，保留 VP_OUTPUT 与 VP_INPUT（0xC0）。 */
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_YUY2, 0, 0) == 0xC0u);
   /* 仅报告其他解码 profile、未报告接受 YUY2 的 profile 时：清除 YUY2 的 DECODER_OUTPUT（0xC0）。 */
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_YUY2, 1, 0) == 0xC0u);
   /* NV12 保持 0xE0（报告解码 profile）与 0xC0（未报告解码 profile），其余格式不随第三个入参变化。 */
   CHECK(vfmtCheckFormatSupportForDevice(DXGIF_NV12, 1) == 0xE0u);
   CHECK(vfmtCheckFormatSupportForDevice(DXGIF_NV12, 0) == 0xC0u);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_NV12, 1, 0) ==
         vfmtCheckFormatSupportForDevice(DXGIF_NV12, 1));
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_NV12, 0, 1) ==
         vfmtCheckFormatSupportForDevice(DXGIF_NV12, 0));
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_P010, 1, 0) == 0xA0u);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_P010, 0, 1) == 0x80u);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(DXGIF_AYUV, 1, 1) == 0x80u);
   CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(0u, 1, 1) == 0u);
   /* 单项 DECODER_OUTPUT 判定：D3D11 与 D3D12 共用同一入口。 */
   CHECK(vfmtIsDecoderOutputForDevice(DXGIF_NV12, 1, 0) == 1);
   CHECK(vfmtIsDecoderOutputForDevice(DXGIF_P010, 1, 0) == 1);
   CHECK(vfmtIsDecoderOutputForDevice(DXGIF_YUY2, 1, 0) == 0);
   CHECK(vfmtIsDecoderOutputForDevice(DXGIF_YUY2, 1, 1) == 1);
   CHECK(vfmtIsDecoderOutputForDevice(DXGIF_YUY2, 0, 1) == 0);
   CHECK(vfmtIsDecoderOutputForDevice(DXGIF_AYUV, 1, 1) == 0);
   CHECK(vfmtIsDecoderOutputForDevice(0u, 1, 1) == 0);
}

static void test_array_layout(void)
{
   /* NV12 1920×1080, decoder, ArraySize=17 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout L;
   vfmtComputeLayout(info, 1920, 1080, 17, 1, &L);

   CHECK(L.slice_size == 3342336);
   CHECK(L.array_stride == 3342336);
   CHECK(L.total_size == 3342336ULL * 17);

   /* Mapping: slice 5 */
   struct VfmtMapInfo M;
   vfmtGetMapInfo(info, &L, 5, &M);
   CHECK(M.data_offset == 3342336ULL * 5);
   CHECK(M.row_pitch == 2048);
   CHECK(M.depth_pitch == 3342336);
}

/* 拷贝框余下边界（单测要求 3：NV12 奇 y / 奇高拒、越平面拒；
 * YUY2 奇宽拒）与映射起点的解码 / 数组手算。 */
static void test_copy_box_extra(void)
{
   struct VfmtCopyBox planes[2];
   struct VfmtReject rej;
   uint32_t n;

   /* NV12: odd y -> reject bad_field=1 */
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtCopyBox src = {10, 11, 100, 80};
   n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 1);
   CHECK(rej.bad_field == 1);
   CHECK(n == 0);

   /* NV12: odd h -> reject bad_field=3 */
   src.x = 10; src.y = 20; src.w = 100; src.h = 81;
   n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 1);
   CHECK(rej.bad_field == 3);

   /* NV12: box off the plane (y+h > height) -> reject bad_field=3 */
   src.x = 0; src.y = 1040; src.w = 100; src.h = 80;
   n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 1);
   CHECK(rej.bad_field == 3);

   /* NV12: full-plane even box accepted, chroma halved */
   src.x = 0; src.y = 0; src.w = 1920; src.h = 1080;
   n = vfmtSplitCopyBox(info, &src, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 0);
   CHECK(n == 2);
   CHECK(planes[1].w == 960 && planes[1].h == 540);

   /* YUY2 (4:2:2): odd width -> reject bad_field=2; odd y/h are allowed */
   const struct VfmtInfo *yuy2 = vfmtGetInfo(DXGIF_YUY2);
   struct VfmtCopyBox y = {10, 1, 101, 51};  /* w odd */
   n = vfmtSplitCopyBox(yuy2, &y, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 1);
   CHECK(rej.bad_field == 2);

   /* YUY2: odd y/h but even x/w -> accepted (single plane) */
   y.x = 10; y.y = 3; y.w = 100; y.h = 51;
   n = vfmtSplitCopyBox(yuy2, &y, 1920, 1080, planes, &rej);
   CHECK(rej.rejected == 0);
   CHECK(n == 1);
}

static void test_map_info_decoder_and_p010(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout L;
   struct VfmtMapInfo M;

   /* NV12 1920×1080 decoder: uv 落在 RowPitch×aligned_height（1088），
    * 不等于暂存口径的 RowPitch×Height（1080）——映射起点用对齐高度。 */
   vfmtComputeLayout(info, 1920, 1080, 1, 1, &L);
   vfmtGetMapInfo(info, &L, 0, &M);
   CHECK(L.aligned_height == 1088);
   CHECK(M.uv_offset == 2048ULL * 1088);          /* 2228224 */
   CHECK(M.uv_offset != 2048ULL * 1080);          /* 与 staging 口径不同 */
   CHECK(M.depth_pitch == 3342336);

   /* NV12 decoder array_size=2, slice 1: base = array_stride, uv = base + 2228224 */
   vfmtComputeLayout(info, 1920, 1080, 2, 1, &L);
   vfmtGetMapInfo(info, &L, 1, &M);
   CHECK(L.array_stride == 3342336);
   CHECK(M.data_offset == 3342336ULL);
   CHECK(M.uv_offset == 3342336ULL + 2048ULL * 1088);

   /* P010 1920×1080 staging: row_pitch=3840, uv = RowPitch×Height = 4147200 */
   const struct VfmtInfo *p010 = vfmtGetInfo(DXGIF_P010);
   struct VfmtLayout P;
   vfmtComputeLayout(p010, 1920, 1080, 1, 0, &P);
   CHECK(P.row_pitch == 3840);
   CHECK(P.plane_offset[1] == 3840ULL * 1080);
   vfmtGetMapInfo(p010, &P, 0, &M);
   CHECK(M.row_pitch == 3840);
   CHECK(M.uv_offset == 3840ULL * 1080);          /* 4147200 */
   CHECK(M.depth_pitch == align4096(3840ULL * 1080 + 3840ULL * 540));
}

/* 初始数据的一个平面读到的最后一个字节之后的偏移：用来核对读取不越过调用方
 * 的缓冲。 */
static uint64_t init_plane_end(const struct VfmtInitPlane *ip, uint32_t src_pitch)
{
   return ip->offset + (uint64_t)(ip->rows - 1) * src_pitch + ip->row_bytes;
}

/* 初始数据的源排法：NV12 64×64。SysMemPitch 64、缓冲 6,144 字节是视频处理器
 * 探针的输入纹理（开发板实测：这份输入在 ARM64 与 x86 上使进程以 0xC0000005
 * 退出）。分配的行距是 256，按它找色度会从偏移 16,384 起读。 */
static void test_init_data_nv12_64x64(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtInitPlane y, uv;

   CHECK(vfmtInitialDataPlane(info, 64, 64, 64, 0, &y) == VFMT_INIT_OK);
   CHECK(y.offset == 0);
   CHECK(y.rows == 64);
   CHECK(y.row_bytes == 64);

   CHECK(vfmtInitialDataPlane(info, 64, 64, 64, 1, &uv) == VFMT_INIT_OK);
   CHECK(uv.offset == 4096);
   CHECK(uv.rows == 32);
   CHECK(uv.row_bytes == 64);
   /* 色度的最后一个字节正好是缓冲的最后一个字节。 */
   CHECK(init_plane_end(&uv, 64) == 6144);

   /* 分配的行距与调用方的行距不同：色度偏移跟调用方走。 */
   struct VfmtLayout L;
   vfmtComputeLayout(info, 64, 64, 1, 0, &L);
   CHECK(L.row_pitch == 256);
   CHECK(L.plane_offset[1] == 16384);
   CHECK(uv.offset != L.plane_offset[1]);

   /* SysMemPitch 大于一行的字节数：偏移按 SysMemPitch，每行仍只取 64 字节。 */
   CHECK(vfmtInitialDataPlane(info, 64, 64, 256, 1, &uv) == VFMT_INIT_OK);
   CHECK(uv.offset == 16384);
   CHECK(uv.rows == 32);
   CHECK(uv.row_bytes == 64);
   CHECK(init_plane_end(&uv, 256) == 256ULL * 64 + 256ULL * 31 + 64);

   CHECK(vfmtInitialDataPlane(info, 64, 64, 320, 1, &uv) == VFMT_INIT_OK);
   CHECK(uv.offset == 20480);
   CHECK(uv.rows == 32);
   CHECK(uv.row_bytes == 64);
   CHECK(init_plane_end(&uv, 320) <= 320ULL * 64 * 3 / 2);
}

/* 1920×1080 带 BIND_DECODER：分配的高度对齐到 1,088，源仍是 1,080 行亮度与
 * 540 行色度。 */
static void test_init_data_nv12_1920x1080_decoder(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout L;
   vfmtComputeLayout(info, 1920, 1080, 1, 1, &L);
   CHECK(L.aligned_height == 1088);

   static const uint32_t pitches[] = { 1920, 2048 };
   for (unsigned i = 0; i < 2; i++) {
      const uint32_t pitch = pitches[i];
      struct VfmtInitPlane y, uv;
      CHECK(vfmtInitialDataPlane(info, 1920, 1080, pitch, 0, &y) == VFMT_INIT_OK);
      CHECK(y.offset == 0);
      CHECK(y.rows == 1080);
      CHECK(y.rows != L.aligned_height);
      CHECK(y.row_bytes == 1920);

      CHECK(vfmtInitialDataPlane(info, 1920, 1080, pitch, 1, &uv) == VFMT_INIT_OK);
      CHECK(uv.offset == (uint64_t)pitch * 1080);
      CHECK(uv.offset != (uint64_t)pitch * L.aligned_height);
      CHECK(uv.rows == 540);
      CHECK(uv.rows != L.aligned_height / 2);
      CHECK(uv.row_bytes == 1920);
      CHECK(init_plane_end(&uv, pitch) <= (uint64_t)pitch * 1080 * 3 / 2);
   }
}

static void test_init_data_p010_and_packed(void)
{
   struct VfmtInitPlane ip;

   /* P010 1920×1080：两个平面每行都是 3,840 字节。 */
   const struct VfmtInfo *p010 = vfmtGetInfo(DXGIF_P010);
   CHECK(vfmtInitialDataPlane(p010, 1920, 1080, 3840, 0, &ip) == VFMT_INIT_OK);
   CHECK(ip.offset == 0 && ip.rows == 1080 && ip.row_bytes == 3840);
   CHECK(vfmtInitialDataPlane(p010, 1920, 1080, 3840, 1, &ip) == VFMT_INIT_OK);
   CHECK(ip.offset == 3840ULL * 1080);
   CHECK(ip.rows == 540);
   CHECK(ip.row_bytes == 3840);
   CHECK(init_plane_end(&ip, 3840) == 3840ULL * 1080 * 3 / 2);
   /* 放不下一行的 SysMemPitch 被拒绝，色度平面同样按亮度的行宽判。 */
   CHECK(vfmtInitialDataPlane(p010, 1920, 1080, 3839, 0, &ip) == VFMT_INIT_BAD_PITCH);
   CHECK(vfmtInitialDataPlane(p010, 1920, 1080, 3839, 1, &ip) == VFMT_INIT_BAD_PITCH);

   /* YUY2 64×64：一个平面，每行 64 × 2 = 128 字节。 */
   const struct VfmtInfo *yuy2 = vfmtGetInfo(DXGIF_YUY2);
   CHECK(vfmtInitialDataPlane(yuy2, 64, 64, 128, 0, &ip) == VFMT_INIT_OK);
   CHECK(ip.offset == 0 && ip.rows == 64 && ip.row_bytes == 128);
   CHECK(init_plane_end(&ip, 128) == 128ULL * 64);
   CHECK(vfmtInitialDataPlane(yuy2, 64, 64, 128, 1, &ip) == VFMT_INIT_BAD_PLANE);
   CHECK(vfmtInitialDataPlane(yuy2, 64, 64, 127, 0, &ip) == VFMT_INIT_BAD_PITCH);

   /* AYUV 64×64：一个平面，每行 64 × 4 = 256 字节。 */
   const struct VfmtInfo *ayuv = vfmtGetInfo(DXGIF_AYUV);
   CHECK(vfmtInitialDataPlane(ayuv, 64, 64, 256, 0, &ip) == VFMT_INIT_OK);
   CHECK(ip.offset == 0 && ip.rows == 64 && ip.row_bytes == 256);
   CHECK(vfmtInitialDataPlane(ayuv, 64, 64, 256, 1, &ip) == VFMT_INIT_BAD_PLANE);
   CHECK(vfmtInitialDataPlane(ayuv, 64, 64, 255, 0, &ip) == VFMT_INIT_BAD_PITCH);
}

static void test_init_data_rejects(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtInitPlane ip;

   /* SysMemPitch 为 0（调用方没有填）与 63（比一行少一个字节）。 */
   for (uint32_t plane = 0; plane < 2; plane++) {
      CHECK(vfmtInitialDataPlane(info, 64, 64, 0, plane, &ip) == VFMT_INIT_BAD_PITCH);
      CHECK(ip.offset == 0 && ip.rows == 0 && ip.row_bytes == 0);
      CHECK(vfmtInitialDataPlane(info, 64, 64, 63, plane, &ip) == VFMT_INIT_BAD_PITCH);
   }
   CHECK(vfmtInitialDataPlane(info, 64, 64, 64, 2, &ip) == VFMT_INIT_BAD_PLANE);

   CHECK(strcmp(vfmtInitVerdictField(VFMT_INIT_BAD_PITCH), "SysMemPitch") == 0);
   CHECK(strcmp(vfmtInitVerdictField(VFMT_INIT_BAD_PLANE), "plane") == 0);
   CHECK(strcmp(vfmtInitVerdictField(VFMT_INIT_OK), "none") == 0);
}

/* 开发板实测的四个解码表面布局（宽高与层数取自开发板日志里的分配；尺寸按
 * 按 64 行对齐重算：开发板当时的 16 行对齐给出 114688、6684672、368640、
 * 1474560，64 行对齐把 144、240 两行抬高到 192、256，故 176×144、320×240
 * 三组的层大小变大；1920×1080 的 align(1080,16) 与 align(1080,64) 同为
 * 1088，尺寸不变）。 */
static void test_board_decoder_surface_sizes(void)
{
   static const struct {
      uint32_t width, height, array_size;
      uint64_t size;
   } board[] = {
      {  176,  144, 2,  147456 },
      { 1920, 1080, 2, 6684672 },
      {  320,  240, 2,  393216 },
      {  320,  240, 8, 1572864 },
   };
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   for (unsigned i = 0; i < sizeof board / sizeof board[0]; i++) {
      struct VfmtLayout L;
      vfmtComputeLayout(info, board[i].width, board[i].height,
                        board[i].array_size, 1, &L);
      CHECK(L.total_size == board[i].size);
   }
}

/* 逻辑高度与对齐高度分开：320×240 单层 NV12 的共享解码表面（开发板实测：
 * 打开方日志 fmt=103 320x240 array=1 pitch=512 size=196608；同尺寸的暂存纹理
 * 与它做整份拷贝时，两边亮度别名的 height0 一个是 256、一个是 240，断言中止）。
 * 建方与打开方都用私有数据里的同一组值（宽 320、高 240、带 BIND_DECODER）算
 * 布局与别名尺寸，所以这里算一遍就是两边各自得到的结果。 */
static void test_logical_and_aligned_height_320x240(void)
{
   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout D, S;
   uint32_t w = 0, h = 0;

   /* 带 BIND_DECODER：布局按对齐高度 256，每层 512 × 256 × 1.5 = 196,608。 */
   vfmtComputeLayout(info, 320, 240, 1, 1, &D);
   CHECK(D.row_pitch == 512);
   CHECK(D.aligned_height == 256);
   CHECK(D.plane_offset[1] == 512ULL * 256);
   CHECK(D.slice_size == 196608);
   CHECK(D.total_size == 196608);

   /* 别名的尺寸按逻辑高度 240：亮度 320×240，色度 160×120。 */
   CHECK(vfmtPlaneExtent(info, 320, 240, 0, &w, &h) == 1);
   CHECK(w == 320 && h == 240);
   CHECK(h != D.aligned_height);
   CHECK(vfmtPlaneExtent(info, 320, 240, 1, &w, &h) == 1);
   CHECK(w == 160 && h == 120);

   /* 别名的最后一行在本平面之内：亮度不越过色度起点，色度不越过层的末尾。 */
   CHECK(D.row_pitch * 240 <= D.plane_offset[1]);
   CHECK(D.plane_offset[1] + D.row_pitch * 120 <= D.slice_size);

   /* 同尺寸的暂存纹理：布局不同（512 × 240 × 1.5 = 184,320），别名尺寸相同，
    * 整份拷贝的两边因此对得上。 */
   vfmtComputeLayout(info, 320, 240, 1, 0, &S);
   CHECK(S.aligned_height == 240);
   CHECK(S.total_size == 184320);
   CHECK(S.plane_offset[1] != D.plane_offset[1]);
   CHECK(vfmtPlaneExtent(info, 320, 240, 0, &w, &h) == 1 && h == 240);

   /* 两层的 176×144（开发板实测：建方日志 size=147456）：每层 256 × 192 × 1.5，
    * 别名 176×144 与 88×72。 */
   vfmtComputeLayout(info, 176, 144, 2, 1, &D);
   CHECK(D.aligned_height == 192);
   CHECK(D.total_size == 147456);
   CHECK(vfmtPlaneExtent(info, 176, 144, 0, &w, &h) == 1 && w == 176 && h == 144);
   CHECK(vfmtPlaneExtent(info, 176, 144, 1, &w, &h) == 1 && w == 88 && h == 72);

   /* 1920×1080：对齐高度 1,088，别名 1,080 与 540。 */
   CHECK(vfmtPlaneExtent(info, 1920, 1080, 0, &w, &h) == 1 && h == 1080);
   CHECK(vfmtPlaneExtent(info, 1920, 1080, 1, &w, &h) == 1 && w == 960 && h == 540);

   /* 打包格式只有平面 0：YUY2 的元素宽是一半，AYUV 不减半；平面 1 被拒绝。 */
   const struct VfmtInfo *yuy2 = vfmtGetInfo(DXGIF_YUY2);
   CHECK(vfmtPlaneExtent(yuy2, 64, 64, 0, &w, &h) == 1 && w == 32 && h == 64);
   CHECK(vfmtPlaneExtent(yuy2, 64, 64, 1, &w, &h) == 0 && w == 0 && h == 0);
   const struct VfmtInfo *ayuv = vfmtGetInfo(DXGIF_AYUV);
   CHECK(vfmtPlaneExtent(ayuv, 64, 64, 0, &w, &h) == 1 && w == 64 && h == 64);
   CHECK(vfmtPlaneExtent(info, 320, 240, 2, &w, &h) == 0 && w == 0 && h == 0);
}

/* 共享 NV12 与 P010 的两平面布局：与内核 test/hosttest_core.c 的"NV12 与 P010
 * 两平面布局"一表逐行相同（主仓库 driver/surfdesc.h 的 RkgSurfYuvLayout）。本驱动
 * 建资源时把 vfmtComputeLayout 的行距写进 RKG_SURF_PRIV.Pitch，内核按它与
 * BIND_DECODER 位算色度起点与总长；两端算出的色度起点、行距、紧凑行距与总长必须
 * 一致，层大小（按 4 KiB 取整）等于内核表的分配大小。带 BIND_DECODER 的 P010 的
 * 总长含紧凑区。开发板上还没有记下 NV12 与 P010 的 RKG_SURF_PRIV 原值，BindFlags
 * 另按 SDK 输入 0 与全 1。 */
static void test_shared_nv12_layout_matches_kernel(void)
{
   static const struct {
      uint32_t fmt, w, h, bind, pitch, aligned_h;
      uint64_t chroma, compact, total, alloc;
   } nv[] = {
      { 103u, 1920u, 1080u, 0x28u,  2048u, 1080u, 2211840ull, 0u, 3317760ull, 3317760ull },
      { 103u, 1920u, 1080u, 0x208u, 2048u, 1088u, 2228224ull, 0u, 3342336ull, 3342336ull },
      { 103u, 1280u, 720u,  0x28u,  1280u, 720u,  921600ull,  0u, 1382400ull, 1384448ull },
      { 103u, 3840u, 2160u, 0x200u, 3840u, 2176u, 8355840ull, 0u, 12533760ull, 12533760ull },
      { 103u, 64u,   64u,   0u,     256u,  64u,   16384ull,   0u, 24576ull,   24576ull },
      { 103u, 352u,  288u,  0x200u, 512u,  320u,  163840ull,  0u, 245760ull,  245760ull },
      { 103u, 640u,  360u,  0xFFFFFFFFu, 768u, 384u, 294912ull, 0u, 442368ull, 442368ull },
      { 104u, 1920u, 1080u, 0x28u,  3840u, 1080u, 4147200ull, 0u,    6220800ull,  6221824ull },
      { 104u, 1920u, 1080u, 0x208u, 3840u, 1088u, 4177920ull, 2560u, 10444800ull, 10444800ull },
      { 104u, 1280u, 720u,  0x28u,  2560u, 720u,  1843200ull, 0u,    2764800ull,  2764800ull },
      { 104u, 3840u, 2160u, 0x200u, 7680u, 2176u, 16711680ull, 4864u, 40943616ull, 40943616ull },
      { 104u, 64u,   64u,   0u,     256u,  64u,   16384ull,   0u,    24576ull,    24576ull },
      { 104u, 352u,  288u,  0x200u, 768u,  320u,  245760ull,  512u,  614400ull,   614400ull },
      { 104u, 640u,  360u,  0xFFFFFFFFu, 1280u, 384u, 491520ull, 1024u, 1327104ull, 1327104ull },
   };
   for (size_t i = 0; i < sizeof nv / sizeof nv[0]; ++i) {
      const struct VfmtInfo *info = vfmtGetInfo(nv[i].fmt);
      struct VfmtLayout L;
      const int decoder = (nv[i].bind & 0x200u) != 0u;
      vfmtComputeLayout(info, nv[i].w, nv[i].h, 1, decoder, &L);
      CHECK(L.row_pitch == nv[i].pitch);
      CHECK(L.aligned_height == nv[i].aligned_h);
      CHECK(L.plane_offset[1] == nv[i].chroma);
      CHECK(L.compact_pitch == nv[i].compact);
      const uint64_t end = L.compact_pitch != 0
         ? L.compact_offset[1] + L.compact_pitch * (L.aligned_height / 2)
         : L.plane_offset[1] + L.row_pitch * (L.aligned_height / 2);
      CHECK(end == nv[i].total);
      CHECK(L.slice_size == nv[i].alloc);
      /* 创建方写的就是本驱动的行距：按它重排时布局不变。 */
      struct VfmtLayout K = L;
      CHECK(vfmtLayoutWithPitch(info, nv[i].w, 1, nv[i].pitch, &K) == 1);
      CHECK(memcmp(&K, &L, sizeof K) == 0);
   }

   /* P010 解码表面按别的行距打开（1920 宽按 4096 字节建）：两个 P010 平面随行距，
    * 紧凑区的行距不变、接在新的色度平面之后。 */
   {
      const struct VfmtInfo *p010 = vfmtGetInfo(DXGIF_P010);
      struct VfmtLayout P;
      vfmtComputeLayout(p010, 1920, 1080, 1, 1, &P);
      CHECK(vfmtLayoutWithPitch(p010, 1920, 1, 4096, &P) == 1);
      CHECK(P.row_pitch == 4096 && P.aligned_height == 1088);
      CHECK(P.plane_offset[1] == 4096ull * 1088ull);
      CHECK(P.compact_pitch == 2560);
      CHECK(P.compact_offset[0] == 4096ull * 1088ull * 3ull / 2ull);
      CHECK(P.compact_offset[1] == P.compact_offset[0] + 2560ull * 1088ull);
      CHECK(P.slice_size == align4096(P.compact_offset[1] + 2560ull * 544ull));
      /* P010 一行亮度 3840 字节：小于它的行距拒绝。 */
      vfmtComputeLayout(p010, 1920, 1080, 1, 1, &P);
      CHECK(vfmtLayoutWithPitch(p010, 1920, 1, 2048, &P) == 0);
   }

   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);

   /* 创建方的行距不同（1920 宽按 1920 字节建）：色度起点随行距，对齐高度不变。 */
   struct VfmtLayout L;
   vfmtComputeLayout(info, 1920, 1080, 1, 0, &L);
   CHECK(vfmtLayoutWithPitch(info, 1920, 1, 1920, &L) == 1);
   CHECK(L.row_pitch == 1920 && L.aligned_height == 1080);
   CHECK(L.plane_offset[1] == 1920ull * 1080ull);
   CHECK(L.slice_size == align4096(1920ull * 1080ull * 3ull / 2ull));
   CHECK(L.total_size == L.slice_size && L.array_stride == 0);
   /* 行距小于一行亮度或不是 16 的倍数：拒绝，布局不动。 */
   vfmtComputeLayout(info, 1920, 1080, 1, 0, &L);
   struct VfmtLayout before = L;
   CHECK(vfmtLayoutWithPitch(info, 1920, 1, 1918, &L) == 0);
   CHECK(vfmtLayoutWithPitch(info, 1920, 1, 1928 + 4, &L) == 0);
   CHECK(vfmtLayoutWithPitch(info, 1920, 1, 0, &L) == 0);
   CHECK(memcmp(&before, &L, sizeof L) == 0);
   /* 纹理数组按新行距重算层距与总大小。 */
   vfmtComputeLayout(info, 1920, 1080, 4, 1, &L);
   CHECK(vfmtLayoutWithPitch(info, 1920, 4, 1920, &L) == 1);
   CHECK(L.array_stride == align4096(1920ull * 1088ull * 3ull / 2ull));
   CHECK(L.total_size == L.array_stride * 4ull);
   /* 打包格式（YUY2）只有平面 0：平面 1 偏移恒 0。 */
   const struct VfmtInfo *yuy2 = vfmtGetInfo(DXGIF_YUY2);
   vfmtComputeLayout(yuy2, 64, 64, 1, 0, &L);
   CHECK(vfmtLayoutWithPitch(yuy2, 64, 1, 512, &L) == 1);
   CHECK(L.row_pitch == 512 && L.plane_offset[1] == 0 && L.slice_size == align4096(512ull * 64ull));
}

/* 枚举值逐个与 SDK 的 dxgiformat.h 对照：视图兼容表按运行时交来的真实 DXGI 值
 * 查，枚举写错的那一项永远匹配不上（P010 的 R16 系列视图曾因此全部被拒）。 */
static void test_dxgi_values_match_sdk(void)
{
   CHECK((unsigned)DXGIF_R8G8_B8G8_UNORM == (unsigned)DXGI_FORMAT_R8G8_B8G8_UNORM);
   CHECK((unsigned)DXGIF_R8G8B8A8_UNORM == (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK((unsigned)DXGIF_R8G8B8A8_UINT == (unsigned)DXGI_FORMAT_R8G8B8A8_UINT);
   CHECK((unsigned)DXGIF_R32_UINT == (unsigned)DXGI_FORMAT_R32_UINT);
   CHECK((unsigned)DXGIF_R8_UNORM == (unsigned)DXGI_FORMAT_R8_UNORM);
   CHECK((unsigned)DXGIF_R8_UINT == (unsigned)DXGI_FORMAT_R8_UINT);
   CHECK((unsigned)DXGIF_R8G8_UNORM == (unsigned)DXGI_FORMAT_R8G8_UNORM);
   CHECK((unsigned)DXGIF_R8G8_UINT == (unsigned)DXGI_FORMAT_R8G8_UINT);
   CHECK((unsigned)DXGIF_R16_UNORM == (unsigned)DXGI_FORMAT_R16_UNORM);
   CHECK((unsigned)DXGIF_R16_UINT == (unsigned)DXGI_FORMAT_R16_UINT);
   CHECK((unsigned)DXGIF_R16G16_UNORM == (unsigned)DXGI_FORMAT_R16G16_UNORM);
   CHECK((unsigned)DXGIF_R16G16_UINT == (unsigned)DXGI_FORMAT_R16G16_UINT);
   CHECK((unsigned)DXGIF_NV12 == (unsigned)DXGI_FORMAT_NV12);
   CHECK((unsigned)DXGIF_P010 == (unsigned)DXGI_FORMAT_P010);
   CHECK((unsigned)DXGIF_YUY2 == (unsigned)DXGI_FORMAT_YUY2);
   CHECK((unsigned)DXGIF_AYUV == (unsigned)DXGI_FORMAT_AYUV);

   /* 按 SDK 的值查表：P010 的四种 SRV/RTV 视图、NV12 的两种 UINT 视图与 YUY2 的
    * R8G8_B8G8 视图都能查到。 */
   CHECK(vfmtFindView(DXGI_FORMAT_P010, DXGI_FORMAT_R16_UNORM) != NULL);
   CHECK(vfmtFindView(DXGI_FORMAT_P010, DXGI_FORMAT_R16_UINT) != NULL);
   CHECK(vfmtFindView(DXGI_FORMAT_P010, DXGI_FORMAT_R16G16_UNORM) != NULL);
   CHECK(vfmtFindView(DXGI_FORMAT_P010, DXGI_FORMAT_R16G16_UINT) != NULL);
   CHECK(vfmtFindView(DXGI_FORMAT_NV12, DXGI_FORMAT_R8_UINT) != NULL);
   CHECK(vfmtFindView(DXGI_FORMAT_NV12, DXGI_FORMAT_R8G8_UINT) != NULL);
   CHECK(vfmtFindView(DXGI_FORMAT_YUY2, DXGI_FORMAT_R8G8_B8G8_UNORM) != NULL);
   /* 写错时的那几个值（BC1_TYPELESS、R8_SNORM 等）不在表里。 */
   CHECK(vfmtFindView(DXGI_FORMAT_P010, DXGI_FORMAT_BC1_UNORM_SRGB) == NULL);
   CHECK(vfmtFindView(DXGI_FORMAT_NV12, DXGI_FORMAT_R8_SNORM) == NULL);
}

/* 像素框到纹素框：YUY2 的平面一个纹素是一对像素，x 与宽减半；NV12 色度半宽
 * 半高；AYUV 不变。拷贝与上传都按这个结果寻址别名。 */
static void test_plane_box(void)
{
   struct VfmtCopyBox planes[2];
   struct VfmtReject rej;
   const struct VfmtInfo *yuy2 = vfmtGetInfo(DXGIF_YUY2);
   struct VfmtCopyBox px = {10, 3, 100, 51};
   CHECK(vfmtSplitCopyBox(yuy2, &px, 1920, 1080, planes, &rej) == 1);
   CHECK(planes[0].x == 5 && planes[0].y == 3 && planes[0].w == 50 &&
         planes[0].h == 51);
   /* 整份 1920 宽的 YUY2：纹素框 960 宽，不超出 960 宽的别名。 */
   struct VfmtCopyBox whole = {0, 0, 1920, 1080};
   CHECK(vfmtSplitCopyBox(yuy2, &whole, 1920, 1080, planes, &rej) == 1);
   CHECK(planes[0].w == 960 && planes[0].h == 1080);

   const struct VfmtInfo *nv12 = vfmtGetInfo(DXGIF_NV12);
   struct VfmtCopyBox b = {10, 20, 100, 80};
   CHECK(vfmtSplitCopyBox(nv12, &b, 1920, 1080, planes, &rej) == 2);
   CHECK(planes[0].x == 10 && planes[0].w == 100);
   CHECK(planes[1].x == 5 && planes[1].y == 10 && planes[1].w == 50 &&
         planes[1].h == 40);

   const struct VfmtInfo *ayuv = vfmtGetInfo(DXGIF_AYUV);
   struct VfmtCopyBox a = {11, 7, 33, 9};
   CHECK(vfmtSplitCopyBox(ayuv, &a, 1920, 1080, planes, &rej) == 1);
   CHECK(planes[0].x == 11 && planes[0].w == 33);

   /* 向外取整（ClearView）：YUY2 像素 3..8 落在纹素 1..4（含像素对 2-3 与
    * 8-9），共 4 个纹素。 */
   struct VfmtCopyBox c = {3, 0, 6, 1};
   const struct VfmtCopyBox t = vfmtPlaneBoxOutward(yuy2, 0, &c);
   CHECK(t.x == 1 && t.w == 4);
   /* NV12 色度：像素 1..4（宽 4）→ 色度 0..2（向外取整为 0..3，宽 3）。 */
   struct VfmtCopyBox d = {1, 1, 4, 4};
   const struct VfmtCopyBox u = vfmtPlaneBoxOutward(nv12, 1, &d);
   CHECK(u.x == 0 && u.w == 3 && u.y == 0 && u.h == 3);
}

/* 上传的源只含框内的数据：NV12 64×32 的框、RowPitch 128，色度起点在
 * 128 × 32（框高），不是 128 × 资源高；YUY2 每行 64 像素 = 128 字节。 */
static void test_upload_plane(void)
{
   const struct VfmtInfo *nv12 = vfmtGetInfo(DXGIF_NV12);
   struct VfmtCopyBox box = {16, 8, 64, 32};
   struct VfmtInitPlane ip;
   CHECK(vfmtUploadPlane(nv12, &box, 128, 0, &ip) == VFMT_INIT_OK);
   CHECK(ip.offset == 0 && ip.rows == 32 && ip.row_bytes == 64);
   CHECK(vfmtUploadPlane(nv12, &box, 128, 1, &ip) == VFMT_INIT_OK);
   CHECK(ip.offset == 128ull * 32 && ip.rows == 16 && ip.row_bytes == 64);
   /* 行距不够一行：拒绝，不读出缓冲。 */
   CHECK(vfmtUploadPlane(nv12, &box, 63, 0, &ip) == VFMT_INIT_BAD_PITCH);

   const struct VfmtInfo *yuy2 = vfmtGetInfo(DXGIF_YUY2);
   struct VfmtCopyBox ybox = {0, 0, 64, 4};
   CHECK(vfmtUploadPlane(yuy2, &ybox, 128, 0, &ip) == VFMT_INIT_OK);
   CHECK(ip.offset == 0 && ip.rows == 4 && ip.row_bytes == 128);
}

/* 两条布局入口共用一条公式：按自己的行距重排时布局逐项不变；按别的行距重排
 * 与"以那个行距自算"一致（解码 P010 的紧凑区接在新色度之后）。 */
static void test_layout_single_formula(void)
{
   const uint32_t fmts[] = { DXGIF_NV12, DXGIF_P010, DXGIF_YUY2, DXGIF_AYUV };
   for (unsigned f = 0; f < 4; f++) {
      const struct VfmtInfo *info = vfmtGetInfo(fmts[f]);
      for (int dec = 0; dec < 2; dec++) {
         /* VfmtLayout 在 aligned_height 之后有填充字节：四份先清零，复制用
          * memcpy，整块 memcmp 才只比成员 */
         struct VfmtLayout a, b, c, d;
         memset(&a, 0, sizeof a);
         memset(&d, 0, sizeof d);
         vfmtComputeLayout(info, 1920, 1080, 3, dec, &a);
         memcpy(&b, &a, sizeof b);
         CHECK(vfmtLayoutWithPitch(info, 1920, 3, a.row_pitch, &b) == 1);
         CHECK(memcmp(&a, &b, sizeof a) == 0);
         memcpy(&c, &a, sizeof c);
         CHECK(vfmtLayoutWithPitch(info, 1920, 3, a.row_pitch + 256, &c) == 1);
         vfmtFillLayout(info, a.row_pitch + 256, a.aligned_height,
                        a.compact_pitch, 3, &d);
         CHECK(memcmp(&c, &d, sizeof c) == 0);
         CHECK(c.plane_offset[1] ==
               (info->num_planes == 2 ? (a.row_pitch + 256) * a.aligned_height
                                      : 0));
      }
   }
}

/* 可映射纹理即使带 BIND_DECODER 也按 Height 排（vfmtDecoderLayout），映射口径
 * UV = RowPitch × Height 才成立。取值是开发板实测：浏览器播放 1280×720 与
 * 640×360 视频时内核记下的 NV12 共享表面，按解码布局排的是 chroma at f0000 /
 * size 168000 与 chroma at 48000，按 Height 排的是 chroma at e1000 / size 152000
 * 与 chroma at 43800。 */
static void test_cpu_mappable_decoder_layout(void)
{
   CHECK(vfmtDecoderLayout(1, 0) == 1);   /* DEFAULT + BIND_DECODER */
   CHECK(vfmtDecoderLayout(1, 1) == 0);   /* DYNAMIC 或 STAGING + BIND_DECODER */
   CHECK(vfmtDecoderLayout(0, 0) == 0);
   CHECK(vfmtDecoderLayout(0, 1) == 0);

   const struct VfmtInfo *info = vfmtGetInfo(DXGIF_NV12);
   struct VfmtLayout L;
   struct VfmtMapInfo M;

   vfmtComputeLayout(info, 1280, 720, 1, vfmtDecoderLayout(1, 0), &L);
   CHECK(L.aligned_height == 768);
   CHECK(L.plane_offset[1] == 0xF0000);
   CHECK(L.total_size == 0x168000);

   vfmtComputeLayout(info, 1280, 720, 1, vfmtDecoderLayout(1, 1), &L);
   vfmtGetMapInfo(info, &L, 0, &M);
   CHECK(L.aligned_height == 720);
   CHECK(L.plane_offset[1] == 0xE1000);
   CHECK(L.total_size == 0x152000);
   CHECK(M.row_pitch == 1280);
   CHECK(M.uv_offset == 1280ULL * 720);   /* RowPitch × Height */

   vfmtComputeLayout(info, 640, 360, 1, vfmtDecoderLayout(1, 0), &L);
   CHECK(L.row_pitch == 768);
   CHECK(L.plane_offset[1] == 0x48000);
   vfmtComputeLayout(info, 640, 360, 1, vfmtDecoderLayout(1, 1), &L);
   CHECK(L.plane_offset[1] == 0x43800);

   /* P010 可映射时没有紧凑区（紧凑区只给解码单元写）。 */
   const struct VfmtInfo *p010 = vfmtGetInfo(DXGIF_P010);
   vfmtComputeLayout(p010, 1280, 720, 1, vfmtDecoderLayout(1, 1), &L);
   CHECK(L.compact_pitch == 0);
   CHECK(L.plane_offset[1] == 2560ULL * 720);
}

/* D3D12 视频纹理的布局：七种尺寸、单层与三层，逐项与脚本
 * 相同。脚本算的是同一份公式的
 * 独立实现，用于核对本头没有写错行距、对齐高度与层距。 */
static void test_d3d12_layout_table(void)
{
   static const struct {
      uint32_t dxgi;
      uint32_t width;
      uint32_t height;
      uint64_t row_pitch;
      uint32_t aligned_height;
      uint64_t plane1_offset;
      uint64_t slice_size;
   } cases[] = {
      {DXGIF_NV12, 64, 64, 256, 64, 16384, 24576},
      {DXGIF_NV12, 176, 144, 256, 192, 49152, 73728},
      {DXGIF_NV12, 320, 240, 512, 256, 131072, 196608},
      {DXGIF_NV12, 1280, 720, 1280, 768, 983040, 1474560},
      {DXGIF_NV12, 1920, 1080, 2048, 1088, 2228224, 3342336},
      {DXGIF_NV12, 3840, 2160, 3840, 2176, 8355840, 12533760},
      {DXGIF_NV12, 4096, 2304, 4096, 2304, 9437184, 14155776},
      {DXGIF_P010, 64, 64, 256, 64, 16384, 24576},
      {DXGIF_P010, 176, 144, 512, 192, 98304, 147456},
      {DXGIF_P010, 320, 240, 768, 256, 196608, 294912},
      {DXGIF_P010, 1280, 720, 2560, 768, 1966080, 2949120},
      {DXGIF_P010, 1920, 1080, 3840, 1088, 4177920, 6266880},
      {DXGIF_P010, 3840, 2160, 7680, 2176, 16711680, 25067520},
      {DXGIF_P010, 4096, 2304, 8192, 2304, 18874368, 28311552},
   };

   for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct VfmtInfo *info = vfmtGetInfo(cases[i].dxgi);
      struct VfmtLayout L;

      CHECK(info != NULL);
      if (info == NULL)
         continue;

      /* 单层：层距写 0，总大小就是层大小。 */
      memset(&L, 0x5a, sizeof(L));
      vfmtComputeD3d12Layout(info, cases[i].width, cases[i].height, 1, &L);
      CHECK(L.row_pitch == cases[i].row_pitch);
      CHECK(L.aligned_height == cases[i].aligned_height);
      CHECK(L.slice_size == cases[i].slice_size);
      CHECK(L.plane_offset[0] == 0);
      CHECK(L.plane_offset[1] == cases[i].plane1_offset);
      CHECK(L.array_stride == 0);
      CHECK(L.total_size == cases[i].slice_size);
      /* 紧凑行距与两个紧凑偏移都是 0：D3D12 没有紧凑区。 */
      CHECK(L.compact_pitch == 0);
      CHECK(L.compact_offset[0] == 0);
      CHECK(L.compact_offset[1] == 0);

      /* 三层：层距等于层大小，总大小是层大小的三倍。 */
      vfmtComputeD3d12Layout(info, cases[i].width, cases[i].height, 3, &L);
      CHECK(L.row_pitch == cases[i].row_pitch);
      CHECK(L.aligned_height == cases[i].aligned_height);
      CHECK(L.slice_size == cases[i].slice_size);
      CHECK(L.plane_offset[1] == cases[i].plane1_offset);
      CHECK(L.array_stride == cases[i].slice_size);
      CHECK(L.total_size == cases[i].slice_size * 3);
      CHECK(L.compact_pitch == 0);
   }
}

/* D3D12 布局与 D3D11 解码布局的关系：NV12 两边相同（NV12 没有紧凑区），
 * P010 的 D3D11 解码布局多一块紧凑区，层大小更大。 */
static void test_d3d12_layout_against_decoder_layout(void)
{
   const struct VfmtInfo *nv12 = vfmtGetInfo(DXGIF_NV12);
   const struct VfmtInfo *p010 = vfmtGetInfo(DXGIF_P010);
   struct VfmtLayout d3d12;
   struct VfmtLayout d3d11;

   vfmtComputeD3d12Layout(nv12, 1920, 1080, 1, &d3d12);
   vfmtComputeLayout(nv12, 1920, 1080, 1, 1, &d3d11);
   CHECK(d3d12.row_pitch == d3d11.row_pitch);
   CHECK(d3d12.aligned_height == d3d11.aligned_height);
   CHECK(d3d12.plane_offset[1] == d3d11.plane_offset[1]);
   CHECK(d3d12.slice_size == d3d11.slice_size);
   CHECK(d3d12.total_size == d3d11.total_size);
   CHECK(d3d11.compact_pitch == 0);

   vfmtComputeD3d12Layout(p010, 1920, 1080, 1, &d3d12);
   vfmtComputeLayout(p010, 1920, 1080, 1, 1, &d3d11);
   CHECK(d3d12.slice_size == 6266880);
   CHECK(d3d11.slice_size == 10444800);
   CHECK(d3d11.slice_size > d3d12.slice_size);
   /* 紧凑区是两者唯一的不同：两个平面的排法相同。 */
   CHECK(d3d11.plane_offset[1] == d3d12.plane_offset[1]);
   CHECK(d3d11.aligned_height == d3d12.aligned_height);
   CHECK(d3d11.compact_pitch != 0);
   CHECK(d3d12.compact_pitch == 0);
}

/* 归一化坐标的期望值按三处不同的算式得到，末位会差一点：按 1e-7 比。 */
static int near1(float a, float b) { return fabsf(a - b) <= 1e-7f; }

/* 视频处理器取样坐标的夹取范围：源矩形内缩半个纹素。
 *
 * 解码表面的纹理按对齐高度多排几行（1080 行的内容放在 1088 行的纹理里），源矩形
 * 贴着内容下沿又放大时，最后一个输出像素的取样坐标落在 1079 行与对齐行 1080 之间，
 * 双线性过滤把解码器决定内容的对齐行掺进最后一行的四分之一。夹到源矩形内缩半个
 * 纹素之后，最后一行只取到内容最后一行（1079）的纹素中心。 */
static void test_sample_clamp(void)
{
   /* 内容 1920 × 1080 放在 1920 × 1088 的纹理里，源矩形是整幅内容，输出放大到两倍
    * （2160 行）。源矩形按纹理宽高归一化：下沿 = 1080 / 1088。 */
   const float bottom = 1080.0f / 1088.0f;

   /* 最后一个输出行（第 2159 行）的中心：不夹时是 1079.75 行，落在内容最后一行
    * （1079）与对齐行 1080 之间，对齐行占四分之一的权重。 */
   const float v_last = (2159.5f / 2160.0f) * bottom;
   CHECK(v_last * 1088.0f > 1079.5f);

   /* 夹取范围：上下左右各内缩半个纹素（1920 × 1088 的第一平面）。 */
   const struct VfmtSampleClamp cl = vfmtSampleClampOf(0.0f, 0.0f, 1.0f, bottom,
                                                        1920u, 1088u);
   CHECK(cl.u_lo == 0.5f / 1920.0f);
   CHECK(cl.u_hi == 1919.5f / 1920.0f);
   CHECK(cl.v_lo == 0.5f / 1088.0f);
   CHECK(cl.v_hi == 1079.5f / 1088.0f);

   /* 夹过之后最后一个输出行落在 1079 行的纹素中心：对齐行 1080 一点也取不到。 */
   const float v_clamped = v_last < cl.v_hi ? v_last : cl.v_hi;
   CHECK(v_clamped * 1088.0f == 1079.5f);

   /* 1:1 拷贝（输出 1080 行、与内容同高）不受影响：每个输出行本来就落在纹素中心上，
    * 全在夹取范围之内。 */
   int inside = 0;

   for (int i = 0; i < 1080; i++) {
      const float v = ((float)i + 0.5f) / 1080.0f * bottom;
      if (v >= cl.v_lo && v <= cl.v_hi)
         inside++;
   }
   CHECK(inside == 1080);

   /* 源矩形是内容中间的一块（裁切）：范围跟着源矩形走，不是整幅纹理。 */
   const struct VfmtSampleClamp crop = vfmtSampleClampOf(640.0f / 1920.0f,
                                                         360.0f / 1088.0f,
                                                         1280.0f / 1920.0f,
                                                         720.0f / 1088.0f,
                                                         1920u, 1088u);
   CHECK(near1(crop.u_lo, 640.5f / 1920.0f));
   CHECK(near1(crop.u_hi, 1279.5f / 1920.0f));
   CHECK(near1(crop.v_lo, 360.5f / 1088.0f));
   CHECK(near1(crop.v_hi, 719.5f / 1088.0f));

   /* 源矩形不足一个纹素：上下界交叉，退回源矩形中心的一个点。 */
   const struct VfmtSampleClamp tiny = vfmtSampleClampOf(4.5f / 1920.0f,
                                                         4.5f / 1088.0f,
                                                         5.5f / 1920.0f,
                                                         5.5f / 1088.0f,
                                                         1920u, 1088u);
   CHECK(tiny.u_lo == tiny.u_hi && tiny.u_hi == 5.0f / 1920.0f);
   CHECK(tiny.v_lo == tiny.v_hi && tiny.v_hi == 5.0f / 1088.0f);

   /* 纹理宽高为 0（分量视图还没建成）时给不打夹的整个纹理范围。 */
   const struct VfmtSampleClamp none = vfmtSampleClampOf(0.0f, 0.0f, 1.0f, 1.0f, 0u, 0u);
   CHECK(none.u_lo == 0.0f && none.v_lo == 0.0f);
   CHECK(none.u_hi == 1.0f && none.v_hi == 1.0f);
}

/* 视频处理输出的两处答案（A3.6）：`CheckFormatSupport` 的 VIDEO_PROCESSOR_OUTPUT 位
 * 取自本头的 `format_support_bits`，视频处理器的格式枚举与输出视图校验取自
 * VideoProcessorState.h 的 `FormatSupportBits` 的 kFormatOutput。两处除 YUY2 之外
 * 逐格式相同：
 *   · NV12 两处都是输出；
 *   · P010 与 AYUV 两处都只作输入；
 *   · YUY2 只有 `CheckFormatSupport` 带这一位——它留给 `IDXGIFactoryMedia::
 *     CreateSwapChainForCompositionSurfaceHandle` 的 YUY2 合成交换链（缺这一位时
 *     系统在创建交换链资源前回 E_INVALIDARG，开发板实测），不代表本设备把 YUY2
 *     当视频处理器输出。YUY2 的 packed 4:2:2 写路径没实现，D3D12 视频格式支持
 *     （`vcore_c_vp_format_support_bits`，读的是同一张格式表）同样不收它作输出。
 * 这一条把差异钉在这里：哪天实现了 packed 4:2:2 输出，这一行会红，提醒同时改
 * VideoProcessorState.h 的格式表、绘制路径与两侧文档。 */
static void test_vp_output_bit_consistency(void)
{
   static const struct {
      uint32_t dxgi;
      const char *name;
      int      check_format_support;   /* CheckFormatSupport 带 VIDEO_PROCESSOR_OUTPUT */
      int      vp_table_output;        /* 视频处理的格式表带 kFormatOutput */
   } rows[] = {
      { DXGIF_NV12, "NV12", 1, 1 },
      { DXGIF_P010, "P010", 0, 0 },
      { DXGIF_YUY2, "YUY2", 1, 0 },   /* 只为合成交换链报这一位 */
      { DXGIF_AYUV, "AYUV", 0, 0 },
   };

   for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++) {
      const uint32_t cfs = vfmtCheckFormatSupport(rows[i].dxgi);
      const uint32_t vp = d3d10umd_vidvp::FormatSupportBits(rows[i].dxgi);

      CHECK(((cfs & VID_FMT_SUPPORT_VP_OUTPUT) != 0u) ==
            (rows[i].check_format_support != 0));
      CHECK(((vp & d3d10umd_vidvp::kFormatOutput) != 0u) ==
            (rows[i].vp_table_output != 0));
      /* 除 YUY2 外两处相同；YUY2 差的就是合成交换链那一位。 */
      if (rows[i].dxgi != DXGIF_YUY2) {
         CHECK(((cfs & VID_FMT_SUPPORT_VP_OUTPUT) != 0u) ==
               ((vp & d3d10umd_vidvp::kFormatOutput) != 0u));
      }
   }

   /* 两处的输入位也一致：四格式全是视频处理输入。 */
   for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++) {
      CHECK((vfmtCheckFormatSupport(rows[i].dxgi) & VID_FMT_SUPPORT_VP_INPUT) != 0u);
      CHECK((d3d10umd_vidvp::FormatSupportBits(rows[i].dxgi) &
             d3d10umd_vidvp::kFormatInput) != 0u);
   }
}

int main(void)
{
   test_dxgi_values_match_sdk();
   test_plane_box();
   test_upload_plane();
   test_layout_single_formula();
   test_logical_and_aligned_height_320x240();
   test_nv12_decoder_176x144();
   test_nv12_staging_176x144();
   test_nv12_decoder_1920x1080();
   test_nv12_staging_1920x1080();
   test_yuy2_layout();
   test_ayuv_layout();
   test_p010_layout();
   test_p010_decoder_layout();
   test_odd_dimension_rejected();
   test_size_by_subsample();
   test_open_alloc_size();
   test_view_table();
   test_copy_box_nv12();
   test_copy_box_yuy2();
   test_copy_box_ayuv();
   test_format_support();
   test_yuy2_decoder_bit();
   test_array_layout();
   test_copy_box_extra();
   test_map_info_decoder_and_p010();
   test_init_data_nv12_64x64();
   test_init_data_nv12_1920x1080_decoder();
   test_init_data_p010_and_packed();
   test_init_data_rejects();
   test_board_decoder_surface_sizes();
   test_shared_nv12_layout_matches_kernel();
   test_cpu_mappable_decoder_layout();
   test_d3d12_layout_table();
   test_d3d12_layout_against_decoder_layout();
   test_sample_clamp();
   test_vp_output_bit_consistency();

   printf("VideoFormat: pass=%d fail=%d\n", g_pass, g_fail);
   return g_fail ? 1 : 0;
}
