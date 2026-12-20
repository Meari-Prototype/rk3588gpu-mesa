/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXGI 格式换算（模块文档 rk3588gpu-win/docs/d3d12/textures/formats/）。
 *
 * 一张以 DXGI 取值为下标的表 d3d12_format_table，写法按 vkd3d-proton
 * libs/vkd3d/utils.c 的 vkd3d_formats 与 vkd3d_depth_stencil_formats：每一行写全
 * 一个 DXGI 格式的各项回答，d3d12_format.h 的各个换算函数都只查这一张表。
 * 一行的各列：
 *   - view：视图与缓冲用的 pipe 格式（d3d12_format_to_pipe）。名字含 TYPELESS
 *     的取值与四个深度 DXGI 格式没有视图格式，写 PIPE_FORMAT_NONE；
 *   - color、depth：建资源用的 pipe 格式，不带与带深度模板标志
 *     （d3d12_format_resource_pipe）；
 *   - bytes：一个块的字节数（d3d12_format_element_bytes），与 view 对应，view
 *     为 NONE 或块位数为 0 时写 0；
 *   - planes：资源的平面数（d3d12_format_plane_count）；
 *   - dsv、dsv_aspects：作深度模板目标时附件的 pipe 格式与深度、模板两个面
 *     （d3d12_format_dsv），不能作深度模板目标的写 NONE 与 0；
 *   - typeless：无类型母格式（d3d12_format_typeless）。vkd3d-proton 同样把这一
 *     类别记在格式表里（VKD3D_FORMAT_TYPE_TYPELESS）。18 个颜色与块压缩族的母格式
 *     加深度模板四族的母格式，共 22 个；B8G8R8X8_TYPELESS 在 vkd3d-proton 的表里
 *     没有这一标志，本表按族的母格式记（理由见模块文档 formats/design.md 的设计
 *     选择）。只开深度或只开模板的四个视图格式名字含 TYPELESS，但不是母格式。
 * 表里没有的取值（包括表长之外的数与 DXGI_FORMAT_FORCE_UINT）各列都是 NONE 与 0，
 * 平面数回答 1。
 *
 * 视图格式按 gallium d3d12 前端 d3d12_format.c 正向表反查：多个 pipe 格式映到
 * 同一 DXGI 格式时取同名的一项，没有同名项时取枚举值最小的一项；BC1 两项例外，
 * 按 vkd3d-proton 取带 alpha 的 DXT1_RGBA 与 DXT1_SRGBA。B8G8R8X8_UNORM、
 * B8G8R8X8_UNORM_SRGB 与 A4B4G4R4_UNORM 在正向表里没有反查项，按同名 pipe 格式
 * 填：它们在 vkd3d-proton 的表里是 VK_FORMAT_B8G8R8A8_UNORM/SRGB 与
 * VK_FORMAT_R4G4B4A4_UNORM_PACK16（utils.c），pipe 到 VkFormat 一步
 * （d3d12_panvk_backend.h 的 d3d12_panvk_vk_format）给出同样的 VkFormat。
 *
 * 资源格式：无类型格式与深度 DXGI 格式在资源上各取族内一个 pipe 格式。代表与
 * d3d10umd 前端 FormatTranslate（gallium/frontends/d3d10umd/Format.cpp）对同一
 * GPU 的既有映射相同，与 vkd3d-proton 的差异记在模块文档。族表是 DXGI 的可互转
 * 格式族，划分与 d3d10umd 前端 FormatFamily（Device.cpp）相同，另加 BC6H 与 BC7
 * 两族。
 *
 * 深度模板目标的列取自 vkd3d-proton 的 vkd3d_depth_stencil_formats 与
 * vkd3d_get_format(device, format, true)：四个深度 DXGI 格式、四族的无类型母格式、
 * 只开深度或只开模板的四个视图格式，以及 R32_FLOAT 与 R16_UNORM（vkd3d-proton
 * 把它们也当成 D32、D16 的深度目标）。
 *
 * 两个两平面视频格式的视图格式与平面由公共层回答：d3d12_format_video_plane 查
 * VideoFormat.h 的 vfmtFindView，d3d12_format_is_video_planar 查 vfmtGetInfo 的
 * 平面数。视图兼容表与平面构成只在公共层一处，本文件不另写一份。
 *
 * 文档：D12-TEX-FMT
 */

#include "d3d12_format.h"

/* 视频格式的平面构成与视图兼容表（vfmtGetInfo、vfmtFindView）。这两个表是
 * D3D11、D3D9 与 D3D12 三个前端共用的唯一一份，本文件不另写一份。 */
#include "rockchip/vcore/VideoFormat.h"

#define D3D12_FORMAT_DSV_DEPTH 0x1u
#define D3D12_FORMAT_DSV_STENCIL 0x2u

