/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * StereoPrimary_test.cpp -- x64 host 的立体主表面纯逻辑单测。
 *
 * 覆盖：形状与线性扫描格式判定、右视图偏移与分配大小、资源级私有数据全部
 * 字段（含非立体逐字节对照）、打开方立体核对、呈现标志映射、blit 子资源
 * 编号与轮换子资源数。布局与私有数据逐项用驱动里的 RkgS3dSurfCheck（内核
 * 的纯函数，编译进本测试）复核：同一组输入必须答通过。真实输入取开发板
 * 实测的 dwm 交换链 / 主表面形状：1920x1080 B8G8R8A8、行距 7680、
 * BindFlags 0xa8；AFBC-only 输入取 R10G10B10A2_UNORM。
 * 文档：DSP-TOP-S3D
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "StereoPrimary.h"

extern "C" uint32_t RkgS3dSurfCheck(
   uint32_t Width, uint32_t Height, uint32_t Pitch, uint64_t Modifier,
   uint32_t ArraySize, uint32_t Flags, uint64_t RightOffset,
   uint64_t AllocSize, uint32_t *Reason);

static int failures = 0;

#define CHECK(cond) do { \
   if (!(cond)) { \
      ++failures; \
      printf("FAIL %d: %s\n", __LINE__, #cond); \
   } \
} while (0)

using namespace d3d10umd_stereo_primary;

static void
test_shape_and_format(void)
{
   CHECK(ShapeFor(false, DDI_PRIMARY_STEREO, 2, 1, 1) == SHAPE_NOT_STEREO);
   CHECK(ShapeFor(true, 0, 2, 1, 1) == SHAPE_NOT_STEREO);
   CHECK(ShapeFor(true, DDI_PRIMARY_STEREO, 1, 1, 1) == SHAPE_BAD_ARRAY_SIZE);
   CHECK(ShapeFor(true, DDI_PRIMARY_STEREO, 3, 1, 1) == SHAPE_BAD_ARRAY_SIZE);
   CHECK(ShapeFor(true, DDI_PRIMARY_STEREO, 2, 2, 1) == SHAPE_BAD_MIP_LEVELS);
   CHECK(ShapeFor(true, DDI_PRIMARY_STEREO, 2, 1, 4) == SHAPE_BAD_SAMPLES);
   CHECK(ShapeFor(true, DDI_PRIMARY_STEREO, 2, 1, 1) == SHAPE_OK);
   CHECK(ShapeFor(true, DDI_PRIMARY_STEREO | 0x8u, 2, 1, 1) == SHAPE_OK);

   CHECK(LinearScanoutFormatOk(DXGI_FMT_B8G8R8A8_UNORM));
   CHECK(LinearScanoutFormatOk(DXGI_FMT_B8G8R8X8_UNORM));
   CHECK(LinearScanoutFormatOk(DXGI_FMT_R8G8B8A8_UNORM));
   CHECK(LinearScanoutFormatOk(DXGI_FMT_B8G8R8A8_UNORM_SRGB));
   CHECK(LinearScanoutFormatOk(DXGI_FMT_B8G8R8X8_UNORM_SRGB));
   CHECK(LinearScanoutFormatOk(DXGI_FMT_R8G8B8A8_UNORM_SRGB));
   /* AFBC-only：R10G10B10A2 线性不可扫描，立体主表面必须拒绝。 */
   CHECK(!LinearScanoutFormatOk(DXGI_FMT_R10G10B10A2_UNORM));
   CHECK(!LinearScanoutFormatOk(0u));
   CHECK(!LinearScanoutFormatOk(103u));
}

