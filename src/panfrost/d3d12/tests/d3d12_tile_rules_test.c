/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 保留（平铺）资源规则头 d3d12_tile_rules.h 的单元测试。
 *
 * 被测代码为 header-only 纯规则函数，不建设备、不分配堆内存，逐项核对：
 *   1. DDI 枚举边界与常量核对（含未定布局与无标志取值）；
 *   2. 标准块形状（缓冲 65536x1x1、二维 8/16/32/64/128 位 1x/4x 与 BC1/BC7，
 *      以及 96 位、带模板、视频格式、三维/一维、非法采样数与 128 位 4x 拒绝）；
 *   3. Tier 1 与 Tier 2 的打包起点与块号空间（含多切片带打包段、缓冲与溢出）；
 *   4. 区域展开与 UpdateTileMappings 范围配给（含 UseBox 跨级拒绝、乘积不等、
 *      标志 0x3/0x8 拒绝、总块数不等、打包级 Y=1 拒绝、SKIP 与后写覆盖、数组
 *      Depth 跨切片及 API 空指针缺省）；
 *   5. 打包段整体检查（0 块与全映射通过，1 块与 2 块局部映射拒绝）；
 *   6. CopyTiles 每块像素盒与缓冲偏移（含右/下缘裁剪、BC1 行距、部分缓冲块、
 *      BufferStartOffsetInBytes=4096 非对齐拒绝及访问打包块拒绝）；
 *   7. 层级判定：全部满足为 2；层级 1 与层级 2 的每一条单独不满足各一次（回答
 *      的档、原因与掩码）；mip 尾的早、晚、没有读数、只有上界四种；按
 *      residencyAlignedMipSize 取的上界（B 表项 0 早于 1）；开关 0、1、2、3 与
 *      非法取值的截断；架构表；开发板实测的一组（G610 v10、11_0）答 1。
 *
 * 输入取 DDI 头的基准值：D3D12DDI_TL_UNDEFINED 与
 * D3D12DDI_TILE_RANGE_FLAG_NONE 等。
 * 文档：D12-ADV-TIL3D、D12-TILE
 */

#include "d3d12_tile_rules.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

_Static_assert(D3D12_TILE_SIZE_BYTES == 65536u, "tile size must be 64 KiB");
_Static_assert(D3D12_TILE_PACKED_INDEX == 0xFFFFFFFFu,
               "packed subresource start index must be 0xFFFFFFFF");
_Static_assert(D3D12_TILE_RANGE_FLAGS_KNOWN == 0x7u,
               "known tile range flags mask must be 0x7");
_Static_assert((unsigned)D3D12DDI_TL_UNDEFINED == 0u,
               "D3D12DDI_TL_UNDEFINED must be 0");
_Static_assert((unsigned)D3D12DDI_TL_ROW_MAJOR == 1u,
               "D3D12DDI_TL_ROW_MAJOR must be 1");
_Static_assert((unsigned)D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE == 2u,
               "D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE must be 2");
_Static_assert((unsigned)D3D12DDI_TILE_RANGE_FLAG_NONE == 0u,
               "D3D12DDI_TILE_RANGE_FLAG_NONE must be 0");
_Static_assert((unsigned)D3D12DDI_TILE_RANGE_FLAG_NULL == 0x1u,
               "D3D12DDI_TILE_RANGE_FLAG_NULL must be 0x1");
_Static_assert((unsigned)D3D12DDI_TILE_RANGE_FLAG_SKIP == 0x2u,
               "D3D12DDI_TILE_RANGE_FLAG_SKIP must be 0x2");
_Static_assert((unsigned)D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE == 0x4u,
               "D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE must be 0x4");
_Static_assert((unsigned)D3D12DDI_TILE_MAPPING_FLAG_NONE == 0u,
               "D3D12DDI_TILE_MAPPING_FLAG_NONE must be 0");
_Static_assert((unsigned)D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD == 0x1u,
               "D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD must be 0x1");
_Static_assert((unsigned)D3D12DDI_TILE_COPY_FLAG_NONE == 0u,
               "D3D12DDI_TILE_COPY_FLAG_NONE must be 0");
_Static_assert((unsigned)D3D12DDI_TILED_RESOURCES_TIER_1 == 1u,
               "D3D12DDI_TILED_RESOURCES_TIER_1 must be 1");
_Static_assert((unsigned)D3D12DDI_TILED_RESOURCES_TIER_2 == 2u,
               "D3D12DDI_TILED_RESOURCES_TIER_2 must be 2");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static D3D12DDIARG_CREATERESOURCE_0109
make_res_desc(D3D12DDI_RESOURCE_TYPE type, uint64_t width, unsigned height,
              unsigned array_size, unsigned mips, DXGI_FORMAT format,
              unsigned samples)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = type;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = (UINT16)array_size;
   desc.MipLevels = (UINT16)mips;
   desc.Format = format;
   desc.SampleDesc.Count = samples;
   desc.SampleDesc.Quality = 0;
   desc.Layout = (type == D3D12DDI_RT_BUFFER) ?
      D3D12DDI_TL_ROW_MAJOR : D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   return desc;
}

static void
check_err(const struct d3d12_texture_rules_error *err, const char *field,
          unsigned long long value)
{
   CHECK(err->field != NULL && strcmp(err->field, field) == 0);
   CHECK(err->value == value);
   CHECK(err->reason != NULL && err->reason[0] != '\0');
   CHECK(err->hr == E_INVALIDARG);
}

static void
check_shape_ok(DXGI_FORMAT fmt, unsigned samples, D3D12DDI_RESOURCE_TYPE dim,
               uint32_t exp_w, uint32_t exp_h, uint32_t exp_d,
               uint32_t exp_bytes, uint32_t exp_bw, uint32_t exp_bh,
               bool exp_bc, bool exp_buf)
{
   struct d3d12_tile_shape_info s;
   struct d3d12_texture_rules_error err = { "unchanged", 0xABCD, "unchanged",
                                            (HRESULT)0xDEADBEEF };

   CHECK(d3d12_tile_shape(fmt, samples, dim, &s, &err) == 1);
   CHECK(strcmp(err.field, "unchanged") == 0);
   CHECK(err.value == 0xABCD);
   CHECK(s.width == exp_w);
   CHECK(s.height == exp_h);
   CHECK(s.depth == exp_d);
   CHECK(s.texel_bytes == exp_bytes);
   CHECK(s.block_width == exp_bw);
   CHECK(s.block_height == exp_bh);
   CHECK(s.samples == samples);
   CHECK(s.is_compressed == exp_bc);
   CHECK(s.is_buffer == exp_buf);
}

static void
check_shape_rej(DXGI_FORMAT fmt, unsigned samples, D3D12DDI_RESOURCE_TYPE dim,
                const char *field, unsigned long long value)
{
   struct d3d12_tile_shape_info s;
   struct d3d12_texture_rules_error err = { "", 0, "", 0 };

   CHECK(d3d12_tile_shape(fmt, samples, dim, &s, &err) == 0);
   check_err(&err, field, value);
}