struct d3d12_format_entry {
   enum pipe_format view;
   enum pipe_format color;
   enum pipe_format depth;
   enum pipe_format dsv;
   uint8_t bytes;
   uint8_t planes;
   uint8_t dsv_aspects;
   bool listed;
   bool typeless;
};

/* 表长是 A4B4G4R4_UNORM + 1。该取值是 dxgiformat.h 里 FORCE_UINT 之前的
 * 最大取值。 */
#define D3D12_FORMAT_TABLE_LEN ((unsigned)DXGI_FORMAT_A4B4G4R4_UNORM + 1u)

/* 有视图格式的一行：视图、颜色与深度三列都是同一个 pipe 格式，一个平面。 */
#define FMT(dxgi, pipe, nbytes)                                              \
   [DXGI_FORMAT_##dxgi] = { PIPE_FORMAT_##pipe, PIPE_FORMAT_##pipe,          \
                            PIPE_FORMAT_##pipe, PIPE_FORMAT_NONE, nbytes, 1, \
                            0, true, false }
/* 无类型格式：没有视图格式，资源取族内代表。 */
#define TYPELESS(dxgi, color_pipe, depth_pipe, nplanes)                      \
   [DXGI_FORMAT_##dxgi] = { PIPE_FORMAT_NONE, PIPE_FORMAT_##color_pipe,      \
                            PIPE_FORMAT_##depth_pipe, PIPE_FORMAT_NONE, 0,   \
                            nplanes, 0, true, true }

