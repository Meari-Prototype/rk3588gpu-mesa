/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXGI 格式换算的单测（meson test，套件 d3d12，名称 D12-TEX-FMT；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测函数在 d3d12_format.c。输入取自
 * SDK 的 dxgiformat.h：每个已命名取值各一次，含 0（DXGI_FORMAT_UNKNOWN）。
 * 头文件里没有名字的数值也输入：116 到 129、133 到 188、191 之后的
 * 192、255、1000、0x7fffffff，以及 DXGI_FORMAT_FORCE_UINT。
 *
 * 期望的 pipe 格式按 gallium d3d12_format.c 的正向表反查。同一 DXGI
 * 格式有多项时，先取与 DXGI 同名的 pipe 格式。没有同名项时，取枚举值
 * 最小的一项。名字含 TYPELESS 的取值改为 PIPE_FORMAT_NONE。五个取值按
 * vkd3d-proton 的格式表（libs/vkd3d/utils.c）例外：B8G8R8X8_UNORM、
 * B8G8R8X8_UNORM_SRGB 与 A4B4G4R4_UNORM 在正向表里没有反查项，取同名 pipe 格式；
 * BC1_UNORM 与 BC1_UNORM_SRGB 取带 alpha 的 DXT1_RGBA 与 DXT1_SRGBA。元素字节数
 * 是该 pipe 格式的块位数除以 8。块位数为 0 或没有对应格式时，字节数为 0。
 *
 * 渲染目标与深度模板目标的换算（d3d12_format_rtv_pipe、d3d12_format_dsv）按
 * vkd3d-proton 的两张表逐项写期望：深度模板目标一张取自
 * vkd3d_depth_stencil_formats（12 项）；渲染目标一张写 TYPELESS、深度格式、
 * B8G8R8X8 与块压缩格式的代表项。与 vkd3d-proton 不同的几项（四个 32 位与两个
 * 16 位通道族的无类型代表取 UINT 或 UNORM）在 k_rtv 里逐个注明。
 *
 * 缓冲常用的 43 个格式在 k_buffer_cases 里逐个写明 pipe 格式与字节数。
 *
 * 资源格式、格式族与平面数三组用例共用同一批输入，每个取值各一遍：
 * 资源格式带与不带深度模板标志各查一次，期望表取自 d3d10umd 前端
 * FormatTranslate 的既有映射；格式族的期望按 18 个连续 DXGI 区间与
 * 四个逐个列出的族独立生成，与 d3d10umd 前端 FormatFamily 的划分一致；
 * 平面数按平面视频名单与两个深度模板族区间核对：两个建得出资源的平面视频格式
 * （NV12、P010）与两个深度模板族为 2，其余六个平面视频格式为 0。
 *
 * 视频平面的视图映射（d3d12_format_video_plane）按公共层 VideoFormat.h 的
 * vfmtFindView 写期望：NV12 的 R8 视图读平面 0、R8G8 视图读平面 1，P010 的 R16
 * 视图读平面 0、R16G16 与 R32_UINT 视图读平面 1，资源或视图不在表里返回 -1。
 * 两个资源格式换成多平面 VkFormat 的数值（1000156003、1000156030）按
 * vulkan_core.h 核对。深度模板视图格式的平面（d3d12_format_view_plane）与起点
 * 相同。
 *
 * 顶点取数格式（d3d12_format_vertex_pipe）按微软格式支持表
 * Input Assembler Vertex Buffer 一行独立写期望：47 个允许取值（必需 44 个、
 * 可选 3 个）以外回答 PIPE_FORMAT_NONE，B8G8R8X8_UNORM 回答
 * PIPE_FORMAT_B8G8R8_UNORM，其余 46 个与 d3d12_format_to_pipe 相同。
 */
// 文档：D12-TEX-FMT

#include "d3d12_format.h"

#include "util/format/u_format.h"
#include "vulkan/util/vk_format.h"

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

#define NELEMS(a) (sizeof(a) / sizeof((a)[0]))

struct d3d12_format_forward {
   enum pipe_format pipe;
   DXGI_FORMAT dxgi;
};

/* gallium 正向表展开后的每一项。深度格式映到无类型 DXGI 名字，
 * expect_pipe 再把这些名字改成 PIPE_FORMAT_NONE。 */
