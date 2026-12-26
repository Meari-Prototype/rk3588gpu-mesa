/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavFormatCaps_test.cpp --
 *    rk3588gpu-win D11-UAV-FMT：可读写资源的格式能力位（UAV_WRITES / UAV_READS）的
 *    PC 单测。判据五条，都用真实输入：
 *      1. 11_0 硬件格式表的有类型 UAV 写集合逐格式核：40 个是 D3D 表的写
 *         集合；本驱动实际报 UAV_WRITES 的是 39 个（A8_UNORM 的 DDI 两位都
 *         不报）；应用侧看到的 UAV_TYPED_STORE 由运行时按 11_0 表算，不看这
 *         两位；UNKNOWN、TYPELESS、sRGB、B8G8R8A8、BC、视频格式不报。
 *      2. 有类型读的格式逐格式核：15 个成组格式（R32G32B32A32、R16G16B16A16
 *         的 FLOAT / UINT / SINT，R8G8B8A8 的 UNORM / UINT / SINT，R16 的
 *         FLOAT / UINT / SINT，R8 的 UNORM / UINT / SINT）必须可读；其余可选
 *         格式按 v10 格式表带不带存储图像位逐个核，共 39 个可读。A8_UNORM 不
 *         可读。
 *      3. 读写位组合：可读的 39 个报 UAV_WRITES | UAV_READS（0x20200）；
 *         A8_UNORM 在"屏有硬件格式号且 Mali 规则放行"这一输入下只报
 *         UAV_WRITES（0x200，规则实际不放行，见）；等级门关着或屏没有
 *         存储图像时两位都不报。
 *      4. 管线等级：10_0 / 10_1（0、1）与 9_1～9_3（4、5、6）不报；11_0、
 *         11_1、12_0、12_1（2、3、7、8）报；枚举外的值不报。
 *      5. 族内一致：本文件的前端规则（UavFormatCaps.h 的 MaliImageFormatRule）
 *         与 panfrost v10 真表的 PAN_BIND_STORAGE_IMAGE 位逐格式一致，假屏
 *         （SimPan10Supported 的问法：want 绑定 0）与真表的 hw 号答案也一致。
 *    真表用的是链进来的 pan_pipe_format_v10，与 DLL 里是同一份；表的一行经桥函数
 *    d3d10umd_pan10_format_row（PanFormatBridge.c，与 DLL 里同一个桥）取，本文件
 *    不抄 pan_format.h 的布局。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_format_caps；不链
 *    libpanfrost_dep，把 ../pan_format.c 按 PAN_ARCH=10 与 PanFormatBridge.c
 *    编进测试。
 * 文档：D11-UAV-FMT
 */

#include "FormatCaps.h"
#include "PanFormatBridge.h"
#include "UavFormatCaps.h"

#include <stdio.h>

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

/* v10 表里格式 format 的一行（经桥函数取）。本文件只问非 NONE 的格式，桥函数
 * 返回 false 记一次失败。 */
static d3d10umd_pan_format_row
Pan10Row(enum pipe_format format)
{
   d3d10umd_pan_format_row pan = {};
   CHECK(d3d10umd_pan10_format_row(format, &pan));
   return pan;
}

/* 40 个有类型 UAV 写格式：DXGI 格式号、翻出来的 pipe 格式、名字、是不是 15 个
 * 成组格式之一、报不报有类型读。pipe 格式取自 Format.cpp 的 FormatTranslate。
 * 读集合是写集合里除 A8_UNORM 之外的 39 个：v10 格式表给它们存储图像位。 */
