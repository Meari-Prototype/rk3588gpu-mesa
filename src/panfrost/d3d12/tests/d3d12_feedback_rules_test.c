/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 采样器反馈纯规则头的边界用例。按 WDK 与 DXGI 头输入两种不透明格式、全 0 的
 * “未定”mip 区域、缺省采样质量与 UNKNOWN 布局，再逐项改成非法值；另按开发板
 * 实测输入运行时交下的两种反馈图描述（Flags=0x98，不带 SAMPLER_FEEDBACK 位，
 * 见 case_board_descs）。尺寸期望按采样器反馈的规则逐条算出，不由被测头里
 * 的函数生成。描述相等的用例取同一组形状，逐字段改成另一个取值。 */
// 文档：D12-ADV-SFB

#include "d3d12_feedback_rules.h"

#include <stdio.h>
#include <string.h>

_Static_assert((unsigned)DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE == 189,
               "MIN_MIP_OPAQUE is 189");
_Static_assert((unsigned)DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE ==
                  190,
               "MIP_REGION_USED_OPAQUE is 190");
_Static_assert((unsigned)DXGI_FORMAT_R8_TYPELESS == 60,
               "R8_TYPELESS is 60");
_Static_assert((unsigned)DXGI_FORMAT_R8_UNORM == 61, "R8_UNORM is 61");
_Static_assert((unsigned)DXGI_FORMAT_R8_UINT == 62, "R8_UINT is 62");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK == 0x800,
               "the sampler feedback resource flag is 0x800");
_Static_assert((unsigned)D3D12DDI_TL_UNDEFINED == 0,
               "texture layout UNKNOWN maps to DDI UNDEFINED");
_Static_assert(D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073 == 4,
               "sampler feedback encode is resolve mode 4");
_Static_assert(D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073 == 5,
               "sampler feedback decode is resolve mode 5");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                 \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static D3D12DDIARG_CREATERESOURCE_0109
make_feedback(DXGI_FORMAT format, uint64_t width, unsigned height,
              unsigned mips, unsigned layers, unsigned rw, unsigned rh)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = layers;
   desc.MipLevels = mips;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK;
   desc.SamplerFeedbackMipRegion.Width = rw;
   desc.SamplerFeedbackMipRegion.Height = rh;
   desc.SamplerFeedbackMipRegion.Depth = 1;
   return desc;
}

static D3D12DDIARG_CREATERESOURCE_0109
make_texture(DXGI_FORMAT format, uint64_t width, unsigned height,
             unsigned mips, unsigned layers)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = layers;
   desc.MipLevels = mips;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   return desc;
}

static D3D12DDIARG_CREATERESOURCE_0109
make_buffer(uint64_t bytes)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = bytes;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   return desc;
}

static void
check_reject(int valid, const struct d3d12_feedback_rules_error *err,
             const char *field, unsigned long long value)
{
   CHECK(!valid);
   CHECK(err->field != NULL && strcmp(err->field, field) == 0);
   CHECK(err->value == value);
   CHECK(err->reason != NULL && err->reason[0] != '\0');
   CHECK(err->hr == E_INVALIDARG);
}

static void
case_formats_and_desc(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      make_feedback(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE,
                    256, 256, 9, 1, 8, 8);
   struct d3d12_feedback_rules_error err;

   CHECK(d3d12_feedback_is_format(
      DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE));
   CHECK(d3d12_feedback_is_format(
      DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE));
   CHECK(!d3d12_feedback_is_format(DXGI_FORMAT_R8_UINT));
   CHECK(!d3d12_feedback_is_format(DXGI_FORMAT_UNKNOWN));
   CHECK(d3d12_feedback_desc_valid(&desc, &err));
   desc.Format = DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE;
   CHECK(d3d12_feedback_desc_valid(&desc, &err));

   desc.ResourceType = D3D12DDI_RT_TEXTURE3D;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err,
                "ResourceType", D3D12DDI_RT_TEXTURE3D);
   desc = make_feedback(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE,
                        256, 256, 9, 1, 8, 8);
   desc.SampleDesc.Count = 4;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err,
                "SampleDesc.Count", 4);
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 1;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err,
                "SampleDesc.Quality", 1);
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err,
                "Layout", D3D12DDI_TL_ROW_MAJOR);
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err,
                "Flags", desc.Flags);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK |
                D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err,
                "Flags", desc.Flags);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
                D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK |
                D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err,
                "Flags", desc.Flags);
   /* 反馈图按格式识别：只带 ALLOW_UNORDERED_ACCESS、不带 SAMPLER_FEEDBACK 位
    * 也收下（运行时可以不给这一位）。 */
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   CHECK(d3d12_feedback_desc_valid(&desc, &err));

   /* 普通格式误带反馈位也走本规则，不能当普通 R8_UINT 纹理收下。 */
   desc.Flags |= D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK;
   desc.Format = DXGI_FORMAT_R8_UINT;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err,
                "Format", DXGI_FORMAT_R8_UINT);
}