static const struct d3d12_format_forward k_forward[] = {
   { PIPE_FORMAT_R32_UINT, DXGI_FORMAT_R32_UINT },
   { PIPE_FORMAT_R32G32_UINT, DXGI_FORMAT_R32G32_UINT },
   { PIPE_FORMAT_R32G32B32_UINT, DXGI_FORMAT_R32G32B32_UINT },
   { PIPE_FORMAT_R32G32B32A32_UINT, DXGI_FORMAT_R32G32B32A32_UINT },
   { PIPE_FORMAT_R32_SINT, DXGI_FORMAT_R32_SINT },
   { PIPE_FORMAT_R32G32_SINT, DXGI_FORMAT_R32G32_SINT },
   { PIPE_FORMAT_R32G32B32_SINT, DXGI_FORMAT_R32G32B32_SINT },
   { PIPE_FORMAT_R32G32B32A32_SINT, DXGI_FORMAT_R32G32B32A32_SINT },
   { PIPE_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_FLOAT },
   { PIPE_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32_FLOAT },
   { PIPE_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT },
   { PIPE_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT },
   { PIPE_FORMAT_R16_UINT, DXGI_FORMAT_R16_UINT },
   { PIPE_FORMAT_R16G16_UINT, DXGI_FORMAT_R16G16_UINT },
   { PIPE_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R16G16B16A16_UINT },
   { PIPE_FORMAT_R16_SINT, DXGI_FORMAT_R16_SINT },
   { PIPE_FORMAT_R16G16_SINT, DXGI_FORMAT_R16G16_SINT },
   { PIPE_FORMAT_R16G16B16A16_SINT, DXGI_FORMAT_R16G16B16A16_SINT },
   { PIPE_FORMAT_R16_FLOAT, DXGI_FORMAT_R16_FLOAT },
   { PIPE_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16_FLOAT },
   { PIPE_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT },
   { PIPE_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UNORM },
   { PIPE_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_UNORM },
   { PIPE_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM },
   { PIPE_FORMAT_R16_SNORM, DXGI_FORMAT_R16_SNORM },
   { PIPE_FORMAT_R16G16_SNORM, DXGI_FORMAT_R16G16_SNORM },
   { PIPE_FORMAT_R16G16B16A16_SNORM, DXGI_FORMAT_R16G16B16A16_SNORM },
   { PIPE_FORMAT_R8_UINT, DXGI_FORMAT_R8_UINT },
   { PIPE_FORMAT_R8G8_UINT, DXGI_FORMAT_R8G8_UINT },
   { PIPE_FORMAT_R8G8B8A8_UINT, DXGI_FORMAT_R8G8B8A8_UINT },
   { PIPE_FORMAT_R8_SINT, DXGI_FORMAT_R8_SINT },
   { PIPE_FORMAT_R8G8_SINT, DXGI_FORMAT_R8G8_SINT },
   { PIPE_FORMAT_R8G8B8A8_SINT, DXGI_FORMAT_R8G8B8A8_SINT },
   { PIPE_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM },
   { PIPE_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_UNORM },
   { PIPE_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM },
   { PIPE_FORMAT_R8_SNORM, DXGI_FORMAT_R8_SNORM },
   { PIPE_FORMAT_R8G8_SNORM, DXGI_FORMAT_R8G8_SNORM },
   { PIPE_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_R8G8B8A8_SNORM },
   { PIPE_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM },
   { PIPE_FORMAT_R10G10B10A2_UINT, DXGI_FORMAT_R10G10B10A2_UINT },
   { PIPE_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM },
   { PIPE_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT },
   { PIPE_FORMAT_YUYV, DXGI_FORMAT_YUY2 },
   { PIPE_FORMAT_AYUV, DXGI_FORMAT_AYUV },
   { PIPE_FORMAT_NV12, DXGI_FORMAT_NV12 },
   { PIPE_FORMAT_P010, DXGI_FORMAT_P010 },
   { PIPE_FORMAT_Y210, DXGI_FORMAT_Y210 },
   { PIPE_FORMAT_Y410, DXGI_FORMAT_Y410 },
   { PIPE_FORMAT_DXT1_RGB, DXGI_FORMAT_BC1_UNORM },
   { PIPE_FORMAT_DXT1_RGBA, DXGI_FORMAT_BC1_UNORM },
   { PIPE_FORMAT_DXT3_RGBA, DXGI_FORMAT_BC2_UNORM },
   { PIPE_FORMAT_DXT5_RGBA, DXGI_FORMAT_BC3_UNORM },
   { PIPE_FORMAT_DXT1_SRGB, DXGI_FORMAT_BC1_UNORM_SRGB },
   { PIPE_FORMAT_DXT1_SRGBA, DXGI_FORMAT_BC1_UNORM_SRGB },
   { PIPE_FORMAT_DXT3_SRGBA, DXGI_FORMAT_BC2_UNORM_SRGB },
   { PIPE_FORMAT_DXT5_SRGBA, DXGI_FORMAT_BC3_UNORM_SRGB },
   { PIPE_FORMAT_RGTC1_UNORM, DXGI_FORMAT_BC4_UNORM },
   { PIPE_FORMAT_RGTC1_SNORM, DXGI_FORMAT_BC4_SNORM },
   { PIPE_FORMAT_RGTC2_UNORM, DXGI_FORMAT_BC5_UNORM },
   { PIPE_FORMAT_RGTC2_SNORM, DXGI_FORMAT_BC5_SNORM },
   { PIPE_FORMAT_BPTC_RGBA_UNORM, DXGI_FORMAT_BC7_UNORM },
   { PIPE_FORMAT_BPTC_RGB_FLOAT, DXGI_FORMAT_BC6H_SF16 },
   { PIPE_FORMAT_BPTC_RGB_UFLOAT, DXGI_FORMAT_BC6H_UF16 },
   { PIPE_FORMAT_BPTC_SRGBA, DXGI_FORMAT_BC7_UNORM_SRGB },
   { PIPE_FORMAT_Z16_UNORM, DXGI_FORMAT_R16_TYPELESS },
   { PIPE_FORMAT_Z32_FLOAT, DXGI_FORMAT_R32_TYPELESS },
   { PIPE_FORMAT_Z24_UNORM_S8_UINT, DXGI_FORMAT_R24G8_TYPELESS },
   { PIPE_FORMAT_X24S8_UINT, DXGI_FORMAT_R24G8_TYPELESS },
   { PIPE_FORMAT_Z24X8_UNORM, DXGI_FORMAT_R24G8_TYPELESS },
   { PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, DXGI_FORMAT_R32G8X24_TYPELESS },
   { PIPE_FORMAT_X32_S8X24_UINT, DXGI_FORMAT_R32G8X24_TYPELESS },
   { PIPE_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM },
   { PIPE_FORMAT_R8G8B8X8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM },
   { PIPE_FORMAT_B5G5R5X1_UNORM, DXGI_FORMAT_B5G5R5A1_UNORM },
   { PIPE_FORMAT_B5G5R5A1_UNORM, DXGI_FORMAT_B5G5R5A1_UNORM },
   { PIPE_FORMAT_B4G4R4A4_UNORM, DXGI_FORMAT_B4G4R4A4_UNORM },
   { PIPE_FORMAT_B5G6R5_UNORM, DXGI_FORMAT_B5G6R5_UNORM },
   { PIPE_FORMAT_L8_UNORM, DXGI_FORMAT_R8_UNORM },
   { PIPE_FORMAT_A8_UNORM, DXGI_FORMAT_A8_UNORM },
   { PIPE_FORMAT_I8_UNORM, DXGI_FORMAT_R8_UNORM },
   { PIPE_FORMAT_L8A8_UNORM, DXGI_FORMAT_R8G8_UNORM },
   { PIPE_FORMAT_L16_UNORM, DXGI_FORMAT_R16_UNORM },
   { PIPE_FORMAT_A16_UNORM, DXGI_FORMAT_R16_UNORM },
   { PIPE_FORMAT_I16_UNORM, DXGI_FORMAT_R16_UNORM },
   { PIPE_FORMAT_L16A16_UNORM, DXGI_FORMAT_R16G16_UNORM },
   { PIPE_FORMAT_A8_SNORM, DXGI_FORMAT_R8_SNORM },
   { PIPE_FORMAT_L8_SNORM, DXGI_FORMAT_R8_SNORM },
   { PIPE_FORMAT_L8A8_SNORM, DXGI_FORMAT_R8G8_SNORM },
   { PIPE_FORMAT_I8_SNORM, DXGI_FORMAT_R8_SNORM },
   { PIPE_FORMAT_A16_SNORM, DXGI_FORMAT_R16_SNORM },
   { PIPE_FORMAT_L16_SNORM, DXGI_FORMAT_R16_SNORM },
   { PIPE_FORMAT_L16A16_SNORM, DXGI_FORMAT_R16G16_SNORM },
   { PIPE_FORMAT_I16_SNORM, DXGI_FORMAT_R16_SNORM },
   { PIPE_FORMAT_A16_FLOAT, DXGI_FORMAT_R16_FLOAT },
   { PIPE_FORMAT_L16_FLOAT, DXGI_FORMAT_R16_FLOAT },
   { PIPE_FORMAT_L16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT },
   { PIPE_FORMAT_I16_FLOAT, DXGI_FORMAT_R16_FLOAT },
   { PIPE_FORMAT_A32_FLOAT, DXGI_FORMAT_R32_FLOAT },
   { PIPE_FORMAT_L32_FLOAT, DXGI_FORMAT_R32_FLOAT },
   { PIPE_FORMAT_L32A32_FLOAT, DXGI_FORMAT_R32G32_FLOAT },
   { PIPE_FORMAT_I32_FLOAT, DXGI_FORMAT_R32_FLOAT },
   { PIPE_FORMAT_R8G8B8A8_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB },
   { PIPE_FORMAT_B8G8R8A8_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB },
   { PIPE_FORMAT_R9G9B9E5_FLOAT, DXGI_FORMAT_R9G9B9E5_SHAREDEXP },
   { PIPE_FORMAT_A8_UINT, DXGI_FORMAT_R8_UINT },
   { PIPE_FORMAT_I8_UINT, DXGI_FORMAT_R8_UINT },
   { PIPE_FORMAT_L8_UINT, DXGI_FORMAT_R8_UINT },
   { PIPE_FORMAT_L8A8_UINT, DXGI_FORMAT_R8G8_UINT },
   { PIPE_FORMAT_A8_SINT, DXGI_FORMAT_R8_SINT },
   { PIPE_FORMAT_I8_SINT, DXGI_FORMAT_R8_SINT },
   { PIPE_FORMAT_L8_SINT, DXGI_FORMAT_R8_SINT },
   { PIPE_FORMAT_L8A8_SINT, DXGI_FORMAT_R8G8_SINT },
   { PIPE_FORMAT_A16_UINT, DXGI_FORMAT_R16_UINT },
   { PIPE_FORMAT_I16_UINT, DXGI_FORMAT_R16_UINT },
   { PIPE_FORMAT_L16_UINT, DXGI_FORMAT_R16_UINT },
   { PIPE_FORMAT_L16A16_UINT, DXGI_FORMAT_R16G16_UINT },
   { PIPE_FORMAT_A16_SINT, DXGI_FORMAT_R16_SINT },
   { PIPE_FORMAT_I16_SINT, DXGI_FORMAT_R16_SINT },
   { PIPE_FORMAT_L16_SINT, DXGI_FORMAT_R16_SINT },
   { PIPE_FORMAT_L16A16_SINT, DXGI_FORMAT_R16G16_SINT },
   { PIPE_FORMAT_A32_UINT, DXGI_FORMAT_R32_UINT },
   { PIPE_FORMAT_I32_UINT, DXGI_FORMAT_R32_UINT },
   { PIPE_FORMAT_L32_UINT, DXGI_FORMAT_R32_UINT },
   { PIPE_FORMAT_L32A32_UINT, DXGI_FORMAT_R32G32_UINT },
   { PIPE_FORMAT_A32_SINT, DXGI_FORMAT_R32_SINT },
   { PIPE_FORMAT_I32_SINT, DXGI_FORMAT_R32_SINT },
   { PIPE_FORMAT_L32_SINT, DXGI_FORMAT_R32_SINT },
   { PIPE_FORMAT_L32A32_SINT, DXGI_FORMAT_R32G32_SINT },
   { PIPE_FORMAT_R8G8B8X8_SNORM, DXGI_FORMAT_R8G8B8A8_SNORM },
   { PIPE_FORMAT_R8G8B8X8_UINT, DXGI_FORMAT_R8G8B8A8_UINT },
   { PIPE_FORMAT_R8G8B8X8_SINT, DXGI_FORMAT_R8G8B8A8_SINT },
};

