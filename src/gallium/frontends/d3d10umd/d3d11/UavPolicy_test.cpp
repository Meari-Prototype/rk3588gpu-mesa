/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavPolicy_test.cpp --
 *    rk3588gpu-win D11-UAV-BUF：结构化与原始缓冲资源侧判定的 PC 单测。
 *    四组判据：
 *      1. 11.0 的 MiscFlags 按 WDK 头逐位输入一遍（含 10.x 已转发的位、
 *         D11-UAV-BUF 新增的三位与 WDDM 3.2 的 NO_SHADER_ACCESS），核收下与
 *         拒绝的分界只动了本次该动的位。
 *      2. ByteStride 0、4、16、2048 与非 4 的倍数；非 buffer 维度的非 0 步长。
 *      3. SRV 原始 / 结构化视图折算成 R32_UINT 字下标：用探针 fl11probe 的实际
 *         输入（结构化 8 元素 × 步长 16、原始 8 字；UAV 用例的 128 元素 × 16）
 *         与 ~0u（到缓冲末尾）各核一遍。
 *      4. 受保护内容的四位（位值之和 0x00051800）：四位各在拒绝集里，且
 *         CreateResource11 的拒绝行按它与被拒的位有无交集加最终原因。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_policy；只
 *    #include 前端目录里的 UavPolicy.h，不链别的库。
 * 文档：D11-UAV-BUF
 */

#include "UavPolicy.h"

#include <stdio.h>

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