static void
case_mip_regions(void)
{
   static const struct {
      uint64_t width;
      unsigned height, rw, rh, depth;
      int valid;
      const char *field;
      unsigned value;
   } cases[] = {
      {256, 256, 4, 4, 1, 1, NULL, 0},
      {256, 256, 4, 4, 0, 1, NULL, 0},
      {256, 256, 2, 4, 1, 0, "SamplerFeedbackMipRegion.Width", 2},
      {256, 256, 4, 4, 2, 0, "SamplerFeedbackMipRegion.Depth", 2},
      {256, 256, 6, 8, 1, 0, "SamplerFeedbackMipRegion.Width", 6},
      {256, 256, 256, 4, 1, 0, "SamplerFeedbackMipRegion.Width", 256},
      {32, 32, 16, 16, 1, 1, NULL, 0},
      {32, 32, 32, 16, 1, 0, "SamplerFeedbackMipRegion.Width", 32},
      {100, 100, 32, 32, 1, 1, NULL, 0},
      {100, 100, 64, 64, 1, 0, "SamplerFeedbackMipRegion.Width", 64},
      {256, 256, 16, 8, 1, 1, NULL, 0},
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      D3D12DDIARG_CREATERESOURCE_0109 desc = make_feedback(
         DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, cases[i].width,
         cases[i].height, 1, 1, cases[i].rw, cases[i].rh);
      struct d3d12_feedback_rules_error err;
      int valid;

      desc.SamplerFeedbackMipRegion.Depth = cases[i].depth;
      valid = d3d12_feedback_desc_valid(&desc, &err);
      if (cases[i].valid) {
         CHECK(valid);
      } else {
         check_reject(valid, &err, cases[i].field, cases[i].value);
      }
   }

   /* DDI 的全 0“未定”区域先触发宽不小于 4，不发生零值幂判定或除零。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 desc = make_feedback(
         DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256, 1, 1, 4, 4);
      struct d3d12_feedback_rules_error err;

      memset(&desc.SamplerFeedbackMipRegion, 0,
             sizeof(desc.SamplerFeedbackMipRegion));
      check_reject(d3d12_feedback_desc_valid(&desc, &err), &err,
                   "SamplerFeedbackMipRegion.Width", 0);
   }
}

static void
case_extents(void)
{
   static const struct {
      uint64_t width;
      unsigned height, rw, rh;
      uint64_t dw, dh, pw, ph, bytes;
   } cases[] = {
      {256, 256, 4, 4, 64, 64, 66, 66, 34848},
      {256, 256, 8, 8, 32, 32, 35, 35, 9800},
      {256, 256, 16, 8, 16, 32, 20, 35, 5600},
      {100, 100, 4, 4, 25, 25, 34, 34, 9248},
      {100, 100, 8, 8, 13, 13, 19, 19, 2888},
      {100, 100, 32, 32, 4, 4, 5, 5, 200},
      {1920, 1080, 4, 4, 480, 270, 482, 274, 1056544},
      {16384, 16384, 4, 4, 4096, 4096, 4098, 4098, 134348832},
      {16384, 16384, 64, 64, 256, 256, 262, 262, 549152},
      {8, 8, 4, 4, 2, 2, 2, 2, 32},
      {64, 16, 8, 4, 8, 4, 19, 18, 2736},
   };
   static const uint64_t mip_dims[7][2] = {
      {16, 16}, {8, 8}, {4, 4}, {2, 2}, {1, 1}, {1, 1}, {1, 1},
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint64_t dw = 0, dh = 0, pw = 0, ph = 0;

      d3d12_feedback_decoded_extent(cases[i].width, cases[i].height, 0,
                                    cases[i].rw, cases[i].rh, &dw, &dh);
      d3d12_feedback_padded_extent(cases[i].width, cases[i].height,
                                   cases[i].rw, cases[i].rh, &pw, &ph);
      CHECK(dw == cases[i].dw);
      CHECK(dh == cases[i].dh);
      CHECK(pw == cases[i].pw);
      CHECK(ph == cases[i].ph);
      CHECK(pw * ph * 8 == cases[i].bytes);
   }

   for (i = 0; i < 7; i++) {
      uint64_t dw = 0, dh = 0;

      d3d12_feedback_decoded_extent(64, 64, i, 4, 4, &dw, &dh);
      CHECK(dw == mip_dims[i][0]);
      CHECK(dh == mip_dims[i][1]);
   }
}

/* 两份描述的相等比较：任何一项不同都不相等。用例取两种不透明格式的真实形状
 * （256×256、区域 8×8、9 级 mip、2 层；100×100、区域 8×8、7 级 mip、2 层），
 * 逐项改成另一个取值。 */
static void
case_desc_equal(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 a = make_feedback(
      DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256, 9, 2, 8, 8);
   D3D12DDIARG_CREATERESOURCE_0109 b = a;
   const D3D12DDIARG_CREATERESOURCE_0075 *ra =
      (const D3D12DDIARG_CREATERESOURCE_0075 *)&a;
   const D3D12DDIARG_CREATERESOURCE_0075 *rb =
      (const D3D12DDIARG_CREATERESOURCE_0075 *)&b;

   CHECK(d3d12_feedback_desc_equal(ra, rb));
   CHECK(!d3d12_feedback_desc_equal(NULL, rb));
   CHECK(!d3d12_feedback_desc_equal(ra, NULL));
   CHECK(!d3d12_feedback_desc_equal(NULL, NULL));

   b = a;
   b.Format = DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
   b = a;
   b.Width = 100;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
   b = a;
   b.Height = 100;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
   b = a;
   b.MipLevels = 1;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
   b = a;
   b.DepthOrArraySize = 1;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
   b = a;
   b.SampleDesc.Count = 4;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
   b = a;
   b.SampleDesc.Quality = 1;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
   b = a;
   b.SamplerFeedbackMipRegion.Width = 4;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
   b = a;
   b.SamplerFeedbackMipRegion.Height = 4;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
   /* DDI 的全 0 深度是“未定”，与 1 不同。 */
   b = a;
   b.SamplerFeedbackMipRegion.Depth = 0;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));

   /* 另一组真实形状：MipRegionUsed 100×100、区域 8×8、7 级 mip、2 层。 */
   a = make_feedback(DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE, 100,
                     100, 7, 2, 8, 8);
   b = a;
   CHECK(d3d12_feedback_desc_equal(ra, rb));
   b.SamplerFeedbackMipRegion.Depth = 0;
   CHECK(!d3d12_feedback_desc_equal(ra, rb));
}