static const DXGI_FORMAT k_named[] = {
   DXGI_FORMAT_UNKNOWN,
   DXGI_FORMAT_R32G32B32A32_TYPELESS,
   DXGI_FORMAT_R32G32B32A32_FLOAT,
   DXGI_FORMAT_R32G32B32A32_UINT,
   DXGI_FORMAT_R32G32B32A32_SINT,
   DXGI_FORMAT_R32G32B32_TYPELESS,
   DXGI_FORMAT_R32G32B32_FLOAT,
   DXGI_FORMAT_R32G32B32_UINT,
   DXGI_FORMAT_R32G32B32_SINT,
   DXGI_FORMAT_R16G16B16A16_TYPELESS,
   DXGI_FORMAT_R16G16B16A16_FLOAT,
   DXGI_FORMAT_R16G16B16A16_UNORM,
   DXGI_FORMAT_R16G16B16A16_UINT,
   DXGI_FORMAT_R16G16B16A16_SNORM,
   DXGI_FORMAT_R16G16B16A16_SINT,
   DXGI_FORMAT_R32G32_TYPELESS,
   DXGI_FORMAT_R32G32_FLOAT,
   DXGI_FORMAT_R32G32_UINT,
   DXGI_FORMAT_R32G32_SINT,
   DXGI_FORMAT_R32G8X24_TYPELESS,
   DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
   DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
   DXGI_FORMAT_X32_TYPELESS_G8X24_UINT,
   DXGI_FORMAT_R10G10B10A2_TYPELESS,
   DXGI_FORMAT_R10G10B10A2_UNORM,
   DXGI_FORMAT_R10G10B10A2_UINT,
   DXGI_FORMAT_R11G11B10_FLOAT,
   DXGI_FORMAT_R8G8B8A8_TYPELESS,
   DXGI_FORMAT_R8G8B8A8_UNORM,
   DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
   DXGI_FORMAT_R8G8B8A8_UINT,
   DXGI_FORMAT_R8G8B8A8_SNORM,
   DXGI_FORMAT_R8G8B8A8_SINT,
   DXGI_FORMAT_R16G16_TYPELESS,
   DXGI_FORMAT_R16G16_FLOAT,
   DXGI_FORMAT_R16G16_UNORM,
   DXGI_FORMAT_R16G16_UINT,
   DXGI_FORMAT_R16G16_SNORM,
   DXGI_FORMAT_R16G16_SINT,
   DXGI_FORMAT_R32_TYPELESS,
   DXGI_FORMAT_D32_FLOAT,
   DXGI_FORMAT_R32_FLOAT,
   DXGI_FORMAT_R32_UINT,
   DXGI_FORMAT_R32_SINT,
   DXGI_FORMAT_R24G8_TYPELESS,
   DXGI_FORMAT_D24_UNORM_S8_UINT,
   DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
   DXGI_FORMAT_X24_TYPELESS_G8_UINT,
   DXGI_FORMAT_R8G8_TYPELESS,
   DXGI_FORMAT_R8G8_UNORM,
   DXGI_FORMAT_R8G8_UINT,
   DXGI_FORMAT_R8G8_SNORM,
   DXGI_FORMAT_R8G8_SINT,
   DXGI_FORMAT_R16_TYPELESS,
   DXGI_FORMAT_R16_FLOAT,
   DXGI_FORMAT_D16_UNORM,
   DXGI_FORMAT_R16_UNORM,
   DXGI_FORMAT_R16_UINT,
   DXGI_FORMAT_R16_SNORM,
   DXGI_FORMAT_R16_SINT,
   DXGI_FORMAT_R8_TYPELESS,
   DXGI_FORMAT_R8_UNORM,
   DXGI_FORMAT_R8_UINT,
   DXGI_FORMAT_R8_SNORM,
   DXGI_FORMAT_R8_SINT,
   DXGI_FORMAT_A8_UNORM,
   DXGI_FORMAT_R1_UNORM,
   DXGI_FORMAT_R9G9B9E5_SHAREDEXP,
   DXGI_FORMAT_R8G8_B8G8_UNORM,
   DXGI_FORMAT_G8R8_G8B8_UNORM,
   DXGI_FORMAT_BC1_TYPELESS,
   DXGI_FORMAT_BC1_UNORM,
   DXGI_FORMAT_BC1_UNORM_SRGB,
   DXGI_FORMAT_BC2_TYPELESS,
   DXGI_FORMAT_BC2_UNORM,
   DXGI_FORMAT_BC2_UNORM_SRGB,
   DXGI_FORMAT_BC3_TYPELESS,
   DXGI_FORMAT_BC3_UNORM,
   DXGI_FORMAT_BC3_UNORM_SRGB,
   DXGI_FORMAT_BC4_TYPELESS,
   DXGI_FORMAT_BC4_UNORM,
   DXGI_FORMAT_BC4_SNORM,
   DXGI_FORMAT_BC5_TYPELESS,
   DXGI_FORMAT_BC5_UNORM,
   DXGI_FORMAT_BC5_SNORM,
   DXGI_FORMAT_B5G6R5_UNORM,
   DXGI_FORMAT_B5G5R5A1_UNORM,
   DXGI_FORMAT_B8G8R8A8_UNORM,
   DXGI_FORMAT_B8G8R8X8_UNORM,
   DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM,
   DXGI_FORMAT_B8G8R8A8_TYPELESS,
   DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
   DXGI_FORMAT_B8G8R8X8_TYPELESS,
   DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,
   DXGI_FORMAT_BC6H_TYPELESS,
   DXGI_FORMAT_BC6H_UF16,
   DXGI_FORMAT_BC6H_SF16,
   DXGI_FORMAT_BC7_TYPELESS,
   DXGI_FORMAT_BC7_UNORM,
   DXGI_FORMAT_BC7_UNORM_SRGB,
   DXGI_FORMAT_AYUV,
   DXGI_FORMAT_Y410,
   DXGI_FORMAT_Y416,
   DXGI_FORMAT_NV12,
   DXGI_FORMAT_P010,
   DXGI_FORMAT_P016,
   DXGI_FORMAT_420_OPAQUE,
   DXGI_FORMAT_YUY2,
   DXGI_FORMAT_Y210,
   DXGI_FORMAT_Y216,
   DXGI_FORMAT_NV11,
   DXGI_FORMAT_AI44,
   DXGI_FORMAT_IA44,
   DXGI_FORMAT_P8,
   DXGI_FORMAT_A8P8,
   DXGI_FORMAT_B4G4R4A4_UNORM,
   DXGI_FORMAT_P208,
   DXGI_FORMAT_V208,
   DXGI_FORMAT_V408,
   DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE,
   DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE,
   DXGI_FORMAT_A4B4G4R4_UNORM,
   DXGI_FORMAT_FORCE_UINT
};

static const DXGI_FORMAT k_typeless[] = {
   DXGI_FORMAT_R32G32B32A32_TYPELESS,
   DXGI_FORMAT_R32G32B32_TYPELESS,
   DXGI_FORMAT_R16G16B16A16_TYPELESS,
   DXGI_FORMAT_R32G32_TYPELESS,
   DXGI_FORMAT_R32G8X24_TYPELESS,
   DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
   DXGI_FORMAT_X32_TYPELESS_G8X24_UINT,
   DXGI_FORMAT_R10G10B10A2_TYPELESS,
   DXGI_FORMAT_R8G8B8A8_TYPELESS,
   DXGI_FORMAT_R16G16_TYPELESS,
   DXGI_FORMAT_R32_TYPELESS,
   DXGI_FORMAT_R24G8_TYPELESS,
   DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
   DXGI_FORMAT_X24_TYPELESS_G8_UINT,
   DXGI_FORMAT_R8G8_TYPELESS,
   DXGI_FORMAT_R16_TYPELESS,
   DXGI_FORMAT_R8_TYPELESS,
   DXGI_FORMAT_BC1_TYPELESS,
   DXGI_FORMAT_BC2_TYPELESS,
   DXGI_FORMAT_BC3_TYPELESS,
   DXGI_FORMAT_BC4_TYPELESS,
   DXGI_FORMAT_BC5_TYPELESS,
   DXGI_FORMAT_B8G8R8A8_TYPELESS,
   DXGI_FORMAT_B8G8R8X8_TYPELESS,
   DXGI_FORMAT_BC6H_TYPELESS,
   DXGI_FORMAT_BC7_TYPELESS
};

struct d3d12_format_case {
   DXGI_FORMAT dxgi;
   enum pipe_format pipe;
   unsigned bytes;
};

static const struct d3d12_format_case k_buffer_cases[] = {
   { DXGI_FORMAT_R32G32B32A32_FLOAT, PIPE_FORMAT_R32G32B32A32_FLOAT, 16 },
   { DXGI_FORMAT_R32G32B32A32_UINT, PIPE_FORMAT_R32G32B32A32_UINT, 16 },
   { DXGI_FORMAT_R32G32B32A32_SINT, PIPE_FORMAT_R32G32B32A32_SINT, 16 },
   { DXGI_FORMAT_R32G32B32_FLOAT, PIPE_FORMAT_R32G32B32_FLOAT, 12 },
   { DXGI_FORMAT_R32G32B32_UINT, PIPE_FORMAT_R32G32B32_UINT, 12 },
   { DXGI_FORMAT_R32G32B32_SINT, PIPE_FORMAT_R32G32B32_SINT, 12 },
   { DXGI_FORMAT_R16G16B16A16_FLOAT, PIPE_FORMAT_R16G16B16A16_FLOAT, 8 },
   { DXGI_FORMAT_R16G16B16A16_UNORM, PIPE_FORMAT_R16G16B16A16_UNORM, 8 },
   { DXGI_FORMAT_R16G16B16A16_UINT, PIPE_FORMAT_R16G16B16A16_UINT, 8 },
   { DXGI_FORMAT_R16G16B16A16_SNORM, PIPE_FORMAT_R16G16B16A16_SNORM, 8 },
   { DXGI_FORMAT_R16G16B16A16_SINT, PIPE_FORMAT_R16G16B16A16_SINT, 8 },
   { DXGI_FORMAT_R32G32_FLOAT, PIPE_FORMAT_R32G32_FLOAT, 8 },
   { DXGI_FORMAT_R32G32_UINT, PIPE_FORMAT_R32G32_UINT, 8 },
   { DXGI_FORMAT_R32G32_SINT, PIPE_FORMAT_R32G32_SINT, 8 },
   { DXGI_FORMAT_R10G10B10A2_UNORM, PIPE_FORMAT_R10G10B10A2_UNORM, 4 },
   { DXGI_FORMAT_R10G10B10A2_UINT, PIPE_FORMAT_R10G10B10A2_UINT, 4 },
   { DXGI_FORMAT_R11G11B10_FLOAT, PIPE_FORMAT_R11G11B10_FLOAT, 4 },
   { DXGI_FORMAT_R8G8B8A8_UNORM, PIPE_FORMAT_R8G8B8A8_UNORM, 4 },
   { DXGI_FORMAT_R8G8B8A8_UINT, PIPE_FORMAT_R8G8B8A8_UINT, 4 },
   { DXGI_FORMAT_R8G8B8A8_SNORM, PIPE_FORMAT_R8G8B8A8_SNORM, 4 },
   { DXGI_FORMAT_R8G8B8A8_SINT, PIPE_FORMAT_R8G8B8A8_SINT, 4 },
   { DXGI_FORMAT_R16G16_FLOAT, PIPE_FORMAT_R16G16_FLOAT, 4 },
   { DXGI_FORMAT_R16G16_UNORM, PIPE_FORMAT_R16G16_UNORM, 4 },
   { DXGI_FORMAT_R16G16_UINT, PIPE_FORMAT_R16G16_UINT, 4 },
   { DXGI_FORMAT_R16G16_SNORM, PIPE_FORMAT_R16G16_SNORM, 4 },
   { DXGI_FORMAT_R16G16_SINT, PIPE_FORMAT_R16G16_SINT, 4 },
   { DXGI_FORMAT_R32_FLOAT, PIPE_FORMAT_R32_FLOAT, 4 },
   { DXGI_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, 4 },
   { DXGI_FORMAT_R32_SINT, PIPE_FORMAT_R32_SINT, 4 },
   { DXGI_FORMAT_R8G8_UNORM, PIPE_FORMAT_R8G8_UNORM, 2 },
   { DXGI_FORMAT_R8G8_UINT, PIPE_FORMAT_R8G8_UINT, 2 },
   { DXGI_FORMAT_R8G8_SNORM, PIPE_FORMAT_R8G8_SNORM, 2 },
   { DXGI_FORMAT_R8G8_SINT, PIPE_FORMAT_R8G8_SINT, 2 },
   { DXGI_FORMAT_R16_FLOAT, PIPE_FORMAT_R16_FLOAT, 2 },
   { DXGI_FORMAT_R16_UNORM, PIPE_FORMAT_R16_UNORM, 2 },
   { DXGI_FORMAT_R16_UINT, PIPE_FORMAT_R16_UINT, 2 },
   { DXGI_FORMAT_R16_SNORM, PIPE_FORMAT_R16_SNORM, 2 },
   { DXGI_FORMAT_R16_SINT, PIPE_FORMAT_R16_SINT, 2 },
   { DXGI_FORMAT_R8_UNORM, PIPE_FORMAT_R8_UNORM, 1 },
   { DXGI_FORMAT_R8_UINT, PIPE_FORMAT_R8_UINT, 1 },
   { DXGI_FORMAT_R8_SNORM, PIPE_FORMAT_R8_SNORM, 1 },
   { DXGI_FORMAT_R8_SINT, PIPE_FORMAT_R8_SINT, 1 },
   { DXGI_FORMAT_A8_UNORM, PIPE_FORMAT_A8_UNORM, 1 },
};