static void
case_tile_shape(void)
{
   /* 缓冲返回 65536x1x1 字节口径。 */
   check_shape_ok(DXGI_FORMAT_UNKNOWN, 1u, D3D12DDI_RT_BUFFER, 65536u, 1u, 1u,
                  1u, 1u, 1u, false, true);
   check_shape_rej(DXGI_FORMAT_UNKNOWN, 4u, D3D12DDI_RT_BUFFER,
                   "SampleDesc.Count", 4u);
   check_shape_rej(DXGI_FORMAT_R8G8B8A8_UNORM, 1u, D3D12DDI_RT_BUFFER, "Format",
                   (unsigned long long)DXGI_FORMAT_R8G8B8A8_UNORM);

   /* 标准块形状 8/16/32/64/128 位五行，含 1x 与 4x（块内宽高按格式每像素字节与
    * 64 KiB 块换算）。 */
   check_shape_ok(DXGI_FORMAT_R8_UNORM, 1u, D3D12DDI_RT_TEXTURE2D, 256u, 256u,
                  1u, 1u, 1u, 1u, false, false);
   check_shape_ok(DXGI_FORMAT_R8_UNORM, 4u, D3D12DDI_RT_TEXTURE2D, 128u, 128u,
                  1u, 1u, 1u, 1u, false, false);

   check_shape_ok(DXGI_FORMAT_R16_FLOAT, 1u, D3D12DDI_RT_TEXTURE2D, 256u, 128u,
                  1u, 2u, 1u, 1u, false, false);
   check_shape_ok(DXGI_FORMAT_D16_UNORM, 1u, D3D12DDI_RT_TEXTURE2D, 256u, 128u,
                  1u, 2u, 1u, 1u, false, false);
   check_shape_ok(DXGI_FORMAT_R16_FLOAT, 4u, D3D12DDI_RT_TEXTURE2D, 128u, 64u,
                  1u, 2u, 1u, 1u, false, false);

   check_shape_ok(DXGI_FORMAT_R8G8B8A8_UNORM, 1u, D3D12DDI_RT_TEXTURE2D, 128u,
                  128u, 1u, 4u, 1u, 1u, false, false);
   check_shape_ok(DXGI_FORMAT_R8G8B8A8_TYPELESS, 1u, D3D12DDI_RT_TEXTURE2D,
                  128u, 128u, 1u, 4u, 1u, 1u, false, false);
   check_shape_ok(DXGI_FORMAT_D32_FLOAT, 1u, D3D12DDI_RT_TEXTURE2D, 128u, 128u,
                  1u, 4u, 1u, 1u, false, false);
   check_shape_ok(DXGI_FORMAT_R8G8B8A8_UNORM, 4u, D3D12DDI_RT_TEXTURE2D, 64u,
                  64u, 1u, 4u, 1u, 1u, false, false);

   check_shape_ok(DXGI_FORMAT_R16G16B16A16_FLOAT, 1u, D3D12DDI_RT_TEXTURE2D,
                  128u, 64u, 1u, 8u, 1u, 1u, false, false);
   check_shape_ok(DXGI_FORMAT_R16G16B16A16_FLOAT, 4u, D3D12DDI_RT_TEXTURE2D,
                  64u, 32u, 1u, 8u, 1u, 1u, false, false);

   check_shape_ok(DXGI_FORMAT_R32G32B32A32_FLOAT, 1u, D3D12DDI_RT_TEXTURE2D,
                  64u, 64u, 1u, 16u, 1u, 1u, false, false);

   /* BC1/BC4（8 字节 4x4 块）与 BC2/BC3/BC5/BC6H/BC7（16 字节 4x4 块）。 */
   check_shape_ok(DXGI_FORMAT_BC1_UNORM, 1u, D3D12DDI_RT_TEXTURE2D, 512u, 256u,
                  1u, 8u, 4u, 4u, true, false);
   check_shape_ok(DXGI_FORMAT_BC4_UNORM, 1u, D3D12DDI_RT_TEXTURE2D, 512u, 256u,
                  1u, 8u, 4u, 4u, true, false);
   check_shape_ok(DXGI_FORMAT_BC7_UNORM, 1u, D3D12DDI_RT_TEXTURE2D, 256u, 256u,
                  1u, 16u, 4u, 4u, true, false);
   check_shape_ok(DXGI_FORMAT_BC7_TYPELESS, 1u, D3D12DDI_RT_TEXTURE2D, 256u,
                  256u, 1u, 16u, 4u, 4u, true, false);

   /* 逐项核拒绝：96 位、带模板、视频格式、三维/一维、2 倍采样、128 位配 4 倍、BC 配 4 倍。 */
   check_shape_rej(DXGI_FORMAT_R32G32B32_FLOAT, 1u, D3D12DDI_RT_TEXTURE2D,
                   "Format", (unsigned long long)DXGI_FORMAT_R32G32B32_FLOAT);
   check_shape_rej(DXGI_FORMAT_D24_UNORM_S8_UINT, 1u, D3D12DDI_RT_TEXTURE2D,
                   "Format", (unsigned long long)DXGI_FORMAT_D24_UNORM_S8_UINT);
   check_shape_rej(DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 1u, D3D12DDI_RT_TEXTURE2D,
                   "Format",
                   (unsigned long long)DXGI_FORMAT_D32_FLOAT_S8X24_UINT);
   check_shape_rej(DXGI_FORMAT_R24G8_TYPELESS, 1u, D3D12DDI_RT_TEXTURE2D,
                   "Format", (unsigned long long)DXGI_FORMAT_R24G8_TYPELESS);
   check_shape_rej(DXGI_FORMAT_NV12, 1u, D3D12DDI_RT_TEXTURE2D, "Format",
                   (unsigned long long)DXGI_FORMAT_NV12);
   check_shape_rej(DXGI_FORMAT_YUY2, 1u, D3D12DDI_RT_TEXTURE2D, "Format",
                   (unsigned long long)DXGI_FORMAT_YUY2);
   check_shape_rej(DXGI_FORMAT_Y410, 1u, D3D12DDI_RT_TEXTURE2D, "Format",
                   (unsigned long long)DXGI_FORMAT_Y410);
   check_shape_rej(DXGI_FORMAT_P016, 1u, D3D12DDI_RT_TEXTURE2D, "Format",
                   (unsigned long long)DXGI_FORMAT_P016);
   check_shape_rej(DXGI_FORMAT_R8G8B8A8_UNORM, 1u, D3D12DDI_RT_TEXTURE3D,
                   "ResourceType", (unsigned long long)D3D12DDI_RT_TEXTURE3D);
   check_shape_rej(DXGI_FORMAT_R8G8B8A8_UNORM, 1u, D3D12DDI_RT_TEXTURE1D,
                   "ResourceType", (unsigned long long)D3D12DDI_RT_TEXTURE1D);
   check_shape_rej(DXGI_FORMAT_R8G8B8A8_UNORM, 2u, D3D12DDI_RT_TEXTURE2D,
                   "SampleDesc.Count", 2u);
   check_shape_rej(DXGI_FORMAT_R8G8B8A8_UNORM, 0u, D3D12DDI_RT_TEXTURE2D,
                   "SampleDesc.Count", 0u);
   check_shape_rej(DXGI_FORMAT_R32G32B32A32_FLOAT, 4u, D3D12DDI_RT_TEXTURE2D,
                   "SampleDesc.Count", 4u);
   check_shape_rej(DXGI_FORMAT_BC1_UNORM, 4u, D3D12DDI_RT_TEXTURE2D,
                   "SampleDesc.Count", 4u);
   check_shape_rej(DXGI_FORMAT_UNKNOWN, 1u, D3D12DDI_RT_TEXTURE2D, "Format",
                   (unsigned long long)DXGI_FORMAT_UNKNOWN);
   check_shape_rej(DXGI_FORMAT_FORCE_UINT, 1u, D3D12DDI_RT_TEXTURE2D, "Format",
                   (unsigned long long)DXGI_FORMAT_FORCE_UINT);
}

struct exp_mip {
   uint32_t w;
   uint32_t h;
   uint32_t start;
};