static void
case_subresources(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc = make_feedback(
      DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE,
      256, 256, 9, 2, 8, 8);
   static const struct {
      uint32_t sub;
      unsigned mip, layer;
   } cases[] = {
      {0, 0, 0}, {8, 8, 0}, {9, 0, 1}, {17, 8, 1},
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      unsigned mip = 99, layer = 99;

      CHECK(d3d12_feedback_subresource(&desc, cases[i].sub, &mip, &layer) ==
            D3D12_FEEDBACK_SUBRESOURCE_ONE);
      CHECK(mip == cases[i].mip);
      CHECK(layer == cases[i].layer);
   }
   {
      unsigned mip = 0, layer = 0;

      CHECK(d3d12_feedback_subresource(&desc, UINT32_MAX, &mip, &layer) ==
            D3D12_FEEDBACK_SUBRESOURCE_ALL);
      CHECK(mip == UINT32_MAX);
      CHECK(layer == UINT32_MAX);
      CHECK(d3d12_feedback_subresource(&desc, 18, &mip, &layer) ==
            D3D12_FEEDBACK_SUBRESOURCE_INVALID);
   }
}

static void
case_transcode(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 fb = make_feedback(
      DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256, 9, 1, 8, 8);
   D3D12DDIARG_CREATERESOURCE_0109 other =
      make_texture(DXGI_FORMAT_R8_UINT, 32, 32, 1, 1);
   D3D12DDIARG_CREATERESOURCE_0109 buffer;
   struct d3d12_feedback_rules_error err;
   D3D12DDI_RECT rect = {0, 0, 4, 4};

   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
      UINT32_MAX, UINT32_MAX, NULL, &err));
   other.Width = 31;
   check_reject(d3d12_feedback_transcode_valid(
                   &fb, &other,
                   D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
                   UINT32_MAX, UINT32_MAX, NULL, &err),
                &err, "Width", 31);
   other.Width = 32;
   other.Format = DXGI_FORMAT_R8_TYPELESS;
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
      UINT32_MAX, UINT32_MAX, NULL, &err));
   check_reject(d3d12_feedback_transcode_valid(
                   &fb, &other,
                   D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073,
                   UINT32_MAX, UINT32_MAX, NULL, &err),
                &err, "Format", DXGI_FORMAT_R8_TYPELESS);
   other.Format = DXGI_FORMAT_R8_UNORM;
   check_reject(d3d12_feedback_transcode_valid(
                   &fb, &other,
                   D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
                   UINT32_MAX, UINT32_MAX, NULL, &err),
                &err, "Format", DXGI_FORMAT_R8_UNORM);

   buffer = make_buffer(1024);
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &buffer, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
      UINT32_MAX, UINT32_MAX, NULL, &err));
   buffer.Width = 1023;
   check_reject(d3d12_feedback_transcode_valid(
                   &fb, &buffer,
                   D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
                   UINT32_MAX, UINT32_MAX, NULL, &err),
                &err, "Width", 1023);

   fb.DepthOrArraySize = 2;
   buffer.Width = 2048;
   check_reject(d3d12_feedback_transcode_valid(
                   &fb, &buffer,
                   D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
                   UINT32_MAX, UINT32_MAX, NULL, &err),
                &err, "DepthOrArraySize", 2);

   fb = make_feedback(DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE,
                      64, 64, 7, 2, 4, 4);
   other = make_texture(DXGI_FORMAT_R8_UINT, 16, 16, 1, 2);
   check_reject(d3d12_feedback_transcode_valid(
                   &fb, &other,
                   D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
                   UINT32_MAX, UINT32_MAX, NULL, &err),
                &err, "MipLevels", 1);
   other.MipLevels = 7;
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
      UINT32_MAX, UINT32_MAX, NULL, &err));
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
      9, 9, NULL, &err));

   check_reject(d3d12_feedback_transcode_valid(
                   &fb, &other,
                   D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
                   UINT32_MAX, UINT32_MAX, &rect, &err),
                &err, "pSrcRect", 1);
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
      9, 9, &rect, &err));
   check_reject(d3d12_feedback_transcode_valid(
                   &fb, &other,
                   D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
                   UINT32_MAX, 9, NULL, &err),
                &err, "Subresources", UINT32_MAX);
}