static const struct d3d12_format_case k_special[] = {
   { DXGI_FORMAT_UNKNOWN, PIPE_FORMAT_NONE, 0 },
   { DXGI_FORMAT_R32_TYPELESS, PIPE_FORMAT_NONE, 0 },
   { DXGI_FORMAT_R16_TYPELESS, PIPE_FORMAT_NONE, 0 },
   { DXGI_FORMAT_R24G8_TYPELESS, PIPE_FORMAT_NONE, 0 },
   { DXGI_FORMAT_R32G8X24_TYPELESS, PIPE_FORMAT_NONE, 0 },
   { DXGI_FORMAT_D32_FLOAT, PIPE_FORMAT_NONE, 0 },
   { DXGI_FORMAT_D16_UNORM, PIPE_FORMAT_NONE, 0 },
   { DXGI_FORMAT_D24_UNORM_S8_UINT, PIPE_FORMAT_NONE, 0 },
   { DXGI_FORMAT_D32_FLOAT_S8X24_UINT, PIPE_FORMAT_NONE, 0 },
   /* vkd3d-proton 的格式表：88 与 93 是 B8G8R8A8 的 Vulkan 格式，pipe 一侧取
    * 同名格式（pipe 到 VkFormat 一步换成 B8G8R8A8）；191 是 R4G4B4A4_UNORM_PACK16，
    * 对应 PIPE_FORMAT_A4B4G4R4_UNORM。 */
   { DXGI_FORMAT_B8G8R8X8_UNORM, PIPE_FORMAT_B8G8R8X8_UNORM, 4 },
   { DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, PIPE_FORMAT_B8G8R8X8_SRGB, 4 },
   { DXGI_FORMAT_A4B4G4R4_UNORM, PIPE_FORMAT_A4B4G4R4_UNORM, 2 },
   { DXGI_FORMAT_BC1_UNORM, PIPE_FORMAT_DXT1_RGBA, 8 },
   { DXGI_FORMAT_BC1_UNORM_SRGB, PIPE_FORMAT_DXT1_SRGBA, 8 },
   { DXGI_FORMAT_B5G5R5A1_UNORM, PIPE_FORMAT_B5G5R5A1_UNORM, 2 },
};

/* 表内空档，以及大于 191 的取值。0xffffffff 是 FORCE_UINT。 */
static const unsigned k_outside[] = {
   116, 120, 129, 133, 160, 188, 192, 255, 1000, 0x7fffffffu, 0xffffffffu,
};

static int
is_typeless(DXGI_FORMAT format)
{
   unsigned i;

   for (i = 0; i < NELEMS(k_typeless); i++) {
      if (k_typeless[i] == format)
         return 1;
   }
   return 0;
}

static enum pipe_format
expect_pipe(DXGI_FORMAT format)
{
   unsigned best = ~0u;
   enum pipe_format found = PIPE_FORMAT_NONE;
   unsigned i;

   if (is_typeless(format))
      return PIPE_FORMAT_NONE;
   /* 同名优先。B5G5R5A1_UNORM 的同名项枚举值大于 B5G5R5X1。其余多项的
    * 同名项已经是枚举值最小的一项，由下面的比较选出。没有同名项时，
    * 例如 BC1_UNORM，仍取枚举值最小的一项。 */
   if (format == DXGI_FORMAT_B5G5R5A1_UNORM)
      return PIPE_FORMAT_B5G5R5A1_UNORM;
   /* 按 vkd3d-proton 的五个例外（见文件头）。 */
   switch (format) {
   case DXGI_FORMAT_B8G8R8X8_UNORM:
      return PIPE_FORMAT_B8G8R8X8_UNORM;
   case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
      return PIPE_FORMAT_B8G8R8X8_SRGB;
   case DXGI_FORMAT_A4B4G4R4_UNORM:
      return PIPE_FORMAT_A4B4G4R4_UNORM;
   case DXGI_FORMAT_BC1_UNORM:
      return PIPE_FORMAT_DXT1_RGBA;
   case DXGI_FORMAT_BC1_UNORM_SRGB:
      return PIPE_FORMAT_DXT1_SRGBA;
   default:
      break;
   }
   for (i = 0; i < NELEMS(k_forward); i++) {
      if (k_forward[i].dxgi == format && (unsigned)k_forward[i].pipe < best) {
         best = (unsigned)k_forward[i].pipe;
         found = k_forward[i].pipe;
      }
   }
   return found;
}

static unsigned
expect_bytes(enum pipe_format pipe)
{
   const struct util_format_description *desc;

   if (pipe == PIPE_FORMAT_NONE)
      return 0;
   desc = util_format_description(pipe);
   if (desc == NULL || (desc->block.bits % 8) != 0)
      return 0;
   return desc->block.bits / 8;
}

static void
check_one(DXGI_FORMAT format, enum pipe_format pipe, unsigned bytes)
{
   CHECK(d3d12_format_to_pipe(format) == pipe);
   CHECK(d3d12_format_element_bytes(format) == bytes);
   if (pipe == PIPE_FORMAT_NONE)
      CHECK(bytes == 0);
}

static unsigned
case_span(void)
{
   unsigned i;
   unsigned mapped = 0;

   for (i = 0; i <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; i++) {
      DXGI_FORMAT format = (DXGI_FORMAT)i;
      enum pipe_format pipe = expect_pipe(format);

      check_one(format, pipe, expect_bytes(pipe));
      if (pipe != PIPE_FORMAT_NONE)
         mapped++;
   }
   return mapped;
}

static void
case_named(void)
{
   unsigned i;

   for (i = 0; i < NELEMS(k_named); i++) {
      DXGI_FORMAT format = k_named[i];
      enum pipe_format pipe = expect_pipe(format);

      check_one(format, pipe, expect_bytes(pipe));
   }
}

static void
case_outside(void)
{
   unsigned i;

   for (i = 0; i < NELEMS(k_outside); i++) {
      DXGI_FORMAT format = (DXGI_FORMAT)k_outside[i];

      check_one(format, PIPE_FORMAT_NONE, 0);
      CHECK(expect_pipe(format) == PIPE_FORMAT_NONE);
   }
}

static void
case_typeless(void)
{
   unsigned i;

   for (i = 0; i < NELEMS(k_typeless); i++) {
      check_one(k_typeless[i], PIPE_FORMAT_NONE, 0);
      CHECK(expect_pipe(k_typeless[i]) == PIPE_FORMAT_NONE);
   }
}

static void
case_listed(const struct d3d12_format_case *cases, unsigned count)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      CHECK(expect_pipe(cases[i].dxgi) == cases[i].pipe);
      CHECK(expect_bytes(cases[i].pipe) == cases[i].bytes);
      check_one(cases[i].dxgi, cases[i].pipe, cases[i].bytes);
   }
}

/* ---- 资源格式（d3d12_format_resource_pipe）---- */

struct d3d12_format_resource_case {
   DXGI_FORMAT dxgi;
   enum pipe_format color;
   enum pipe_format depth;
};

/* 期望表：与 d3d10umd 前端 FormatTranslate 的映射一致。四个 32 位通道
 * 族的无类型母格式映到 UINT；R32_TYPELESS 与 R16_TYPELESS 随深度模板
 * 标志在颜色代表与深度代表之间切换；R24G8_TYPELESS 与 R32G8X24_TYPELESS
 * 两族只有深度代表；B8G8R8X8 两个取值按同名回答；深度 DXGI 格式不带
 * 标志时没有资源格式。 */