static void
test_layout(void)
{
   struct Row {
      unsigned width;
      unsigned height;
      uint32_t pitch;
      uint64_t view;
      uint32_t right;
      uint64_t allocation;
   };
   static const Row rows[] = {
      { 1920, 1080, 7680,  8294400ull,  8294400u, 16588800ull },
      { 1280,  720, 5120,  3686400ull,  3686400u,  7372800ull },
      { 1366,  768, 5632,  4325376ull,  4325376u,  8650752ull },
      {  100,    3, 1000,     3000ull,     4096u,     8192ull },
   };

   for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
      LayoutStatus st = LAYOUT_ZERO_INPUT;
      const Layout l = LayoutFor(rows[i].width, rows[i].height, rows[i].pitch, &st);
      CHECK(st == LAYOUT_OK);
      CHECK(l.view_size == rows[i].view);
      CHECK(l.right_offset == rows[i].right);
      CHECK(l.allocation_size == rows[i].allocation);
      CHECK((l.right_offset % RIGHT_ALIGN) == 0);
      CHECK(l.right_offset >= l.view_size);
      CHECK(l.right_offset + l.view_size <= l.allocation_size);

      uint32_t reason = 999u;
      const uint32_t ok = RkgS3dSurfCheck(
         rows[i].width, rows[i].height, rows[i].pitch, 0u,
         STEREO_ARRAY_SIZE, RKG_SURF_PRIV_F_STEREO, l.right_offset,
         l.allocation_size, &reason);
      CHECK(ok == 1u);
      CHECK(reason == 0u);
   }

   LayoutStatus st = LAYOUT_OK;
   Layout zero = LayoutFor(64, 0, 256, &st);
   CHECK(st == LAYOUT_ZERO_INPUT);
   CHECK(zero.right_offset == 0);
   zero = LayoutFor(64, 64, 0, &st);
   CHECK(st == LAYOUT_ZERO_INPUT);
}

/* 手工写出的非立体 56 字节期望。这个 helper 只在期望一侧使用；实际值必须
 * 由生产填法 FillSurfPrivBase 生成，避免测试拿自己的临时代码自证。 */
static void
fill_manual_expected_mono(RKG_SURF_PRIV *surf)
{
   memset(surf, 0, sizeof *surf);
   surf->Magic = RKG_SURF_PRIV_MAGIC;
   surf->Version = RKG_SURF_PRIV_VERSION;
   surf->Flags = 0;
   surf->Width = 1920;
   surf->Height = 1080;
   surf->Pitch = 7680;
   surf->Format = DXGI_FMT_B8G8R8A8_UNORM;
   surf->BindFlags = 0xa8u;
   surf->MiscFlags = 0x20000u;
   surf->MipLevels = 1u;
   surf->ArraySize = 1u;
   surf->SampleCount = 1u;
   surf->RightOffset = 0u;
   surf->Modifier = 0u;
}