/* 开发板实测：系统自带的运行时对两种反馈图交下的资源标志是 0x98
 * （SIMULTANEOUS_ACCESS 0x8 | SHADER_RESOURCE 0x10 | UNORDERED_ACCESS 0x80），
 * 不带 SAMPLER_FEEDBACK（0x800）。两组形状取开发板探针的两张反馈图：格式 189、
 * 256×256、9 级、1 层、区域 8×8×1；格式 190、100×100、7 级、2 层、区域 8×8×1。
 * 另保留带 0x800 的同一组（Flags=0x898）。普通格式 28 带 0x800 仍按 Format
 * 拒绝。 */
static void
case_board_descs(void)
{
   static const struct {
      DXGI_FORMAT format;
      uint64_t width;
      unsigned height, mips, layers;
   } shapes[] = {
      {DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256, 9, 1},
      {DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE, 100, 100, 7, 2},
   };
   static const unsigned flags[] = {0x98u, 0x898u};
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDIARG_CREATERESOURCE_0109 other;
   struct d3d12_feedback_rules_error err;
   unsigned i, j;

   for (i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
      for (j = 0; j < sizeof(flags) / sizeof(flags[0]); j++) {
         desc = make_feedback(shapes[i].format, shapes[i].width,
                              shapes[i].height, shapes[i].mips,
                              shapes[i].layers, 8, 8);
         desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flags[j];
         memset(&err, 0, sizeof(err));
         CHECK(d3d12_feedback_desc_valid(&desc, &err));
         CHECK(err.field == NULL);
      }
   }

   /* 带 0x98 的 MinMip 图仍然参与转码核对：256×256、区域 8×8 解码为 32×32。 */
   desc = make_feedback(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256,
                        9, 1, 8, 8);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x98u;
   other = make_texture(DXGI_FORMAT_R8_UINT, 32, 32, 1, 1);
   CHECK(d3d12_feedback_transcode_valid(
      &desc, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
      UINT32_MAX, UINT32_MAX, NULL, &err));

   /* 其余核对不因 0x800 可有可无而放宽：0x98 去掉 UNORDERED_ACCESS 仍拒绝。 */
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x18u;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err, "Flags", 0x18u);

   desc = make_texture(DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 9, 1);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x898u;
   check_reject(d3d12_feedback_desc_valid(&desc, &err), &err, "Format",
                DXGI_FORMAT_R8G8B8A8_UNORM);
}