static const struct d3d12_format_entry
d3d12_format_table[D3D12_FORMAT_TABLE_LEN] = {
   FMT(R32G32B32A32_FLOAT, R32G32B32A32_FLOAT, 16),
   FMT(R32G32B32A32_UINT, R32G32B32A32_UINT, 16),
   FMT(R32G32B32A32_SINT, R32G32B32A32_SINT, 16),
   FMT(R32G32B32_FLOAT, R32G32B32_FLOAT, 12),
   FMT(R32G32B32_UINT, R32G32B32_UINT, 12),
   FMT(R32G32B32_SINT, R32G32B32_SINT, 12),
   FMT(R16G16B16A16_FLOAT, R16G16B16A16_FLOAT, 8),
   FMT(R16G16B16A16_UNORM, R16G16B16A16_UNORM, 8),
   FMT(R16G16B16A16_UINT, R16G16B16A16_UINT, 8),
   FMT(R16G16B16A16_SNORM, R16G16B16A16_SNORM, 8),
   FMT(R16G16B16A16_SINT, R16G16B16A16_SINT, 8),
   FMT(R32G32_FLOAT, R32G32_FLOAT, 8),
   FMT(R32G32_UINT, R32G32_UINT, 8),
   FMT(R32G32_SINT, R32G32_SINT, 8),
   FMT(R10G10B10A2_UNORM, R10G10B10A2_UNORM, 4),
   FMT(R10G10B10A2_UINT, R10G10B10A2_UINT, 4),
   FMT(R11G11B10_FLOAT, R11G11B10_FLOAT, 4),
   FMT(R8G8B8A8_UNORM, R8G8B8A8_UNORM, 4),
   FMT(R8G8B8A8_UNORM_SRGB, R8G8B8A8_SRGB, 4),
   FMT(R8G8B8A8_UINT, R8G8B8A8_UINT, 4),
   FMT(R8G8B8A8_SNORM, R8G8B8A8_SNORM, 4),
   FMT(R8G8B8A8_SINT, R8G8B8A8_SINT, 4),
   FMT(R16G16_FLOAT, R16G16_FLOAT, 4),
   FMT(R16G16_UNORM, R16G16_UNORM, 4),
   FMT(R16G16_UINT, R16G16_UINT, 4),
   FMT(R16G16_SNORM, R16G16_SNORM, 4),
   FMT(R16G16_SINT, R16G16_SINT, 4),
   FMT(R32_UINT, R32_UINT, 4),
   FMT(R32_SINT, R32_SINT, 4),
   FMT(R8G8_UNORM, R8G8_UNORM, 2),
   FMT(R8G8_UINT, R8G8_UINT, 2),
   FMT(R8G8_SNORM, R8G8_SNORM, 2),
   FMT(R8G8_SINT, R8G8_SINT, 2),
   FMT(R16_FLOAT, R16_FLOAT, 2),
   FMT(R16_UINT, R16_UINT, 2),
   FMT(R16_SNORM, R16_SNORM, 2),
   FMT(R16_SINT, R16_SINT, 2),
   FMT(R8_UNORM, R8_UNORM, 1),
   FMT(R8_UINT, R8_UINT, 1),
   FMT(R8_SNORM, R8_SNORM, 1),
   FMT(R8_SINT, R8_SINT, 1),
   FMT(A8_UNORM, A8_UNORM, 1),
   /* 正向表把 FLOAT 写成 SHAREDEXP。 */
   FMT(R9G9B9E5_SHAREDEXP, R9G9B9E5_FLOAT, 4),
   /* BC1 取带 alpha 的 DXT1_RGBA 与 DXT1_SRGBA，不按反查规则取枚举值更小的
    * DXT1_RGB：D3D 的 BC1 带 1 位 alpha，vkd3d-proton 映到
    * VK_FORMAT_BC1_RGBA_UNORM_BLOCK 与 _SRGB_BLOCK（utils.c）。块是 8 字节。 */
   FMT(BC1_UNORM, DXT1_RGBA, 8),
   FMT(BC1_UNORM_SRGB, DXT1_SRGBA, 8),
   FMT(BC2_UNORM, DXT3_RGBA, 16),
   FMT(BC2_UNORM_SRGB, DXT3_SRGBA, 16),
   FMT(BC3_UNORM, DXT5_RGBA, 16),
   FMT(BC3_UNORM_SRGB, DXT5_SRGBA, 16),
   FMT(BC4_UNORM, RGTC1_UNORM, 8),
   FMT(BC4_SNORM, RGTC1_SNORM, 8),
   FMT(BC5_UNORM, RGTC2_UNORM, 16),
   FMT(BC5_SNORM, RGTC2_SNORM, 16),
   FMT(B5G6R5_UNORM, B5G6R5_UNORM, 2),
   /* 同名项是 A1。B5G5R5X1 的枚举值更小，不取。两者都是 2 字节。 */
   FMT(B5G5R5A1_UNORM, B5G5R5A1_UNORM, 2),
   FMT(B8G8R8A8_UNORM, B8G8R8A8_UNORM, 4),
   FMT(B8G8R8A8_UNORM_SRGB, B8G8R8A8_SRGB, 4),
   /* 正向表没有反查项，按同名 pipe 格式填（见文件头）。 */
   FMT(B8G8R8X8_UNORM, B8G8R8X8_UNORM, 4),
   FMT(B8G8R8X8_UNORM_SRGB, B8G8R8X8_SRGB, 4),
   FMT(BC6H_UF16, BPTC_RGB_UFLOAT, 16),
   FMT(BC6H_SF16, BPTC_RGB_FLOAT, 16),
   FMT(BC7_UNORM, BPTC_RGBA_UNORM, 16),
   FMT(BC7_UNORM_SRGB, BPTC_SRGBA, 16),
   /* 块位数是 8，元素字节数是 1。 */
   FMT(AYUV, AYUV, 1),
   FMT(Y410, Y410, 4),
   /* 正向表把 YUYV 写成 YUY2。 */
   FMT(YUY2, YUYV, 4),
   FMT(Y210, Y210, 8),
   FMT(B4G4R4A4_UNORM, B4G4R4A4_UNORM, 2),
   /* 正向表没有反查项，按同名 pipe 格式填（见文件头）。 */
   FMT(A4B4G4R4_UNORM, A4B4G4R4_UNORM, 2),

   /* 平面视频格式：明度与色度分开成多个平面。NV12 与 P010 建得出资源，平面数
    * 为 2：视图列是两个 D3D 前端共用的一对旧 pipe 名称，资源列取 vkd3d-proton 对
    * 这两个 DXGI 格式用的多平面 VkFormat（VK_FORMAT_G8_B8R8_2PLANE_420_UNORM 与
    * VK_FORMAT_G16_B16R16_2PLANE_420_UNORM），vk_format.c 的
    * vk_format_to_pipe_format 把这两个 VkFormat 换成下面两个 pipe 格式。其余六个格式本驱动的解码、编码与视频处理都不产出、不收，仍回答 0 个
    * 平面、没有 pipe 格式。块位数是 0，字节数写 0。AYUV、YUY2、Y210、Y410 等
    * 打包格式只有一个平面，在上面。 */
   [DXGI_FORMAT_NV12] = { PIPE_FORMAT_NV12, PIPE_FORMAT_G8_B8R8_420_UNORM,
                          PIPE_FORMAT_G8_B8R8_420_UNORM, PIPE_FORMAT_NONE, 0, 2,
                          0, true },
   [DXGI_FORMAT_P010] = { PIPE_FORMAT_P010, PIPE_FORMAT_P016, PIPE_FORMAT_P016,
                          PIPE_FORMAT_NONE, 0, 2, 0, true },
   [DXGI_FORMAT_P016] = { PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, PIPE_FORMAT_NONE,
                          PIPE_FORMAT_NONE, 0, 0, 0, true },
   [DXGI_FORMAT_420_OPAQUE] = { PIPE_FORMAT_NONE, PIPE_FORMAT_NONE,
                                PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, 0, 0, 0,
                                true },
   [DXGI_FORMAT_NV11] = { PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, PIPE_FORMAT_NONE,
                          PIPE_FORMAT_NONE, 0, 0, 0, true },
   [DXGI_FORMAT_P208] = { PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, PIPE_FORMAT_NONE,
                          PIPE_FORMAT_NONE, 0, 0, 0, true },
   [DXGI_FORMAT_V208] = { PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, PIPE_FORMAT_NONE,
                          PIPE_FORMAT_NONE, 0, 0, 0, true },
   [DXGI_FORMAT_V408] = { PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, PIPE_FORMAT_NONE,
                          PIPE_FORMAT_NONE, 0, 0, 0, true },

   /* 无类型母格式。gallium 没有无类型格式，按 d3d10umd 前端 FormatTranslate 的
    * 既有映射取同宽度的有类型格式。四个 32 位通道族映到 UINT：panfrost 没有
    * 32 位 UNORM（无法创建资源），FLOAT 在 panfrost 上虽可用，但同一 GPU 的 D3D
    * 用户态驱动按 UINT 回答，本驱动保持同一口径。 */
   TYPELESS(R32G32B32A32_TYPELESS, R32G32B32A32_UINT, R32G32B32A32_UINT, 1),
   TYPELESS(R32G32B32_TYPELESS, R32G32B32_UINT, R32G32B32_UINT, 1),
   TYPELESS(R32G32_TYPELESS, R32G32_UINT, R32G32_UINT, 1),
   TYPELESS(R16G16B16A16_TYPELESS, R16G16B16A16_UNORM, R16G16B16A16_UNORM, 1),
   TYPELESS(R16G16_TYPELESS, R16G16_UNORM, R16G16_UNORM, 1),
   TYPELESS(R8G8B8A8_TYPELESS, R8G8B8A8_UNORM, R8G8B8A8_UNORM, 1),
   TYPELESS(R8G8_TYPELESS, R8G8_UNORM, R8G8_UNORM, 1),
   TYPELESS(R8_TYPELESS, R8_UNORM, R8_UNORM, 1),
   TYPELESS(R10G10B10A2_TYPELESS, R10G10B10A2_UNORM, R10G10B10A2_UNORM, 1),
   TYPELESS(B8G8R8A8_TYPELESS, B8G8R8A8_UNORM, B8G8R8A8_UNORM, 1),
   TYPELESS(B8G8R8X8_TYPELESS, B8G8R8X8_UNORM, B8G8R8X8_UNORM, 1),
   TYPELESS(BC1_TYPELESS, DXT1_RGBA, DXT1_RGBA, 1),
   TYPELESS(BC2_TYPELESS, DXT3_RGBA, DXT3_RGBA, 1),
   TYPELESS(BC3_TYPELESS, DXT5_RGBA, DXT5_RGBA, 1),
   TYPELESS(BC4_TYPELESS, RGTC1_UNORM, RGTC1_UNORM, 1),
   TYPELESS(BC5_TYPELESS, RGTC2_UNORM, RGTC2_UNORM, 1),
   TYPELESS(BC6H_TYPELESS, BPTC_RGB_UFLOAT, BPTC_RGB_UFLOAT, 1),
   TYPELESS(BC7_TYPELESS, BPTC_RGBA_UNORM, BPTC_RGBA_UNORM, 1),

   /* 深度模板的四族。R32_TYPELESS 与 R16_TYPELESS 随深度模板标志在颜色代表
    * （R32_FLOAT、R16_UNORM）与深度代表（Z32_FLOAT、Z16_UNORM）之间切换；R24G8 与
    * R32G8X24 两族只有深度代表，标志不影响回答，族内只作视图的取值描述同一个
    * 两平面资源，代表与母格式相同。四个深度 DXGI 格式仅在带标志时用于建资源，
    * 不带标志时没有资源格式。R32_FLOAT 与 R16_UNORM 的视图与资源仍然，另可作
    * 深度目标（vkd3d-proton 的 vkd3d_depth_stencil_formats）。 */
   [DXGI_FORMAT_R32G8X24_TYPELESS] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
      PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, 0, 2,
      D3D12_FORMAT_DSV_DEPTH | D3D12_FORMAT_DSV_STENCIL, true, true },
   [DXGI_FORMAT_D32_FLOAT_S8X24_UINT] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
      PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, 0, 2,
      D3D12_FORMAT_DSV_DEPTH | D3D12_FORMAT_DSV_STENCIL, true },
   [DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
      PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, 0, 2,
      D3D12_FORMAT_DSV_DEPTH, true },
   [DXGI_FORMAT_X32_TYPELESS_G8X24_UINT] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
      PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, 0, 2,
      D3D12_FORMAT_DSV_STENCIL, true },
   [DXGI_FORMAT_R32_TYPELESS] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_R32_FLOAT, PIPE_FORMAT_Z32_FLOAT,
      PIPE_FORMAT_Z32_FLOAT, 0, 1, D3D12_FORMAT_DSV_DEPTH, true, true },
   [DXGI_FORMAT_D32_FLOAT] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, PIPE_FORMAT_Z32_FLOAT,
      PIPE_FORMAT_Z32_FLOAT, 0, 1, D3D12_FORMAT_DSV_DEPTH, true },
   [DXGI_FORMAT_R32_FLOAT] = {
      PIPE_FORMAT_R32_FLOAT, PIPE_FORMAT_R32_FLOAT, PIPE_FORMAT_R32_FLOAT,
      PIPE_FORMAT_Z32_FLOAT, 4, 1, D3D12_FORMAT_DSV_DEPTH, true },
   [DXGI_FORMAT_R24G8_TYPELESS] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_Z24_UNORM_S8_UINT,
      PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT, 0, 2,
      D3D12_FORMAT_DSV_DEPTH | D3D12_FORMAT_DSV_STENCIL, true, true },
   [DXGI_FORMAT_D24_UNORM_S8_UINT] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, PIPE_FORMAT_Z24_UNORM_S8_UINT,
      PIPE_FORMAT_Z24_UNORM_S8_UINT, 0, 2,
      D3D12_FORMAT_DSV_DEPTH | D3D12_FORMAT_DSV_STENCIL, true },
   [DXGI_FORMAT_R24_UNORM_X8_TYPELESS] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_Z24_UNORM_S8_UINT,
      PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT, 0, 2,
      D3D12_FORMAT_DSV_DEPTH, true },
   [DXGI_FORMAT_X24_TYPELESS_G8_UINT] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_Z24_UNORM_S8_UINT,
      PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT, 0, 2,
      D3D12_FORMAT_DSV_STENCIL, true },
   [DXGI_FORMAT_R16_TYPELESS] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_Z16_UNORM,
      PIPE_FORMAT_Z16_UNORM, 0, 1, D3D12_FORMAT_DSV_DEPTH, true, true },
   [DXGI_FORMAT_D16_UNORM] = {
      PIPE_FORMAT_NONE, PIPE_FORMAT_NONE, PIPE_FORMAT_Z16_UNORM,
      PIPE_FORMAT_Z16_UNORM, 0, 1, D3D12_FORMAT_DSV_DEPTH, true },
   [DXGI_FORMAT_R16_UNORM] = {
      PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_R16_UNORM,
      PIPE_FORMAT_Z16_UNORM, 2, 1, D3D12_FORMAT_DSV_DEPTH, true },
};