static void
test_private_data(void)
{
   LayoutStatus st = LAYOUT_ZERO_INPUT;
   const Layout l = LayoutFor(1920, 1080, 7680, &st);
   RKG_SURF_PRIV surf;

   memset(&surf, 0xa5, sizeof surf);
   FillSurfPrivBase(&surf, 1920, 1080, 7680, DXGI_FMT_B8G8R8A8_UNORM,
                    0xa8u, 0x20000u, 1u, 1u, 1u, 0u);
   FillSurfPriv(&surf, l);
   CHECK(surf.Magic == RKG_SURF_PRIV_MAGIC);
   CHECK(surf.Version == RKG_SURF_PRIV_VERSION);
   CHECK(surf.Width == 1920u);
   CHECK(surf.Height == 1080u);
   CHECK(surf.Pitch == 7680u);
   CHECK(surf.Format == DXGI_FMT_B8G8R8A8_UNORM);
   CHECK(surf.BindFlags == 0xa8u);
   CHECK(surf.MiscFlags == 0x20000u);
   CHECK(surf.MipLevels == 1u);
   CHECK(surf.SampleCount == 1u);
   CHECK(surf.Modifier == 0u);
   CHECK(surf.Flags == RKG_SURF_PRIV_F_STEREO);
   CHECK(surf.ArraySize == 2u);
   CHECK(surf.RightOffset == 8294400u);

   uint32_t reason = 999u;
   CHECK(RkgS3dSurfCheck(surf.Width, surf.Height, surf.Pitch, surf.Modifier,
                         surf.ArraySize, surf.Flags, surf.RightOffset,
                         l.allocation_size, &reason) == 1u);
   CHECK(reason == 0u);

   /* 非立体主表面：按开发板实测的 dwm 主表面输入 1920x1080 B8G8R8A8、
    * BindFlags 0xa8、MiscFlags 0x20000（不共享、带主表面描述），全部字段
    * 与起点填法逐字节相同。实际值由生产填法 FillSurfPrivBase 生成；期望
    * 是手工写出的 56 字节结构，不用同一 helper 填两份自证。 */
   RKG_SURF_PRIV mono;
   RKG_SURF_PRIV expected;
   memset(&mono, 0xa5, sizeof mono);
   FillSurfPrivBase(&mono, 1920, 1080, 7680, DXGI_FMT_B8G8R8A8_UNORM,
                    0xa8u, 0x20000u, 1u, 1u, 1u, 0u);
   fill_manual_expected_mono(&expected);
   CHECK(mono.Magic == RKG_SURF_PRIV_MAGIC);
   CHECK(mono.Version == RKG_SURF_PRIV_VERSION);
   CHECK(mono.Flags == 0u);
   CHECK(mono.Width == 1920u);
   CHECK(mono.Height == 1080u);
   CHECK(mono.Pitch == 7680u);
   CHECK(mono.Format == DXGI_FMT_B8G8R8A8_UNORM);
   CHECK(mono.BindFlags == 0xa8u);
   CHECK(mono.MiscFlags == 0x20000u);
   CHECK(mono.MipLevels == 1u);
   CHECK(mono.ArraySize == 1u);
   CHECK(mono.SampleCount == 1u);
   CHECK(mono.RightOffset == 0u);
   CHECK(mono.Reserved == 0u);
   CHECK(mono.Modifier == 0u);
   CHECK(sizeof(mono) == 56u);
   CHECK(memcmp(&mono, &expected, sizeof mono) == 0);
   CHECK(RkgS3dSurfCheck(mono.Width, mono.Height, mono.Pitch, mono.Modifier,
                         mono.ArraySize, mono.Flags, mono.RightOffset,
                         mono.Pitch * (uint64_t)mono.Height, &reason) == 0u);
   CHECK(reason == 1u);
}

static void
test_open_stereo(void)
{
   const uint32_t flags = RKG_SURF_PRIV_F_STEREO;

   CHECK(OpenStereoFor(flags, 0, 2, 1, 1, 7680, 1080, 8294400, 16588800) ==
         OPEN_STEREO_OK);
   CHECK(OpenStereoFor(0, 0, 1, 1, 1, 7680, 1080, 0, 8294400) ==
         OPEN_STEREO_NOT_STEREO);
   CHECK(OpenStereoFor(flags | 2u, 0, 2, 1, 1, 7680, 1080, 8294400, 16588800) ==
         OPEN_STEREO_BAD_FLAGS);
   CHECK(OpenStereoFor(flags, 0x0800000000000051ull, 2, 1, 1, 7680, 1080,
                       8294400, 16588800) == OPEN_STEREO_BAD_MODIFIER);
   CHECK(OpenStereoFor(flags, 0, 1, 1, 1, 7680, 1080, 8294400, 16588800) ==
         OPEN_STEREO_BAD_ARRAY_SIZE);
   CHECK(OpenStereoFor(flags, 0, 2, 2, 1, 7680, 1080, 8294400, 16588800) ==
         OPEN_STEREO_BAD_MIP_LEVELS);
   CHECK(OpenStereoFor(flags, 0, 2, 1, 4, 7680, 1080, 8294400, 16588800) ==
         OPEN_STEREO_BAD_SAMPLES);
   CHECK(OpenStereoFor(flags, 0, 2, 1, 1, 7680, 1080, 8294401, 16588800) ==
         OPEN_STEREO_BAD_ALIGNMENT);
   CHECK(OpenStereoFor(flags, 0, 2, 1, 1, 7680, 1080, 4096, 16588800) ==
         OPEN_STEREO_SMALL_OFFSET);
   CHECK(OpenStereoFor(flags, 0, 2, 1, 1, 7680, 1080, 8294400, 8294400) ==
         OPEN_STEREO_ALLOCATION_SHORT);
}