static void
check_tiling_case(uint32_t width, uint32_t height, unsigned mips,
                  DXGI_FORMAT fmt, D3D12DDI_TILED_RESOURCES_TIER tier,
                  uint32_t exp_std_mips, uint32_t exp_packed_mips,
                  uint32_t exp_std_tiles, uint32_t packed_tiles_in,
                  const struct exp_mip *exp_mips)
{
   struct d3d12_tile_shape_info shape;
   struct d3d12_tile_space space;
   struct d3d12_texture_rules_error err = { 0 };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned first_packed;
   uint32_t m;

   CHECK(d3d12_tile_shape(fmt, 1u, D3D12DDI_RT_TEXTURE2D, &shape, &err) == 1);
   first_packed = d3d12_tile_first_packed(width, height, mips, &shape, tier);
   CHECK(first_packed == exp_std_mips);
   CHECK(mips - first_packed == exp_packed_mips);

   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, width, height, 1u, mips, fmt, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, exp_packed_mips, packed_tiles_in,
                               &space, &err) == 1);
   CHECK(space.num_standard_mips == exp_std_mips);
   CHECK(space.num_packed_mips == exp_packed_mips);
   CHECK(space.standard_tiles_per_slice == exp_std_tiles);
   CHECK(space.tiles_per_slice == exp_std_tiles + packed_tiles_in);
   CHECK(space.total_tiles == space.tiles_per_slice);

   for (m = 0u; m < exp_std_mips; m++) {
      struct d3d12_tile_subresource_tiling sub;

      CHECK(!space.mips[m].is_packed);
      CHECK(space.mips[m].width_in_tiles == exp_mips[m].w);
      CHECK(space.mips[m].height_in_tiles == exp_mips[m].h);
      CHECK(space.mips[m].start_tile_in_slice == exp_mips[m].start);
      CHECK(d3d12_tile_space_subresource(&space, m, &sub, &err) == 1);
      CHECK(sub.width_in_tiles == exp_mips[m].w);
      CHECK(sub.height_in_tiles == exp_mips[m].h);
      CHECK(sub.depth_in_tiles == 1u);
      CHECK(sub.start_tile_index_in_overall_resource == exp_mips[m].start);
   }

   for (m = exp_std_mips; m < mips; m++) {
      struct d3d12_tile_subresource_tiling sub;

      CHECK(space.mips[m].is_packed);
      CHECK(space.mips[m].start_tile_in_slice == D3D12_TILE_PACKED_INDEX);
      CHECK(d3d12_tile_space_subresource(&space, m, &sub, &err) == 1);
      CHECK(sub.width_in_tiles == 0u);
      CHECK(sub.height_in_tiles == 0u);
      CHECK(sub.depth_in_tiles == 0u);
      CHECK(sub.start_tile_index_in_overall_resource ==
            D3D12_TILE_PACKED_INDEX);
   }
}

static void
case_tile_space(void)
{
   struct d3d12_tile_shape_info shape;
   struct d3d12_tile_space space;
   struct d3d12_tile_subresource_tiling sub;
   struct d3d12_texture_rules_error err = { 0 };
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   /* A~E 五张纹理按 Tier 1 与 Tier 2 各核一遍（打包起点按各层块数与起始块累加）。 */
   static const struct exp_mip a_mips[] = {
      { 8u, 8u, 0u },
      { 4u, 4u, 64u },
      { 2u, 2u, 80u },
      { 1u, 1u, 84u },
   };
   static const struct exp_mip b_t2_mips[] = {
      { 3u, 2u, 0u },
   };
   static const struct exp_mip c_mips[] = {
      { 4u, 8u, 0u },
      { 2u, 4u, 32u },
      { 1u, 2u, 40u },
   };
   static const struct exp_mip d_mips[] = {
      { 4u, 4u, 0u },
      { 2u, 2u, 16u },
      { 1u, 1u, 20u },
   };
   static const struct exp_mip e_mips[] = {
      { 16u, 16u, 0u },
      { 8u, 8u, 256u },
      { 4u, 4u, 320u },
      { 2u, 2u, 336u },
      { 1u, 1u, 340u },
   };

   check_tiling_case(1024u, 1024u, 11u, DXGI_FORMAT_R8G8B8A8_UNORM,
                     D3D12DDI_TILED_RESOURCES_TIER_1, 4u, 7u, 85u, 1u, a_mips);
   check_tiling_case(1024u, 1024u, 11u, DXGI_FORMAT_R8G8B8A8_UNORM,
                     D3D12DDI_TILED_RESOURCES_TIER_2, 4u, 7u, 85u, 1u, a_mips);

   /* B（300x200）：Tier 1 标准级 0 个、打包级 9 个；Tier 2 标准级 1 个（3x2=6 块）。 */
   check_tiling_case(300u, 200u, 9u, DXGI_FORMAT_R8G8B8A8_UNORM,
                     D3D12DDI_TILED_RESOURCES_TIER_1, 0u, 9u, 0u, 1u, NULL);
   check_tiling_case(300u, 200u, 9u, DXGI_FORMAT_R8G8B8A8_UNORM,
                     D3D12DDI_TILED_RESOURCES_TIER_2, 1u, 8u, 6u, 1u, b_t2_mips);

   check_tiling_case(2048u, 2048u, 12u, DXGI_FORMAT_BC1_UNORM,
                     D3D12DDI_TILED_RESOURCES_TIER_1, 3u, 9u, 42u, 1u, c_mips);
   check_tiling_case(2048u, 2048u, 12u, DXGI_FORMAT_BC1_UNORM,
                     D3D12DDI_TILED_RESOURCES_TIER_2, 3u, 9u, 42u, 1u, c_mips);

   check_tiling_case(512u, 256u, 10u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                     D3D12DDI_TILED_RESOURCES_TIER_1, 3u, 7u, 21u, 1u, d_mips);
   check_tiling_case(512u, 256u, 10u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                     D3D12DDI_TILED_RESOURCES_TIER_2, 3u, 7u, 21u, 1u, d_mips);

   check_tiling_case(4096u, 4096u, 13u, DXGI_FORMAT_R8_UNORM,
                     D3D12DDI_TILED_RESOURCES_TIER_1, 5u, 8u, 341u, 1u, e_mips);
   check_tiling_case(4096u, 4096u, 13u, DXGI_FORMAT_R8_UNORM,
                     D3D12DDI_TILED_RESOURCES_TIER_2, 5u, 8u, 341u, 1u, e_mips);

   /* 多切片数组纹理：每切片标准块后紧跟本切片的打包块。 */
   CHECK(d3d12_tile_shape(DXGI_FORMAT_R8G8B8A8_UNORM, 1u,
                          D3D12DDI_RT_TEXTURE2D, &shape, &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 1024u, 1024u, 2u, 11u,
                        DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 7u, 1u, &space, &err) == 1);
   CHECK(space.tiles_per_slice == 86u);
   CHECK(space.total_tiles == 172u);
   CHECK(d3d12_tile_space_slice_packed_start(&space, 0u) == 85u);
   CHECK(d3d12_tile_space_slice_packed_start(&space, 1u) == 171u);
   CHECK(d3d12_tile_space_subresource(&space, 11u, &sub, &err) == 1);
   CHECK(sub.start_tile_index_in_overall_resource == 86u);
   CHECK(d3d12_tile_space_subresource(&space, 12u, &sub, &err) == 1);
   CHECK(sub.start_tile_index_in_overall_resource == 150u);
   CHECK(d3d12_tile_space_subresource(&space, 15u, &sub, &err) == 1);
   CHECK(sub.start_tile_index_in_overall_resource == D3D12_TILE_PACKED_INDEX);
   CHECK(d3d12_tile_space_subresource(&space, 22u, &sub, &err) == 0);
   check_err(&err, "Subresource", 22u);

   /* 缓冲块号空间与总块数超过 UINT32_MAX 拒绝。 */
   CHECK(d3d12_tile_shape(DXGI_FORMAT_UNKNOWN, 1u, D3D12DDI_RT_BUFFER, &shape,
                          &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_BUFFER, 200000ull, 1u, 1u, 1u,
                        DXGI_FORMAT_UNKNOWN, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 0u, 0u, &space, &err) == 1);
   CHECK(space.total_tiles == 4u);
   CHECK(space.standard_tiles_per_slice == 4u);
   CHECK(space.num_packed_mips == 0u);

   desc.Width = ((uint64_t)UINT32_MAX + 1ull) * (uint64_t)D3D12_TILE_SIZE_BYTES;
   CHECK(d3d12_tile_space_init(&desc, &shape, 0u, 0u, &space, &err) == 0);
   check_err(&err, "Width", desc.Width);

   /* 二维数组与超大打包块数相乘超过 UINT32_MAX 同样拒绝。 */
   CHECK(d3d12_tile_shape(DXGI_FORMAT_R8G8B8A8_UNORM, 1u,
                          D3D12DDI_RT_TEXTURE2D, &shape, &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 1024u, 1024u, 2048u, 11u,
                        DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 7u, 3000000u, &space, &err) == 0);
   check_err(&err, "total_tiles", (85ull + 3000000ull) * 2048ull);
}

static void
apply_updates(const struct d3d12_tile_update *updates, uint32_t count,
              bool *mapped, uint32_t *heap_tiles)
{
   for (uint32_t i = 0u; i < count; i++) {
      uint32_t t = updates[i].resource_tile;
      mapped[t] = updates[i].mapped;
      heap_tiles[t] = updates[i].heap_tile;
   }
}