static const struct d3d12_format_resource_case k_resource[] = {
   { DXGI_FORMAT_R32G32B32A32_TYPELESS, PIPE_FORMAT_R32G32B32A32_UINT,
     PIPE_FORMAT_R32G32B32A32_UINT },
   { DXGI_FORMAT_R32G32B32_TYPELESS, PIPE_FORMAT_R32G32B32_UINT,
     PIPE_FORMAT_R32G32B32_UINT },
   { DXGI_FORMAT_R32G32_TYPELESS, PIPE_FORMAT_R32G32_UINT,
     PIPE_FORMAT_R32G32_UINT },
   { DXGI_FORMAT_R16G16B16A16_TYPELESS, PIPE_FORMAT_R16G16B16A16_UNORM,
     PIPE_FORMAT_R16G16B16A16_UNORM },
   { DXGI_FORMAT_R16G16_TYPELESS, PIPE_FORMAT_R16G16_UNORM,
     PIPE_FORMAT_R16G16_UNORM },
   { DXGI_FORMAT_R8G8B8A8_TYPELESS, PIPE_FORMAT_R8G8B8A8_UNORM,
     PIPE_FORMAT_R8G8B8A8_UNORM },
   { DXGI_FORMAT_R8G8_TYPELESS, PIPE_FORMAT_R8G8_UNORM,
     PIPE_FORMAT_R8G8_UNORM },
   { DXGI_FORMAT_R8_TYPELESS, PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R8_UNORM },
   { DXGI_FORMAT_R10G10B10A2_TYPELESS, PIPE_FORMAT_R10G10B10A2_UNORM,
     PIPE_FORMAT_R10G10B10A2_UNORM },
   { DXGI_FORMAT_B8G8R8A8_TYPELESS, PIPE_FORMAT_B8G8R8A8_UNORM,
     PIPE_FORMAT_B8G8R8A8_UNORM },
   { DXGI_FORMAT_B8G8R8X8_TYPELESS, PIPE_FORMAT_B8G8R8X8_UNORM,
     PIPE_FORMAT_B8G8R8X8_UNORM },
   { DXGI_FORMAT_R32_TYPELESS, PIPE_FORMAT_R32_FLOAT, PIPE_FORMAT_Z32_FLOAT },
   { DXGI_FORMAT_R16_TYPELESS, PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_Z16_UNORM },
   { DXGI_FORMAT_R24G8_TYPELESS, PIPE_FORMAT_Z24_UNORM_S8_UINT,
     PIPE_FORMAT_Z24_UNORM_S8_UINT },
   { DXGI_FORMAT_R24_UNORM_X8_TYPELESS, PIPE_FORMAT_Z24_UNORM_S8_UINT,
     PIPE_FORMAT_Z24_UNORM_S8_UINT },
   { DXGI_FORMAT_X24_TYPELESS_G8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT,
     PIPE_FORMAT_Z24_UNORM_S8_UINT },
   { DXGI_FORMAT_R32G8X24_TYPELESS, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
     PIPE_FORMAT_Z32_FLOAT_S8X24_UINT },
   { DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
     PIPE_FORMAT_Z32_FLOAT_S8X24_UINT },
   { DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
     PIPE_FORMAT_Z32_FLOAT_S8X24_UINT },
   { DXGI_FORMAT_BC1_TYPELESS, PIPE_FORMAT_DXT1_RGBA, PIPE_FORMAT_DXT1_RGBA },
   { DXGI_FORMAT_BC2_TYPELESS, PIPE_FORMAT_DXT3_RGBA, PIPE_FORMAT_DXT3_RGBA },
   { DXGI_FORMAT_BC3_TYPELESS, PIPE_FORMAT_DXT5_RGBA, PIPE_FORMAT_DXT5_RGBA },
   { DXGI_FORMAT_BC4_TYPELESS, PIPE_FORMAT_RGTC1_UNORM,
     PIPE_FORMAT_RGTC1_UNORM },
   { DXGI_FORMAT_BC5_TYPELESS, PIPE_FORMAT_RGTC2_UNORM,
     PIPE_FORMAT_RGTC2_UNORM },
   { DXGI_FORMAT_BC6H_TYPELESS, PIPE_FORMAT_BPTC_RGB_UFLOAT,
     PIPE_FORMAT_BPTC_RGB_UFLOAT },
   { DXGI_FORMAT_BC7_TYPELESS, PIPE_FORMAT_BPTC_RGBA_UNORM,
     PIPE_FORMAT_BPTC_RGBA_UNORM },
   { DXGI_FORMAT_D32_FLOAT, PIPE_FORMAT_NONE, PIPE_FORMAT_Z32_FLOAT },
   { DXGI_FORMAT_D16_UNORM, PIPE_FORMAT_NONE, PIPE_FORMAT_Z16_UNORM },
   { DXGI_FORMAT_D24_UNORM_S8_UINT, PIPE_FORMAT_NONE,
     PIPE_FORMAT_Z24_UNORM_S8_UINT },
   { DXGI_FORMAT_D32_FLOAT_S8X24_UINT, PIPE_FORMAT_NONE,
     PIPE_FORMAT_Z32_FLOAT_S8X24_UINT },
   { DXGI_FORMAT_B8G8R8X8_UNORM, PIPE_FORMAT_B8G8R8X8_UNORM,
     PIPE_FORMAT_B8G8R8X8_UNORM },
   { DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, PIPE_FORMAT_B8G8R8X8_SRGB,
     PIPE_FORMAT_B8G8R8X8_SRGB },
   /* 两个两平面视频格式：视图列仍是 D3D 前端共用的一对旧 pipe 名称，资源列取
    * vkd3d-proton 对这两个 DXGI 格式用的多平面 VkFormat（utils.c 的两行）；
    * vk_format.c 的 vk_format_to_pipe_format 把这两个 VkFormat 换成
    * G8_B8R8_420_UNORM 与 P016。 */
   { DXGI_FORMAT_NV12, PIPE_FORMAT_G8_B8R8_420_UNORM,
     PIPE_FORMAT_G8_B8R8_420_UNORM },
   { DXGI_FORMAT_P010, PIPE_FORMAT_P016, PIPE_FORMAT_P016 },
};

/* 资源格式随深度模板标志变化的全部取值：两个可切换族的母格式与四个
 * 深度 DXGI 格式。其余取值两种标志的回答相同。 */
static const DXGI_FORMAT k_ds_dependent[] = {
   DXGI_FORMAT_R32_TYPELESS,
   DXGI_FORMAT_R16_TYPELESS,
   DXGI_FORMAT_D32_FLOAT,
   DXGI_FORMAT_D16_UNORM,
   DXGI_FORMAT_D24_UNORM_S8_UINT,
   DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
};

static const struct d3d12_format_resource_case *
find_resource_case(DXGI_FORMAT format)
{
   unsigned i;

   for (i = 0; i < NELEMS(k_resource); i++) {
      if (k_resource[i].dxgi == format)
         return &k_resource[i];
   }
   return NULL;
}

static int
is_ds_dependent(DXGI_FORMAT format)
{
   unsigned i;

   for (i = 0; i < NELEMS(k_ds_dependent); i++) {
      if (k_ds_dependent[i] == format)
         return 1;
   }
   return 0;
}

static void
case_resource(void)
{
   unsigned v;
   unsigned i;

   /* 表内取值：带与不带深度模板标志各一遍。 */
   for (i = 0; i < NELEMS(k_resource); i++) {
      CHECK(d3d12_format_resource_pipe(k_resource[i].dxgi, false) ==
            k_resource[i].color);
      CHECK(d3d12_format_resource_pipe(k_resource[i].dxgi, true) ==
            k_resource[i].depth);
   }

   /* 全部取值：表外的与 d3d12_format_to_pipe 相同；标志只影响六个取值。 */
   for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
      DXGI_FORMAT format = (DXGI_FORMAT)v;
      const struct d3d12_format_resource_case *c = find_resource_case(format);

      if (c == NULL) {
         CHECK(d3d12_format_resource_pipe(format, false) ==
               d3d12_format_to_pipe(format));
         CHECK(d3d12_format_resource_pipe(format, true) ==
               d3d12_format_to_pipe(format));
      }
      CHECK((d3d12_format_resource_pipe(format, false) !=
             d3d12_format_resource_pipe(format, true)) ==
            is_ds_dependent(format));
   }
   for (v = 0; v < NELEMS(k_outside); v++) {
      DXGI_FORMAT format = (DXGI_FORMAT)k_outside[v];

      CHECK(d3d12_format_resource_pipe(format, false) == PIPE_FORMAT_NONE);
      CHECK(d3d12_format_resource_pipe(format, true) == PIPE_FORMAT_NONE);
      CHECK(!is_ds_dependent(format));
   }

   /* 两个两平面视频格式：视图格式仍是一对旧 pipe 名称，资源格式是多平面格式，
    * 带与不带深度模板标志相同（两个都不作深度模板目标）。 */
   CHECK(d3d12_format_to_pipe(DXGI_FORMAT_NV12) == PIPE_FORMAT_NV12);
   CHECK(d3d12_format_to_pipe(DXGI_FORMAT_P010) == PIPE_FORMAT_P010);
   CHECK(d3d12_format_resource_pipe(DXGI_FORMAT_NV12, false) ==
         PIPE_FORMAT_G8_B8R8_420_UNORM);
   CHECK(d3d12_format_resource_pipe(DXGI_FORMAT_NV12, true) ==
         PIPE_FORMAT_G8_B8R8_420_UNORM);
   CHECK(d3d12_format_resource_pipe(DXGI_FORMAT_P010, false) ==
         PIPE_FORMAT_P016);
   CHECK(d3d12_format_resource_pipe(DXGI_FORMAT_P010, true) ==
         PIPE_FORMAT_P016);
   /* 资源格式再换成 VkFormat（后端对这两个格式不加特例，直接转
    * vk_format_from_pipe_format）：两个多平面格式的数值由 vulkan_core.h 定死。 */
   CHECK((uint32_t)vk_format_from_pipe_format(PIPE_FORMAT_G8_B8R8_420_UNORM) ==
         1000156003u);
   CHECK((uint32_t)vk_format_from_pipe_format(PIPE_FORMAT_P016) ==
         1000156030u);

   /* 无类型取值两种标志下都有资源格式。 */
   for (v = 0; v < NELEMS(k_typeless); v++) {
      CHECK(d3d12_format_resource_pipe(k_typeless[v], false) !=
            PIPE_FORMAT_NONE);
      CHECK(d3d12_format_resource_pipe(k_typeless[v], true) !=
            PIPE_FORMAT_NONE);
   }
}

/* ---- 格式族（d3d12_format_family）---- */

/* 期望族表，独立于实现：18 个族是连续的 DXGI 取值区间，成员即区间内的
 * 取值；两个 BGRA 族与 BC6H、BC7 逐个列出。 */
struct d3d12_format_family_range {
   DXGI_FORMAT first;
   DXGI_FORMAT last;
};