#undef FMT
#undef TYPELESS

static_assert(DXGI_FORMAT_UNKNOWN == 0, "UNKNOWN is 0");
static_assert(DXGI_FORMAT_A4B4G4R4_UNORM == 191, "last format value");
static_assert(D3D12_FORMAT_TABLE_LEN == 192u, "table covers 0..191");
static_assert((unsigned)DXGI_FORMAT_FORCE_UINT == 0xffffffffu, "FORCE_UINT");

/* 取一行。表外的数回答一行全零（listed 为假）。 */
static const struct d3d12_format_entry *
d3d12_format_entry(DXGI_FORMAT format)
{
   static const struct d3d12_format_entry none;
   unsigned index = (unsigned)format;

   if (index >= D3D12_FORMAT_TABLE_LEN)
      return &none;
   return &d3d12_format_table[index];
}

enum pipe_format
d3d12_format_to_pipe(DXGI_FORMAT format)
{
   return d3d12_format_entry(format)->view;
}

unsigned
d3d12_format_element_bytes(DXGI_FORMAT format)
{
   return d3d12_format_entry(format)->bytes;
}

/* 顶点缓冲视图格式的允许表：微软格式支持表（FL11_0 与 FL12_0 两份一致）的
 * "Input Assembler Vertex Buffer" 一行里 "Hardware support required" 的 44 个与
 * "optional" 的 3 个（B5G6R5_UNORM、B5G5R5A1_UNORM、B4G4R4A4_UNORM），其余取值
 * 一律 "Disallowed or not available"
 * [参考: ext-src/ms-win32-dxgi-formats/format-support-for-direct3d-11-0-feature-level-hardware.md
 *  与 hardware-support-for-direct3d-12-0-formats.md 各格式的
 *  Input Assembler Vertex Buffer 行]。按 DXGI 取值升序。 */
