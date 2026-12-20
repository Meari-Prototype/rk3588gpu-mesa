/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：D12-DRAW-TCOPY
 */

/*
 * 纹理拷贝足迹换算的单测（meson test，套件 d3d12，名称 D12-DRAW-TCOPY
 * (rules)；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_tcopy_rules.h 逐值输入：三种布局 0、1、2、0x40 与表外值，
 * 格式 R8G8B8A8_UNORM、BC1_UNORM、R32G32B32_FLOAT、D24_UNORM_S8_UINT 两个
 * 平面与 D32_FLOAT，行距 256、512 与不能整除时的按块行拆段，方框为空、越界与
 * 按块对齐，子资源拆分与计划展开；目的坐标换成缓冲偏移、BC 格式按块行算的末
 * 字节、SlicePitch 作片步长（整段、按片拆段）与缓冲偏移的对齐；一对平面的格式
 * 相容判定（aspect 相同、名单内、名单外、maintenance8 未启用）；开发板实测的
 * BC1 足迹（Physical* 按纹素：64×64、62×62 与 60×60 的 mip 1）与 BC7 的行距
 * 边界走完解析与计划。用例与模块文档
 * docs/d3d12/draw/texture-copy/ 的"电脑上的检查"逐条对应。
 */

#include "d3d12_adapter.h"
#include "d3d12_tcopy_rules.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static D3D12DDIARG_CREATERESOURCE_0109
texture_desc(DXGI_FORMAT format, UINT width, UINT height, UINT16 depth_or_array,
             UINT16 mips, D3D12DDI_RESOURCE_FLAGS_0003 flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = depth_or_array;
   desc.MipLevels = mips;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = flags;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

static D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT
physical_layout(DXGI_FORMAT format, UINT width, UINT height, UINT depth,
                UINT pitch, UINT slice_pitch)
{
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT layout;

   memset(&layout, 0, sizeof(layout));
   layout.Format = format;
   layout.PhysicalWidth = width;
   layout.PhysicalHeight = height;
   layout.PhysicalDepth = depth;
   layout.Pitch = pitch;
   layout.SlicePitch = slice_pitch;
   return layout;
}

static D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT
virtual_layout(DXGI_FORMAT format, UINT virtual_width, UINT virtual_height,
               UINT virtual_depth, UINT physical_width, UINT physical_height,
               UINT physical_depth, UINT pitch, UINT slice_pitch)
{
   D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT layout;

   memset(&layout, 0, sizeof(layout));
   layout.Format = format;
   layout.VirtualWidth = virtual_width;
   layout.VirtualHeight = virtual_height;
   layout.VirtualDepth = virtual_depth;
   layout.PhysicalWidth = physical_width;
   layout.PhysicalHeight = physical_height;
   layout.PhysicalDepth = physical_depth;
   layout.Pitch = pitch;
   layout.SlicePitch = slice_pitch;
   return layout;
}

static void
test_footprint_parse(void)
{
   struct d3d12_tcopy_footprint fp;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT physical;
   D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT virt;
   enum d3d12_tcopy_error err;

   err = d3d12_tcopy_footprint_parse(D3D12DDI_RL_UNDEFINED, NULL, 0,
                                     DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_LAYOUT);
   err = d3d12_tcopy_footprint_parse(3, NULL, 0, DXGI_FORMAT_UNKNOWN, false,
                                     &fp);
   CHECK(err == D3D12_TCOPY_ERR_LAYOUT);
   err = d3d12_tcopy_footprint_parse(0x41, NULL, 0, DXGI_FORMAT_UNKNOWN, false,
                                     &fp);
   CHECK(err == D3D12_TCOPY_ERR_LAYOUT);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, NULL, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_LAYOUT_DATA);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED, NULL, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_LAYOUT_DATA);

   /* R8G8B8A8_UNORM：1×1 的块，4 字节；物理 64×64 块就是 64×64 纹素。 */
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256,
                              16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0x1000,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.layout == D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED);
   CHECK(fp.format == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(fp.block_width == 1 && fp.block_height == 1 && fp.block_bytes == 4);
   CHECK(fp.physical[0] == 64 && fp.physical[1] == 64 && fp.physical[2] == 1);
   CHECK(fp.virtual[0] == 64 && fp.virtual[1] == 64 && fp.virtual[2] == 1);
   CHECK(fp.row_pitch == 256 && fp.slice_pitch == 16384);
   CHECK(fp.start == 0x1000);

   /* BC1_UNORM：4×4 的块，8 字节；Physical* 按纹素给 64×64，是 16×16 块。
    * 一行 16 × 8 = 128 字节，恰好等于行距。 */
   physical = physical_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 128, 2048);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.block_width == 4 && fp.block_height == 4 && fp.block_bytes == 8);
   CHECK(fp.layout_physical[0] == 64 && fp.layout_physical[1] == 64);
   CHECK(fp.physical[0] == 16 && fp.physical[1] == 16);
   CHECK(fp.virtual[0] == 64 && fp.virtual[1] == 64);

   /* 开发板实测（BC1 64×64 单级纹理，原生 D3D12 读回）：运行时交
    * "layout=1 format=71 physical=64x64x1 pitch=256 slice=4096"，应用足迹
    * Width=64、16 个块行、RowPitch=256。按纹素读是 16×16 块；按块数读时一行
    * 64 × 8 = 512 字节大于行距 256，会被当作行距不足。 */
   physical = physical_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 256, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.physical[0] == 16 && fp.physical[1] == 16 && fp.physical[2] == 1);
   CHECK(fp.virtual[0] == 64 && fp.virtual[1] == 64 && fp.virtual[2] == 1);
   CHECK(fp.row_pitch == 256 && fp.slice_pitch == 4096);
   /* 反例：64 当块数时一行的字节数大于行距。 */
   CHECK((uint64_t)fp.layout_physical[0] * fp.block_bytes > fp.row_pitch);
   CHECK((uint64_t)fp.physical[0] * fp.block_bytes <= fp.row_pitch);

   /* 开发板实测（BC1 62×62 单级纹理）：运行时同样交
    * "physical=64x64x1 pitch=256 slice=4096"（应用足迹 Width=64、Height=64），
    * 即按块对齐后的纹素数。按 62 输入时块数同为 16×16，virtual 保留 62。 */
   physical = physical_layout(DXGI_FORMAT_BC1_UNORM, 62, 62, 1, 256, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.physical[0] == 16 && fp.physical[1] == 16);
   CHECK(fp.virtual[0] == 62 && fp.virtual[1] == 62);

   /* 开发板实测（BC1 60×60 的 mip 1，30×30）：运行时交
    * "physical=32x32x1 pitch=256 slice=2048 start=4096"：8×8 块。 */
   physical = physical_layout(DXGI_FORMAT_BC1_UNORM, 32, 32, 1, 256, 2048);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 4096,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.physical[0] == 8 && fp.physical[1] == 8);
   CHECK(fp.virtual[0] == 32 && fp.virtual[1] == 32);
   CHECK(fp.start == 4096);

   /* BC7_UNORM：4×4 的块，16 字节；64 纹素宽是 16 块、一行 256 字节，行距 256
    * 恰好够，255 不够。 */
   physical = physical_layout(DXGI_FORMAT_BC7_UNORM, 64, 64, 1, 256, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.block_bytes == 16);
   CHECK(fp.physical[0] == 16 && fp.physical[1] == 16);
   physical = physical_layout(DXGI_FORMAT_BC7_UNORM, 64, 64, 1, 255, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_PITCH);

   /* R32G32B32_FLOAT：1×1 的块，12 字节；行距 1024 不能被 12 整除。 */
   physical = physical_layout(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1024,
                              4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.block_width == 1 && fp.block_height == 1 && fp.block_bytes == 12);
   CHECK(fp.virtual[0] == 65 && fp.virtual[1] == 4);

   /* D24_UNORM_S8_UINT：两个平面；块 1×1、4 字节。 */
   physical = physical_layout(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 256,
                              16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, true, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.block_width == 1 && fp.block_height == 1 && fp.block_bytes == 4);
   CHECK(fp.virtual[0] == 64 && fp.virtual[1] == 64);

   /* D32_FLOAT：单平面深度格式，块 1×1、4 字节。 */
   physical = physical_layout(DXGI_FORMAT_D32_FLOAT, 32, 32, 1, 128, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, true, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.block_bytes == 4);
   CHECK(fp.virtual[0] == 32 && fp.virtual[1] == 32);

   /* 虚拟布局：Virtual* 与 Physical* 都按纹素计。 */
   virt = virtual_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 64, 64, 1, 512,
                         32768);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED, &virt, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.virtual[0] == 64 && fp.virtual[1] == 64 && fp.virtual[2] == 1);
   CHECK(fp.physical[0] == 64 && fp.physical[1] == 64 && fp.physical[2] == 1);
   CHECK(fp.row_pitch == 512 && fp.slice_pitch == 32768);

   /* 虚拟布局的 Physical* 为 0 时按虚拟尺寸与块几何补；为 64（纹素）时结果
    * 相同。开发板上运行时只用过布局 1，布局 2 尚无实收值，0 与非 0 各输入
    * 一遍。 */
   virt = virtual_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 0, 0, 0, 128, 2048);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED, &virt, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.physical[0] == 16 && fp.physical[1] == 16 && fp.physical[2] == 1);
   CHECK(fp.virtual[0] == 64 && fp.virtual[1] == 64 && fp.virtual[2] == 1);
   virt = virtual_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 64, 64, 1, 128,
                         2048);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED, &virt, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.physical[0] == 16 && fp.physical[1] == 16 && fp.physical[2] == 1);
   CHECK(fp.virtual[0] == 64 && fp.virtual[1] == 64 && fp.virtual[2] == 1);

   /* SELECT_SUBRESOURCE：格式取纹理描述，尺寸留 0，起点是子资源下标。 */
   err = d3d12_tcopy_footprint_parse(D3D12DDI_RL_SELECT_SUBRESOURCE, NULL, 7,
                                     DXGI_FORMAT_R8G8B8A8_UNORM, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(fp.layout == D3D12DDI_RL_SELECT_SUBRESOURCE);
   CHECK(fp.format == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(fp.block_bytes == 4);
   CHECK(fp.physical[0] == 0 && fp.virtual[0] == 0);
   CHECK(fp.row_pitch == 0 && fp.slice_pitch == 0);
   CHECK(fp.start == 7);

   /* 拒绝：格式没有块、尺寸为 0、行距与片距不够。 */
   physical = physical_layout(DXGI_FORMAT_UNKNOWN, 64, 64, 1, 256, 16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_FORMAT);

   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 0, 16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_PITCH);

   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 100,
                              16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_PITCH);

   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 256, 1000);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_PITCH);

   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 0, 64, 1, 256, 16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_DIMENSION);

   virt = virtual_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 0, 64, 1, 64, 64, 1, 256,
                         16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED, &virt, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_DIMENSION);

   /* 纹素宽取上限：块数向上取整不溢出，一行的字节数大于行距。 */
   physical = physical_layout(DXGI_FORMAT_BC1_UNORM, 0xFFFFFFFFu, 4, 1, 8, 8);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_ERR_PITCH);
   CHECK(fp.physical[0] == 0x40000000u);
}