static const struct {
   unsigned dxgi;
   enum pipe_format pipe;
   const char *name;
   bool grouped;
   bool readable;
} store[] = {
   { 2, PIPE_FORMAT_R32G32B32A32_FLOAT, "R32G32B32A32_FLOAT", true, true },
   { 3, PIPE_FORMAT_R32G32B32A32_UINT, "R32G32B32A32_UINT", true, true },
   { 4, PIPE_FORMAT_R32G32B32A32_SINT, "R32G32B32A32_SINT", true, true },
   { 10, PIPE_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT", true, true },
   { 11, PIPE_FORMAT_R16G16B16A16_UNORM, "R16G16B16A16_UNORM", false, true },
   { 12, PIPE_FORMAT_R16G16B16A16_UINT, "R16G16B16A16_UINT", true, true },
   { 13, PIPE_FORMAT_R16G16B16A16_SNORM, "R16G16B16A16_SNORM", false, true },
   { 14, PIPE_FORMAT_R16G16B16A16_SINT, "R16G16B16A16_SINT", true, true },
   { 16, PIPE_FORMAT_R32G32_FLOAT, "R32G32_FLOAT", false, true },
   { 17, PIPE_FORMAT_R32G32_UINT, "R32G32_UINT", false, true },
   { 18, PIPE_FORMAT_R32G32_SINT, "R32G32_SINT", false, true },
   { 24, PIPE_FORMAT_R10G10B10A2_UNORM, "R10G10B10A2_UNORM", false, true },
   { 25, PIPE_FORMAT_R10G10B10A2_UINT, "R10G10B10A2_UINT", false, true },
   { 26, PIPE_FORMAT_R11G11B10_FLOAT, "R11G11B10_FLOAT", false, true },
   { 28, PIPE_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", true, true },
   { 30, PIPE_FORMAT_R8G8B8A8_UINT, "R8G8B8A8_UINT", true, true },
   { 31, PIPE_FORMAT_R8G8B8A8_SNORM, "R8G8B8A8_SNORM", false, true },
   { 32, PIPE_FORMAT_R8G8B8A8_SINT, "R8G8B8A8_SINT", true, true },
   { 34, PIPE_FORMAT_R16G16_FLOAT, "R16G16_FLOAT", false, true },
   { 35, PIPE_FORMAT_R16G16_UNORM, "R16G16_UNORM", false, true },
   { 36, PIPE_FORMAT_R16G16_UINT, "R16G16_UINT", false, true },
   { 37, PIPE_FORMAT_R16G16_SNORM, "R16G16_SNORM", false, true },
   { 38, PIPE_FORMAT_R16G16_SINT, "R16G16_SINT", false, true },
   { 41, PIPE_FORMAT_R32_FLOAT, "R32_FLOAT", false, true },
   { 42, PIPE_FORMAT_R32_UINT, "R32_UINT", false, true },
   { 43, PIPE_FORMAT_R32_SINT, "R32_SINT", false, true },
   { 49, PIPE_FORMAT_R8G8_UNORM, "R8G8_UNORM", false, true },
   { 50, PIPE_FORMAT_R8G8_UINT, "R8G8_UINT", false, true },
   { 51, PIPE_FORMAT_R8G8_SNORM, "R8G8_SNORM", false, true },
   { 52, PIPE_FORMAT_R8G8_SINT, "R8G8_SINT", false, true },
   { 54, PIPE_FORMAT_R16_FLOAT, "R16_FLOAT", true, true },
   { 56, PIPE_FORMAT_R16_UNORM, "R16_UNORM", false, true },
   { 57, PIPE_FORMAT_R16_UINT, "R16_UINT", true, true },
   { 58, PIPE_FORMAT_R16_SNORM, "R16_SNORM", false, true },
   { 59, PIPE_FORMAT_R16_SINT, "R16_SINT", true, true },
   { 61, PIPE_FORMAT_R8_UNORM, "R8_UNORM", true, true },
   { 62, PIPE_FORMAT_R8_UINT, "R8_UINT", true, true },
   { 63, PIPE_FORMAT_R8_SNORM, "R8_SNORM", false, true },
   { 64, PIPE_FORMAT_R8_SINT, "R8_SINT", true, true },
   { 65, PIPE_FORMAT_A8_UNORM, "A8_UNORM", false, false },
};

/* 不该报 UAV_WRITES 的：UNKNOWN 与 FORCE_UINT 两个未定/未指定值、TYPELESS 母
 * 格式、sRGB、B8G8R8A8、BC、R32G32B32 三兄弟、视频格式。 */
static const unsigned not_store[] = {
   0,           /* DXGI_FORMAT_UNKNOWN */
   1, 5, 9, 15, 19, 23, 27, 33, 39, 44, 48, 53, 60, 70, 73, 76, 79, 82, 90,
   92, 94, 97,  /* TYPELESS 母格式 */
   6, 7, 8,     /* R32G32B32_FLOAT / UINT / SINT */
   29,          /* R8G8B8A8_UNORM_SRGB */
   87, 88, 91, 93, /* B8G8R8A8/B8G8R8X8 族 */
   71, 74, 77, 80, 83, 98, 99, /* BC 族 */
   100, 103, 104, 105, 106, 107, 108, 109, 110, /* 视频格式 */
   0xffffffffu, /* DXGI_FORMAT_FORCE_UINT */
};

static bool
RowHasStorageImage(enum pipe_format format)
{
   const d3d10umd_pan_format_row pan = Pan10Row(format);
   return ((pan.hw >> 12) & 0xffu) != 0 &&
          (pan.bind & d3d10umd_fmt::PAN_BIND_STORAGE_IMAGE) != 0 &&
          !util_format_is_compressed(format);
}

int
main(void)
{
   using namespace d3d10umd_uavfmt;
   unsigned grouped_count = 0;
   unsigned readable_count = 0;

   /* 第 1、2、3、5 条：40 个格式各核一遍。写位、读位、读写组合、前端规则与
    * 真表。mali_storage_image 传 true 与 false 各一次：true 是"屏有硬件格式号
    * 且 Mali 规则放行"的输入，false 是规则或屏拒绝的输入。 */
   for (unsigned i = 0; i < sizeof store / sizeof store[0]; i++) {
      const unsigned dxgi = store[i].dxgi;
      const enum pipe_format pipe = store[i].pipe;
      const unsigned want = DDI_UAV_WRITES | (store[i].readable ? DDI_UAV_READS : 0);

      if (store[i].grouped)
         grouped_count++;
      if (store[i].readable)
         readable_count++;

      CHECK(TypedUavStoreFormat(dxgi));
      CHECK(TypedUavLoadFormat(dxgi) == store[i].readable);
      /* 读写位组合：屏放行时按格式报写位，可读的另报读位。 */
      CHECK(UavFormatSupportBits(dxgi, 2, true) == want);
      /* 屏不放行时两位都不报。 */
      CHECK(UavFormatSupportBits(dxgi, 2, false) == 0);

      /* 前端规则与 v10 真表：除 A8_UNORM 外都应判成可当存储图像，且真表的行
       * 带 PAN_BIND_STORAGE_IMAGE、hw 格式号非 0。A8_UNORM 是唯一落在"表里没有
       * 存储图像位"那条上的写格式。 */
      if (pipe == PIPE_FORMAT_A8_UNORM) {
         CHECK(!MaliImageFormatRule(pipe));
         CHECK(Pan10Row(pipe).bind & d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW);
         CHECK((Pan10Row(pipe).bind & d3d10umd_fmt::PAN_BIND_STORAGE_IMAGE) == 0);
         CHECK(((Pan10Row(pipe).hw >> 12) & 0xffu) != 0);
         /* 规则判不能写：合成后的位里没有 UAV 位。 */
         CHECK(UavFormatSupportBits(dxgi, 2, MaliImageFormatRule(pipe)) == 0);
      } else {
         if (!MaliImageFormatRule(pipe) || !RowHasStorageImage(pipe)) {
            fprintf(stderr, "FAIL %s: rule=%d row=%d (pipe=%d)\n", store[i].name,
                    (int)MaliImageFormatRule(pipe), (int)RowHasStorageImage(pipe),
                    (int)pipe);
            g_failures++;
         }
         CHECK(UavFormatSupportBits(dxgi, 2, MaliImageFormatRule(pipe)) == want);
      }

      /* 第 2 条的族内核对：读集合与 v10 真表的存储图像位逐格式一致。 */
      CHECK(TypedUavLoadFormat(dxgi) == RowHasStorageImage(pipe));
   }

   /* 第 2 条的计数：40 个写格式里 15 个成组、39 个可读。 */
   CHECK(grouped_count == 15);
   CHECK(readable_count == 39);

   /* 15 个成组格式逐个再核一次（不依赖上面的表）：写位与读位都在。 */
   {
      static const unsigned grouped[] = {
         2, 3, 4,       /* R32G32B32A32_FLOAT / UINT / SINT */
         10, 12, 14,    /* R16G16B16A16_FLOAT / UINT / SINT */
         28, 30, 32,    /* R8G8B8A8_UNORM / UINT / SINT */
         54, 57, 59,    /* R16_FLOAT / UINT / SINT */
         61, 62, 64,    /* R8_UNORM / UINT / SINT */
      };
      for (unsigned i = 0; i < sizeof grouped / sizeof grouped[0]; i++) {
         CHECK(TypedUavStoreFormat(grouped[i]));
         CHECK(TypedUavLoadFormat(grouped[i]));
         CHECK(UavFormatSupportBits(grouped[i], 2, true) ==
               (DDI_UAV_WRITES | DDI_UAV_READS));
      }
   }

   /* 第 2 条反向：A8_UNORM 可写不可读；其余不该报的格式读位也不报。 */
   CHECK(TypedUavStoreFormat(65));
   CHECK(!TypedUavLoadFormat(65));
   CHECK(UavFormatSupportBits(65, 2, true) == DDI_UAV_WRITES);
   for (unsigned i = 0; i < sizeof not_store / sizeof not_store[0]; i++) {
      CHECK(!TypedUavStoreFormat(not_store[i]));
      CHECK(!TypedUavLoadFormat(not_store[i]));
      CHECK(UavFormatSupportBits(not_store[i], 2, true) == 0);
   }

   /* 枚举扫一遍：0～115 里报写位的恰好是 store 表的 40 个、报读位的恰好是
    * 39 个，不多不少。 */
   {
      unsigned writes = 0;
      unsigned reads = 0;
      for (unsigned f = 0; f <= 115; f++) {
         bool expect_store = false;
         bool expect_load = false;
         for (unsigned i = 0; i < sizeof store / sizeof store[0]; i++) {
            if (store[i].dxgi == f) {
               expect_store = true;
               expect_load = store[i].readable;
            }
         }
         if (TypedUavStoreFormat(f) != expect_store) {
            fprintf(stderr, "FAIL dxgi=%u store=%d want=%d\n", f,
                    (int)TypedUavStoreFormat(f), (int)expect_store);
            g_failures++;
         }
         if (TypedUavLoadFormat(f) != expect_load) {
            fprintf(stderr, "FAIL dxgi=%u load=%d want=%d\n", f,
                    (int)TypedUavLoadFormat(f), (int)expect_load);
            g_failures++;
         }
         if (TypedUavStoreFormat(f))
            writes++;
         if (TypedUavLoadFormat(f))
            reads++;
      }
      CHECK(writes == 40);
      CHECK(reads == 39);
   }

   /* 管线等级的九个枚举值与枚举外的值。9_1～9_3（4～6）的数值比 11_0
    * 大，不能按大小判 [SDK: um/d3d10umddi.h 的 D3D11DDI_3DPIPELINELEVEL]。 */
   {
      static const struct {
         unsigned level;
         bool report;
         const char *name;
      } levels[] = {
         { 0, false, "10_0" },
         { 1, false, "10_1" },
         { 2, true, "11_0" },
         { 3, true, "11_1" },
         { 4, false, "9_1" },
         { 5, false, "9_2" },
         { 6, false, "9_3" },
         { 7, true, "12_0" },
         { 8, true, "12_1" },
         { 9, false, "out of enum" },
         { 0xffffffffu, false, "out of enum (all ones)" },
      };
      for (unsigned i = 0; i < sizeof levels / sizeof levels[0]; i++) {
         const unsigned bits = UavFormatSupportBits(42, levels[i].level, true);
         if ((bits != 0) != levels[i].report) {
            fprintf(stderr, "FAIL level=%s(%u): bits=0x%x\n", levels[i].name,
                    levels[i].level, bits);
            g_failures++;
         }
         /* 可读的格式在等级门放行时两位都有。 */
         if (levels[i].report)
            CHECK(bits == (DDI_UAV_WRITES | DDI_UAV_READS));
      }
   }

   /* 第 5 条剩下的部分：前端规则排除的格式在真表里也都没有存储图像位。 */
   {
      static const enum pipe_format no_image[] = {
         PIPE_FORMAT_A8_UNORM,
         PIPE_FORMAT_R10G10B10A2_SINT,
         PIPE_FORMAT_B10G10R10A2_SINT,
         PIPE_FORMAT_R4G4B4A4_UNORM,
         PIPE_FORMAT_B4G4R4A4_UNORM,
         PIPE_FORMAT_A4R4G4B4_UNORM,
         PIPE_FORMAT_A4B4G4R4_UNORM,
      };
      for (unsigned i = 0; i < sizeof no_image / sizeof no_image[0]; i++) {
         CHECK(!MaliImageFormatRule(no_image[i]));
         CHECK((Pan10Row(no_image[i]).bind &
                d3d10umd_fmt::PAN_BIND_STORAGE_IMAGE) == 0);
         CHECK(((Pan10Row(no_image[i]).hw >> 12) & 0xffu) != 0);
      }
      /* 压缩格式：Mali 不能把压缩格式当存储图像写，上游修复（pan/format: Disable
       * storage image support for compressed formats）已把真表里这一位去掉，
       * 前端规则与真表两边都不报。深度格式两个方向都不行。 */
      CHECK(!MaliImageFormatRule(PIPE_FORMAT_BPTC_RGBA_UNORM));
      CHECK((Pan10Row(PIPE_FORMAT_BPTC_RGBA_UNORM).bind &
             d3d10umd_fmt::PAN_BIND_STORAGE_IMAGE) == 0);
      CHECK(!MaliImageFormatRule(PIPE_FORMAT_Z32_FLOAT));
      CHECK(!MaliImageFormatRule(PIPE_FORMAT_NONE));
   }

   if (g_failures) {
      fprintf(stderr, "UavFormatCaps_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("UavFormatCaps_test: all passed (40 typed UAV store formats, 39 typed "
          "loads: 15 grouped + 24 optional, levels 2/3/7/8 only)\n");
   return 0;
}