static const DXGI_FORMAT d3d12_format_vertex_table[] = {
   DXGI_FORMAT_R32G32B32A32_FLOAT,
   DXGI_FORMAT_R32G32B32A32_UINT,
   DXGI_FORMAT_R32G32B32A32_SINT,
   DXGI_FORMAT_R32G32B32_FLOAT,
   DXGI_FORMAT_R32G32B32_UINT,
   DXGI_FORMAT_R32G32B32_SINT,
   DXGI_FORMAT_R16G16B16A16_FLOAT,
   DXGI_FORMAT_R16G16B16A16_UNORM,
   DXGI_FORMAT_R16G16B16A16_UINT,
   DXGI_FORMAT_R16G16B16A16_SNORM,
   DXGI_FORMAT_R16G16B16A16_SINT,
   DXGI_FORMAT_R32G32_FLOAT,
   DXGI_FORMAT_R32G32_UINT,
   DXGI_FORMAT_R32G32_SINT,
   DXGI_FORMAT_R10G10B10A2_UNORM,
   DXGI_FORMAT_R10G10B10A2_UINT,
   DXGI_FORMAT_R11G11B10_FLOAT,
   DXGI_FORMAT_R8G8B8A8_UNORM,
   DXGI_FORMAT_R8G8B8A8_UINT,
   DXGI_FORMAT_R8G8B8A8_SNORM,
   DXGI_FORMAT_R8G8B8A8_SINT,
   DXGI_FORMAT_R16G16_FLOAT,
   DXGI_FORMAT_R16G16_UNORM,
   DXGI_FORMAT_R16G16_UINT,
   DXGI_FORMAT_R16G16_SNORM,
   DXGI_FORMAT_R16G16_SINT,
   DXGI_FORMAT_R32_FLOAT,
   DXGI_FORMAT_R32_UINT,
   DXGI_FORMAT_R32_SINT,
   DXGI_FORMAT_R8G8_UNORM,
   DXGI_FORMAT_R8G8_UINT,
   DXGI_FORMAT_R8G8_SNORM,
   DXGI_FORMAT_R8G8_SINT,
   DXGI_FORMAT_R16_FLOAT,
   DXGI_FORMAT_R16_UNORM,
   DXGI_FORMAT_R16_UINT,
   DXGI_FORMAT_R16_SNORM,
   DXGI_FORMAT_R16_SINT,
   DXGI_FORMAT_R8_UNORM,
   DXGI_FORMAT_R8_UINT,
   DXGI_FORMAT_R8_SNORM,
   DXGI_FORMAT_R8_SINT,
   DXGI_FORMAT_B5G6R5_UNORM,
   DXGI_FORMAT_B5G5R5A1_UNORM,
   DXGI_FORMAT_B8G8R8A8_UNORM,
   DXGI_FORMAT_B8G8R8X8_UNORM,
   DXGI_FORMAT_B4G4R4A4_UNORM,
};