static const struct d3d12_format_family_range k_family_ranges[] = {
   { DXGI_FORMAT_R32G32B32A32_TYPELESS, DXGI_FORMAT_R32G32B32A32_SINT },
   { DXGI_FORMAT_R32G32B32_TYPELESS, DXGI_FORMAT_R32G32B32_SINT },
   { DXGI_FORMAT_R16G16B16A16_TYPELESS, DXGI_FORMAT_R16G16B16A16_SINT },
   { DXGI_FORMAT_R32G32_TYPELESS, DXGI_FORMAT_R32G32_SINT },
   { DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_X32_TYPELESS_G8X24_UINT },
   { DXGI_FORMAT_R10G10B10A2_TYPELESS, DXGI_FORMAT_R10G10B10A2_UINT },
   { DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_SINT },
   { DXGI_FORMAT_R16G16_TYPELESS, DXGI_FORMAT_R16G16_SINT },
   { DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_SINT },
   { DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT },
   { DXGI_FORMAT_R8G8_TYPELESS, DXGI_FORMAT_R8G8_SINT },
   { DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_SINT },
   { DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_R8_SINT },
   { DXGI_FORMAT_BC1_TYPELESS, DXGI_FORMAT_BC1_UNORM_SRGB },
   { DXGI_FORMAT_BC2_TYPELESS, DXGI_FORMAT_BC2_UNORM_SRGB },
   { DXGI_FORMAT_BC3_TYPELESS, DXGI_FORMAT_BC3_UNORM_SRGB },
   { DXGI_FORMAT_BC4_TYPELESS, DXGI_FORMAT_BC4_SNORM },
   { DXGI_FORMAT_BC5_TYPELESS, DXGI_FORMAT_BC5_SNORM },
};

static const DXGI_FORMAT k_family_bgra8[] = {
   DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM,
   DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
};

static const DXGI_FORMAT k_family_bgrx8[] = {
   DXGI_FORMAT_B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM,
   DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,
};

static const DXGI_FORMAT k_family_bc6h[] = {
   DXGI_FORMAT_BC6H_TYPELESS, DXGI_FORMAT_BC6H_UF16, DXGI_FORMAT_BC6H_SF16,
};

static const DXGI_FORMAT k_family_bc7[] = {
   DXGI_FORMAT_BC7_TYPELESS, DXGI_FORMAT_BC7_UNORM,
   DXGI_FORMAT_BC7_UNORM_SRGB,
};

/* 期望的族内成员：命中时写进 members 并返回成员数，否则返回 0。 */
static unsigned
expect_family(DXGI_FORMAT format, DXGI_FORMAT members[8])
{
   const DXGI_FORMAT *listed = NULL;
   unsigned listed_count = 0;
   unsigned r;
   unsigned i;

   for (r = 0; r < NELEMS(k_family_ranges); r++) {
      if ((unsigned)format >= (unsigned)k_family_ranges[r].first &&
          (unsigned)format <= (unsigned)k_family_ranges[r].last) {
         DXGI_FORMAT f = k_family_ranges[r].first;
         unsigned n = 0;

         while ((unsigned)f <= (unsigned)k_family_ranges[r].last && n < 8)
            members[n++] = f++;
         return n;
      }
   }
   if (format == DXGI_FORMAT_B8G8R8A8_TYPELESS ||
       format == DXGI_FORMAT_B8G8R8A8_UNORM ||
       format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
      listed = k_family_bgra8;
      listed_count = NELEMS(k_family_bgra8);
   } else if (format == DXGI_FORMAT_B8G8R8X8_TYPELESS ||
              format == DXGI_FORMAT_B8G8R8X8_UNORM ||
              format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB) {
      listed = k_family_bgrx8;
      listed_count = NELEMS(k_family_bgrx8);
   } else if (format == DXGI_FORMAT_BC6H_TYPELESS ||
              format == DXGI_FORMAT_BC6H_UF16 ||
              format == DXGI_FORMAT_BC6H_SF16) {
      listed = k_family_bc6h;
      listed_count = NELEMS(k_family_bc6h);
   } else if (format == DXGI_FORMAT_BC7_TYPELESS ||
              format == DXGI_FORMAT_BC7_UNORM ||
              format == DXGI_FORMAT_BC7_UNORM_SRGB) {
      listed = k_family_bc7;
      listed_count = NELEMS(k_family_bc7);
   }
   if (listed == NULL)
      return 0;
   for (i = 0; i < listed_count; i++)
      members[i] = listed[i];
   return listed_count;
}

static void
check_depth_family(enum d3d12_format_family_id id, const DXGI_FORMAT *expect,
                   unsigned count)
{
   struct d3d12_format_family_info info;
   unsigned i;

   for (i = 0; i < count; i++) {
      d3d12_format_family(expect[i], &info);
      CHECK(info.id == id);
      CHECK(info.member_count == count);
      if (info.member_count == count && info.members != NULL) {
         unsigned j;

         for (j = 0; j < count; j++)
            CHECK(info.members[j] == expect[j]);
      }
   }
}

static void
case_family(void)
{
   unsigned v;
   unsigned i;

   /* 全部取值：期望的成员表与实现的回答一致。 */
   for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
      DXGI_FORMAT members[8];
      unsigned count = expect_family((DXGI_FORMAT)v, members);
      struct d3d12_format_family_info info;

      d3d12_format_family((DXGI_FORMAT)v, &info);
      if (count == 0) {
         CHECK(info.id == D3D12_FORMAT_FAMILY_NONE);
         CHECK(info.member_count == 0);
         CHECK(info.members == NULL);
         continue;
      }
      CHECK(info.id != D3D12_FORMAT_FAMILY_NONE);
      CHECK(info.member_count == count);
      if (info.member_count != count || info.members == NULL)
         continue;
      for (i = 0; i < count; i++)
         CHECK(info.members[i] == members[i]);
   }
   for (v = 0; v < NELEMS(k_outside); v++) {
      struct d3d12_format_family_info info;

      d3d12_format_family((DXGI_FORMAT)k_outside[v], &info);
      CHECK(info.id == D3D12_FORMAT_FAMILY_NONE);
      CHECK(info.member_count == 0);
   }

   /* 四个深度族：R32 与 R16 族包含深度 DXGI 格式，两个深度模板族只有
    * 深度成员。 */
   {
      static const DXGI_FORMAT r32[] = {
         DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT,
         DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32_SINT,
      };
      static const DXGI_FORMAT r16[] = {
         DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_FLOAT,
         DXGI_FORMAT_D16_UNORM, DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UINT,
         DXGI_FORMAT_R16_SNORM, DXGI_FORMAT_R16_SINT,
      };
      static const DXGI_FORMAT r24g8[] = {
         DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT,
         DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_X24_TYPELESS_G8_UINT,
      };
      static const DXGI_FORMAT r32g8x24[] = {
         DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
         DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
         DXGI_FORMAT_X32_TYPELESS_G8X24_UINT,
      };

      check_depth_family(D3D12_FORMAT_FAMILY_R32, r32, NELEMS(r32));
      check_depth_family(D3D12_FORMAT_FAMILY_R16, r16, NELEMS(r16));
      check_depth_family(D3D12_FORMAT_FAMILY_R24G8, r24g8, NELEMS(r24g8));
      check_depth_family(D3D12_FORMAT_FAMILY_R32G8X24, r32g8x24,
                         NELEMS(r32g8x24));

      /* 深度代表随标志切换；两个深度模板族的代表不随标志切换。 */
      CHECK(d3d12_format_resource_pipe(DXGI_FORMAT_R32_TYPELESS, true) ==
            PIPE_FORMAT_Z32_FLOAT);
      CHECK(d3d12_format_resource_pipe(DXGI_FORMAT_R16_TYPELESS, true) ==
            PIPE_FORMAT_Z16_UNORM);
      CHECK(d3d12_format_resource_pipe(DXGI_FORMAT_R24G8_TYPELESS, false) ==
            PIPE_FORMAT_Z24_UNORM_S8_UINT);
      CHECK(d3d12_format_resource_pipe(DXGI_FORMAT_R32G8X24_TYPELESS, true) ==
            PIPE_FORMAT_Z32_FLOAT_S8X24_UINT);
   }

   /* 不在任何族里的取值：A8、R11G11B10、R9G9B9E5 与 XR_BIAS。 */
   {
      static const DXGI_FORMAT single[] = {
         DXGI_FORMAT_A8_UNORM, DXGI_FORMAT_R11G11B10_FLOAT,
         DXGI_FORMAT_R9G9B9E5_SHAREDEXP,
         DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM,
      };
      struct d3d12_format_family_info info;

      for (i = 0; i < NELEMS(single); i++) {
         d3d12_format_family(single[i], &info);
         CHECK(info.id == D3D12_FORMAT_FAMILY_NONE);
         CHECK(info.member_count == 0);
      }
   }
}

/* ---- 渲染目标与深度模板目标（d3d12_format_rtv_pipe、d3d12_format_dsv）---- */

struct d3d12_format_rtv_case {
   DXGI_FORMAT dxgi;
   enum pipe_format pipe;
   bool listed;
};

/* 渲染目标：TYPELESS 取族内代表（vkd3d-proton 同样取代表的 VkFormat）；深度
 * 格式与 BC1 等在表内但不能作颜色附件（调用方再按格式能力当空附件）；
 * UNKNOWN 与表外的数不在表内。 */