/* 转码纹理较细的级比该级解码尺寸小：规范只要求 0 级不小于解码尺寸、mip 数等于
 * 配对纹理的 mip 数，较细的级按两者较小的一个转码。输入取开发板探针的反馈图：
 * 格式 190、100×100、7 级、2 层、区域 8×8×1、Flags=0x98，转码纹理 13×13、7 级、
 * 2 层（0 级正好等于解码尺寸 13）。各级解码宽 13、7、4、2、1、1、1，转码纹理
 * 各级宽 13、6、3、1、1、1、1，覆盖宽取较小者。另两组：格式 189、256×256、9 级、
 * 1 层、区域 8×8 与 32×32 的转码纹理覆盖 32；格式 190、64×64、7 级、1 层、区域
 * 4×4 与 16×16、7 级的转码纹理各级覆盖 16、8、4、2、1、1、1。MipRegionUsed 两端
 * 子资源号可以不同：反馈图子资源 1（第 1 级，解码 7）与转码纹理子资源 9（第 1 层
 * 第 2 级，宽 3）收下，覆盖取 3；反馈图子资源 2（第 2 级，解码 4）与转码纹理
 * 子资源 7（第 1 层第 0 级，宽 13）覆盖取 4。源矩形只按源一端那一级限制：解码
 * 1 与 9 的源是反馈图第 1 级（解码 7），右边 7 收下、8 按 pSrcRect.right 拒绝；
 * 解码 7 与 9 从反馈图第 0 级（解码 13）取 {10,0,13,3} 收下；编码 7 到 2 从转码
 * 纹理第 0 级（宽 13）取 {9,0,13,4} 收下、右边 14 拒绝。 */