enum pipe_format
d3d12_format_vertex_pipe(DXGI_FORMAT format)
{
   unsigned i;

   for (i = 0; i < sizeof(d3d12_format_vertex_table) /
                      sizeof(d3d12_format_vertex_table[0]); i++) {
      if (d3d12_format_vertex_table[i] == format)
         break;
   }
   if (i == sizeof(d3d12_format_vertex_table) /
              sizeof(d3d12_format_vertex_table[0]))
      return PIPE_FORMAT_NONE;
   /* B8G8R8X8_UNORM 顶点输入一路取 B8G8R8_UNORM 而不是自己的视图格式：元素
    * 是四个字节，X 分量是缺失分量，功能规范 19.1.3.3 规定缺失分量为 1；3 字节
    * 的 BGR 格式读出同样的前三个字节，Vulkan 按缺失分量填 1，两者对顶点取数
    * 等价；Mali 对 B8G8R8_UNORM（RGB8_UNORM、BGR1 分量映射）报顶点缓冲位
    * （pan_format.c）。元素字节数与追加偏移仍按 4 字节
    * （d3d12_format_element_bytes 按 DXGI 格式回答）。 */
   if (format == DXGI_FORMAT_B8G8R8X8_UNORM)
      return PIPE_FORMAT_B8G8R8_UNORM;
   return d3d12_format_to_pipe(format);
}

enum pipe_format
d3d12_format_resource_pipe(DXGI_FORMAT format, bool depth_stencil)
{
   const struct d3d12_format_entry *entry = d3d12_format_entry(format);

   return depth_stencil ? entry->depth : entry->color;
}

unsigned
d3d12_format_plane_count(DXGI_FORMAT format)
{
   const struct d3d12_format_entry *entry = d3d12_format_entry(format);

   return entry->listed ? entry->planes : 1u;
}