static void
test_subresource_split(void)
{
   unsigned plane, mip, layer;

   d3d12_tcopy_subresource_split(0, 4, 2, &plane, &mip, &layer);
   CHECK(plane == 0 && mip == 0 && layer == 0);
   d3d12_tcopy_subresource_split(3, 4, 2, &plane, &mip, &layer);
   CHECK(plane == 0 && mip == 3 && layer == 0);
   d3d12_tcopy_subresource_split(4, 4, 2, &plane, &mip, &layer);
   CHECK(plane == 0 && mip == 0 && layer == 1);
   d3d12_tcopy_subresource_split(7, 4, 2, &plane, &mip, &layer);
   CHECK(plane == 0 && mip == 3 && layer == 1);
   d3d12_tcopy_subresource_split(8, 4, 2, &plane, &mip, &layer);
   CHECK(plane == 1 && mip == 0 && layer == 0);
   d3d12_tcopy_subresource_split(15, 4, 2, &plane, &mip, &layer);
   CHECK(plane == 1 && mip == 3 && layer == 1);
}

static void
test_box_plan(void)
{
   struct d3d12_tcopy_box box;
   D3D12DDI_BOX src;
   enum d3d12_tcopy_error err;

   err = d3d12_tcopy_box_plan(NULL, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(box.x == 0 && box.y == 0 && box.z == 0);
   CHECK(box.width == 64 && box.height == 64 && box.depth == 1);

   err = d3d12_tcopy_box_plan(NULL, 2, 2, 1, 4, 4, &box);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(box.width == 2 && box.height == 2);

   memset(&src, 0, sizeof(src));
   src.Left = 8;
   src.Top = 8;
   src.Right = 24;
   src.Bottom = 24;
   src.Back = 1;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(box.x == 8 && box.y == 8 && box.z == 0);
   CHECK(box.width == 16 && box.height == 16 && box.depth == 1);

   /* 按块对齐：起点向下、终点向上，再裁到 mip 边缘。 */
   src.Left = 1;
   src.Top = 1;
   src.Right = 3;
   src.Bottom = 3;
   src.Back = 1;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 4, 4, &box);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(box.x == 0 && box.y == 0);
   CHECK(box.width == 4 && box.height == 4);

   src.Left = 0;
   src.Top = 0;
   src.Right = 2;
   src.Bottom = 2;
   src.Back = 1;
   err = d3d12_tcopy_box_plan(&src, 2, 2, 1, 4, 4, &box);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(box.width == 2 && box.height == 2);

   /* 空方框：三边各一次。 */
   src.Left = 8;
   src.Top = 8;
   src.Right = 8;
   src.Bottom = 24;
   src.Back = 1;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_ERR_BOX_EMPTY);
   src.Right = 24;
   src.Bottom = 8;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_ERR_BOX_EMPTY);
   src.Bottom = 24;
   src.Back = 0;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_ERR_BOX_EMPTY);

   /* 越界：负坐标、右/下/后越过 mip、起点已在 mip 之外。 */
   src.Left = -1;
   src.Top = 0;
   src.Right = 8;
   src.Bottom = 8;
   src.Back = 1;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_ERR_BOX_RANGE);
   src.Left = 0;
   src.Right = 65;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_ERR_BOX_RANGE);
   src.Right = 64;
   src.Bottom = 65;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_ERR_BOX_RANGE);
   src.Bottom = 64;
   src.Back = 2;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_ERR_BOX_RANGE);
   src.Left = 64;
   src.Right = 65;
   src.Back = 1;
   err = d3d12_tcopy_box_plan(&src, 64, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_ERR_BOX_RANGE);

   err = d3d12_tcopy_box_plan(NULL, 0, 64, 1, 1, 1, &box);
   CHECK(err == D3D12_TCOPY_ERR_DIMENSION);
}

static void
test_row_plan(void)
{
   struct d3d12_tcopy_row_plan row;
   enum d3d12_tcopy_error err;

   err = d3d12_tcopy_row_plan(256, 4, 1, 1, 64, 64, &row);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(row.row_length == 64 && row.image_height == 64);
   CHECK(row.segment_count == 1 && !row.split);

   err = d3d12_tcopy_row_plan(512, 4, 1, 1, 64, 64, &row);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(row.row_length == 128 && row.image_height == 64);
   CHECK(row.segment_count == 1 && !row.split);

   err = d3d12_tcopy_row_plan(128, 8, 4, 4, 64, 64, &row);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(row.row_length == 64 && row.image_height == 64);

   /* 1024 不能被 12 整除：按块行拆成 4 段，两个步长写 0。 */
   err = d3d12_tcopy_row_plan(1024, 12, 1, 1, 4, 4, &row);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(row.row_length == 0 && row.image_height == 0);
   CHECK(row.segment_count == 4 && row.split);

   /* 768 能被 12 整除：不拆。 */
   err = d3d12_tcopy_row_plan(768, 12, 1, 1, 4, 4, &row);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(row.row_length == 64 && row.image_height == 4);
   CHECK(row.segment_count == 1 && !row.split);

   err = d3d12_tcopy_row_plan(0, 4, 1, 1, 64, 64, &row);
   CHECK(err == D3D12_TCOPY_ERR_PITCH);
   /* 块高大于 1 的压缩格式行距不能整除块字节数：拒绝，不按块行拆。 */
   err = d3d12_tcopy_row_plan(9, 8, 4, 4, 64, 64, &row);
   CHECK(err == D3D12_TCOPY_ERR_PITCH);
   err = d3d12_tcopy_row_plan(256, 0, 1, 1, 64, 64, &row);
   CHECK(err == D3D12_TCOPY_ERR_DIMENSION);
   err = d3d12_tcopy_row_plan(256, 4, 1, 1, 64, 0, &row);
   CHECK(err == D3D12_TCOPY_ERR_DIMENSION);
   err = d3d12_tcopy_row_plan(0xffffffffu, 1, 4, 1, 64, 64, &row);
   CHECK(err == D3D12_TCOPY_ERR_OVERFLOW);
}