static void
case_transcode_coverage(void)
{
   static const unsigned cover_100[7] = {13, 6, 3, 1, 1, 1, 1};
   static const unsigned cover_64[7] = {16, 8, 4, 2, 1, 1, 1};
   D3D12DDIARG_CREATERESOURCE_0109 fb = make_feedback(
      DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE, 100, 100, 7, 2, 8,
      8);
   D3D12DDIARG_CREATERESOURCE_0109 other =
      make_texture(DXGI_FORMAT_R8_UINT, 13, 13, 7, 2);
   struct d3d12_feedback_rules_error err;
   uint64_t w = 0, h = 0, dw = 0, dh = 0;
   unsigned mip;

   fb.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x98u;
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
      UINT32_MAX, UINT32_MAX, NULL, &err));
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073,
      UINT32_MAX, UINT32_MAX, NULL, &err));
   /* 单个子资源：第 1 级第 0 层（子资源 1），解码宽 7 而转码纹理该级宽 6。 */
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073, 1, 1,
      NULL, &err));
   for (mip = 0; mip < 7; mip++) {
      d3d12_feedback_transcode_extent(&fb, mip, &other, mip, &w, &h);
      CHECK(w == cover_100[mip] && h == cover_100[mip]);
   }
   d3d12_feedback_decoded_extent(100, 100, 1, 8, 8, &dw, &dh);
   CHECK(dw == 7 && dh == 7);
   /* 0 级仍须不小于解码尺寸。 */
   other.Width = 12;
   check_reject(d3d12_feedback_transcode_valid(
                   &fb, &other,
                   D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
                   UINT32_MAX, UINT32_MAX, NULL, &err),
                &err, "Width", 12);
   other.Width = 13;
   /* 两端子资源号不同：各按自己的级转码。 */
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073, 1, 8,
      NULL, &err));
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073, 1, 9,
      NULL, &err));
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073, 1, 9,
      NULL, &err));
   d3d12_feedback_transcode_extent(&fb, 1, &other, 2, &w, &h);
   CHECK(w == 3 && h == 3);
   d3d12_feedback_transcode_extent(&fb, 2, &other, 0, &w, &h);
   CHECK(w == 4 && h == 4);
   {
      D3D12DDI_RECT rect = {0, 0, 7, 3};

      CHECK(d3d12_feedback_transcode_valid(
         &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073, 1,
         9, &rect, &err));
      rect.right = 8;
      check_reject(d3d12_feedback_transcode_valid(
                      &fb, &other,
                      D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073, 1,
                      9, &rect, &err),
                   &err, "pSrcRect.right", 8);
      rect.left = 10;
      rect.right = 13;
      CHECK(d3d12_feedback_transcode_valid(
         &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073, 7,
         9, &rect, &err));
      rect.left = 9;
      rect.bottom = 4;
      CHECK(d3d12_feedback_transcode_valid(
         &fb, &other, D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073, 2,
         7, &rect, &err));
      rect.right = 14;
      check_reject(d3d12_feedback_transcode_valid(
                      &fb, &other,
                      D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073, 2,
                      7, &rect, &err),
                   &err, "pSrcRect.right", 14);
   }

   fb = make_feedback(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256, 256, 9,
                      1, 8, 8);
   fb.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x98u;
   other = make_texture(DXGI_FORMAT_R8_UINT, 32, 32, 1, 1);
   d3d12_feedback_transcode_extent(&fb, 0, &other, 0, &w, &h);
   CHECK(w == 32 && h == 32);
   /* 缓冲一端没有级，取解码尺寸。 */
   other = make_buffer(1024);
   d3d12_feedback_transcode_extent(&fb, 0, &other, 0, &w, &h);
   CHECK(w == 32 && h == 32);

   fb = make_feedback(DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE, 64,
                      64, 7, 1, 4, 4);
   fb.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x98u;
   other = make_texture(DXGI_FORMAT_R8_UINT, 16, 16, 7, 1);
   CHECK(d3d12_feedback_transcode_valid(
      &fb, &other, D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073,
      UINT32_MAX, UINT32_MAX, NULL, &err));
   for (mip = 0; mip < 7; mip++) {
      d3d12_feedback_transcode_extent(&fb, mip, &other, mip, &w, &h);
      CHECK(w == cover_64[mip] && h == cover_64[mip]);
   }
}

int
main(void)
{
   case_formats_and_desc();
   case_mip_regions();
   case_extents();
   case_desc_equal();
   case_subresources();
   case_transcode();
   case_board_descs();
   case_transcode_coverage();

   printf("d3d12_feedback_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