int
d3d12_format_view_plane(DXGI_FORMAT format)
{
   const struct d3d12_format_entry *entry = d3d12_format_entry(format);

   if (!entry->listed || entry->planes != 2)
      return -1;
   if (entry->dsv_aspects == D3D12_FORMAT_DSV_DEPTH)
      return 0;
   if (entry->dsv_aspects == D3D12_FORMAT_DSV_STENCIL)
      return 1;
   return -1;
}

bool
d3d12_format_typeless(DXGI_FORMAT format)
{
   return d3d12_format_entry(format)->typeless;
}

bool
d3d12_format_is_video(DXGI_FORMAT format)
{
   return vfmtGetInfo((uint32_t)format) != NULL;
}

bool
d3d12_format_is_video_planar(DXGI_FORMAT format)
{
   const struct VfmtInfo *info = vfmtGetInfo((uint32_t)format);

   return info != NULL && info->num_planes == 2u;
}

int
d3d12_format_video_plane(DXGI_FORMAT format, DXGI_FORMAT view)
{
   const struct VfmtViewEntry *entry;

   /* 只有两个两平面视频格式的两个平面由视图格式决定；打包视频格式只有一个
    * 平面，其余格式没有视频平面。 */
   if (!d3d12_format_is_video_planar(format))
      return -1;
   entry = vfmtFindView((uint32_t)format, (uint32_t)view);
   return entry != NULL ? (int)entry->plane_index : -1;
}

enum pipe_format
d3d12_format_rtv_pipe(DXGI_FORMAT format, bool *listed)
{
   const struct d3d12_format_entry *entry = d3d12_format_entry(format);

   if (listed != NULL)
      *listed = entry->listed;
   return entry->color;
}

bool
d3d12_format_dsv(DXGI_FORMAT format, struct d3d12_format_dsv_info *out)
{
   const struct d3d12_format_entry *entry = d3d12_format_entry(format);

   out->pipe = entry->dsv;
   out->depth = (entry->dsv_aspects & D3D12_FORMAT_DSV_DEPTH) != 0;
   out->stencil = (entry->dsv_aspects & D3D12_FORMAT_DSV_STENCIL) != 0;
   /* D3D12 的 DepthBias 以最小可表示深度差 r 为单位：UNORM 格式的 r 是最小正的
    * 可表示值，D16 是 1/65535，D24 是 1/16777215；浮点格式的 r 随图元的最大深度
    * 变化（2^(指数 - 23)），不是常数，记 0。没有深度面时同样记 0。 */
   switch (entry->dsv) {
   case PIPE_FORMAT_Z16_UNORM:
      out->depth_bias_unit = 1.0f / 65535.0f;
      break;
   case PIPE_FORMAT_Z24_UNORM_S8_UINT:
      out->depth_bias_unit = 1.0f / 16777215.0f;
      break;
   default:
      out->depth_bias_unit = 0.0f;
      break;
   }
   return format == DXGI_FORMAT_UNKNOWN || entry->listed;
}

/* 可互转格式族。划分与 d3d10umd 前端 FormatFamily（Device.cpp）相同：18 个
 * 连续区间的族加两个 BGRA 族；成员即区间内的 DXGI 取值，深度 DXGI 格式
 * 落在 R32 与 R16 两个区间的中间，是族内成员。BC6H 与 BC7 两族另加：
 * FormatFamily 的区间表没有这两族，D3D12 的 11_0 设备可互转它们，划分
 * 与 vkd3d-proton utils.c 的兼容表相同。A8_UNORM、R11G11B10_FLOAT、
 * R9G9B9E5_SHAREDEXP 与 XR_BIAS 不在任何族里。 */