static void
test_plan_image_to_buffer(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_tcopy_footprint fp;
   struct d3d12_tcopy_plan plan;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT physical;
   D3D12DDI_BOX box;
   enum d3d12_tcopy_error err;

   /* R8G8B8A8_UNORM 64×64、4 级 mip、2 层；mip 0 的足迹。 */
   desc = texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 4,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256,
                              16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.aspects == D3D12_TCOPY_ASPECT_COLOR);
   CHECK(plan.mip_level == 0 && plan.base_array_layer == 0);
   CHECK(plan.layer_count == 1);
   CHECK(plan.image_offset[0] == 0 && plan.image_offset[1] == 0 &&
         plan.image_offset[2] == 0);
   CHECK(plan.image_extent[0] == 64 && plan.image_extent[1] == 64 &&
         plan.image_extent[2] == 1);
   CHECK(plan.buffer_row_length == 64 && plan.buffer_image_height == 64);
   CHECK(plan.buffer_offset == 0);
   CHECK(plan.segment_count == 1 && !plan.split_rows);

   /* 方框 8,8 到 24,24、目的坐标 0：源方框只进图像偏移，缓冲偏移是足迹
    * 起点 0（vkd3d-proton 的 imageOffset 取 src_box、bufferOffset 只含目的
    * 坐标）。 */
   memset(&box, 0, sizeof(box));
   box.Left = 8;
   box.Top = 8;
   box.Right = 24;
   box.Bottom = 24;
   box.Back = 1;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.image_offset[0] == 8 && plan.image_offset[1] == 8);
   CHECK(plan.image_extent[0] == 16 && plan.image_extent[1] == 16);
   CHECK(plan.buffer_offset == 0);

   /* 同一方框拷到足迹内 (4, 2, 0)：缓冲偏移 = 2 × 256 + 4 × 4 = 528，图像
    * 偏移仍是方框起点。末字节 = 528 + 15 × 256 + 16 × 4 = 4432。 */
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 4, 2, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.buffer_offset == 528);
   /* 目的区域越出足迹：16×16 的方框写到 (49, 0, 0) 越出 64 宽，写到 (0, 49, 0)
    * 越出 64 高，写到 (0, 0, 1) 越出 1 片深，都回 ERR_BOX_RANGE；写到 (48, 48, 0)
    * 恰好到边。 */
   CHECK(d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 49, 0, 0, &box,
                                          &plan) == D3D12_TCOPY_ERR_BOX_RANGE);
   CHECK(d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 49, 0, &box,
                                          &plan) == D3D12_TCOPY_ERR_BOX_RANGE);
   CHECK(d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 1, &box,
                                          &plan) == D3D12_TCOPY_ERR_BOX_RANGE);
   CHECK(d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 48, 48, 0, &box,
                                          &plan) == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 4, 2, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.image_offset[0] == 8 && plan.image_offset[1] == 8);
   {
      uint64_t end = 0;

      CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) && end == 4432);
   }

   /* 足迹起点 0x200（GetCopyableFootprints 的第 2 个子资源按 512 对齐）加
    * 目的坐标 (1, 1, 0)：0x200 + 256 + 4 = 772。 */
   fp.start = 0x200;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 1, 1, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.buffer_offset == 772);
   CHECK(plan.buffer_alignment == 4);
   fp.start = 0;

   /* mip 1 与层 1：子资源 1 与 4。 */
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, 128, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 1, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.mip_level == 1 && plan.base_array_layer == 0);
   CHECK(plan.image_extent[0] == 32 && plan.image_extent[1] == 32);
   CHECK(plan.buffer_row_length == 32 && plan.buffer_image_height == 32);

   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256,
                              16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 4, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.mip_level == 0 && plan.base_array_layer == 1);

   /* BC1_UNORM 64×64、6 级 mip；mip 5 是 2×2，方框在 mip 边缘不满一块。 */
   desc = texture_desc(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 6,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   /* 足迹 4×4 纹素，一个块。 */
   physical = physical_layout(DXGI_FORMAT_BC1_UNORM, 4, 4, 1, 8, 8);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   memset(&box, 0, sizeof(box));
   box.Right = 2;
   box.Bottom = 2;
   box.Back = 1;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 5, &fp, 0, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.mip_level == 5);
   CHECK(plan.image_extent[0] == 2 && plan.image_extent[1] == 2);
   CHECK(plan.buffer_row_length == 4 && plan.buffer_image_height == 4);

   /* R32G32B32_FLOAT 65×4；行距 1024 不能被 12 整除，按行拆成 4 段。 */
   desc = texture_desc(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   physical = physical_layout(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1024,
                              4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.split_rows && plan.segment_count == 4);
   CHECK(plan.buffer_row_length == 0 && plan.buffer_image_height == 0);
   CHECK(plan.buffer_offset == 0);
   CHECK(plan.image_extent[0] == 65 && plan.image_extent[1] == 4);

   /* D24_UNORM_S8_UINT 两个平面：平面 0 深度、平面 1 模板。 */
   desc = texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   physical = physical_layout(DXGI_FORMAT_R24_UNORM_X8_TYPELESS, 64, 64, 1, 256,
                              16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, true, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.aspects == D3D12_TCOPY_ASPECT_DEPTH);
   CHECK(plan.buffer_row_length == 64 && plan.buffer_image_height == 64);

   physical = physical_layout(DXGI_FORMAT_R8_UINT, 64, 64, 1, 64, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, true, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 1, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.aspects == D3D12_TCOPY_ASPECT_STENCIL);
   CHECK(plan.mip_level == 0 && plan.base_array_layer == 0);
   CHECK(plan.buffer_row_length == 64 && plan.buffer_image_height == 64);

   /* D32_FLOAT：单平面深度格式按深度面。 */
   desc = texture_desc(DXGI_FORMAT_D32_FLOAT, 32, 32, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   physical = physical_layout(DXGI_FORMAT_D32_FLOAT, 32, 32, 1, 128, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, true, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.aspects == D3D12_TCOPY_ASPECT_DEPTH);
   CHECK(plan.buffer_row_length == 32);

   /* 拒绝：子资源越界、方框越界与为空、目的不是缓冲足迹、起点溢出。 */
   desc = texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 4,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256,
                              16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   /* 末个合法子资源 7（4 mip × 2 层）：mip 3、层 1。 */
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 7, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.mip_level == 3 && plan.base_array_layer == 1);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 8, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_SUBRESOURCE);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0xffffffffu, &fp, 0, 0, 0,
                                          NULL, &plan);
   CHECK(err == D3D12_TCOPY_ERR_SUBRESOURCE);

   memset(&box, 0, sizeof(box));
   box.Right = 65;
   box.Bottom = 64;
   box.Back = 1;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_BOX_RANGE);
   box.Right = 0;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_BOX_EMPTY);

   fp.layout = D3D12DDI_RL_SELECT_SUBRESOURCE;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_LAYOUT);

   /* 起点溢出：源方框不计入缓冲偏移，起点 UINT64_MAX − 4 加 DstX = 8 的
    * 32 字节回绕。 */
   fp.layout = D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED;
   fp.start = UINT64_MAX - 4;
   memset(&box, 0, sizeof(box));
   box.Left = 8;
   box.Right = 64;
   box.Bottom = 64;
   box.Back = 1;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 8, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_OVERFLOW);
}

/* 目的坐标、块行数、片步长与对齐。限制：开发板尚无足迹的实收值，取值按 SDK
 * 头文件的字段与 GetCopyableFootprints 的对齐（起点 512、行距 256）。 */
static void
test_plan_destination_and_pitch(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_tcopy_footprint fp;
   struct d3d12_tcopy_plan plan;
   struct d3d12_tcopy_region region;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT physical;
   D3D12DDI_BOX box;
   enum d3d12_tcopy_error err;
   uint64_t end;

   /* BC1_UNORM 64×64 的 mip 0，方框 0,0 到 16,16（4×4 块）。足迹 64×64 纹素（16×16 块）、
    * 行距 256。末字节按块行数算：3 × 256 + 4 × 8 = 800，不按纹素行的
    * 15 × 256 + 32。 */
   desc = texture_desc(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   physical = physical_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 256, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   memset(&box, 0, sizeof(box));
   box.Right = 16;
   box.Bottom = 16;
   box.Back = 1;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.buffer_row_length == 128 && plan.buffer_image_height == 64);
   CHECK(plan.buffer_alignment == 8);
   end = 0;
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) && end == 800);

   /* 同一方框拷到 (8, 4, 0)：DstY ÷ 4 = 1 个块行、DstX ÷ 4 = 2 个块，
    * 偏移 256 + 16 = 272，末字节 272 + 800 = 1072。 */
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 8, 4, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.buffer_offset == 272);
   CHECK(plan.image_offset[0] == 0 && plan.image_offset[1] == 0);
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) && end == 1072);

   /* 三维 R8G8B8A8_UNORM 16×16×4，足迹行距 256、SlicePitch 等于 行距 × 16 =
    * 4096：整段一次，bufferImageHeight 16，末字节 3 × 4096 + 15 × 256 + 64。 */
   desc = texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 16, 16, 4, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   desc.ResourceType = D3D12DDI_RT_TEXTURE3D;
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 16, 16, 4, 256,
                              4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.segment_count == 1 && !plan.split_rows && !plan.split_slices);
   CHECK(plan.buffer_row_length == 64 && plan.buffer_image_height == 16);
   CHECK(plan.image_extent[2] == 4);
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) &&
         end == 3 * 4096 + 15 * 256 + 64);

   /* SlicePitch 8192 大于 行距 × 16：bufferImageHeight = 8192 ÷ 256 = 32，
    * Vulkan 推出的片步长等于 SlicePitch；末字节用同一片距。 */
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 16, 16, 4, 256,
                              8192);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.segment_count == 1 && !plan.split_slices);
   CHECK(plan.buffer_image_height == 32);
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) &&
         end == 3 * 8192 + 15 * 256 + 64);

   /* DstZ = 1：缓冲偏移加一个 SlicePitch。 */
   memset(&box, 0, sizeof(box));
   box.Right = 16;
   box.Bottom = 16;
   box.Back = 2;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 1, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.buffer_offset == 8192);
   CHECK(plan.image_offset[2] == 0 && plan.image_extent[2] == 2);

   /* SlicePitch 4100 不能被行距 256 整除：按片拆成 4 段，每段一片，偏移按
    * 片距递增，两个步长照整段。 */
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 16, 16, 4, 256,
                              4100);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.split_slices && !plan.split_rows && plan.segment_count == 4);
   for (uint32_t i = 0; i < 4; i++) {
      d3d12_tcopy_plan_segment(&plan, i, &region);
      CHECK(region.buffer_offset == (uint64_t)i * 4100);
      CHECK(region.buffer_row_length == 64 && region.buffer_image_height == 16);
      CHECK(region.image_offset[2] == i && region.image_extent[2] == 1);
      CHECK(region.image_extent[0] == 16 && region.image_extent[1] == 16);
   }
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) &&
         end == 3 * 4100 + 15 * 256 + 64);

   /* 深度只有一片时不看 SlicePitch。 */
   memset(&box, 0, sizeof(box));
   box.Right = 16;
   box.Bottom = 16;
   box.Front = 3;
   box.Back = 4;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.segment_count == 1 && !plan.split_slices);
   CHECK(plan.buffer_image_height == 16 && plan.image_offset[2] == 3);

   /* 对齐：R8G8B8A8 要 4 字节，起点 2 拒绝；R8_UNORM 是 1 字节，DstX = 1
    * 也收。 */
   desc = texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256,
                              16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 2,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_ALIGNMENT);

   desc = texture_desc(DXGI_FORMAT_R8_UNORM, 64, 64, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   physical = physical_layout(DXGI_FORMAT_R8_UNORM, 64, 64, 1, 256, 16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   memset(&box, 0, sizeof(box));
   box.Right = 32;
   box.Bottom = 32;
   box.Back = 1;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 1, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.buffer_offset == 1 && plan.buffer_alignment == 1);

   /* R32G32B32_FLOAT（12 字节）：对齐是 4。DstX = 1 的偏移 12 收；起点 0x202
    * 不是 4 的倍数拒绝；按行拆段的行距 1026 不是 4 的倍数拒绝。 */
   desc = texture_desc(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   physical = physical_layout(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1024,
                              4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   memset(&box, 0, sizeof(box));
   box.Right = 64;
   box.Bottom = 4;
   box.Back = 1;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 1, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.split_rows && plan.buffer_offset == 12);
   CHECK(plan.buffer_alignment == 4);
   fp.start = 0x202;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_ALIGNMENT);
   physical = physical_layout(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1026,
                              8192);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_ALIGNMENT);

   /* 模板面（R8_UINT，1 字节）至少 4 字节：起点 2 拒绝。 */
   desc = texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   physical = physical_layout(DXGI_FORMAT_R8_UINT, 64, 64, 1, 64, 4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 2,
      DXGI_FORMAT_UNKNOWN, true, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 1, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_ALIGNMENT);

   /* 4 片深的三维子资源拷进只有 1 片深、片距为 0 的足迹：目的区域越出足迹的
    * 深度，在核片距之前按越界拒绝（越出时会写进足迹之后的内存）。 */
   desc = texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 16, 16, 4, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   desc.ResourceType = D3D12DDI_RT_TEXTURE3D;
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 16, 16, 1, 256, 0);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_ERR_BOX_RANGE);

   /* 空计划没有末字节。 */
   memset(&plan, 0, sizeof(plan));
   CHECK(!d3d12_tcopy_plan_buffer_end(&plan, &end));
   CHECK(!d3d12_tcopy_plan_buffer_end(NULL, &end));
}