static void
case_region_and_update(void)
{
   struct d3d12_tile_shape_info shape;
   struct d3d12_tile_space space, arr_space;
   struct d3d12_texture_rules_error err = { 0 };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_tile_update updates[64];
   uint32_t tiles[64];
   uint32_t count = 0u;
   bool mapped[32] = { false };
   uint32_t heap_tiles[32] = { 0 };

   /* 512x512 RGBA8 mips=3 共 21 块，mip0 4x4@0、mip1 2x2@16、mip2 1x1@20；
    * 块号按块内行列与 mip 起始块累加。 */
   CHECK(d3d12_tile_shape(DXGI_FORMAT_R8G8B8A8_UNORM, 1u,
                          D3D12DDI_RT_TEXTURE2D, &shape, &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 512u, 512u, 1u, 3u,
                        DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 0u, 0u, &space, &err) == 1);
   CHECK(space.total_tiles == 21u);

   /* 用例 1：box (1,1,0,0) 2x2x1 NumTiles=4，NONE 堆块 10；按 UpdateTileMappings
    * 的盒展开。 */
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c = { 1u, 1u, 0u, 0u };
      D3D12DDI_TILE_REGION_SIZE s = { 4u, TRUE, 2u, 2u, 1u };
      D3D12DDI_TILE_RANGE_FLAGS rf = D3D12DDI_TILE_RANGE_FLAG_NONE;
      UINT hs = 10u;
      UINT rc = 4u;

      CHECK(d3d12_tile_plan_update(&space, 1u, &c, &s, 1u, &rf, &hs, &rc,
                                   updates, 64u, &count, &err) == 1);
      CHECK(count == 4u);
      CHECK(updates[0].resource_tile == 5u && updates[0].mapped &&
            updates[0].heap_tile == 10u);
      CHECK(updates[1].resource_tile == 6u && updates[1].mapped &&
            updates[1].heap_tile == 11u);
      CHECK(updates[2].resource_tile == 9u && updates[2].mapped &&
            updates[2].heap_tile == 12u);
      CHECK(updates[3].resource_tile == 10u && updates[3].mapped &&
            updates[3].heap_tile == 13u);
      apply_updates(updates, count, mapped, heap_tiles);
   }

   /* 用例 2：linear (2,3,0,0) NumTiles=4（跨越 mip0 14..15 与 mip1 16..17），
    * REUSE 7 两块、SKIP 一块、NULL 一块；按范围标志与计数配给堆块。 */
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c = { 2u, 3u, 0u, 0u };
      D3D12DDI_TILE_REGION_SIZE s = { 4u, FALSE, 0u, 0u, 0u };
      D3D12DDI_TILE_RANGE_FLAGS rf[3] = {
         D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE,
         D3D12DDI_TILE_RANGE_FLAG_SKIP,
         D3D12DDI_TILE_RANGE_FLAG_NULL,
      };
      UINT hs[3] = { 7u, 0u, 0u };
      UINT rc[3] = { 2u, 1u, 1u };

      CHECK(d3d12_tile_plan_update(&space, 1u, &c, &s, 3u, rf, hs, rc, updates,
                                   64u, &count, &err) == 1);
      CHECK(count == 3u);
      CHECK(updates[0].resource_tile == 14u && updates[0].mapped &&
            updates[0].heap_tile == 7u);
      CHECK(updates[1].resource_tile == 15u && updates[1].mapped &&
            updates[1].heap_tile == 7u);
      CHECK(updates[2].resource_tile == 17u && !updates[2].mapped);
      apply_updates(updates, count, mapped, heap_tiles);
      CHECK(!mapped[16]);
   }

   /* 用例 3：两个区域重叠，块 1 被第二个区域覆盖成堆块 30；后写覆盖前写。 */
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c[2] = {
         { 0u, 0u, 0u, 0u },
         { 1u, 0u, 0u, 0u },
      };
      D3D12DDI_TILE_REGION_SIZE s[2] = {
         { 2u, TRUE, 2u, 1u, 1u },
         { 1u, FALSE, 0u, 0u, 0u },
      };
      D3D12DDI_TILE_RANGE_FLAGS rf[2] = {
         D3D12DDI_TILE_RANGE_FLAG_NONE,
         D3D12DDI_TILE_RANGE_FLAG_NONE,
      };
      UINT hs[2] = { 0u, 30u };
      UINT rc[2] = { 2u, 1u };

      CHECK(d3d12_tile_plan_update(&space, 2u, c, s, 2u, rf, hs, rc, updates,
                                   64u, &count, &err) == 1);
      CHECK(count == 2u);
      CHECK(updates[0].resource_tile == 0u && updates[0].mapped &&
            updates[0].heap_tile == 0u);
      CHECK(updates[1].resource_tile == 1u && updates[1].mapped &&
            updates[1].heap_tile == 30u);
      apply_updates(updates, count, mapped, heap_tiles);

      CHECK(mapped[0] && heap_tiles[0] == 0u);
      CHECK(mapped[1] && heap_tiles[1] == 30u);
      CHECK(mapped[5] && heap_tiles[5] == 10u);
      CHECK(mapped[6] && heap_tiles[6] == 11u);
      CHECK(mapped[9] && heap_tiles[9] == 12u);
      CHECK(mapped[10] && heap_tiles[10] == 13u);
      CHECK(mapped[14] && heap_tiles[14] == 7u);
      CHECK(mapped[15] && heap_tiles[15] == 7u);
      CHECK(!mapped[16] && !mapped[17]);
   }

   /* API 缺省：pCoords==NULL 且 pSizes==NULL 映整资源；pRangeTileCounts==NULL 单范围取总块数。 */
   {
      D3D12DDI_TILE_RANGE_FLAGS rf = D3D12DDI_TILE_RANGE_FLAG_NULL;

      CHECK(d3d12_tile_plan_update(&space, 1u, NULL, NULL, 1u, &rf, NULL, NULL,
                                   updates, 64u, &count, &err) == 1);
      CHECK(count == 21u);
      CHECK(updates[0].resource_tile == 0u && !updates[0].mapped);
      CHECK(updates[20].resource_tile == 20u && !updates[20].mapped);
   }

   /* 仅 pSizes==NULL 时每个区域默认 1 块；pRangeTileCounts==NULL 多范围时每范围 1 块。 */
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c[2] = {
         { 0u, 0u, 0u, 1u },
         { 0u, 0u, 0u, 2u },
      };
      UINT hs[2] = { 100u, 200u };

      CHECK(d3d12_tile_plan_update(&space, 2u, c, NULL, 2u, NULL, hs, NULL,
                                   updates, 64u, &count, &err) == 1);
      CHECK(count == 2u);
      CHECK(updates[0].resource_tile == 16u && updates[0].heap_tile == 100u);
      CHECK(updates[1].resource_tile == 20u && updates[1].heap_tile == 200u);
   }

   /* 多切片与打包级：UseBox 的 Depth 走下一切片，任意打包子资源都指到本切片打包段。 */
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 1024u, 1024u, 2u, 11u,
                        DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 7u, 1u, &arr_space, &err) == 1);
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c = { 1u, 1u, 0u, 1u };
      D3D12DDI_TILE_REGION_SIZE s = { 4u, TRUE, 2u, 1u, 2u };

      CHECK(d3d12_tile_expand_region(&arr_space, &c, &s, tiles, 64u, &count,
                                     &err) == 1);
      CHECK(count == 4u);
      CHECK(tiles[0] == 69u && tiles[1] == 70u && tiles[2] == 155u &&
            tiles[3] == 156u);
   }
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c4 = { 0u, 0u, 0u, 15u };
      D3D12DDI_TILED_RESOURCE_COORDINATE c10 = { 0u, 0u, 0u, 21u };
      D3D12DDI_TILE_REGION_SIZE s = { 1u, FALSE, 0u, 0u, 0u };
      uint32_t t1 = 0u, t2 = 0u;

      CHECK(d3d12_tile_expand_region(&arr_space, &c4, &s, &t1, 1u, &count,
                                     &err) == 1);
      CHECK(d3d12_tile_expand_region(&arr_space, &c10, &s, &t2, 1u, &count,
                                     &err) == 1);
      CHECK(t1 == 171u && t2 == 171u);
   }

   /* 拒绝情况：标志 0x3、0x8 拒绝；总块数不等拒绝；UseBox 跨 mip/落打包拒绝；
    * 乘积不等拒绝；打包级 Y=1 拒绝。 */
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c = { 0u, 0u, 0u, 0u };
      D3D12DDI_TILE_REGION_SIZE s = { 1u, FALSE, 0u, 0u, 0u };
      D3D12DDI_TILE_RANGE_FLAGS rf_bad1 = (D3D12DDI_TILE_RANGE_FLAGS)0x3u;
      D3D12DDI_TILE_RANGE_FLAGS rf_bad2 = (D3D12DDI_TILE_RANGE_FLAGS)0x8u;
      D3D12DDI_TILE_RANGE_FLAGS rf_ok = D3D12DDI_TILE_RANGE_FLAG_NULL;
      UINT rc1 = 1u, rc2 = 2u;

      CHECK(d3d12_tile_plan_update(&space, 1u, &c, &s, 1u, &rf_bad1, NULL, &rc1,
                                   updates, 64u, &count, &err) == 0);
      check_err(&err, "pRangeFlags", 0x3u);

      CHECK(d3d12_tile_plan_update(&space, 1u, &c, &s, 1u, &rf_bad2, NULL, &rc1,
                                   updates, 64u, &count, &err) == 0);
      check_err(&err, "pRangeFlags", 0x8u);

      CHECK(d3d12_tile_plan_update(&space, 1u, &c, &s, 1u, &rf_ok, NULL, &rc2,
                                   updates, 64u, &count, &err) == 0);
      check_err(&err, "NumRanges", 2u);
   }
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c_edge = { 0u, 3u, 0u, 0u };
      D3D12DDI_TILE_REGION_SIZE s_cross = { 2u, TRUE, 1u, 2u, 1u };
      D3D12DDI_TILE_REGION_SIZE s_mismatch = { 3u, TRUE, 2u, 2u, 1u };
      D3D12DDI_TILED_RESOURCE_COORDINATE c_packed = { 0u, 1u, 0u, 4u };
      D3D12DDI_TILE_REGION_SIZE s_packed_lin = { 1u, FALSE, 0u, 0u, 0u };
      D3D12DDI_TILE_REGION_SIZE s_packed_box = { 1u, TRUE, 1u, 1u, 1u };

      CHECK(d3d12_tile_expand_region(&space, &c_edge, &s_cross, tiles, 64u,
                                     &count, &err) == 0);
      check_err(&err, "Y", 5u);

      CHECK(d3d12_tile_expand_region(&space, &c_edge, &s_mismatch, tiles, 64u,
                                     &count, &err) == 0);
      check_err(&err, "NumTiles", 3u);

      CHECK(d3d12_tile_expand_region(&arr_space, &c_packed, &s_packed_lin, tiles,
                                     64u, &count, &err) == 0);
      check_err(&err, "Y", 1u);

      c_packed.Y = 0u;
      CHECK(d3d12_tile_expand_region(&arr_space, &c_packed, &s_packed_box, tiles,
                                     64u, &count, &err) == 0);
      check_err(&err, "UseBox", 1u);
   }
}