static const struct d3d12_format_family_entry {
   enum d3d12_format_family_id id;
   unsigned member_count;
   const DXGI_FORMAT members[7];
} d3d12_format_family_table[] = {
   { D3D12_FORMAT_FAMILY_R32G32B32A32, 4,
     { DXGI_FORMAT_R32G32B32A32_TYPELESS, DXGI_FORMAT_R32G32B32A32_FLOAT,
       DXGI_FORMAT_R32G32B32A32_UINT, DXGI_FORMAT_R32G32B32A32_SINT } },
   { D3D12_FORMAT_FAMILY_R32G32B32, 4,
     { DXGI_FORMAT_R32G32B32_TYPELESS, DXGI_FORMAT_R32G32B32_FLOAT,
       DXGI_FORMAT_R32G32B32_UINT, DXGI_FORMAT_R32G32B32_SINT } },
   { D3D12_FORMAT_FAMILY_R16G16B16A16, 6,
     { DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_FLOAT,
       DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_UINT,
       DXGI_FORMAT_R16G16B16A16_SNORM, DXGI_FORMAT_R16G16B16A16_SINT } },
   { D3D12_FORMAT_FAMILY_R32G32, 4,
     { DXGI_FORMAT_R32G32_TYPELESS, DXGI_FORMAT_R32G32_FLOAT,
       DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R32G32_SINT } },
   { D3D12_FORMAT_FAMILY_R32G8X24, 4,
     { DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
       DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
       DXGI_FORMAT_X32_TYPELESS_G8X24_UINT } },
   { D3D12_FORMAT_FAMILY_R10G10B10A2, 3,
     { DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UNORM,
       DXGI_FORMAT_R10G10B10A2_UINT } },
   { D3D12_FORMAT_FAMILY_R8G8B8A8, 6,
     { DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM,
       DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UINT,
       DXGI_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_R8G8B8A8_SINT } },
   { D3D12_FORMAT_FAMILY_R16G16, 6,
     { DXGI_FORMAT_R16G16_TYPELESS, DXGI_FORMAT_R16G16_FLOAT,
       DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_UINT,
       DXGI_FORMAT_R16G16_SNORM, DXGI_FORMAT_R16G16_SINT } },
   { D3D12_FORMAT_FAMILY_R32, 5,
     { DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT,
       DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_SINT } },
   { D3D12_FORMAT_FAMILY_R24G8, 4,
     { DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT,
       DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT } },
   { D3D12_FORMAT_FAMILY_R8G8, 5,
     { DXGI_FORMAT_R8G8_TYPELESS, DXGI_FORMAT_R8G8_UNORM,
       DXGI_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_SNORM,
       DXGI_FORMAT_R8G8_SINT } },
   { D3D12_FORMAT_FAMILY_R16, 7,
     { DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_FLOAT,
       DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UINT,
       DXGI_FORMAT_R16_SNORM, DXGI_FORMAT_R16_SINT } },
   { D3D12_FORMAT_FAMILY_R8, 5,
     { DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UINT,
       DXGI_FORMAT_R8_SNORM, DXGI_FORMAT_R8_SINT } },
   { D3D12_FORMAT_FAMILY_BC1, 3,
     { DXGI_FORMAT_BC1_TYPELESS, DXGI_FORMAT_BC1_UNORM,
       DXGI_FORMAT_BC1_UNORM_SRGB } },
   { D3D12_FORMAT_FAMILY_BC2, 3,
     { DXGI_FORMAT_BC2_TYPELESS, DXGI_FORMAT_BC2_UNORM,
       DXGI_FORMAT_BC2_UNORM_SRGB } },
   { D3D12_FORMAT_FAMILY_BC3, 3,
     { DXGI_FORMAT_BC3_TYPELESS, DXGI_FORMAT_BC3_UNORM,
       DXGI_FORMAT_BC3_UNORM_SRGB } },
   { D3D12_FORMAT_FAMILY_BC4, 3,
     { DXGI_FORMAT_BC4_TYPELESS, DXGI_FORMAT_BC4_UNORM,
       DXGI_FORMAT_BC4_SNORM } },
   { D3D12_FORMAT_FAMILY_BC5, 3,
     { DXGI_FORMAT_BC5_TYPELESS, DXGI_FORMAT_BC5_UNORM,
       DXGI_FORMAT_BC5_SNORM } },
   { D3D12_FORMAT_FAMILY_BC6H, 3,
     { DXGI_FORMAT_BC6H_TYPELESS, DXGI_FORMAT_BC6H_UF16,
       DXGI_FORMAT_BC6H_SF16 } },
   { D3D12_FORMAT_FAMILY_BC7, 3,
     { DXGI_FORMAT_BC7_TYPELESS, DXGI_FORMAT_BC7_UNORM,
       DXGI_FORMAT_BC7_UNORM_SRGB } },
   { D3D12_FORMAT_FAMILY_B8G8R8A8, 3,
     { DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM,
       DXGI_FORMAT_B8G8R8A8_UNORM_SRGB } },
   { D3D12_FORMAT_FAMILY_B8G8R8X8, 3,
     { DXGI_FORMAT_B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM,
       DXGI_FORMAT_B8G8R8X8_UNORM_SRGB } },
};

void
d3d12_format_family(DXGI_FORMAT format, struct d3d12_format_family_info *out)
{
   unsigned i;
   unsigned j;

   if (out == NULL)
      return;
   for (i = 0; i < sizeof(d3d12_format_family_table) /
                      sizeof(d3d12_format_family_table[0]); i++) {
      const struct d3d12_format_family_entry *entry =
         &d3d12_format_family_table[i];

      for (j = 0; j < entry->member_count; j++) {
         if (entry->members[j] == format) {
            out->id = entry->id;
            out->members = entry->members;
            out->member_count = entry->member_count;
            return;
         }
      }
   }
   out->id = D3D12_FORMAT_FAMILY_NONE;
   out->members = NULL;
   out->member_count = 0;
}