static void
test_present_flags(void)
{
   static const unsigned combos[] = {
      0u, PRESENT_PREFER_RIGHT, PRESENT_TEMPORARY_MONO,
      PRESENT_PREFER_RIGHT | PRESENT_TEMPORARY_MONO,
   };

   for (unsigned i = 0; i < sizeof combos / sizeof combos[0]; ++i) {
      const unsigned f = combos[i];
      uint32_t expect = KMT_FLIP_STEREO;
      if (f & PRESENT_PREFER_RIGHT)
         expect |= KMT_FLIP_STEREO_PREFER_RIGHT;
      if (f & PRESENT_TEMPORARY_MONO)
         expect |= KMT_FLIP_STEREO_TEMPORARY_MONO;
      CHECK(PresentKmtFlagsFor(true, true, f, 0, false) == expect);
      CHECK((PresentKmtFlagsFor(true, false, f, 0, false) &
             KMT_FLIP_ONLY_STEREO_MASK) == 0u);
   }

   CHECK(PresentKmtFlagsFor(false, true,
                            PRESENT_PREFER_RIGHT | PRESENT_TEMPORARY_MONO,
                            1, false) == 0u);
   CHECK(PresentKmtFlagsFor(true, false, 0u, 0u, false) == 0u);
   CHECK(PresentKmtFlagsFor(true, false, 0u, 1u, false) == KMT_BLT_STEREO_USE_RIGHT);
   CHECK(PresentKmtFlagsFor(true, false, PRESENT_PREFER_RIGHT, 0u, false) ==
         KMT_BLT_STEREO_USE_RIGHT);
   CHECK(PresentKmtFlagsFor(true, false, PRESENT_TEMPORARY_MONO, 0u, false) == 0u);
   CHECK(PresentKmtFlagsFor(true, false, PRESENT_PREFER_RIGHT, 1u, true) == 0u);
   CHECK(KMT_FLIP_STEREO == 0x00020000u);
   CHECK(KMT_FLIP_STEREO_TEMPORARY_MONO == 0x00040000u);
   CHECK(KMT_FLIP_STEREO_PREFER_RIGHT == 0x00080000u);
   CHECK(KMT_BLT_STEREO_USE_RIGHT == 0x00100000u);

   CHECK(FlipPresentCanExpressAllocation(0u, 0u, false));
   CHECK(FlipPresentCanExpressAllocation(0u, 0u, true));
   CHECK(!FlipPresentCanExpressAllocation(1u, 0u, false));
   CHECK(!FlipPresentCanExpressAllocation(0u, 1u, true));
}

static void
test_copy_rules(void)
{
   CHECK(BltSourceSubresourceFor(0u) == 0u);
   CHECK(BltSourceSubresourceFor(1u) == 1u);
   CHECK(RotateSubresourceCount(2u, 1u) == 2u);
   CHECK(RotateSubresourceCount(1u, 1u) == 1u);
}

int
main(void)
{
   test_shape_and_format();
   test_layout();
   test_private_data();
   test_open_stereo();
   test_present_flags();
   test_copy_rules();

   if (failures) {
      printf("d3d10umd_stereo_primary_test: FAIL (%d checks failed)\n", failures);
      return 1;
   }
   printf("d3d10umd_stereo_primary_test: PASS (0 checks failed)\n");
   return 0;
}