static const struct d3d12_format_rtv_case k_rtv[] = {
   { DXGI_FORMAT_R8G8B8A8_TYPELESS, PIPE_FORMAT_R8G8B8A8_UNORM, true },
   { DXGI_FORMAT_R8G8B8A8_UNORM, PIPE_FORMAT_R8G8B8A8_UNORM, true },
   { DXGI_FORMAT_B8G8R8X8_UNORM, PIPE_FORMAT_B8G8R8X8_UNORM, true },
   { DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, PIPE_FORMAT_B8G8R8X8_SRGB, true },
   { DXGI_FORMAT_B8G8R8X8_TYPELESS, PIPE_FORMAT_B8G8R8X8_UNORM, true },
   { DXGI_FORMAT_A4B4G4R4_UNORM, PIPE_FORMAT_A4B4G4R4_UNORM, true },
   /* 与 vkd3d-proton 不同：vkd3d-proton 取 R32G32B32A32_SFLOAT 与
    * R16G16B16A16_SFLOAT，本驱动与 d3d10umd 前端同一口径取 UINT 与 UNORM。 */
   { DXGI_FORMAT_R32G32B32A32_TYPELESS, PIPE_FORMAT_R32G32B32A32_UINT, true },
   { DXGI_FORMAT_R16G16B16A16_TYPELESS, PIPE_FORMAT_R16G16B16A16_UNORM, true },
   /* 两平面的深度族：颜色代表就是深度格式，格式能力没有颜色附件位，调用方当空
    * 附件；vkd3d-proton 的 vkd3d_get_format 对两平面格式同样交出深度格式。 */
   { DXGI_FORMAT_R24G8_TYPELESS, PIPE_FORMAT_Z24_UNORM_S8_UINT, true },
   { DXGI_FORMAT_D32_FLOAT, PIPE_FORMAT_NONE, true },
   { DXGI_FORMAT_D24_UNORM_S8_UINT, PIPE_FORMAT_NONE, true },
   { DXGI_FORMAT_BC1_UNORM, PIPE_FORMAT_DXT1_RGBA, true },
   { DXGI_FORMAT_P016, PIPE_FORMAT_NONE, true },
   { DXGI_FORMAT_UNKNOWN, PIPE_FORMAT_NONE, false },
   { DXGI_FORMAT_R1_UNORM, PIPE_FORMAT_NONE, false },
   { (DXGI_FORMAT)192, PIPE_FORMAT_NONE, false },
   { DXGI_FORMAT_FORCE_UINT, PIPE_FORMAT_NONE, false },
};

struct d3d12_format_dsv_case {
   DXGI_FORMAT dxgi;
   enum pipe_format pipe;
   bool depth;
   bool stencil;
   float bias_unit;
};

/* 深度模板目标：vkd3d-proton 的 vkd3d_depth_stencil_formats 十二项，加两个深度
 * DXGI 格式（vkd3d-proton 在颜色表里给它们 DEPTH 面）。 */
static const struct d3d12_format_dsv_case k_dsv[] = {
   { DXGI_FORMAT_R32G8X24_TYPELESS, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, true,
     true, 0.0f },
   { DXGI_FORMAT_D32_FLOAT_S8X24_UINT, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, true,
     true, 0.0f },
   { DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
     true, false, 0.0f },
   { DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT,
     false, true, 0.0f },
   { DXGI_FORMAT_R32_TYPELESS, PIPE_FORMAT_Z32_FLOAT, true, false, 0.0f },
   { DXGI_FORMAT_R32_FLOAT, PIPE_FORMAT_Z32_FLOAT, true, false, 0.0f },
   { DXGI_FORMAT_D32_FLOAT, PIPE_FORMAT_Z32_FLOAT, true, false, 0.0f },
   { DXGI_FORMAT_R24G8_TYPELESS, PIPE_FORMAT_Z24_UNORM_S8_UINT, true, true,
     1.0f / 16777215.0f },
   { DXGI_FORMAT_D24_UNORM_S8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT, true, true,
     1.0f / 16777215.0f },
   { DXGI_FORMAT_R24_UNORM_X8_TYPELESS, PIPE_FORMAT_Z24_UNORM_S8_UINT, true,
     false, 1.0f / 16777215.0f },
   { DXGI_FORMAT_X24_TYPELESS_G8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT, false,
     true, 1.0f / 16777215.0f },
   { DXGI_FORMAT_R16_TYPELESS, PIPE_FORMAT_Z16_UNORM, true, false,
     1.0f / 65535.0f },
   { DXGI_FORMAT_R16_UNORM, PIPE_FORMAT_Z16_UNORM, true, false,
     1.0f / 65535.0f },
   { DXGI_FORMAT_D16_UNORM, PIPE_FORMAT_Z16_UNORM, true, false,
     1.0f / 65535.0f },
};

static int is_planar_video(DXGI_FORMAT format);

static void
case_rtv_dsv(void)
{
   struct d3d12_format_dsv_info dsv;
   unsigned listed_rtv = 0;
   unsigned i;
   unsigned v;

   for (i = 0; i < NELEMS(k_rtv); i++) {
      bool listed = !k_rtv[i].listed;

      CHECK(d3d12_format_rtv_pipe(k_rtv[i].dxgi, &listed) == k_rtv[i].pipe);
      CHECK(listed == k_rtv[i].listed);
      CHECK(d3d12_format_rtv_pipe(k_rtv[i].dxgi, NULL) == k_rtv[i].pipe);
   }

   /* 全部取值：渲染目标的 pipe 格式就是不带标志的资源格式；在表内的取值都有
    * 资源格式、平面视频格式或深度 DXGI 格式之一。 */
   for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
      DXGI_FORMAT format = (DXGI_FORMAT)v;
      bool listed = false;

      CHECK(d3d12_format_rtv_pipe(format, &listed) ==
            d3d12_format_resource_pipe(format, false));
      if (listed) {
         listed_rtv++;
         CHECK(d3d12_format_resource_pipe(format, false) != PIPE_FORMAT_NONE ||
               d3d12_format_resource_pipe(format, true) != PIPE_FORMAT_NONE ||
               is_planar_video(format));
      } else {
         CHECK(d3d12_format_resource_pipe(format, false) == PIPE_FORMAT_NONE);
         CHECK(d3d12_format_resource_pipe(format, true) == PIPE_FORMAT_NONE);
      }
   }
   /* 73 个有视图格式，加 26 个无类型、4 个深度、6 个没有 pipe 格式的平面视频格式
    * 在表内。 */
   CHECK(listed_rtv == 73 + 26 + 4 + 6);

   for (i = 0; i < NELEMS(k_dsv); i++) {
      memset(&dsv, 0xa5, sizeof(dsv));
      CHECK(d3d12_format_dsv(k_dsv[i].dxgi, &dsv));
      CHECK(dsv.pipe == k_dsv[i].pipe);
      CHECK(dsv.depth == k_dsv[i].depth);
      CHECK(dsv.stencil == k_dsv[i].stencil);
      CHECK(dsv.depth_bias_unit == k_dsv[i].bias_unit);
   }

   /* 不能作深度模板目标：在表内的回答 NONE 并返回真；UNKNOWN 回答 NONE 并返返回
    * 真；表外的数回答 NONE 并返回假。 */
   CHECK(d3d12_format_dsv(DXGI_FORMAT_R8G8B8A8_UNORM, &dsv));
   CHECK(dsv.pipe == PIPE_FORMAT_NONE && !dsv.depth && !dsv.stencil &&
         dsv.depth_bias_unit == 0.0f);
   CHECK(d3d12_format_dsv(DXGI_FORMAT_R32G32B32A32_FLOAT, &dsv));
   CHECK(dsv.pipe == PIPE_FORMAT_NONE);
   CHECK(d3d12_format_dsv(DXGI_FORMAT_UNKNOWN, &dsv));
   CHECK(dsv.pipe == PIPE_FORMAT_NONE && !dsv.depth && !dsv.stencil);
   CHECK(!d3d12_format_dsv(DXGI_FORMAT_R1_UNORM, &dsv));
   CHECK(dsv.pipe == PIPE_FORMAT_NONE);
   for (v = 0; v < NELEMS(k_outside); v++) {
      CHECK(!d3d12_format_dsv((DXGI_FORMAT)k_outside[v], &dsv));
      CHECK(dsv.pipe == PIPE_FORMAT_NONE);
   }

   /* 能作深度模板目标的取值正好是 k_dsv 那十四项。 */
   {
      unsigned count = 0;

      for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
         d3d12_format_dsv((DXGI_FORMAT)v, &dsv);
         if (dsv.pipe != PIPE_FORMAT_NONE)
            count++;
      }
      CHECK(count == NELEMS(k_dsv));
   }
}

/* ---- 平面数（d3d12_format_plane_count）---- */

static const DXGI_FORMAT k_planar_video[] = {
   DXGI_FORMAT_NV12,
   DXGI_FORMAT_P010,
   DXGI_FORMAT_P016,
   DXGI_FORMAT_420_OPAQUE,
   DXGI_FORMAT_NV11,
   DXGI_FORMAT_P208,
   DXGI_FORMAT_V208,
   DXGI_FORMAT_V408,
};

/* 无法创建资源的六个平面视频格式：本驱动不产出也不收，平面数回答 0。NV12 与 P010
 * 建得出资源，是两个平面。 */
static const DXGI_FORMAT k_planar_video_empty[] = {
   DXGI_FORMAT_P016,
   DXGI_FORMAT_420_OPAQUE,
   DXGI_FORMAT_NV11,
   DXGI_FORMAT_P208,
   DXGI_FORMAT_V208,
   DXGI_FORMAT_V408,
};

static int
is_planar_video(DXGI_FORMAT format)
{
   unsigned i;

   for (i = 0; i < NELEMS(k_planar_video); i++) {
      if (k_planar_video[i] == format)
         return 1;
   }
   return 0;
}

/* 两个建得出资源的平面视频格式，平面数为 2。 */
static int
is_resource_planar_video(DXGI_FORMAT format)
{
   return format == DXGI_FORMAT_NV12 || format == DXGI_FORMAT_P010;
}

/* 两个深度模板族的成员是连续的 DXGI 取值区间。 */
static int
is_depth_stencil_format(DXGI_FORMAT format)
{
   return (((unsigned)format >= (unsigned)DXGI_FORMAT_R32G8X24_TYPELESS &&
            (unsigned)format <= (unsigned)DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) ||
           ((unsigned)format >= (unsigned)DXGI_FORMAT_R24G8_TYPELESS &&
            (unsigned)format <= (unsigned)DXGI_FORMAT_X24_TYPELESS_G8_UINT));
}