static void
test_plan_segment(void)
{
   struct d3d12_tcopy_plan plan;
   struct d3d12_tcopy_region region;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_tcopy_footprint fp;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT physical;
   D3D12DDI_BOX box;
   enum d3d12_tcopy_error err;

   /* 整段：只有一段，字段照计划。 */
   desc = texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   physical = physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256,
                              16384);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   d3d12_tcopy_plan_segment(&plan, 0, &region);
   CHECK(region.buffer_offset == 0);
   CHECK(region.buffer_row_length == 64 && region.buffer_image_height == 64);
   CHECK(region.image_extent[0] == 64 && region.image_extent[1] == 64);
   CHECK(region.aspects == D3D12_TCOPY_ASPECT_COLOR);

   /* 拆段：每段一行，偏移按行距递增、图像 y 按块高递增。 */
   desc = texture_desc(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   physical = physical_layout(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 1, 1024,
                              4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, NULL,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   for (uint32_t i = 0; i < 4; i++) {
      d3d12_tcopy_plan_segment(&plan, i, &region);
      CHECK(region.buffer_offset == (uint64_t)i * 1024);
      CHECK(region.buffer_row_length == 0 && region.buffer_image_height == 0);
      CHECK(region.image_offset[1] == i);
      CHECK(region.image_extent[0] == 65 && region.image_extent[1] == 1);
   }
   d3d12_tcopy_plan_segment(&plan, 4, &region);
   CHECK(region.buffer_offset == 0 && region.image_extent[0] == 0);

   /* 三维：R32G32B32_FLOAT 65×4×3，方框 z 1～3（深度 2）。按（片, 行）
    * 展开成 2 × 4 = 8 段，每段的缓冲偏移加片号 × 片距与行号 × 行距，图像
    * z 是方框 z 加片号、深度为 1。方框的 z 只进图像偏移，缓冲偏移从足迹起点
    * 0 开始。 */
   desc = texture_desc(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 3, 1,
                       D3D12DDI_RESOURCE_FLAG_0003_NONE);
   desc.ResourceType = D3D12DDI_RT_TEXTURE3D;
   physical = physical_layout(DXGI_FORMAT_R32G32B32_FLOAT, 65, 4, 3, 1024,
                              4096);
   err = d3d12_tcopy_footprint_parse(
      D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 0,
      DXGI_FORMAT_UNKNOWN, false, &fp);
   CHECK(err == D3D12_TCOPY_OK);
   memset(&box, 0, sizeof(box));
   box.Right = 65;
   box.Bottom = 4;
   box.Front = 1;
   box.Back = 3;
   err = d3d12_tcopy_plan_image_to_buffer(&desc, 0, &fp, 0, 0, 0, &box,
                                          &plan);
   CHECK(err == D3D12_TCOPY_OK);
   CHECK(plan.split_rows && plan.segment_count == 8);
   CHECK(plan.rows_per_slice == 4);
   CHECK(plan.image_offset[2] == 1 && plan.image_extent[2] == 2);
   CHECK(plan.buffer_offset == 0);
   for (uint32_t i = 0; i < 8; i++) {
      uint32_t slice = i / 4;
      uint32_t row = i % 4;

      d3d12_tcopy_plan_segment(&plan, i, &region);
      CHECK(region.buffer_offset ==
            (uint64_t)slice * 4096 + (uint64_t)row * 1024);
      CHECK(region.buffer_row_length == 0 && region.buffer_image_height == 0);
      CHECK(region.image_offset[1] == row);
      CHECK(region.image_offset[2] == 1 + slice);
      CHECK(region.image_extent[0] == 65 && region.image_extent[1] == 1);
      CHECK(region.image_extent[2] == 1);
   }
}

/* 缓冲到图像的计划：源方框是足迹内的区域，决定缓冲偏移；目的坐标是图像偏移；
 * 大小取方框与 mip 剩余的较小者。目的坐标越出 mip 或不按块对齐回
 * ERR_BOX_RANGE；方框越出足迹同样回 ERR_BOX_RANGE。 */
static void
test_plan_buffer_to_image(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 color =
      texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 4,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 bc =
      texture_desc(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 7,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT physical =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT bc_physical =
      physical_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 256, 4096);
   struct d3d12_tcopy_footprint fp;
   struct d3d12_tcopy_plan plan;
   D3D12DDI_BOX box;
   uint64_t end;

   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &physical, 512,
            color.Format, false, &fp) == D3D12_TCOPY_OK);

   /* 整个足迹到 mip 0：缓冲偏移是足迹起点 512，大小 64×64。 */
   CHECK(d3d12_tcopy_plan_buffer_to_image(&color, 0, &fp, 0, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_OK);
   CHECK(plan.buffer_offset == 512);
   CHECK(plan.buffer_row_length == 64 && plan.buffer_image_height == 64);
   CHECK(plan.image_offset[0] == 0 && plan.image_offset[1] == 0);
   CHECK(plan.image_extent[0] == 64 && plan.image_extent[1] == 64 &&
         plan.image_extent[2] == 1);
   CHECK(plan.segment_count == 1);
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) &&
         end == 512 + 63 * 256 + 64 * 4);

   /* 源方框 (8,8)-(24,24) 写到 (40,60)：偏移 512 + 8 × 256 + 8 × 4；宽取 16，
    * 高取 mip 剩余的 4。 */
   memset(&box, 0, sizeof(box));
   box.Left = 8;
   box.Top = 8;
   box.Right = 24;
   box.Bottom = 24;
   box.Back = 1;
   CHECK(d3d12_tcopy_plan_buffer_to_image(&color, 0, &fp, 40, 60, 0, &box,
                                          &plan) == D3D12_TCOPY_OK);
   CHECK(plan.buffer_offset == 512 + 8 * 256 + 8 * 4);
   CHECK(plan.image_offset[0] == 40 && plan.image_offset[1] == 60);
   CHECK(plan.image_extent[0] == 16 && plan.image_extent[1] == 4);

   /* 层 1 的 mip 2（子资源 6，16×16）：64×64 的足迹裁到 16×16。 */
   CHECK(d3d12_tcopy_plan_buffer_to_image(&color, 6, &fp, 0, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_OK);
   CHECK(plan.mip_level == 2 && plan.base_array_layer == 1);
   CHECK(plan.image_extent[0] == 16 && plan.image_extent[1] == 16);

   /* 目的坐标越出 mip、方框越出足迹、子资源越界。 */
   CHECK(d3d12_tcopy_plan_buffer_to_image(&color, 0, &fp, 64, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_ERR_BOX_RANGE);
   box.Right = 65;
   CHECK(d3d12_tcopy_plan_buffer_to_image(&color, 0, &fp, 0, 0, 0, &box,
                                          &plan) == D3D12_TCOPY_ERR_BOX_RANGE);
   CHECK(d3d12_tcopy_plan_buffer_to_image(&color, 8, &fp, 0, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_ERR_SUBRESOURCE);

   /* BC1：mip 5 是 2×2，一个 4×4 的块覆盖它；目的坐标须按 4 对齐。 */
   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &bc_physical, 0,
            bc.Format, false, &fp) == D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_plan_buffer_to_image(&bc, 5, &fp, 0, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_OK);
   CHECK(plan.image_extent[0] == 2 && plan.image_extent[1] == 2);
   CHECK(plan.buffer_row_length == 128 && plan.buffer_image_height == 64);
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) && end == 8);
   CHECK(d3d12_tcopy_plan_buffer_to_image(&bc, 0, &fp, 4, 8, 0, NULL,
                                          &plan) == D3D12_TCOPY_OK);
   CHECK(plan.image_extent[0] == 60 && plan.image_extent[1] == 56);
   CHECK(d3d12_tcopy_plan_buffer_to_image(&bc, 0, &fp, 2, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_ERR_BOX_RANGE);
   CHECK(d3d12_tcopy_plan_buffer_to_image(&bc, 0, &fp, 0, 6, 0, NULL,
                                          &plan) == D3D12_TCOPY_ERR_BOX_RANGE);

   /* 块几何的换算：R32G32_UINT 足迹（1×1 块、8 字节）16×16、行距 256 拷到 BC1
    * 纹理（4×4 块、8 字节）。两者块字节数相同，按块对应：缓冲的行长按纹理纹素
    * 计是 256 ÷ 8 × 4 = 128，片高 16 × 4 = 64，大小 64×64；源方框 (4,4)-(8,8) 是
    * 4×4 个块，偏移 4 × 256 + 4 × 8，大小 16×16；目的坐标按纹理的 4 对齐。 */
   {
      D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT rg32_physical =
         physical_layout(DXGI_FORMAT_R32G32_UINT, 16, 16, 1, 256, 4096);
      struct d3d12_tcopy_footprint rg32_fp;

      CHECK(d3d12_tcopy_footprint_parse(
               D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &rg32_physical,
               0, bc.Format, false, &rg32_fp) == D3D12_TCOPY_OK);
      CHECK(d3d12_tcopy_plan_buffer_to_image(&bc, 0, &rg32_fp, 0, 0, 0, NULL,
                                             &plan) == D3D12_TCOPY_OK);
      CHECK(plan.buffer_offset == 0);
      CHECK(plan.buffer_row_length == 128 && plan.buffer_image_height == 64);
      CHECK(plan.image_extent[0] == 64 && plan.image_extent[1] == 64);
      CHECK(plan.block_width == 4 && plan.block_height == 4);
      memset(&box, 0, sizeof(box));
      box.Left = 4;
      box.Top = 4;
      box.Right = 8;
      box.Bottom = 8;
      box.Back = 1;
      CHECK(d3d12_tcopy_plan_buffer_to_image(&bc, 0, &rg32_fp, 8, 8, 0, &box,
                                             &plan) == D3D12_TCOPY_OK);
      CHECK(plan.buffer_offset == 4 * 256 + 4 * 8);
      CHECK(plan.image_offset[0] == 8 && plan.image_offset[1] == 8);
      CHECK(plan.image_extent[0] == 16 && plan.image_extent[1] == 16);
      CHECK(d3d12_tcopy_plan_buffer_to_image(&bc, 0, &rg32_fp, 2, 0, 0, NULL,
                                             &plan) ==
            D3D12_TCOPY_ERR_BOX_RANGE);
   }

   /* 足迹布局不是缓冲足迹、空参数。 */
   fp.layout = D3D12DDI_RL_SELECT_SUBRESOURCE;
   CHECK(d3d12_tcopy_plan_buffer_to_image(&bc, 0, &fp, 0, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_ERR_LAYOUT);
   CHECK(d3d12_tcopy_plan_buffer_to_image(NULL, 0, &fp, 0, 0, 0, NULL,
                                          &plan) ==
         D3D12_TCOPY_ERR_NULL_ARGUMENT);
}

/* 图像之间的计划：按块换算，格式相容按块字节数与 aspect 核对（vkd3d-proton
 * 的 vk_image_copy_from_d3d12 与 d3d12_command_list_init_copy_texture_region），
 * aspect 不同时按 maintenance8 与 Vulkan 的深度模板与颜色相容名单核对。 */
static void
test_plan_image_to_image(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 color =
      texture_desc(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 4,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 rgb =
      texture_desc(DXGI_FORMAT_R32G32B32_FLOAT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 bc =
      texture_desc(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 rg32 =
      texture_desc(DXGI_FORMAT_R32G32_UINT, 16, 16, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 d32 =
      texture_desc(DXGI_FORMAT_D32_FLOAT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   D3D12DDIARG_CREATERESOURCE_0109 r16 =
      texture_desc(DXGI_FORMAT_R16_UNORM, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 r32f =
      texture_desc(DXGI_FORMAT_R32_FLOAT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 r32_typeless =
      texture_desc(DXGI_FORMAT_R32_TYPELESS, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 r32u =
      texture_desc(DXGI_FORMAT_R32_UINT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 r16u =
      texture_desc(DXGI_FORMAT_R16_UINT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 r8u =
      texture_desc(DXGI_FORMAT_R8_UINT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 d16 =
      texture_desc(DXGI_FORMAT_D16_UNORM, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   D3D12DDIARG_CREATERESOURCE_0109 d24s8 =
      texture_desc(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   struct d3d12_tcopy_image_copy copy;
   D3D12DDI_BOX box;

   /* 同格式：层 0 的 (4,4)-(20,12) 拷到层 1 的 (32,40)。 */
   memset(&box, 0, sizeof(box));
   box.Left = 4;
   box.Top = 4;
   box.Right = 20;
   box.Bottom = 12;
   box.Back = 1;
   CHECK(d3d12_tcopy_plan_image_to_image(&color, 0, &color, 4, 32, 40, 0, &box,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(copy.src_aspects == D3D12_TCOPY_ASPECT_COLOR &&
         copy.dst_aspects == D3D12_TCOPY_ASPECT_COLOR);
   CHECK(copy.src_mip_level == 0 && copy.src_array_layer == 0);
   CHECK(copy.dst_mip_level == 0 && copy.dst_array_layer == 1);
   CHECK(copy.src_offset[0] == 4 && copy.src_offset[1] == 4);
   CHECK(copy.dst_offset[0] == 32 && copy.dst_offset[1] == 40);
   CHECK(copy.extent[0] == 16 && copy.extent[1] == 8 && copy.extent[2] == 1);

   /* 目的一侧剩余不够：拷到 (56,60)，宽裁到 8、高裁到 4。 */
   CHECK(d3d12_tcopy_plan_image_to_image(&color, 0, &color, 0, 56, 60, 0, &box,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(copy.extent[0] == 8 && copy.extent[1] == 4);

   /* 块压缩与非压缩之间按块对应：BC1 64×64（16×16 块、每块 8 字节）拷到
    * R32G32_UINT 16×16，大小按源纹素计是 64×64。 */
   CHECK(d3d12_tcopy_plan_image_to_image(&bc, 0, &rg32, 0, 0, 0, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(copy.extent[0] == 64 && copy.extent[1] == 64);
   CHECK(d3d12_tcopy_plan_image_to_image(&rg32, 0, &bc, 0, 4, 8, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(copy.dst_offset[0] == 4 && copy.dst_offset[1] == 8);
   CHECK(copy.extent[0] == 15 && copy.extent[1] == 14);

   /* 格式相容：颜色之间块字节数不同不拷。 */
   CHECK(d3d12_tcopy_plan_image_to_image(&color, 0, &rgb, 0, 0, 0, 0, NULL,
                                         true, &copy) ==
         D3D12_TCOPY_ERR_FORMAT_MISMATCH);

   /* 深度或模板与颜色之间（aspect 不同）：启用 maintenance8 时按 Vulkan 的
    * formats-compatible-zs-color 名单拷，不比块字节数。D32 深度与 R32 族、D16 与
    * R16 族、D24S8 的深度平面与 R32 族、模板平面与 R8 族可拷，两个方向都可；
    * R32_TYPELESS 的颜色资源按代表 R32_FLOAT 建图像，同样可拷。 */
   CHECK(d3d12_tcopy_plan_image_to_image(&d32, 0, &r32f, 0, 0, 0, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(copy.src_aspects == D3D12_TCOPY_ASPECT_DEPTH &&
         copy.dst_aspects == D3D12_TCOPY_ASPECT_COLOR);
   CHECK(copy.extent[0] == 64 && copy.extent[1] == 64 && copy.extent[2] == 1);
   CHECK(d3d12_tcopy_plan_image_to_image(&r32f, 0, &d32, 0, 8, 4, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(copy.src_aspects == D3D12_TCOPY_ASPECT_COLOR &&
         copy.dst_aspects == D3D12_TCOPY_ASPECT_DEPTH);
   CHECK(copy.dst_offset[0] == 8 && copy.dst_offset[1] == 4);
   CHECK(copy.extent[0] == 56 && copy.extent[1] == 60);
   CHECK(d3d12_tcopy_plan_image_to_image(&r32_typeless, 0, &d32, 0, 0, 0, 0,
                                         NULL, true, &copy) == D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_plan_image_to_image(&d16, 0, &r16u, 0, 0, 0, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_plan_image_to_image(&d24s8, 0, &r32u, 0, 0, 0, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(copy.src_aspects == D3D12_TCOPY_ASPECT_DEPTH);
   CHECK(d3d12_tcopy_plan_image_to_image(&d24s8, 1, &r8u, 0, 0, 0, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(copy.src_aspects == D3D12_TCOPY_ASPECT_STENCIL &&
         copy.dst_aspects == D3D12_TCOPY_ASPECT_COLOR);
   CHECK(d3d12_tcopy_plan_image_to_image(&r8u, 0, &d24s8, 1, 0, 0, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_OK);
   CHECK(copy.dst_aspects == D3D12_TCOPY_ASPECT_STENCIL);

   /* 名单外的组合写原因跳过：D32 与 R16 族（大小不同）、模板平面与 R32 族、深度
    * 与模板平面之间（两端都不是颜色，VUID-vkCmdCopyImage2-pRegions-12201）。两个
    * aspect 照填供原因行写出。 */
   CHECK(d3d12_tcopy_plan_image_to_image(&d32, 0, &r16, 0, 0, 0, 0, NULL,
                                         true, &copy) ==
         D3D12_TCOPY_ERR_ASPECT_MISMATCH);
   CHECK(copy.src_aspects == D3D12_TCOPY_ASPECT_DEPTH &&
         copy.dst_aspects == D3D12_TCOPY_ASPECT_COLOR);
   CHECK(d3d12_tcopy_plan_image_to_image(&r16, 0, &d32, 0, 0, 0, 0, NULL,
                                         true, &copy) ==
         D3D12_TCOPY_ERR_ASPECT_MISMATCH);
   CHECK(copy.src_aspects == D3D12_TCOPY_ASPECT_COLOR &&
         copy.dst_aspects == D3D12_TCOPY_ASPECT_DEPTH);
   CHECK(d3d12_tcopy_plan_image_to_image(&d24s8, 1, &r32u, 0, 0, 0, 0, NULL,
                                         true, &copy) ==
         D3D12_TCOPY_ERR_ASPECT_MISMATCH);
   CHECK(d3d12_tcopy_plan_image_to_image(&d24s8, 1, &d32, 0, 0, 0, 0, NULL,
                                         true, &copy) ==
         D3D12_TCOPY_ERR_ASPECT_MISMATCH);
   CHECK(copy.src_aspects == D3D12_TCOPY_ASPECT_STENCIL &&
         copy.dst_aspects == D3D12_TCOPY_ASPECT_DEPTH);

   /* 内部设备没有启用 maintenance8：aspect 不同一律不交拷贝命令
    * （VUID-vkCmdCopyImage2-srcImage-01551），名单里的组合也一样。 */
   CHECK(d3d12_tcopy_plan_image_to_image(&d32, 0, &r32f, 0, 0, 0, 0, NULL,
                                         false, &copy) ==
         D3D12_TCOPY_ERR_ASPECT_MISMATCH);
   CHECK(copy.src_aspects == D3D12_TCOPY_ASPECT_DEPTH &&
         copy.dst_aspects == D3D12_TCOPY_ASPECT_COLOR);
   CHECK(d3d12_tcopy_plan_image_to_image(&color, 0, &color, 4, 0, 0, 0, NULL,
                                         false, &copy) == D3D12_TCOPY_OK);

   /* 裁空、方框为空、负坐标、子资源越界。 */
   CHECK(d3d12_tcopy_plan_image_to_image(&color, 0, &color, 0, 64, 0, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_ERR_BOX_EMPTY);
   box.Right = box.Left;
   CHECK(d3d12_tcopy_plan_image_to_image(&color, 0, &color, 4, 0, 0, 0, &box,
                                         true, &copy) == D3D12_TCOPY_ERR_BOX_EMPTY);
   box.Left = -4;
   box.Right = 4;
   CHECK(d3d12_tcopy_plan_image_to_image(&color, 0, &color, 4, 0, 0, 0, &box,
                                         true, &copy) == D3D12_TCOPY_ERR_BOX_RANGE);
   CHECK(d3d12_tcopy_plan_image_to_image(&color, 8, &color, 0, 0, 0, 0, NULL,
                                         true, &copy) == D3D12_TCOPY_ERR_SUBRESOURCE);
   CHECK(d3d12_tcopy_plan_image_to_image(NULL, 0, &color, 0, 0, 0, 0, NULL,
                                         true, &copy) ==
         D3D12_TCOPY_ERR_NULL_ARGUMENT);
}

/* 一对平面的格式相容判定（CopyTextureRegion 与 CopyResource 共用）：aspect 相同
 * 时比块字节数；aspect 不同时要 maintenance8、一端是颜色且格式对在 Vulkan 的
 * formats-compatible-zs-color 名单里。D16_UNORM（深度模板）对 R32_UINT 名单外。 */
static void
test_formats_copyable(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 r32f =
      texture_desc(DXGI_FORMAT_R32_FLOAT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 r32u =
      texture_desc(DXGI_FORMAT_R32_UINT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 r16 =
      texture_desc(DXGI_FORMAT_R16_UNORM, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 d32 =
      texture_desc(DXGI_FORMAT_D32_FLOAT, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   D3D12DDIARG_CREATERESOURCE_0109 d16 =
      texture_desc(DXGI_FORMAT_D16_UNORM, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);

   /* aspect 相同：块字节数 4 与 4 可拷，4 与 2 不可。 */
   CHECK(d3d12_tcopy_formats_copyable(&r32f, D3D12_TCOPY_ASPECT_COLOR, &r32u,
                                      D3D12_TCOPY_ASPECT_COLOR, false) ==
         D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_formats_copyable(&r32f, D3D12_TCOPY_ASPECT_COLOR, &r16,
                                      D3D12_TCOPY_ASPECT_COLOR, true) ==
         D3D12_TCOPY_ERR_FORMAT_MISMATCH);
   /* 名单内：D32_FLOAT 深度对 R32_FLOAT，两个方向。 */
   CHECK(d3d12_tcopy_formats_copyable(&d32, D3D12_TCOPY_ASPECT_DEPTH, &r32f,
                                      D3D12_TCOPY_ASPECT_COLOR, true) ==
         D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_formats_copyable(&r32f, D3D12_TCOPY_ASPECT_COLOR, &d32,
                                      D3D12_TCOPY_ASPECT_DEPTH, true) ==
         D3D12_TCOPY_OK);
   /* 名单外：D16_UNORM 深度对 R32_UINT。 */
   CHECK(d3d12_tcopy_formats_copyable(&d16, D3D12_TCOPY_ASPECT_DEPTH, &r32u,
                                      D3D12_TCOPY_ASPECT_COLOR, true) ==
         D3D12_TCOPY_ERR_ASPECT_MISMATCH);
   /* maintenance8 未启用：名单内的一对同样不可拷。 */
   CHECK(d3d12_tcopy_formats_copyable(&d32, D3D12_TCOPY_ASPECT_DEPTH, &r32f,
                                      D3D12_TCOPY_ASPECT_COLOR, false) ==
         D3D12_TCOPY_ERR_ASPECT_MISMATCH);
}

/* 两个平面的视频格式（NV12、P010）的子资源拆分、aspect、拷贝足迹格式与缓冲
 * 到图像的计划：平面 0 取 PLANE_0、平面 1 取 PLANE_1，色度平面的尺寸按 4:2:0
 * 半宽半高；足迹格式按该平面的拷贝足迹格式收（NV12 的平面 1 是 R8G8_TYPELESS
 * 一族）。格式号 103、104 是开发板上运行时查格式支持时原样传入的两个取值。 */
static void
test_video_plane_copy(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 nv12 =
      texture_desc(DXGI_FORMAT_NV12, 1920, 1080, 3, 1,
                    D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 nv12_small =
      texture_desc(DXGI_FORMAT_NV12, 320, 240, 1, 1,
                    D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 p010 =
      texture_desc(DXGI_FORMAT_P010, 1920, 1080, 1, 1,
                    D3D12DDI_RESOURCE_FLAG_0003_NONE);
   unsigned mip, layer;
   uint32_t extent[3];
   uint32_t aspects;
   struct d3d12_tcopy_footprint fp;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT chroma;
   struct d3d12_tcopy_plan plan;

   CHECK((unsigned)DXGI_FORMAT_NV12 == 103u);
   CHECK((unsigned)DXGI_FORMAT_P010 == 104u);

   /* 子资源 0、2、3、5：三层单 mip，平面 0 的层 0、2 与平面 1
    * 的层 0、2。平面 1 的尺寸半宽半高（960×540），320×240
    * 的平面 1 是 160×120。子资源 6 越界拒。 */
   CHECK(d3d12_tcopy_subresource_plan(&nv12, 0, &mip, &layer, extent,
                                      &aspects) == D3D12_TCOPY_OK);
   CHECK(mip == 0 && layer == 0 && aspects == D3D12_TCOPY_ASPECT_PLANE_0);
   CHECK(extent[0] == 1920 && extent[1] == 1080 && extent[2] == 1);
   CHECK(d3d12_tcopy_subresource_plan(&nv12, 2, &mip, &layer, extent,
                                      &aspects) == D3D12_TCOPY_OK);
   CHECK(mip == 0 && layer == 2 && aspects == D3D12_TCOPY_ASPECT_PLANE_0);
   CHECK(d3d12_tcopy_subresource_plan(&nv12, 3, &mip, &layer, extent,
                                      &aspects) == D3D12_TCOPY_OK);
   CHECK(mip == 0 && layer == 0 && aspects == D3D12_TCOPY_ASPECT_PLANE_1);
   CHECK(extent[0] == 960 && extent[1] == 540 && extent[2] == 1);
   CHECK(d3d12_tcopy_subresource_plan(&nv12, 5, &mip, &layer, extent,
                                      &aspects) == D3D12_TCOPY_OK);
   CHECK(mip == 0 && layer == 2 && aspects == D3D12_TCOPY_ASPECT_PLANE_1);
   CHECK(d3d12_tcopy_subresource_plan(&nv12_small, 1, &mip, &layer, extent,
                                      &aspects) == D3D12_TCOPY_OK);
   CHECK(aspects == D3D12_TCOPY_ASPECT_PLANE_1);
   CHECK(extent[0] == 160 && extent[1] == 120);
   CHECK(d3d12_tcopy_subresource_plan(&nv12, 6, &mip, &layer, extent,
                                      &aspects) == D3D12_TCOPY_ERR_SUBRESOURCE);

   /* 拷贝足迹格式：NV12 的两个平面是 R8_TYPELESS 与 R8G8_TYPELESS，P010
    * 是 R16_TYPELESS 与 R16G16_TYPELESS。 */
   CHECK(d3d12_tcopy_plane_format(DXGI_FORMAT_NV12,
                                  D3D12_TCOPY_ASPECT_PLANE_0) ==
         DXGI_FORMAT_R8_TYPELESS);
   CHECK(d3d12_tcopy_plane_format(DXGI_FORMAT_NV12,
                                  D3D12_TCOPY_ASPECT_PLANE_1) ==
         DXGI_FORMAT_R8G8_TYPELESS);
   CHECK(d3d12_tcopy_plane_format(DXGI_FORMAT_P010,
                                  D3D12_TCOPY_ASPECT_PLANE_0) ==
         DXGI_FORMAT_R16_TYPELESS);
   CHECK(d3d12_tcopy_plane_format(DXGI_FORMAT_P010,
                                  D3D12_TCOPY_ASPECT_PLANE_1) ==
         DXGI_FORMAT_R16G16_TYPELESS);

   /* 足迹格式的校验：平面 1 收 R8G8_TYPELESS 与同族的 R8G8_UNORM，拒
    * 亮度一族的 R8_TYPELESS；P010 的平面 0 收 R16_UNORM、拒 R8_TYPELESS。 */
   CHECK(d3d12_tcopy_footprint_format_valid(
            DXGI_FORMAT_NV12, D3D12_TCOPY_ASPECT_PLANE_1,
            DXGI_FORMAT_R8G8_TYPELESS));
   CHECK(d3d12_tcopy_footprint_format_valid(
            DXGI_FORMAT_NV12, D3D12_TCOPY_ASPECT_PLANE_1,
            DXGI_FORMAT_R8G8_UNORM));
   CHECK(!d3d12_tcopy_footprint_format_valid(
            DXGI_FORMAT_NV12, D3D12_TCOPY_ASPECT_PLANE_1,
            DXGI_FORMAT_R8_TYPELESS));
   CHECK(d3d12_tcopy_footprint_format_valid(
            DXGI_FORMAT_P010, D3D12_TCOPY_ASPECT_PLANE_0,
            DXGI_FORMAT_R16_UNORM));
   CHECK(!d3d12_tcopy_footprint_format_valid(
            DXGI_FORMAT_P010, D3D12_TCOPY_ASPECT_PLANE_0,
            DXGI_FORMAT_R8_TYPELESS));

   /* 一对平面能否拷贝：同一平面的块字节数相同可拷（R8 对
    * R8）；NV12 的平面 0 对 P010 的平面 0 块字节数不同不可拷（R8 对
    * R16）；两个平面之间的 aspect 不同，不在深度模板与颜色的
    * 相容名单里，不可拷。 */
   CHECK(d3d12_tcopy_formats_copyable(&nv12, D3D12_TCOPY_ASPECT_PLANE_0,
                                      &nv12, D3D12_TCOPY_ASPECT_PLANE_0,
                                      false) == D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_formats_copyable(&nv12, D3D12_TCOPY_ASPECT_PLANE_0,
                                      &p010, D3D12_TCOPY_ASPECT_PLANE_0,
                                      false) ==
         D3D12_TCOPY_ERR_FORMAT_MISMATCH);
   CHECK(d3d12_tcopy_formats_copyable(&nv12, D3D12_TCOPY_ASPECT_PLANE_0,
                                      &nv12, D3D12_TCOPY_ASPECT_PLANE_1,
                                      true) ==
         D3D12_TCOPY_ERR_ASPECT_MISMATCH);

   /* 缓冲到图像：色度平面的足迹按平面自己的尺寸 960×540 描述，
    * 行距 2048；计划的图像大小是平面尺寸，aspect 是 PLANE_1。 */
   chroma = physical_layout(DXGI_FORMAT_R8G8_TYPELESS, 960, 540, 1, 2048,
                            2048 * 540);
   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &chroma, 0,
            DXGI_FORMAT_NV12, false, &fp) == D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_plan_buffer_to_image(&nv12, 3, &fp, 0, 0, 0, NULL,
                                         &plan) == D3D12_TCOPY_OK);
   CHECK(plan.aspects == D3D12_TCOPY_ASPECT_PLANE_1);
   CHECK(plan.image_extent[0] == 960 && plan.image_extent[1] == 540);
   CHECK(plan.buffer_row_length == 1024 && plan.buffer_image_height == 540);

   /* 开发板实测 vproc_ayuv_in 的输入纹理（AYUV 64×64 单层，行距 256、片距
    * 16384）：块几何为 1×1×4 字节，上传与读回的 buffer_row_length 均为 64 个
    * 纹素（256 字节），图像尺寸为 64×64。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 ayuv =
         texture_desc(DXGI_FORMAT_AYUV, 64, 64, 1, 1,
                      D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
      D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT ayuv_fp =
         physical_layout(DXGI_FORMAT_AYUV, 64, 64, 1, 256, 16384);
      D3D12DDIARG_CREATERESOURCE_0109 yuy2 =
         texture_desc(DXGI_FORMAT_YUY2, 64, 64, 1, 1,
                      D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
      D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT yuy2_fp =
         physical_layout(DXGI_FORMAT_YUY2, 64, 64, 1, 256, 16384);
      const uint32_t zero[3] = { 0, 0, 0 };
      struct d3d12_tcopy_packed packed;
      struct d3d12_tcopy_image_copy img_copy;

      CHECK(d3d12_tcopy_footprint_parse(
               D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &ayuv_fp, 0,
               DXGI_FORMAT_AYUV, false, &fp) == D3D12_TCOPY_OK);
      CHECK(fp.block_width == 1 && fp.block_height == 1 && fp.block_bytes == 4);
      CHECK(fp.virtual[0] == 64 && fp.virtual[1] == 64 && fp.virtual[2] == 1);
      CHECK(d3d12_tcopy_plan_buffer_to_image(&ayuv, 0, &fp, 0, 0, 0, NULL,
                                             &plan) == D3D12_TCOPY_OK);
      CHECK(plan.aspects == D3D12_TCOPY_ASPECT_COLOR);
      CHECK(plan.image_extent[0] == 64 && plan.image_extent[1] == 64);
      CHECK(plan.buffer_row_length == 64 && plan.buffer_image_height == 64);
      CHECK(!plan.split_rows && plan.segment_count == 1);
      CHECK(d3d12_tcopy_plan_image_to_buffer(&ayuv, 0, &fp, 0, 0, 0, NULL,
                                             &plan) == D3D12_TCOPY_OK);
      CHECK(plan.image_extent[0] == 64 && plan.image_extent[1] == 64);
      CHECK(plan.buffer_row_length == 64 && plan.buffer_image_height == 64);

      /* YUY2 64×64 单层：运行时的足迹按像素给宽 64；换成取样别名的纹素后为
       * 32×64（每纹素 4 字节），上传、读回与图像间整拷的宽度均为 32 纹素，
       * buffer_row_length 为 64（256 字节）。 */
      CHECK(d3d12_tcopy_packed_prepare(
               DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
               D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &yuy2_fp, zero,
               NULL, &packed) == D3D12_TCOPY_OK);
      CHECK(d3d12_tcopy_footprint_parse(
               D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED,
               packed.layout_data, 0, DXGI_FORMAT_YUY2, false,
               &fp) == D3D12_TCOPY_OK);
      CHECK(fp.format == DXGI_FORMAT_R8G8B8A8_UNORM);
      CHECK(fp.block_width == 1 && fp.block_height == 1 && fp.block_bytes == 4);
      CHECK(fp.virtual[0] == 32 && fp.virtual[1] == 64);
      CHECK(d3d12_tcopy_plan_buffer_to_image(&yuy2, 0, &fp, 0, 0, 0, NULL,
                                             &plan) == D3D12_TCOPY_OK);
      CHECK(plan.image_extent[0] == 32 && plan.image_extent[1] == 64);
      CHECK(plan.buffer_row_length == 64 && plan.buffer_image_height == 64);
      CHECK(d3d12_tcopy_plan_image_to_buffer(&yuy2, 0, &fp, 0, 0, 0, NULL,
                                             &plan) == D3D12_TCOPY_OK);
      CHECK(plan.image_extent[0] == 32 && plan.image_extent[1] == 64);
      CHECK(plan.buffer_row_length == 64 && plan.buffer_image_height == 64);
      CHECK(d3d12_tcopy_plan_image_to_image(&yuy2, 0, &yuy2, 0, 0, 0, 0, NULL,
                                            true, &img_copy) == D3D12_TCOPY_OK);
      CHECK(img_copy.extent[0] == 32 && img_copy.extent[1] == 64);
   }
}

/* 开发板实测的块压缩足迹走完整个计划：原生 D3D12 的 BC1 单级纹理读回与上传。
 * 末字节等于应用 GetCopyableFootprints 给出的 TotalBytes（开发板实测 62×62 与
 * 64×64 都是 3968，60×60 两级是 5952），说明块数与块行的换算与运行时一致。 */
static void
test_board_bc_footprints(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 bc62 =
      texture_desc(DXGI_FORMAT_BC1_UNORM, 62, 62, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 bc64 =
      texture_desc(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   D3D12DDIARG_CREATERESOURCE_0109 bc60 =
      texture_desc(DXGI_FORMAT_BC1_UNORM, 60, 60, 1, 2,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   /* 开发板实测："layout=1 format=71 physical=64x64x1 pitch=256 slice=4096
    * start=0"（62×62 与 64×64 两种纹理相同）。 */
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT board64 =
      physical_layout(DXGI_FORMAT_BC1_UNORM, 64, 64, 1, 256, 4096);
   /* 开发板实测（60×60 的 mip 1）："physical=32x32x1 pitch=256 slice=2048
    * start=4096"。 */
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT board32 =
      physical_layout(DXGI_FORMAT_BC1_UNORM, 32, 32, 1, 256, 2048);
   struct d3d12_tcopy_footprint fp;
   struct d3d12_tcopy_plan plan;
   uint64_t end;

   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board64, 0,
            DXGI_FORMAT_UNKNOWN, false, &fp) == D3D12_TCOPY_OK);

   /* 64×64 读回：整张，bufferRowLength 128 纹素（256 ÷ 8 × 4），图像高 64
    * 纹素即 16 个块行。 */
   CHECK(d3d12_tcopy_plan_image_to_buffer(&bc64, 0, &fp, 0, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_OK);
   CHECK(plan.image_extent[0] == 64 && plan.image_extent[1] == 64);
   CHECK(plan.buffer_row_length == 128 && plan.buffer_image_height == 64);
   CHECK(plan.buffer_offset == 0 && plan.segment_count == 1);
   end = 0;
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) && end == 3968);

   /* 62×62 读回：图像一侧 62×62，缓冲一侧同一足迹。 */
   CHECK(d3d12_tcopy_plan_image_to_buffer(&bc62, 0, &fp, 0, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_OK);
   CHECK(plan.image_extent[0] == 62 && plan.image_extent[1] == 62);
   CHECK(plan.buffer_row_length == 128 && plan.buffer_image_height == 64);
   end = 0;
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) && end == 3968);

   /* 62×62 上传：源方框为空取整个足迹 64×64，图像一侧裁到 62×62。 */
   CHECK(d3d12_tcopy_plan_buffer_to_image(&bc62, 0, &fp, 0, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_OK);
   CHECK(plan.image_extent[0] == 62 && plan.image_extent[1] == 62);
   CHECK(plan.buffer_row_length == 128 && plan.buffer_image_height == 64);

   /* 60×60 的 mip 1（30×30）：8×8 块，图像高 32 纹素；按块数解释时是 128。 */
   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board32, 4096,
            DXGI_FORMAT_UNKNOWN, false, &fp) == D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_plan_image_to_buffer(&bc60, 1, &fp, 0, 0, 0, NULL,
                                          &plan) == D3D12_TCOPY_OK);
   CHECK(plan.mip_level == 1);
   CHECK(plan.image_extent[0] == 30 && plan.image_extent[1] == 30);
   CHECK(plan.buffer_row_length == 128 && plan.buffer_image_height == 32);
   CHECK(plan.buffer_offset == 4096);
   end = 0;
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) && end == 5952);
}

/* YUY2 的像素换算，输入取开发板实测：JPEG 4:2:2 解码输出的 YUY2 纹理 1280×736
 * 单层单级，读回足迹 layout=1 format=107 physical=1280x736x1 pitch=2560
 * slice=1884160 start=0，目的坐标 0,0,0，方框为空。不换算时解足迹按行距不足拒
 * （1280 个 4 字节纹素要 5120 字节）；换算后是 640×736 的别名纹素，一行 640 个
 * 纹素、末字节 1884160，与读回缓冲的大小相同。 */
static void
test_packed_yuy2(void)
{
   const D3D12DDIARG_CREATERESOURCE_0109 yuy2 =
      texture_desc(DXGI_FORMAT_YUY2, 1280, 736, 1, 1,
                   D3D12DDI_RESOURCE_FLAG_0003_NONE);
   const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT board =
      physical_layout(DXGI_FORMAT_YUY2, 1280, 736, 1, 2560, 1884160);
   const D3D12DDIARG_VIRTUAL_SUBRESOURCE_PITCHED_LAYOUT board_virtual =
      virtual_layout(DXGI_FORMAT_YUY2, 1280, 736, 1, 0, 0, 0, 2560, 1884160);
   const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT rgba_fp =
      physical_layout(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 256, 16384);
   const uint32_t zero[3] = { 0, 0, 0 };
   const uint32_t dst3[3] = { 3, 0, 0 };
   const uint32_t dst2[3] = { 2, 0, 0 };
   D3D12DDI_BOX box;
   struct d3d12_tcopy_packed packed;
   struct d3d12_tcopy_footprint fp;
   struct d3d12_tcopy_plan plan;
   struct d3d12_tcopy_image_copy img_copy;
   uint64_t end;

   CHECK((unsigned)DXGI_FORMAT_YUY2 == 107u);
   CHECK(d3d12_tcopy_pixels_per_texel(DXGI_FORMAT_YUY2) == 2u);
   CHECK(d3d12_tcopy_pixels_per_texel(DXGI_FORMAT_AYUV) == 1u);
   CHECK(d3d12_tcopy_pixels_per_texel(DXGI_FORMAT_NV12) == 1u);
   CHECK(d3d12_tcopy_pixels_per_texel(DXGI_FORMAT_R8G8B8A8_UNORM) == 1u);
   CHECK(d3d12_tcopy_pixels_per_texel(DXGI_FORMAT_UNKNOWN) == 1u);

   /* 开发板上的结果：原样解足迹按行距不足拒。 */
   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board, 0,
            DXGI_FORMAT_YUY2, false, &fp) == D3D12_TCOPY_ERR_PITCH);

   /* 读回（图像到缓冲），方框为空。 */
   CHECK(d3d12_tcopy_packed_prepare(
            DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board, zero, NULL,
            &packed) == D3D12_TCOPY_OK);
   CHECK(packed.layout_data != (const void *)&board);
   CHECK(packed.box == NULL);
   CHECK(packed.footprint_converted && !packed.box_converted &&
         packed.coords_converted);
   CHECK(packed.footprint_raw_format == DXGI_FORMAT_YUY2 &&
         packed.footprint_raw_width == 1280);
   CHECK(packed.layout.physical.PhysicalWidth == 640);
   CHECK(packed.layout.physical.PhysicalHeight == 736);
   CHECK(packed.layout.physical.Pitch == 2560);
   CHECK(packed.layout.physical.SlicePitch == 1884160);
   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, packed.layout_data,
            0, DXGI_FORMAT_YUY2, false, &fp) == D3D12_TCOPY_OK);
   CHECK(fp.format == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(fp.block_width == 1 && fp.block_height == 1 && fp.block_bytes == 4);
   CHECK(fp.physical[0] == 640 && fp.physical[1] == 736);
   CHECK(fp.virtual[0] == 640 && fp.virtual[1] == 736);
   CHECK(d3d12_tcopy_plan_image_to_buffer(&yuy2, 0, &fp, packed.coords[0],
                                          packed.coords[1], packed.coords[2],
                                          packed.box, &plan) == D3D12_TCOPY_OK);
   CHECK(plan.aspects == D3D12_TCOPY_ASPECT_COLOR);
   CHECK(plan.image_offset[0] == 0 && plan.image_offset[1] == 0);
   CHECK(plan.image_extent[0] == 640 && plan.image_extent[1] == 736 &&
         plan.image_extent[2] == 1);
   CHECK(plan.buffer_row_length == 640 && plan.buffer_image_height == 736);
   CHECK(plan.buffer_offset == 0 && plan.segment_count == 1);
   CHECK(d3d12_tcopy_plan_buffer_end(&plan, &end) && end == 1884160u);

   /* 上传（缓冲到图像）同一足迹。 */
   CHECK(d3d12_tcopy_plan_buffer_to_image(&yuy2, 0, &fp, packed.coords[0],
                                          packed.coords[1], packed.coords[2],
                                          packed.box, &plan) == D3D12_TCOPY_OK);
   CHECK(plan.image_extent[0] == 640 && plan.image_extent[1] == 736);
   CHECK(plan.buffer_row_length == 640);

   /* 虚拟布局（Physical* 为 0）：Virtual* 同样按像素换算。 */
   CHECK(d3d12_tcopy_packed_prepare(
            DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
            D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED, &board_virtual,
            zero, NULL, &packed) == D3D12_TCOPY_OK);
   CHECK(packed.layout.virt.VirtualWidth == 640 &&
         packed.layout.virt.PhysicalWidth == 0);
   CHECK(packed.footprint_converted && packed.footprint_raw_width == 1280);
   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_VIRTUAL_SUBRESOURCE_PITCHED, packed.layout_data,
            0, DXGI_FORMAT_YUY2, false, &fp) == D3D12_TCOPY_OK);
   CHECK(fp.virtual[0] == 640 && fp.physical[0] == 640);

   /* 带方框的读回：像素 [2, 1280) 写到足迹的像素 2 处。图像偏移 1 纹素、宽
    * 639 纹素；缓冲起点 = 2 像素 × 2 字节 = 4。 */
   memset(&box, 0, sizeof(box));
   box.Left = 2;
   box.Right = 1280;
   box.Top = 0;
   box.Bottom = 736;
   box.Front = 0;
   box.Back = 1;
   CHECK(d3d12_tcopy_packed_prepare(
            DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board, dst2, &box,
            &packed) == D3D12_TCOPY_OK);
   CHECK(packed.coords[0] == 1 && packed.box != &box);
   CHECK(packed.coords_converted && packed.box_converted);
   CHECK(packed.box->Left == 1 && packed.box->Right == 640);
   CHECK(packed.box->Top == 0 && packed.box->Bottom == 736);
   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, packed.layout_data,
            0, DXGI_FORMAT_YUY2, false, &fp) == D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_plan_image_to_buffer(&yuy2, 0, &fp, packed.coords[0],
                                          packed.coords[1], packed.coords[2],
                                          packed.box, &plan) == D3D12_TCOPY_OK);
   CHECK(plan.image_offset[0] == 1 && plan.image_extent[0] == 639);
   CHECK(plan.buffer_offset == 4);

   /* 奇数的像素坐标：半个纹素拷不出来，回 ERR_ALIGNMENT。 */
   CHECK(d3d12_tcopy_packed_prepare(
            DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board, dst3, NULL,
            &packed) == D3D12_TCOPY_ERR_ALIGNMENT);
   box.Left = 1;
   CHECK(d3d12_tcopy_packed_prepare(
            DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board, zero, &box,
            &packed) == D3D12_TCOPY_ERR_ALIGNMENT);
   box.Left = 0;
   box.Right = 1279;
   CHECK(d3d12_tcopy_packed_prepare(
            DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board, zero, &box,
            &packed) == D3D12_TCOPY_ERR_ALIGNMENT);

   /* 方框左边为负（应用交 Left=-2、Right=640，DstX=2）：方框与目的坐标都不
    * 换，保持像素；足迹仍然换算。随后方框计划按负坐标拒绝。 */
   box.Left = -2;
   box.Right = 640;
   CHECK(d3d12_tcopy_packed_prepare(
            DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board, dst2, &box,
            &packed) == D3D12_TCOPY_OK);
   CHECK(packed.box == &box && !packed.box_converted);
   CHECK(packed.coords[0] == 2 && !packed.coords_converted);
   CHECK(packed.footprint_converted);
   CHECK(d3d12_tcopy_footprint_parse(
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, packed.layout_data,
            0, DXGI_FORMAT_YUY2, false, &fp) == D3D12_TCOPY_OK);
   CHECK(d3d12_tcopy_plan_image_to_buffer(&yuy2, 0, &fp, packed.coords[0],
                                          packed.coords[1], packed.coords[2],
                                          packed.box, &plan) != D3D12_TCOPY_OK);
   /* 右边为负、目的坐标为奇数：不换也不判对齐，留给方框计划。 */
   box.Left = 0;
   box.Right = -4;
   CHECK(d3d12_tcopy_packed_prepare(
            DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &board, dst3, &box,
            &packed) == D3D12_TCOPY_OK);
   CHECK(packed.coords[0] == 3 && packed.box == &box);

   /* 图像之间：源方框像素 [0, 640)、16 行，目的 x = 2 像素 → 源宽 320 纹素、
    * 目的偏移 1 纹素；没有足迹时不碰布局数据。 */
   box.Left = 0;
   box.Right = 640;
   box.Bottom = 16;
   CHECK(d3d12_tcopy_packed_prepare(DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
                                    DXGI_FORMAT_UNKNOWN, 0u, NULL, dst2, &box,
                                    &packed) == D3D12_TCOPY_OK);
   CHECK(packed.layout_data == NULL && packed.footprint_pixels == 1u);
   CHECK(!packed.footprint_converted);
   CHECK(d3d12_tcopy_plan_image_to_image(&yuy2, 0, &yuy2, 0, packed.coords[0],
                                         packed.coords[1], packed.coords[2],
                                         packed.box, true,
                                         &img_copy) == D3D12_TCOPY_OK);
   CHECK(img_copy.src_offset[0] == 0 && img_copy.extent[0] == 320 &&
         img_copy.extent[1] == 16);
   CHECK(img_copy.dst_offset[0] == 1);

   /* 非打包格式原样透传：指针不变、坐标不变。 */
   box.Left = 3;
   box.Right = 7;
   CHECK(d3d12_tcopy_packed_prepare(
            DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
            DXGI_FORMAT_R8G8B8A8_UNORM,
            D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &rgba_fp, dst3,
            &box, &packed) == D3D12_TCOPY_OK);
   CHECK(packed.layout_data == (const void *)&rgba_fp && packed.box == &box);
   CHECK(packed.coords[0] == 3 && packed.coords[1] == 0);
   CHECK(!packed.coords_converted && !packed.box_converted &&
         !packed.footprint_converted);

   /* 缺参数：回 ERR_NULL_ARGUMENT，驱动的原因行按此写 null argument。 */
   CHECK(d3d12_tcopy_packed_prepare(DXGI_FORMAT_YUY2, DXGI_FORMAT_YUY2,
                                    DXGI_FORMAT_YUY2, 0u, NULL, NULL, NULL,
                                    &packed) == D3D12_TCOPY_ERR_NULL_ARGUMENT);
}

int
main(void)
{
   test_footprint_parse();
   test_board_bc_footprints();
   test_subresource_split();
   test_box_plan();
   test_row_plan();
   test_plan_image_to_buffer();
   test_plan_segment();
   test_plan_destination_and_pitch();
   test_plan_buffer_to_image();
   test_plan_image_to_image();
   test_formats_copyable();
   test_video_plane_copy();
   test_packed_yuy2();

   if (fails != 0) {
      fprintf(stderr, "d3d12_tcopy_rules_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_tcopy_rules_test: ok\n");
   return 0;
}