int
main(void)
{
   using namespace d3d10umd_uav;

   /* 1. MiscFlags 逐位。底稿是 buffer 维度、ByteStride=0 的普通资源。
    *    收下：AUTO_GEN_MIP_MAP / SHARED / DISCARD_ON_PRESENT /
    *    DRAWINDIRECT_ARGS / BUFFER_ALLOW_RAW_VIEWS / BUFFER_STRUCTURED /
    *    SHARED_KEYEDMUTEX / REMOTE / DISPLAYABLE_SURFACE。
    *    拒绝：TEXTURECUBE / RESOURCE_CLAMP / GDI_COMPATIBLE / 受保护内容 /
    *    CROSS_ADAPTER / TILED / TILE_POOL / NO_SHADER_ACCESS /
    *    PHYSICALLY_CONTIGUOUS（位值 [SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_MISC_FLAG]）。 */
   {
      static const struct {
         unsigned bit;
         bool accepted;
      } bits[] = {
         { 0x00000001u, true },   /* AUTO_GEN_MIP_MAP，10.x 转发 */
         { 0x00000002u, true },   /* SHARED */
         { 0x00000004u, false },  /* TEXTURECUBE（保留位） */
         { 0x00000008u, true },   /* DISCARD_ON_PRESENT */
         { 0x00000010u, true },   /* DRAWINDIRECT_ARGS（本次新增） */
         { 0x00000020u, true },   /* BUFFER_ALLOW_RAW_VIEWS（本次新增） */
         { 0x00000040u, true },   /* BUFFER_STRUCTURED（本次新增） */
         { 0x00000080u, false },  /* RESOURCE_CLAMP */
         { 0x00000100u, true },   /* SHARED_KEYEDMUTEX，折 SHARED */
         { 0x00000200u, false },  /* GDI_COMPATIBLE（保留位） */
         { 0x00000400u, true },   /* REMOTE */
         { 0x00000800u, false },  /* RESTRICTED_CONTENT */
         { 0x00001000u, false },  /* RESTRICT_SHARED_RESOURCE_DRIVER */
         { 0x00002000u, false },  /* CROSS_ADAPTER */
         { 0x00004000u, false },  /* TILED */
         { 0x00008000u, false },  /* TILE_POOL */
         { 0x00010000u, false },  /* HW_PROTECTED */
         { 0x00020000u, true },   /* DISPLAYABLE_SURFACE */
         { 0x00040000u, false },  /* CONTAINS_HW_PROTECTED */
         { 0x00080000u, false },  /* NO_SHADER_ACCESS（WDDM 3.2） */
         { 0x01000000u, false },  /* PHYSICALLY_CONTIGUOUS */
         { 0x80000000u, false },  /* 枚举外的位 */
      };

      for (unsigned i = 0; i < sizeof bits / sizeof bits[0]; i++) {
         const unsigned misc = bits[i].bit;
         CHECK((UnsupportedMiscFlags(misc) == 0) == bits[i].accepted);
         if (!bits[i].accepted)
            CHECK(UnsupportedMiscFlags(misc) == misc);
      }

      /* 位值本次新增的三位各核一次名字，避免抄错常量 */
      CHECK(DDI_MISC_DRAWINDIRECT_ARGS == 0x10u);
      CHECK(DDI_MISC_BUFFER_ALLOW_RAW_VIEWS == 0x20u);
      CHECK(DDI_MISC_BUFFER_STRUCTURED == 0x40u);
      CHECK(DDI_MISC_NO_SHADER_ACCESS == 0x80000u);
      CHECK(DDI_BIND_UNORDERED_ACCESS == 0x100u);

      /* 收下的位全叠在一起不拒；任何拒绝位叠进去都拒 */
      CHECK(UnsupportedMiscFlags(MiscFlagsAccepted()) == 0);
      CHECK(UnsupportedMiscFlags(MiscFlagsAccepted() |
                                 DDI_MISC_TILED) == DDI_MISC_TILED);
      CHECK(UnsupportedMiscFlags(MiscFlagsAccepted() |
                                 DDI_MISC_NO_SHADER_ACCESS) ==
            DDI_MISC_NO_SHADER_ACCESS);

      /* 转发集去掉 KEYEDMUTEX；它由 CreateResource11 折成 SHARED */
      CHECK((MiscFlagsForwarded() & DDI_MISC_SHARED_KEYEDMUTEX) == 0);
      CHECK((MiscFlagsForwarded() & DDI_MISC_BUFFER_STRUCTURED) != 0);
   }

   /* 2. ByteStride。探针 fl11probe 的结构化用例用步长 16、4 与 2048 字节的
    *    缓冲；0 是普通缓冲。非 4 的倍数拒绝，非 buffer 维度的非 0 步长拒绝。 */
   {
      CHECK(StructuredStrideVerdict(DDI_DIMENSION_BUFFER, 0u) == STRIDE_OK);
      CHECK(StructuredStrideVerdict(DDI_DIMENSION_BUFFER, 4u) == STRIDE_OK);
      CHECK(StructuredStrideVerdict(DDI_DIMENSION_BUFFER, 16u) == STRIDE_OK);
      CHECK(StructuredStrideVerdict(DDI_DIMENSION_BUFFER, 2048u) == STRIDE_OK);
      CHECK(StructuredStrideVerdict(DDI_DIMENSION_BUFFER, 0xffffffFCu) ==
            STRIDE_OK);

      static const unsigned bad[] = { 1u, 2u, 3u, 6u, 18u, 0xffffffffu };
      for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
         CHECK(StructuredStrideVerdict(DDI_DIMENSION_BUFFER, bad[i]) ==
               STRIDE_REJECT_NOT_DWORD_ALIGNED);
      }

      /* D3D10DDIRESOURCE_TEXTURE2D = 3 [SDK: um/d3d10umddi.h 的 D3D10DDIRESOURCE_TYPE] */
      CHECK(StructuredStrideVerdict(3u, 16u) == STRIDE_REJECT_NOT_BUFFER);
      CHECK(StructuredStrideVerdict(3u, 0u) == STRIDE_OK);
      CHECK(StrideVerdictText(STRIDE_REJECT_NOT_BUFFER)[0] == 'B');
      CHECK(StrideVerdictText(STRIDE_REJECT_NOT_DWORD_ALIGNED)[0] == 'B');
   }

   /* 3. SRV 折算。输入取自探针：
    *      - 结构化 8 元素 × 步长 16，缓冲 128 B（sb_init[8][4]）；
    *      - 原始 8 字，缓冲 32 B（ByteAddressBuffer）；
    *      - 结构化 128 元素 × 步长 16，缓冲 2048 B（uav_structured）。 */
   {
      SrvDwordRange r;

      CHECK(RawSrvDwordRange(0u, 8u, 32u, &r) == SRV_RANGE_OK);
      CHECK(r.first == 0u && r.num == 8u);
      CHECK(RawSrvDwordRange(8u, 8u, 64u, &r) == SRV_RANGE_OK);
      CHECK(r.first == 8u && r.num == 8u);
      /* ~0u：到缓冲末尾 */
      CHECK(RawSrvDwordRange(0u, 0xffffffffu, 2048u, &r) == SRV_RANGE_OK);
      CHECK(r.first == 0u && r.num == 512u);
      CHECK(RawSrvDwordRange(4u, 0xffffffffu, 2048u, &r) == SRV_RANGE_OK);
      CHECK(r.first == 4u && r.num == 508u);
      /* 越界 */
      CHECK(RawSrvDwordRange(513u, 0u, 2048u, &r) == SRV_RANGE_OUT_OF_BUFFER);
      CHECK(RawSrvDwordRange(512u, 1u, 2048u, &r) == SRV_RANGE_TOO_LONG);

      CHECK(StructuredSrvDwordRange(0u, 8u, 16u, 128u, &r) == SRV_RANGE_OK);
      CHECK(r.first == 0u && r.num == 32u);
      CHECK(StructuredSrvDwordRange(2u, 2u, 16u, 64u, &r) == SRV_RANGE_OK);
      CHECK(r.first == 8u && r.num == 8u);
      CHECK(StructuredSrvDwordRange(0u, 128u, 16u, 2048u, &r) == SRV_RANGE_OK);
      CHECK(r.first == 0u && r.num == 512u);
      CHECK(StructuredSrvDwordRange(0u, 0xffffffffu, 16u, 2048u, &r) ==
            SRV_RANGE_OK);
      CHECK(r.first == 0u && r.num == 512u);
      CHECK(StructuredSrvDwordRange(2u, 0xffffffffu, 16u, 2048u, &r) ==
            SRV_RANGE_OK);
      CHECK(r.first == 8u && r.num == 504u);
      /* 首元素恰好到末尾是空视图；越过就拒 */
      CHECK(StructuredSrvDwordRange(128u, 0u, 16u, 2048u, &r) == SRV_RANGE_OK);
      CHECK(r.first == 512u && r.num == 0u);
      CHECK(StructuredSrvDwordRange(129u, 0u, 16u, 2048u, &r) ==
            SRV_RANGE_OUT_OF_BUFFER);
      CHECK(StructuredSrvDwordRange(0u, 129u, 16u, 2048u, &r) ==
            SRV_RANGE_TOO_LONG);
      /* 步长为 0 或非 4 的倍数 */
      CHECK(StructuredSrvDwordRange(0u, 8u, 0u, 64u, &r) ==
            SRV_RANGE_BAD_STRIDE);
      CHECK(StructuredSrvDwordRange(0u, 8u, 6u, 48u, &r) ==
            SRV_RANGE_BAD_STRIDE);
      CHECK(SrvRangeVerdictText(SRV_RANGE_BAD_STRIDE)[0] == 's');
   }

   /* 4. 受保护内容的四位：CreateResource11 在拒绝的位与它们有交集时，日志末尾
    *    写 reason=no hardware content protection。四位之和 0x00051800，位值
    *    [SDK: um/d3d10umddi.h 的 D3D11_1DDI_RESOURCE_MISC_RESTRICTED_CONTENT、
    *    D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER、
    *    D3DWDDM2_0DDI_RESOURCE_MISC_HW_PROTECTED、
    *    D3DWDDM2_0DDI_RESOURCE_MISC_CONTAINS_HW_PROTECTED]。 */
   {
      CHECK(ProtectedContentMiscFlags() ==
            (0x00000800u | 0x00001000u | 0x00010000u | 0x00040000u));
      CHECK(ProtectedContentMiscFlags() == 0x00051800u);

      static const unsigned protected_bits[] = {
         0x00000800u,  /* RESTRICTED_CONTENT */
         0x00001000u,  /* RESTRICT_SHARED_RESOURCE_DRIVER */
         0x00010000u,  /* HW_PROTECTED */
         0x00040000u,  /* CONTAINS_HW_PROTECTED */
      };
      for (unsigned i = 0; i < sizeof protected_bits / sizeof protected_bits[0]; i++) {
         CHECK(UnsupportedMiscFlags(protected_bits[i]) == protected_bits[i]);
         CHECK((UnsupportedMiscFlags(protected_bits[i]) &
                ProtectedContentMiscFlags()) == protected_bits[i]);
      }

      /* 收下的位与不受保护内容约束的拒绝位都不与该交集误判。 */
      CHECK((UnsupportedMiscFlags(DDI_MISC_SHARED) &
             ProtectedContentMiscFlags()) == 0);
      CHECK((UnsupportedMiscFlags(DDI_MISC_TILED) &
             ProtectedContentMiscFlags()) == 0);
   }

   if (g_failures) {
      fprintf(stderr, "UavPolicy_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("UavPolicy_test: all passed\n");
   return 0;
}