static void
case_planes(void)
{
   unsigned v;

   for (v = 0; v < NELEMS(k_planar_video_empty); v++)
      CHECK(d3d12_format_plane_count(k_planar_video_empty[v]) == 0);

   /* 两平面视频格式与深度模板族是 2，其余取值是 1，包括打包视频格式与表外的
    * 数。 */
   for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
      DXGI_FORMAT format = (DXGI_FORMAT)v;
      int expected = is_resource_planar_video(format) ? 2
                     : is_planar_video(format) ? 0
                     : is_depth_stencil_format(format) ? 2 : 1;

      CHECK(d3d12_format_plane_count(format) == expected);
   }
   for (v = 0; v < NELEMS(k_outside); v++)
      CHECK(d3d12_format_plane_count((DXGI_FORMAT)k_outside[v]) == 1);

   CHECK(d3d12_format_plane_count(DXGI_FORMAT_NV12) == 2);
   CHECK(d3d12_format_plane_count(DXGI_FORMAT_P010) == 2);
   CHECK(d3d12_format_plane_count(DXGI_FORMAT_P016) == 0);
   CHECK(d3d12_format_plane_count(DXGI_FORMAT_420_OPAQUE) == 0);
   CHECK(d3d12_format_plane_count(DXGI_FORMAT_R24G8_TYPELESS) == 2);
   CHECK(d3d12_format_plane_count(DXGI_FORMAT_R8_UNORM) == 1);
   CHECK(d3d12_format_plane_count(DXGI_FORMAT_AYUV) == 1);
   CHECK(d3d12_format_plane_count(DXGI_FORMAT_YUY2) == 1);
   CHECK(d3d12_format_plane_count(DXGI_FORMAT_Y410) == 1);

   /* 两平面视频格式的判定：两个建得出资源的格式为真，打包视频格式与其余六个
    * 平面视频格式为假。 */
   CHECK(d3d12_format_is_video_planar(DXGI_FORMAT_NV12));
   CHECK(d3d12_format_is_video_planar(DXGI_FORMAT_P010));
   CHECK(!d3d12_format_is_video_planar(DXGI_FORMAT_P016));
   CHECK(!d3d12_format_is_video_planar(DXGI_FORMAT_420_OPAQUE));
   CHECK(!d3d12_format_is_video_planar(DXGI_FORMAT_YUY2));
   CHECK(!d3d12_format_is_video_planar(DXGI_FORMAT_AYUV));
   CHECK(!d3d12_format_is_video_planar(DXGI_FORMAT_R24G8_TYPELESS));
   CHECK(!d3d12_format_is_video_planar(DXGI_FORMAT_R8_UNORM));

   /* 视频格式的判定：公共层收的四种为真（两平面的与单平面打包的都算），其余
    * 平面视频格式与普通格式为假。 */
   CHECK(d3d12_format_is_video(DXGI_FORMAT_NV12));
   CHECK(d3d12_format_is_video(DXGI_FORMAT_P010));
   CHECK(d3d12_format_is_video(DXGI_FORMAT_YUY2));
   CHECK(d3d12_format_is_video(DXGI_FORMAT_AYUV));
   CHECK(!d3d12_format_is_video(DXGI_FORMAT_P016));
   CHECK(!d3d12_format_is_video(DXGI_FORMAT_420_OPAQUE));
   CHECK(!d3d12_format_is_video(DXGI_FORMAT_Y410));
   CHECK(!d3d12_format_is_video(DXGI_FORMAT_R8G8B8A8_UNORM));
   CHECK(!d3d12_format_is_video(DXGI_FORMAT_R8_UNORM));
   CHECK(!d3d12_format_is_video((DXGI_FORMAT)116));
}

/* ---- 视频平面的视图映射（d3d12_format_video_plane）---- */

struct d3d12_format_video_plane_case {
   DXGI_FORMAT resource;
   DXGI_FORMAT view;
   int plane;
};

/* 期望取自公共层 VideoFormat.h 的 vfmtFindView：NV12 的 R8 视图读平面 0、R8G8
 * 视图读平面 1；P010 的 R16 视图读平面 0、R16G16 与 R32_UINT 视图读平面 1。
 * 资源格式或视图格式不在表里时返回 -1，包括深度模板的两平面资源。 */
static const struct d3d12_format_video_plane_case k_video_plane[] = {
   { DXGI_FORMAT_NV12, DXGI_FORMAT_R8_UNORM, 0 },
   { DXGI_FORMAT_NV12, DXGI_FORMAT_R8_UINT, 0 },
   { DXGI_FORMAT_NV12, DXGI_FORMAT_R8G8_UNORM, 1 },
   { DXGI_FORMAT_NV12, DXGI_FORMAT_R8G8_UINT, 1 },
   { DXGI_FORMAT_NV12, DXGI_FORMAT_R16_UNORM, -1 },
   { DXGI_FORMAT_P010, DXGI_FORMAT_R16_UNORM, 0 },
   { DXGI_FORMAT_P010, DXGI_FORMAT_R16G16_UNORM, 1 },
   { DXGI_FORMAT_P010, DXGI_FORMAT_R32_UINT, 1 },
   { DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM, -1 },
   { DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_X24_TYPELESS_G8_UINT, -1 },
   { DXGI_FORMAT_YUY2, DXGI_FORMAT_R8G8B8A8_UNORM, -1 },
};

static void
case_video_plane(void)
{
   unsigned i;

   for (i = 0; i < NELEMS(k_video_plane); i++) {
      CHECK(d3d12_format_video_plane(k_video_plane[i].resource,
                                     k_video_plane[i].view) ==
            k_video_plane[i].plane);
   }

   /* 所有资源格式与视图格式的组合都是 -1 或视频格式的平面号。 */
   CHECK(d3d12_format_video_plane(DXGI_FORMAT_NV12, DXGI_FORMAT_NV12) == -1);
   CHECK(d3d12_format_video_plane(DXGI_FORMAT_P010, DXGI_FORMAT_R16G16_UINT) ==
         1);
   CHECK(d3d12_format_video_plane((DXGI_FORMAT)116, DXGI_FORMAT_R8_UNORM) == -1);
   CHECK(d3d12_format_video_plane(DXGI_FORMAT_NV12, (DXGI_FORMAT)116) == -1);

   /* 深度模板的两平面视图格式仍由格式本身决定平面，与视频平面无关。 */
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_R24_UNORM_X8_TYPELESS) == 0);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_X24_TYPELESS_G8_UINT) == 1);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS) == 0);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) == 1);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_NV12) == -1);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_P010) == -1);
}

/* ---- 顶点取数格式（d3d12_format_vertex_pipe）---- */

/* 微软格式支持表 Input Assembler Vertex Buffer 一行（FL11_0 与 FL12_0 两份
 * 一致）里报顶点缓冲的 47 个取值：必需 44 个加可选的 B5G6R5_UNORM、
 * B5G5R5A1_UNORM 与 B4G4R4A4_UNORM，按 DXGI 取值升序。 */
static const DXGI_FORMAT k_vertex[] = {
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

static int
is_vertex_allowed(unsigned v)
{
   unsigned i;

   for (i = 0; i < NELEMS(k_vertex); i++) {
      if ((unsigned)k_vertex[i] == v)
         return 1;
   }
   return 0;
}

/* 全部取值（0～191 与表外的数）逐个核对：非 NONE 的恰好是 47 个允许取值，
 * 88 返回 B8G8R8_UNORM，其余 46 个与 d3d12_format_to_pipe 相同。允许表以外的
 * 具名取值（29、65、67）与 UNKNOWN 返回 NONE。 */
static void
case_vertex_pipe(void)
{
   static const unsigned outside[] = { 192, 0xffffffffu };
   unsigned v;
   unsigned i;
   unsigned mapped = 0;

   CHECK(NELEMS(k_vertex) == 47);
   for (i = 1; i < NELEMS(k_vertex); i++)
      CHECK((unsigned)k_vertex[i - 1] < (unsigned)k_vertex[i]);

   for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
      enum pipe_format fetch = d3d12_format_vertex_pipe((DXGI_FORMAT)v);

      if (!is_vertex_allowed(v)) {
         CHECK(fetch == PIPE_FORMAT_NONE);
         continue;
      }
      CHECK(fetch != PIPE_FORMAT_NONE);
      mapped++;
      if (v == (unsigned)DXGI_FORMAT_B8G8R8X8_UNORM) {
         CHECK(fetch == PIPE_FORMAT_B8G8R8_UNORM);
         CHECK(d3d12_format_to_pipe(DXGI_FORMAT_B8G8R8X8_UNORM) ==
               PIPE_FORMAT_B8G8R8X8_UNORM);
      } else {
         CHECK(fetch == d3d12_format_to_pipe((DXGI_FORMAT)v));
      }
   }
   CHECK(mapped == 47);

   for (i = 0; i < NELEMS(outside); i++)
      CHECK(d3d12_format_vertex_pipe((DXGI_FORMAT)outside[i]) ==
            PIPE_FORMAT_NONE);
   CHECK(d3d12_format_vertex_pipe(DXGI_FORMAT_UNKNOWN) == PIPE_FORMAT_NONE);
   CHECK(d3d12_format_vertex_pipe(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) ==
         PIPE_FORMAT_NONE);
   CHECK(d3d12_format_vertex_pipe(DXGI_FORMAT_A8_UNORM) == PIPE_FORMAT_NONE);
   CHECK(d3d12_format_vertex_pipe(DXGI_FORMAT_R9G9B9E5_SHAREDEXP) ==
         PIPE_FORMAT_NONE);
}

int
main(void)
{
   unsigned mapped = case_span();

   case_named();
   case_outside();
   case_typeless();
   case_listed(k_buffer_cases, (unsigned)NELEMS(k_buffer_cases));
   case_listed(k_special, (unsigned)NELEMS(k_special));
   case_resource();
   case_family();
   case_planes();
   case_video_plane();
   case_rtv_dsv();
   case_vertex_pipe();
   CHECK(NELEMS(k_buffer_cases) == 43);
   /* 正向表反查得 70 个，加 B8G8R8X8 两项与 A4B4G4R4 一项。 */
   CHECK(mapped == 73);

   printf("d3d12_format_test: %s (%d checks failed, mapped %u)\n",
          fails ? "FAIL" : "PASS", fails, mapped);
   return fails ? 1 : 0;
}