static void
case_packed_check(void)
{
   struct d3d12_tile_shape_info shape;
   struct d3d12_tile_space space1, space2, arr_space2;
   struct d3d12_texture_rules_error err = { 0 };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   bool table[256];

   CHECK(d3d12_tile_shape(DXGI_FORMAT_R8G8B8A8_UNORM, 1u,
                          D3D12DDI_RT_TEXTURE2D, &shape, &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 1024u, 1024u, 1u, 11u,
                        DXGI_FORMAT_R8G8B8A8_UNORM, 1u);

   /* 资源 A 打包段 1 块：0 块与 1 块均合法。 */
   CHECK(d3d12_tile_space_init(&desc, &shape, 7u, 1u, &space1, &err) == 1);
   memset(table, 0, sizeof(table));
   CHECK(d3d12_tile_check_packed(&space1, table, &err) == 1);
   table[85] = true;
   CHECK(d3d12_tile_check_packed(&space1, table, &err) == 1);

   /* 改成打包 2 块的资源：0 块与 2 块合法，仅映射 1 块拒绝。 */
   CHECK(d3d12_tile_space_init(&desc, &shape, 7u, 2u, &space2, &err) == 1);
   memset(table, 0, sizeof(table));
   CHECK(d3d12_tile_check_packed(&space2, table, &err) == 1);
   table[85] = true;
   CHECK(d3d12_tile_check_packed(&space2, table, &err) == 0);
   check_err(&err, "packed_tiles", 1u);
   table[86] = true;
   CHECK(d3d12_tile_check_packed(&space2, table, &err) == 1);

   /* 叠算更新列表检查：第二切片局部映射时同样拒绝。 */
   desc.DepthOrArraySize = 2u;
   CHECK(d3d12_tile_space_init(&desc, &shape, 7u, 2u, &arr_space2, &err) == 1);
   {
      struct d3d12_tile_update upd_ok[2] = {
         { 85u, 0u, true },
         { 86u, 1u, true },
      };
      struct d3d12_tile_update upd_bad = { 172u, 2u, true };
      struct d3d12_tile_update upd_mix[3] = {
         { 85u, 0u, true },
         { 86u, 1u, true },
         { 172u, 2u, true },
      };

      memset(table, 0, sizeof(table));
      CHECK(d3d12_tile_check_packed_after_updates(&arr_space2, table, false,
                                                  upd_ok, 2u, &err) == 1);
      CHECK(d3d12_tile_check_packed_after_updates(&arr_space2, table, false,
                                                  &upd_bad, 1u, &err) == 0);
      check_err(&err, "packed_tiles", 1u);
      CHECK(d3d12_tile_check_packed_after_updates(&arr_space2, table, false,
                                                  upd_mix, 3u, &err) == 0);
      check_err(&err, "packed_tiles", 1u);
   }
}

static void
case_copy_tiles(void)
{
   struct d3d12_tile_shape_info shape;
   struct d3d12_tile_space space, b_space, bc_space, buf_space, a_space;
   struct d3d12_texture_rules_error err = { 0 };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_tile_copy_item items[8];
   uint32_t count = 0u;

   /* 512x512 RGBA8 mip0 box (1,2) 2x1，BufferStartOffsetInBytes=131072；
    * 像素盒按块坐标与块 128×128 换算。 */
   CHECK(d3d12_tile_shape(DXGI_FORMAT_R8G8B8A8_UNORM, 1u,
                          D3D12DDI_RT_TEXTURE2D, &shape, &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 512u, 512u, 1u, 3u,
                        DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 0u, 0u, &space, &err) == 1);
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c = { 1u, 2u, 0u, 0u };
      D3D12DDI_TILE_REGION_SIZE s = { 2u, TRUE, 2u, 1u, 1u };

      CHECK(d3d12_tile_copy_plan(&space, &c, &s, 131072ull, items, 8u, &count,
                                 &err) == 1);
      CHECK(count == 2u);
      CHECK(items[0].subresource == 0u);
      CHECK(items[0].x == 128u && items[0].y == 256u && items[0].z == 0u);
      CHECK(items[0].width == 128u && items[0].height == 128u &&
            items[0].depth == 1u);
      CHECK(items[0].buffer_offset == 131072ull);
      CHECK(items[0].buffer_row_pitch == 512u && items[0].rows == 128u);
      CHECK(items[0].valid_bytes == 65536u);

      CHECK(items[1].subresource == 0u);
      CHECK(items[1].x == 256u && items[1].y == 256u && items[1].z == 0u);
      CHECK(items[1].width == 128u && items[1].height == 128u &&
            items[1].depth == 1u);
      CHECK(items[1].buffer_offset == 196608ull);
      CHECK(items[1].buffer_row_pitch == 512u && items[1].rows == 128u);
      CHECK(items[1].valid_bytes == 65536u);

      /* BufferStartOffsetInBytes=4096 拒绝。 */
      CHECK(d3d12_tile_copy_plan(&space, &c, &s, 4096ull, items, 8u, &count,
                                 &err) == 0);
      check_err(&err, "BufferStartOffsetInBytes", 4096ull);
   }

   /* 右下缘裁剪到 mip 尺寸，但缓冲行距仍保持整块宽 512 字节。 */
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 300u, 200u, 1u, 9u,
                        DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 8u, 1u, &b_space, &err) == 1);
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c = { 2u, 1u, 0u, 0u };
      D3D12DDI_TILE_REGION_SIZE s = { 1u, TRUE, 1u, 1u, 1u };

      CHECK(d3d12_tile_copy_plan(&b_space, &c, &s, 0ull, items, 8u, &count,
                                 &err) == 1);
      CHECK(count == 1u);
      CHECK(items[0].x == 256u && items[0].y == 128u);
      CHECK(items[0].width == 44u && items[0].height == 72u);
      CHECK(items[0].buffer_row_pitch == 512u && items[0].rows == 72u);
   }

   /* BC1 整块行距按 4x4 块口径：(512 / 4) * 8 = 1024，64 块行。 */
   CHECK(d3d12_tile_shape(DXGI_FORMAT_BC1_UNORM, 1u, D3D12DDI_RT_TEXTURE2D,
                          &shape, &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 2048u, 2048u, 1u, 12u,
                        DXGI_FORMAT_BC1_UNORM, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 9u, 1u, &bc_space, &err) == 1);
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c = { 0u, 0u, 0u, 0u };
      D3D12DDI_TILE_REGION_SIZE s = { 1u, TRUE, 1u, 1u, 1u };

      CHECK(d3d12_tile_copy_plan(&bc_space, &c, &s, 0ull, items, 8u, &count,
                                 &err) == 1);
      CHECK(items[0].width == 512u && items[0].height == 256u);
      CHECK(items[0].buffer_row_pitch == 1024u && items[0].rows == 64u);
      CHECK(items[0].valid_bytes == 65536u);
   }

   /* 200000 字节保留缓冲共 4 块，末块有效字节 3392；65536 字节一块，
    * 200000 = 3 × 65536 + 3392。 */
   CHECK(d3d12_tile_shape(DXGI_FORMAT_UNKNOWN, 1u, D3D12DDI_RT_BUFFER, &shape,
                          &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_BUFFER, 200000ull, 1u, 1u, 1u,
                        DXGI_FORMAT_UNKNOWN, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 0u, 0u, &buf_space, &err) == 1);
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c = { 0u, 0u, 0u, 0u };
      D3D12DDI_TILE_REGION_SIZE s = { 4u, FALSE, 0u, 0u, 0u };

      CHECK(d3d12_tile_copy_plan(&buf_space, &c, &s, 65536ull, items, 8u, &count,
                                 &err) == 1);
      CHECK(count == 4u);
      CHECK(items[0].valid_bytes == 65536u && items[0].buffer_offset == 65536ull);
      CHECK(items[3].resource_byte_offset == 196608ull);
      CHECK(items[3].width == 3392u && items[3].valid_bytes == 3392u);
      CHECK(items[3].buffer_offset == 65536ull + 3ull * 65536ull);
   }

   /* 打包块拒绝（含直接指向打包级与线性区域跨入打包段）。 */
   CHECK(d3d12_tile_shape(DXGI_FORMAT_R8G8B8A8_UNORM, 1u,
                          D3D12DDI_RT_TEXTURE2D, &shape, &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 1024u, 1024u, 1u, 11u,
                        DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   CHECK(d3d12_tile_space_init(&desc, &shape, 7u, 1u, &a_space, &err) == 1);
   {
      D3D12DDI_TILED_RESOURCE_COORDINATE c_pack = { 0u, 0u, 0u, 4u };
      D3D12DDI_TILE_REGION_SIZE s_pack = { 1u, FALSE, 0u, 0u, 0u };
      D3D12DDI_TILED_RESOURCE_COORDINATE c_spill = { 0u, 0u, 0u, 3u };
      D3D12DDI_TILE_REGION_SIZE s_spill = { 2u, FALSE, 0u, 0u, 0u };

      CHECK(d3d12_tile_copy_plan(&a_space, &c_pack, &s_pack, 0ull, items, 8u,
                                 &count, &err) == 0);
      check_err(&err, "Subresource", 4u);

      CHECK(d3d12_tile_copy_plan(&a_space, &c_spill, &s_spill, 0ull, items, 8u,
                                 &count, &err) == 0);
      check_err(&err, "NumTiles", 2u);
   }
}

static void
case_ddi_enum_boundaries(void)
{
   struct d3d12_texture_rules_error err = { 0 };
   struct d3d12_tile_shape_info shape;
   struct d3d12_tile_space space;
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   /* 按头文件输入 D3D12DDI_TL_UNDEFINED 与 D3D12DDI_TILE_RANGE_FLAG_NONE。 */
   CHECK(d3d12_tile_layout_valid(D3D12DDI_RT_TEXTURE2D,
                                 D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE,
                                 &err) == 1);
   CHECK(d3d12_tile_layout_valid(D3D12DDI_RT_BUFFER, D3D12DDI_TL_ROW_MAJOR,
                                 &err) == 1);
   CHECK(d3d12_tile_layout_valid(D3D12DDI_RT_TEXTURE2D, D3D12DDI_TL_UNDEFINED,
                                 &err) == 0);
   check_err(&err, "Layout", (unsigned long long)D3D12DDI_TL_UNDEFINED);
   CHECK(d3d12_tile_layout_valid(D3D12DDI_RT_BUFFER, D3D12DDI_TL_UNDEFINED,
                                 &err) == 0);
   check_err(&err, "Layout", (unsigned long long)D3D12DDI_TL_UNDEFINED);
   CHECK(d3d12_tile_layout_valid(D3D12DDI_RT_TEXTURE2D,
                                 D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,
                                 &err) == 0);
   check_err(&err, "Layout",
             (unsigned long long)D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0);

   /* 几何空间计算对 Layout 取 D3D12DDI_TL_UNDEFINED 的资源描述仍正常求块号。 */
   CHECK(d3d12_tile_shape(DXGI_FORMAT_R8G8B8A8_UNORM, 1u,
                          D3D12DDI_RT_TEXTURE2D, &shape, &err) == 1);
   desc = make_res_desc(D3D12DDI_RT_TEXTURE2D, 256u, 256u, 1u, 1u,
                        DXGI_FORMAT_R8G8B8A8_UNORM, 1u);
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   CHECK(d3d12_tile_space_init(&desc, &shape, 0u, 0u, &space, &err) == 1);
   CHECK(space.total_tiles == 4u);

   CHECK(d3d12_tile_range_flag_valid(D3D12DDI_TILE_RANGE_FLAG_NONE, &err) == 1);
   CHECK(d3d12_tile_range_flag_valid(D3D12DDI_TILE_RANGE_FLAG_NULL, &err) == 1);
   CHECK(d3d12_tile_range_flag_valid(D3D12DDI_TILE_RANGE_FLAG_SKIP, &err) == 1);
   CHECK(d3d12_tile_range_flag_valid(D3D12DDI_TILE_RANGE_FLAG_REUSE_SINGLE_TILE,
                                     &err) == 1);
   CHECK(d3d12_tile_mapping_flags_valid(D3D12DDI_TILE_MAPPING_FLAG_NONE,
                                        &err) == 1);
   CHECK(d3d12_tile_mapping_flags_valid(D3D12DDI_TILE_MAPPING_FLAG_NO_HAZARD,
                                        &err) == 1);
   CHECK(d3d12_tile_mapping_flags_valid((D3D12DDI_TILE_MAPPING_FLAGS)0x2u,
                                        &err) == 0);
   check_err(&err, "Flags", 0x2u);

   CHECK(d3d12_tile_copy_flags_valid(D3D12DDI_TILE_COPY_FLAG_NONE, &err) == 1);
   CHECK(d3d12_tile_copy_flags_valid(
            (D3D12DDI_TILE_COPY_FLAGS)(
               D3D12DDI_TILE_COPY_FLAG_NO_HAZARD |
               D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE),
            &err) == 1);
   CHECK(d3d12_tile_copy_flags_valid(
            (D3D12DDI_TILE_COPY_FLAGS)(
               D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE |
               D3D12DDI_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER),
            &err) == 0);
   check_err(&err, "Flags", 0x6u);
   CHECK(d3d12_tile_copy_flags_valid((D3D12DDI_TILE_COPY_FLAGS)0x8u, &err) == 0);
   check_err(&err, "Flags", 0x8u);
}

/* ---- 7. 层级判定 ----------------------------------------------------------- */

/* 层级 2 规则表各项的层级 2 打包起点（A～E 的 NumStandardMips；300x200 同 B；
 * 640x480 第 2 级 160x120 起、1000x1000 第 3 级 125x125 起小于 128）。 */
static const unsigned tier2_rule[D3D12_TILE_TIER_MIP_CASES] = {
   4u, 1u, 3u, 3u, 5u, 1u, 2u, 3u,
};

/* 全部条件满足的一组输入：mip 尾按精确值、等于层级 2 的打包起点。 */
static void
tier_all_met(struct d3d12_tile_tier_inputs *in)
{
   unsigned i;

   memset(in, 0, sizeof(*in));
   in->entries = true;
   in->features_known = true;
   in->sparse_binding = true;
   in->sparse_residency_buffer = true;
   in->sparse_residency_image_2d = true;
   in->residency_standard_2d_block_shape = true;
   in->buffer_feedback = true;
   in->residency_table = true;
   in->shader_lowering = true;
   in->filter_minmax = true;
   for (i = 0u; i < D3D12_TILE_TIER_MIP_CASES; i++) {
      in->mip_tails[i].known = true;
      in->mip_tails[i].upper_bound = false;
      in->mip_tails[i].first_lod = tier2_rule[i];
   }
   in->level_11_1 = true;
   in->switch_cap = D3D12_TILE_TIER_NO_CAP;
}

static void
case_tier_verdict(void)
{
   struct d3d12_tile_tier_inputs in;
   struct d3d12_tile_tier_result res;
   struct d3d12_tile_sparse_report report;
   bool known;
   unsigned i;

   /* 规则表与层级 2 的打包起点（按块形状与 d3d12_tile_first_packed 算）。 */
   {
      const struct d3d12_tile_tier_mip_case *cases =
         d3d12_tile_tier_mip_cases();
      struct d3d12_tile_shape_info shape;

      for (i = 0u; i < D3D12_TILE_TIER_MIP_CASES; i++) {
         CHECK(d3d12_tile_shape(cases[i].format, 1u, D3D12DDI_RT_TEXTURE2D,
                                &shape, NULL) == 1);
         CHECK(d3d12_tile_first_packed(cases[i].width, cases[i].height,
                                       cases[i].mips, &shape,
                                       D3D12DDI_TILED_RESOURCES_TIER_2) ==
               tier2_rule[i]);
      }
      CHECK(strcmp(cases[1].name, "B") == 0 && cases[1].width == 300u &&
            cases[1].height == 200u && cases[1].mips == 9u);
   }

   /* 全部满足：层级 2，没有不满足的条件。 */
   tier_all_met(&in);
   d3d12_tile_tier_verdict(&in, &res);
   CHECK(res.judged == 2u && res.reported == 2u);
   CHECK(res.tier1_unmet == D3D12_TILE_TIER_MET);
   CHECK(res.tier2_unmet == D3D12_TILE_TIER_MET && res.tier2_mask == 0u);
   CHECK(res.mip_case == -1);

   /* 层级 1 的每一条单独不满足：答 0，层级 2 停在 tier1。 */
   for (i = 0u; i < 6u; i++) {
      static const enum d3d12_tile_tier_cond want[6] = {
         D3D12_TILE_TIER_NO_ENTRIES,
         D3D12_TILE_TIER_NO_FEATURES,
         D3D12_TILE_TIER_NO_SPARSE_BINDING,
         D3D12_TILE_TIER_NO_SPARSE_BUFFER,
         D3D12_TILE_TIER_NO_SPARSE_IMAGE_2D,
         D3D12_TILE_TIER_NO_STANDARD_2D,
      };

      tier_all_met(&in);
      switch (i) {
      case 0: in.entries = false; break;
      case 1: in.features_known = false; break;
      case 2: in.sparse_binding = false; break;
      case 3: in.sparse_residency_buffer = false; break;
      case 4: in.sparse_residency_image_2d = false; break;
      default: in.residency_standard_2d_block_shape = false; break;
      }
      d3d12_tile_tier_verdict(&in, &res);
      CHECK(res.judged == 0u && res.reported == 0u);
      CHECK(res.tier1_unmet == want[i]);
      CHECK(res.tier2_unmet == D3D12_TILE_TIER_NO_TIER1);
      CHECK(res.tier2_mask == (1u << D3D12_TILE_TIER_NO_TIER1));
   }

   /* 层级 2 的每一条单独不满足：答 1，原因是这一条，掩码只有这一位。 */
   for (i = 0u; i < 5u; i++) {
      static const enum d3d12_tile_tier_cond want[5] = {
         D3D12_TILE_TIER_NO_BUFFER_FEEDBACK,
         D3D12_TILE_TIER_NO_RESIDENCY_TABLE,
         D3D12_TILE_TIER_NO_SHADER_LOWERING,
         D3D12_TILE_TIER_NO_FILTER_MINMAX,
         D3D12_TILE_TIER_LEVEL_BELOW_11_1,
      };

      tier_all_met(&in);
      switch (i) {
      case 0: in.buffer_feedback = false; break;
      case 1: in.residency_table = false; break;
      case 2: in.shader_lowering = false; break;
      case 3: in.filter_minmax = false; break;
      default: in.level_11_1 = false; break;
      }
      d3d12_tile_tier_verdict(&in, &res);
      CHECK(res.judged == 1u && res.reported == 1u);
      CHECK(res.tier1_unmet == D3D12_TILE_TIER_MET);
      CHECK(res.tier2_unmet == want[i]);
      CHECK(res.tier2_mask == (1u << want[i]));
      CHECK(res.mip_case == -1);
   }

   /* mip 尾：B 的精确起点 0 早于层级 2 的 1。 */
   tier_all_met(&in);
   in.mip_tails[1].first_lod = 0u;
   d3d12_tile_tier_verdict(&in, &res);
   CHECK(res.judged == 1u && res.tier2_unmet == D3D12_TILE_TIER_MIP_TAIL_EARLY);
   CHECK(res.tier2_mask == (1u << D3D12_TILE_TIER_MIP_TAIL_EARLY));
   CHECK(res.mip_case == 1 && res.mip_tail_lod == 0u && !res.mip_tail_bound &&
         res.mip_rule_lod == 1u);
   /* 精确起点晚于打包起点（后端把规则允许打包的级留成标准）：满足。 */
   tier_all_met(&in);
   in.mip_tails[0].first_lod = 11u;
   d3d12_tile_tier_verdict(&in, &res);
   CHECK(res.judged == 2u && res.mip_case == -1);
   /* E 没有读数：不能核对。 */
   tier_all_met(&in);
   in.mip_tails[4].known = false;
   d3d12_tile_tier_verdict(&in, &res);
   CHECK(res.judged == 1u &&
         res.tier2_unmet == D3D12_TILE_TIER_MIP_TAIL_UNKNOWN);
   CHECK(res.mip_case == 4);
   /* A 只有上界且等于打包起点：真实起点可能更早，不能核对。 */
   tier_all_met(&in);
   in.mip_tails[0].upper_bound = true;
   d3d12_tile_tier_verdict(&in, &res);
   CHECK(res.tier2_unmet == D3D12_TILE_TIER_MIP_TAIL_UNKNOWN &&
         res.mip_case == 0 && res.mip_tail_bound && res.mip_tail_lod == 4u);
   /* A 不能核对、640x480 早：记下早的那一项，原因取 mip_tail。 */
   in.mip_tails[6].first_lod = 1u;
   d3d12_tile_tier_verdict(&in, &res);
   CHECK(res.tier2_unmet == D3D12_TILE_TIER_MIP_TAIL_EARLY);
   CHECK(res.tier2_mask == ((1u << D3D12_TILE_TIER_MIP_TAIL_EARLY) |
                            (1u << D3D12_TILE_TIER_MIP_TAIL_UNKNOWN)));
   CHECK(res.mip_case == 6 && res.mip_tail_lod == 1u && res.mip_rule_lod == 2u);

   /* 上界：后端报 residencyAlignedMipSize 时取层级 1 的打包起点。 */
   {
      static const unsigned tier1_rule[D3D12_TILE_TIER_MIP_CASES] = {
         4u, 0u, 3u, 3u, 5u, 0u, 0u, 0u,
      };

      tier_all_met(&in);
      d3d12_tile_tier_mip_tail_bounds(true, in.mip_tails);
      for (i = 0u; i < D3D12_TILE_TIER_MIP_CASES; i++) {
         CHECK(in.mip_tails[i].known && in.mip_tails[i].upper_bound);
         CHECK(in.mip_tails[i].first_lod == tier1_rule[i]);
      }
      d3d12_tile_tier_verdict(&in, &res);
      CHECK(res.tier2_unmet == D3D12_TILE_TIER_MIP_TAIL_EARLY &&
            res.mip_case == 1 && res.mip_tail_bound &&
            res.mip_tail_lod == 0u && res.mip_rule_lod == 1u);
      d3d12_tile_tier_mip_tail_bounds(false, in.mip_tails);
      for (i = 0u; i < D3D12_TILE_TIER_MIP_CASES; i++)
         CHECK(!in.mip_tails[i].known);
   }

   /* 次序：缓冲的带状态读排在着色器降级之前。 */
   tier_all_met(&in);
   in.shader_lowering = false;
   in.buffer_feedback = false;
   d3d12_tile_tier_verdict(&in, &res);
   CHECK(res.tier2_unmet == D3D12_TILE_TIER_NO_BUFFER_FEEDBACK);

   /* 开关只向下截断。 */
   {
      static const unsigned caps[4] = { 0u, 1u, 2u, D3D12_TILE_TIER_NO_CAP };
      static const unsigned from2[4] = { 0u, 1u, 2u, 2u };
      static const unsigned from1[4] = { 0u, 1u, 1u, 1u };

      for (i = 0u; i < 4u; i++) {
         tier_all_met(&in);
         in.switch_cap = caps[i];
         d3d12_tile_tier_verdict(&in, &res);
         CHECK(res.judged == 2u && res.reported == from2[i]);
         in.level_11_1 = false;
         d3d12_tile_tier_verdict(&in, &res);
         CHECK(res.judged == 1u && res.reported == from1[i]);
      }
   }
   CHECK(d3d12_tile_tier_switch_cap(NULL, &known) == D3D12_TILE_TIER_NO_CAP &&
         known);
   CHECK(d3d12_tile_tier_switch_cap("3", &known) == D3D12_TILE_TIER_NO_CAP &&
         known);
   CHECK(d3d12_tile_tier_switch_cap("0", &known) == 0u && known);
   CHECK(d3d12_tile_tier_switch_cap("1", &known) == 1u && known);
   CHECK(d3d12_tile_tier_switch_cap("2", &known) == 2u && known);
   CHECK(d3d12_tile_tier_switch_cap("-1", &known) == 0u && !known);
   CHECK(d3d12_tile_tier_switch_cap("foo", &known) == 0u && !known);
   CHECK(d3d12_tile_tier_switch_cap("01", &known) == 0u && !known);
   CHECK(d3d12_tile_tier_switch_cap("", &known) == 0u && !known);

   /* 架构表：10、12、13 有表值，RK_VK_SPARSE=0 关掉稀疏三项；7、9 没有。 */
   CHECK(d3d12_tile_sparse_report_for_arch(10u, NULL, &report));
   CHECK(report.sparse_binding && report.sparse_residency_buffer &&
         report.sparse_residency_image_2d &&
         report.residency_standard_2d_block_shape &&
         report.residency_aligned_mip_size &&
         report.filter_minmax_single_component_formats);
   CHECK(d3d12_tile_sparse_report_for_arch(12u, "1", &report) &&
         report.sparse_binding);
   CHECK(d3d12_tile_sparse_report_for_arch(13u, NULL, &report));
   CHECK(d3d12_tile_sparse_report_for_arch(10u, "0", &report));
   CHECK(!report.sparse_binding && !report.sparse_residency_buffer &&
         !report.sparse_residency_image_2d &&
         report.residency_standard_2d_block_shape);
   CHECK(!d3d12_tile_sparse_report_for_arch(7u, NULL, &report));
   CHECK(!d3d12_tile_sparse_report_for_arch(9u, NULL, &report));
   CHECK(!report.sparse_binding);

   /* 开发板实测的一组：Mali-G610 MC4（v10）的 PanVK 报 "sparse binding, sparse
    * buffer and 2D image residency advertised (v10)"，RK_D3D12_LEVEL=11_0；缓冲
    * 的带状态读译不出、驻留表与着色器降级已编进，mip 尾按
    * residencyAlignedMipSize 的上界。开关未设、"1"、"2" 答 1，"0" 答 0；原因是
    * 缓冲的带状态读，掩码列出四条（C、D、E 的上界等于打包起点，记为不能核对）。 */
   memset(&in, 0, sizeof(in));
   CHECK(d3d12_tile_sparse_report_for_arch(10u, NULL, &report));
   in.entries = true;
   in.features_known = true;
   in.sparse_binding = report.sparse_binding;
   in.sparse_residency_buffer = report.sparse_residency_buffer;
   in.sparse_residency_image_2d = report.sparse_residency_image_2d;
   in.residency_standard_2d_block_shape =
      report.residency_standard_2d_block_shape;
   in.filter_minmax = report.filter_minmax_single_component_formats;
   in.residency_table = true;
   in.shader_lowering = true;
   in.buffer_feedback = false;
   in.level_11_1 = false;
   d3d12_tile_tier_mip_tail_bounds(report.residency_aligned_mip_size,
                                   in.mip_tails);
   for (i = 0u; i < 4u; i++) {
      static const char *const envs[4] = { NULL, "0", "1", "2" };
      static const unsigned want[4] = { 1u, 0u, 1u, 1u };

      in.switch_cap = d3d12_tile_tier_switch_cap(envs[i], &known);
      d3d12_tile_tier_verdict(&in, &res);
      CHECK(res.judged == 1u && res.reported == want[i]);
      CHECK(res.tier1_unmet == D3D12_TILE_TIER_MET);
      CHECK(res.tier2_unmet == D3D12_TILE_TIER_NO_BUFFER_FEEDBACK);
      CHECK(res.tier2_mask == ((1u << D3D12_TILE_TIER_NO_BUFFER_FEEDBACK) |
                               (1u << D3D12_TILE_TIER_MIP_TAIL_EARLY) |
                               (1u << D3D12_TILE_TIER_MIP_TAIL_UNKNOWN) |
                               (1u << D3D12_TILE_TIER_LEVEL_BELOW_11_1)));
      CHECK(res.mip_case == 1);
   }

   /* 每一条都有短名与原因句。 */
   for (i = 0u; i < (unsigned)D3D12_TILE_TIER_COND_COUNT; i++) {
      const char *name =
         d3d12_tile_tier_cond_name((enum d3d12_tile_tier_cond)i);
      const char *text =
         d3d12_tile_tier_cond_text((enum d3d12_tile_tier_cond)i);

      CHECK(name != NULL && strcmp(name, "unknown") != 0);
      CHECK(text != NULL && strcmp(text, "unknown condition") != 0);
   }
   CHECK(strcmp(d3d12_tile_tier_cond_text(D3D12_TILE_TIER_MET), "met") == 0);
   CHECK(strstr(d3d12_tile_tier_cond_text(D3D12_TILE_TIER_NO_BUFFER_FEEDBACK),
                "dxil-spirv has no sparse feedback") != NULL);
}

int
main(void)
{
   case_tile_shape();
   case_tile_space();
   case_region_and_update();
   case_packed_check();
   case_copy_tiles();
   case_ddi_enum_boundaries();
   case_tier_verdict();

   printf("d3d12_tile_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
