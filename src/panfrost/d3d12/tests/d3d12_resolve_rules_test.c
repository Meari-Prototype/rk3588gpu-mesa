/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：D12-RT-RSLV
 */

/*
 * 解析规则换算的单测（meson test，套件 d3d12，名称 D12-RT-RSLV (rules)；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_resolve_rules.h 逐值输入，用例与用例表逐行对应。
 * 输入说明：限制：两个解析入口尚无开发板实收参数，方式按头文件的 0～5 与表外
 * 6、0xFFFFFFFF 逐个输入。覆盖：三种方式与表外方式，二维与三维，子资源越界
 * 与平面不同，采样数三种组合，Format 的 UNKNOWN、无类型与格式族，sRGB 的
 * 两个方向，整数与模板不取平均，源矩形的空、负坐标与越界，whole 的尺寸与
 * 目的区间，DECOMPRESS 的原地与拷贝，采样器反馈转码（方式 4、5）的合法与
 * 拒绝各三组，拒绝原因短句逐个核对（模块文档
 * docs/d3d12/render-targets/resolve/ 与 docs/d3d12/advanced/sampler-feedback/）。
 * 转码的输入取自 d3d12_feedback_rules_test.c 的同一组描述（256×256 区域 8×8、
 * 100×100 区域 4×4 与 64×64 区域 4×4/7 级/2 层），另加"另一端没有
 * ALLOW_UNORDERED_ACCESS"一组。
 */

#include "d3d12_adapter.h"
#include "d3d12_resolve_rules.h"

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

/* 按助手签名建一份二维纹理描述。 */
static D3D12DDIARG_CREATERESOURCE_0109
tex(DXGI_FORMAT format, UINT64 width, UINT height, UINT16 mips, UINT16 layers,
    UINT samples, unsigned flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = layers;
   desc.MipLevels = mips;
   desc.Format = format;
   desc.SampleDesc.Count = samples;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = flags;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

#define RT_FLAG ((unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET)
#define DS_FLAG ((unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)
#define UAV_FLAG ((unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)
#define FEEDBACK_FLAG ((unsigned)D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK)
#define FB_MIN_MIP ((unsigned)DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE)
#define FB_MIP_USED ((unsigned)DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE)

/* 反馈图描述：格式、配对纹理宽高、mip 数、层数与区域宽高。 */
static D3D12DDIARG_CREATERESOURCE_0109
feedback_tex(DXGI_FORMAT format, UINT64 width, UINT height, UINT16 mips,
             UINT16 layers, UINT region_width, UINT region_height)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      tex(format, width, height, mips, layers, 1, UAV_FLAG | FEEDBACK_FLAG);

   desc.SamplerFeedbackMipRegion.Width = region_width;
   desc.SamplerFeedbackMipRegion.Height = region_height;
   desc.SamplerFeedbackMipRegion.Depth = 1;
   return desc;
}

/* 转码另一端的缓冲：Width 是字节数。 */
static D3D12DDIARG_CREATERESOURCE_0109
transcode_buffer(UINT bytes)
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
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   return desc;
}

/* 样本资源。MS 一族 4 采样、SS 一族 1 采样，都是 64×64、1 级
 * mip、1 层；SS_SMALL 32×32；SS_ARR 2 级 mip、3 层（6 个子资源，下标 3 是
 * mip 1、层 1，尺寸 32×32）；TEX3D 在 main 里从 MS 改资源类型得到。 */
static D3D12DDIARG_CREATERESOURCE_0109 MS, SS, SS_SMALL, SS_ARR, TEX3D,
   MS_SRGB, SS_SRGB, MS_TL, SS_TL, MS_BGRA, MS_UINT, SS_UINT, MS_DS, SS_DS,
   MS_2;
/* 转码的两组真实描述与一份缓冲：MinMip 256×256 区域 8×8 对 32×32 的
 * R8_UINT；MipRegionUsed 64×64 区域 4×4、7 级、2 层对 16×16/7 级的 R8_UINT。 */
static D3D12DDIARG_CREATERESOURCE_0109 FB_MIN, R8_MIN, FB_MIN_BUF,
    BUFFER_MIN, FB_MR, R8_MR, R8_NO_UAV, R8_WRONG_MIPS;

/* 请求的缺省值：MS→SS、方式 AVERAGE、子资源 0/0、目的 (0,0)、无源矩形、
 * Format R8G8B8A8_UNORM，其余字段清零。用例只改与缺省不同的字段。 */
static struct d3d12_resolve_request
default_request(void)
{
   struct d3d12_resolve_request req;

   memset(&req, 0, sizeof(req));
   req.src = &MS;
   req.dst = &SS;
   req.mode = D3D12DDI_RESOLVE_MODE_AVERAGE;
   req.format = DXGI_FORMAT_R8G8B8A8_UNORM;
   return req;
}

/* 用例 1～3：三种方式的计划；用例 1 核全部字段。 */
static void
test_modes(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;

   /* 表 1：whole 一路的整子资源解析。 */
   req.whole = true;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_RESOLVE);
   CHECK(plan.resolve.src_aspects == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(plan.resolve.dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(plan.resolve.src_mip_level == 0);
   CHECK(plan.resolve.dst_mip_level == 0);
   CHECK(plan.resolve.src_base_array_layer == 0);
   CHECK(plan.resolve.dst_base_array_layer == 0);
   CHECK(plan.resolve.src_layer_count == 1);
   CHECK(plan.resolve.dst_layer_count == 1);
   CHECK(plan.resolve.src_offset[0] == 0 && plan.resolve.src_offset[1] == 0 &&
         plan.resolve.src_offset[2] == 0);
   CHECK(plan.resolve.dst_offset[0] == 0 && plan.resolve.dst_offset[1] == 0 &&
         plan.resolve.dst_offset[2] == 0);
   CHECK(plan.resolve.extent[0] == 64 && plan.resolve.extent[1] == 64 &&
         plan.resolve.extent[2] == 1);
   CHECK(plan.resolve.mode == D3D12_DRAW_RESOLVE_MODE_AVERAGE);
   CHECK(plan.resolve.stencil_mode == D3D12_DRAW_RESOLVE_MODE_NONE);
   CHECK(plan.resolve.flags == 0);
   CHECK(plan.linear_srgb == false);

   /* 表 2、3：MIN 与 MAX 换成后端的方式常量。 */
   req = default_request();
   req.mode = D3D12DDI_RESOLVE_MODE_MIN;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_RESOLVE);
   CHECK(plan.resolve.mode == D3D12_DRAW_RESOLVE_MODE_MIN);

   req = default_request();
   req.mode = D3D12DDI_RESOLVE_MODE_MAX;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_RESOLVE);
   CHECK(plan.resolve.mode == D3D12_DRAW_RESOLVE_MODE_MAX);
}

/* 用例 4～8：表外的两种方式与三维纹理。 */
static void
test_mode_rejects(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;

   /* 方式 4 与 5 走转码：默认的 R8G8B8A8 目的不是反馈图，按 Format 拒绝。 */
   req.mode = 4;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_FEEDBACK);
   CHECK(strcmp(plan.feedback_error.field, "Format") == 0);
   CHECK(plan.feedback_error.value == (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM);

   req.mode = 5;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_FEEDBACK);
   CHECK(strcmp(plan.feedback_error.field, "Format") == 0);
   CHECK(plan.feedback_error.value == (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM);

   req.mode = 6;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_MODE);

   req.mode = 0xFFFFFFFF;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_MODE);

   req = default_request();
   req.src = &TEX3D;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_DIMENSION);
}

/* 用例 9～11：子资源下标越界与两端平面不同。 */
static void
test_subresource_rejects(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;

   req.src_subresource = 1;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_SUBRESOURCE);

   req = default_request();
   req.dst = &SS_ARR;
   req.dst_subresource = 6;
   req.mode = D3D12DDI_RESOLVE_MODE_MIN;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_SUBRESOURCE);

   req = default_request();
   req.src = &MS_DS;
   req.dst = &SS_DS;
   req.dst_subresource = 1;
   req.mode = D3D12DDI_RESOLVE_MODE_MIN;
   req.format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_PLANE);
}

/* 用例 12～14：采样数的三种组合。 */
static void
test_sample_rejects(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;

   req.mode = D3D12DDI_RESOLVE_MODE_DECOMPRESS;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_SAMPLES);

   req = default_request();
   req.src = &SS;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_SAMPLES);

   req = default_request();
   req.dst = &MS_2;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_SAMPLES);
}

/* 用例 15～18：Format 的 UNKNOWN、无类型母格式与不同族。 */
static void
test_format_rejects(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;

   req.format = DXGI_FORMAT_UNKNOWN;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_FORMAT);

   req.format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_FORMAT);

   req.format = DXGI_FORMAT_B8G8R8A8_UNORM;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_FORMAT_FAMILY);

   req = default_request();
   req.src = &MS_BGRA;
   req.format = DXGI_FORMAT_B8G8R8A8_UNORM;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_FORMAT_FAMILY);
}

/* 用例 19～24：整数与模板不取平均，深度模板资源的两种平面。 */
static void
test_integer_and_planes(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;

   /* 表 19：AVERAGE 对纯整数格式拒绝。 */
   req.src = &MS_UINT;
   req.dst = &SS_UINT;
   req.format = DXGI_FORMAT_R32_UINT;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_INTEGER_AVERAGE);

   /* 表 20：MIN 对整数格式放行。 */
   req.mode = D3D12DDI_RESOLVE_MODE_MIN;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_RESOLVE);
   CHECK(plan.resolve.mode == D3D12_DRAW_RESOLVE_MODE_MIN);
   CHECK(plan.resolve.stencil_mode == D3D12_DRAW_RESOLVE_MODE_NONE);

   /* 表 21：MAX 解析深度平面。 */
   req = default_request();
   req.src = &MS_DS;
   req.dst = &SS_DS;
   req.mode = D3D12DDI_RESOLVE_MODE_MAX;
   req.format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_RESOLVE);
   CHECK(plan.resolve.src_aspects == D3D12_IMAGE_ASPECT_DEPTH);
   CHECK(plan.resolve.dst_aspects == D3D12_IMAGE_ASPECT_DEPTH);
   CHECK(plan.resolve.mode == D3D12_DRAW_RESOLVE_MODE_MAX);
   CHECK(plan.resolve.stencil_mode == D3D12_DRAW_RESOLVE_MODE_NONE);

   /* 表 22：AVERAGE 解析深度平面（深度面不是整数，放行）。 */
   req.mode = D3D12DDI_RESOLVE_MODE_AVERAGE;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_RESOLVE);
   CHECK(plan.resolve.src_aspects == D3D12_IMAGE_ASPECT_DEPTH);
   CHECK(plan.resolve.dst_aspects == D3D12_IMAGE_ASPECT_DEPTH);
   CHECK(plan.resolve.mode == D3D12_DRAW_RESOLVE_MODE_AVERAGE);

   /* 表 23：MIN 解析模板平面，深度一面取 SAMPLE_ZERO。 */
   req.src_subresource = 1;
   req.dst_subresource = 1;
   req.mode = D3D12DDI_RESOLVE_MODE_MIN;
   req.format = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_RESOLVE);
   CHECK(plan.resolve.src_aspects == D3D12_IMAGE_ASPECT_STENCIL);
   CHECK(plan.resolve.dst_aspects == D3D12_IMAGE_ASPECT_STENCIL);
   CHECK(plan.resolve.mode == D3D12_DRAW_RESOLVE_MODE_SAMPLE_ZERO);
   CHECK(plan.resolve.stencil_mode == D3D12_DRAW_RESOLVE_MODE_MIN);

   /* 表 24：AVERAGE 对模板平面拒绝。 */
   req.mode = D3D12DDI_RESOLVE_MODE_AVERAGE;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_INTEGER_AVERAGE);
}

/* 用例 25～28：sRGB 的两个方向（文件头"格式的四条规则"第 3 条）。 */
static void
test_srgb(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;

   /* 表 25：源图像是 sRGB 而 Format 不是 → SKIP_TRANSFER_FUNCTION。 */
   req.src = &MS_SRGB;
   req.dst = &SS_SRGB;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.resolve.flags == D3D12_DRAW_RESOLVE_SKIP_TRANSFER_FUNCTION);
   CHECK(plan.linear_srgb == false);

   /* 表 26：两端都是 sRGB → 不置位。 */
   req.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.resolve.flags == 0);
   CHECK(plan.linear_srgb == false);

   /* 表 27：无类型资源的图像取族内代表，Format 是 sRGB → 仍然解析、
    * linear_srgb。 */
   req = default_request();
   req.src = &MS_TL;
   req.dst = &SS_TL;
   req.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.resolve.flags == 0);
   CHECK(plan.linear_srgb == true);

   /* 表 28：两端都按线性格式 → 不置位。 */
   req.format = DXGI_FORMAT_R8G8B8A8_UNORM;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.resolve.flags == 0);
   CHECK(plan.linear_srgb == false);
}

/* 用例 29～32：源矩形的换算与三种拒绝。 */
static void
test_src_rect(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   D3D12DDI_RECT rect;
   enum d3d12_resolve_error err;

   /* 表 29：矩形的偏移与大小。 */
   req.mode = D3D12DDI_RESOLVE_MODE_MIN;
   rect.left = 8;
   rect.top = 8;
   rect.right = 40;
   rect.bottom = 24;
   req.src_rect = &rect;
   req.dst_x = 4;
   req.dst_y = 4;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.resolve.src_offset[0] == 8 && plan.resolve.src_offset[1] == 8 &&
         plan.resolve.src_offset[2] == 0);
   CHECK(plan.resolve.dst_offset[0] == 4 && plan.resolve.dst_offset[1] == 4 &&
         plan.resolve.dst_offset[2] == 0);
   CHECK(plan.resolve.extent[0] == 32 && plan.resolve.extent[1] == 16 &&
         plan.resolve.extent[2] == 1);

   /* 表 30：右等于左的空矩形。 */
   req = default_request();
   req.mode = D3D12DDI_RESOLVE_MODE_MIN;
   rect.left = 8;
   rect.top = 8;
   rect.right = 8;
   rect.bottom = 24;
   req.src_rect = &rect;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_SRC_RECT);

   /* 表 31：负坐标。 */
   rect.left = -1;
   rect.top = 0;
   rect.right = 8;
   rect.bottom = 8;
   req.src_rect = &rect;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_SRC_RECT);

   /* 表 32：右超出源 mip。 */
   rect.left = 0;
   rect.top = 0;
   rect.right = 65;
   rect.bottom = 8;
   req.src_rect = &rect;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_SRC_RECT);
}

/* 用例 33～36：whole 的尺寸、目的区间与 mip 的区域。 */
static void
test_dst_range(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   D3D12DDI_RECT rect;
   enum d3d12_resolve_error err;

   /* 表 33：whole 一路两端子资源尺寸不同。 */
   req.dst = &SS_SMALL;
   req.whole = true;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_EXTENT);

   /* 表 34：目的坐标加大小越出目的 mip。 */
   req.whole = false;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_DST_RANGE);

   /* 表 35：目的坐标回绕（按 64 位核对）。 */
   req = default_request();
   req.mode = D3D12DDI_RESOLVE_MODE_MIN;
   rect.left = 0;
   rect.top = 0;
   rect.right = 16;
   rect.bottom = 16;
   req.src_rect = &rect;
   req.dst_x = 0xFFFFFFF0;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_DST_RANGE);

   /* 表 36：目的子资源是 mip 1、层 1，区域落在 32×32 之内。 */
   req = default_request();
   req.dst = &SS_ARR;
   req.dst_subresource = 3;
   req.mode = D3D12DDI_RESOLVE_MODE_MIN;
   rect.left = 0;
   rect.top = 0;
   rect.right = 32;
   rect.bottom = 32;
   req.src_rect = &rect;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.resolve.dst_mip_level == 1);
   CHECK(plan.resolve.dst_base_array_layer == 1);
   CHECK(plan.resolve.src_offset[0] == 0 && plan.resolve.src_offset[1] == 0 &&
         plan.resolve.src_offset[2] == 0);
   CHECK(plan.resolve.dst_offset[0] == 0 && plan.resolve.dst_offset[1] == 0 &&
         plan.resolve.dst_offset[2] == 0);
   CHECK(plan.resolve.extent[0] == 32 && plan.resolve.extent[1] == 32 &&
         plan.resolve.extent[2] == 1);
}

/* 用例 37～39：DECOMPRESS 的拷贝与原地两路。 */
static void
test_decompress(void)
{
   struct d3d12_resolve_request req = default_request();
   struct d3d12_resolve_plan plan;
   D3D12DDI_RECT rect;
   enum d3d12_resolve_error err;

   /* 表 37：两份描述、same_resource 假 → 按图像拷贝。 */
   req.src = &MS;
   req.dst = &MS_2;
   req.mode = D3D12DDI_RESOLVE_MODE_DECOMPRESS;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_COPY);
   CHECK(plan.copy.src_aspects == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(plan.copy.dst_aspects == D3D12_IMAGE_ASPECT_COLOR);
   CHECK(plan.copy.src_layer_count == 1);
   CHECK(plan.copy.dst_layer_count == 1);
   CHECK(plan.copy.src_offset[0] == 0 && plan.copy.src_offset[1] == 0 &&
         plan.copy.src_offset[2] == 0);
   CHECK(plan.copy.dst_offset[0] == 0 && plan.copy.dst_offset[1] == 0 &&
         plan.copy.dst_offset[2] == 0);
   CHECK(plan.copy.extent[0] == 64 && plan.copy.extent[1] == 64 &&
         plan.copy.extent[2] == 1);

   /* 表 38：同一资源对象的同一子资源、起点相等 → 原地，什么也不录。 */
   req.same_resource = true;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_NOTHING);

   /* 表 39：源矩形起点不等于目的坐标 → 拷贝。 */
   rect.left = 0;
   rect.top = 0;
   rect.right = 32;
   rect.bottom = 32;
   req.src_rect = &rect;
   req.dst_x = 32;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_COPY);
   CHECK(plan.copy.src_offset[0] == 0 && plan.copy.src_offset[1] == 0 &&
         plan.copy.src_offset[2] == 0);
   CHECK(plan.copy.dst_offset[0] == 32 && plan.copy.dst_offset[1] == 0 &&
         plan.copy.dst_offset[2] == 0);
   CHECK(plan.copy.extent[0] == 32 && plan.copy.extent[1] == 32 &&
         plan.copy.extent[2] == 1);
}

/* 采样器反馈的转码：合法三组（方式 4 编 MinMip 到纹理、方式 5 解 MinMip 到
 * 缓冲、方式 5 解 MipRegionUsed 的整个资源）与拒绝三组（不透明一方不是反馈图、
 * 转码纹理的 mip 数不符、另一端没有 ALLOW_UNORDERED_ACCESS）。 */
static void
test_feedback_transcode(void)
{
   struct d3d12_resolve_request req;
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;

   /* 合法 1：MinMip 编码，源是 32×32 的 R8_UINT mip 0，子资源 0（层 0）。 */
   memset(&req, 0, sizeof(req));
   req.src = &R8_MIN;
   req.src_subresource = 0;
   req.dst = &FB_MIN;
   req.dst_subresource = 0;
   req.format = DXGI_FORMAT_R8_UINT;
   req.mode = D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_FEEDBACK);
   CHECK(!plan.feedback.decode && plan.feedback.min_mip &&
         !plan.feedback.buffer && !plan.feedback.all);
   CHECK(plan.feedback.layer == 0 && plan.feedback.mip == 0);
   CHECK(plan.feedback.passes == 1);
   CHECK(plan.feedback.width == 32 && plan.feedback.height == 32);
   CHECK(plan.feedback.src_x == 0 && plan.feedback.src_y == 0);
   CHECK(plan.feedback.dst_x == 0 && plan.feedback.dst_y == 0);
   CHECK(!plan.feedback.has_rect);

   /* 合法 2：MinMip 解码到缓冲，缓冲按字节计的尺寸等于解码纹素数 32×32。 */
   memset(&req, 0, sizeof(req));
   req.src = &FB_MIN_BUF;
   req.src_subresource = 0;
   req.dst = &BUFFER_MIN;
   req.dst_subresource = 0;
   req.format = DXGI_FORMAT_UNKNOWN;
   req.mode = D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_FEEDBACK);
   CHECK(plan.feedback.decode && plan.feedback.min_mip &&
         plan.feedback.buffer && !plan.feedback.all);
   CHECK(plan.feedback.layer == 0 && plan.feedback.mip == 0);
   CHECK(plan.feedback.passes == 1);

   /* 合法 3：MipRegionUsed 的整个资源，7 级 × 2 层 = 14 趟，首趟 16×16。 */
   memset(&req, 0, sizeof(req));
   req.src = &FB_MR;
   req.src_subresource = UINT32_MAX;
   req.dst = &R8_MR;
   req.dst_subresource = UINT32_MAX;
   req.format = DXGI_FORMAT_R8_UINT;
   req.mode = D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_FEEDBACK);
   CHECK(plan.feedback.decode && !plan.feedback.min_mip &&
         !plan.feedback.buffer && plan.feedback.all);
   CHECK(plan.feedback.passes == 14);
   CHECK(plan.feedback.width == 16 && plan.feedback.height == 16);

   /* 拒绝 1：方式 4 的目的（不是反馈图）按 Format 拒绝。 */
   memset(&req, 0, sizeof(req));
   req.src = &R8_MIN;
   req.src_subresource = 0;
   req.dst = &R8_MIN;
   req.dst_subresource = 0;
   req.format = DXGI_FORMAT_R8_UINT;
   req.mode = D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_FEEDBACK);
   CHECK(strcmp(plan.feedback_error.field, "Format") == 0);
   CHECK(plan.feedback_error.value == (unsigned)DXGI_FORMAT_R8_UINT);

   /* 拒绝 2：MipRegionUsed 的转码纹理 mip 数要等于配对纹理的 mip 数。 */
   memset(&req, 0, sizeof(req));
   req.src = &FB_MR;
   req.src_subresource = UINT32_MAX;
   req.dst = &R8_WRONG_MIPS;
   req.dst_subresource = UINT32_MAX;
   req.format = DXGI_FORMAT_R8_UINT;
   req.mode = D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_FEEDBACK);
   CHECK(strcmp(plan.feedback_error.field, "MipLevels") == 0);
   CHECK(plan.feedback_error.value == 1);

   /* 拒绝 3：转码纹理须带 ALLOW_UNORDERED_ACCESS（计算着色器写存储视图）。 */
   memset(&req, 0, sizeof(req));
   req.src = &R8_NO_UAV;
   req.src_subresource = 0;
   req.dst = &FB_MIN;
   req.dst_subresource = 0;
   req.format = DXGI_FORMAT_R8_UINT;
   req.mode = D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_FEEDBACK);
   CHECK(strcmp(plan.feedback_error.field, "Flags") == 0);
   CHECK(plan.feedback_error.value == 0);
}

/* 转码纹理较细的级比该级解码尺寸小时只转码两者都有的部分。输入取开发板探针的
 * 反馈图：格式 190、100×100、7 级、2 层、区域 8×8×1、Flags=0x98；转码纹理
 * R8_UINT 13×13、7 级、2 层、带 UAV。第 1 级第 0 层（子资源 1）解码宽 7，转码
 * 纹理该级宽 6：计划的宽高是 6×6；解码时目的是转码纹理，DstX=1 加宽 6 超出该级
 * 宽 6，按 DstX 拒绝。整个资源的首趟仍是 0 级的 13×13，共 14 趟。
 * MipRegionUsed 两端子资源号不同时各按自己的级与层：解码反馈图子资源 1（第 0 层
 * 第 1 级，解码 7）到转码纹理子资源 9（第 1 层第 2 级，宽 3），宽高 3×3；编码
 * 转码纹理子资源 7（第 1 层第 0 级，宽 13）到反馈图子资源 2（第 0 层第 2 级，
 * 解码 4），宽高 4×4，目的是反馈图，DstX=1 加宽 4 超出解码宽 4，按 DstX 拒绝。
 * 解码到纹理时目的界限是纹理那一级的尺寸：反馈图子资源 2（解码 4）解码到转码
 * 纹理子资源 7（第 0 级宽 13），宽高 4×4，DstX=5 实写 5～8 收下，DstX=10 实写
 * 10～13 超出宽 13，按 DstX 拒绝。带矩形时本趟宽高取矩形：编码从转码纹理子资源 7
 * 取 {9,0,13,4} 写到反馈图子资源 2，宽高 4×4，DstX=1 拒绝；解码从反馈图子资源 7
 * 取 {10,0,13,3} 写到转码纹理子资源 9（第 2 级宽 3），宽高 3×3，DstX=1 拒绝。 */
static void
test_feedback_transcode_coverage(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 fb =
      feedback_tex(DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE, 100,
                   100, 7, 2, 8, 8);
   D3D12DDIARG_CREATERESOURCE_0109 r8 =
      tex(DXGI_FORMAT_R8_UINT, 13, 13, 7, 2, 1, UAV_FLAG);
   struct d3d12_resolve_request req;
   struct d3d12_resolve_plan plan;
   enum d3d12_resolve_error err;

   fb.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x98u;
   memset(&req, 0, sizeof(req));
   req.src = &fb;
   req.src_subresource = 1;
   req.dst = &r8;
   req.dst_subresource = 1;
   req.format = DXGI_FORMAT_R8_UINT;
   req.mode = D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.path == D3D12_RESOLVE_PATH_FEEDBACK);
   CHECK(plan.feedback.mip == 1 && plan.feedback.layer == 0);
   CHECK(plan.feedback.passes == 1);
   CHECK(plan.feedback.width == 6 && plan.feedback.height == 6);

   req.dst_x = 1;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_DST_RANGE);
   CHECK(strcmp(plan.feedback_error.field, "DstX") == 0);
   CHECK(plan.feedback_error.value == 1);

   req.dst_x = 0;
   req.src_subresource = UINT32_MAX;
   req.dst_subresource = UINT32_MAX;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.feedback.all && plan.feedback.passes == 14);
   CHECK(plan.feedback.width == 13 && plan.feedback.height == 13);

   req.src_subresource = 1;
   req.dst_subresource = 9;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.feedback.mip == 1 && plan.feedback.layer == 0);
   CHECK(plan.feedback.other_mip == 2 && plan.feedback.other_layer == 1);
   CHECK(plan.feedback.passes == 1);
   CHECK(plan.feedback.width == 3 && plan.feedback.height == 3);

   memset(&req, 0, sizeof(req));
   req.src = &r8;
   req.src_subresource = 7;
   req.dst = &fb;
   req.dst_subresource = 2;
   req.format = DXGI_FORMAT_R8_UINT;
   req.mode = D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.feedback.mip == 2 && plan.feedback.layer == 0);
   CHECK(plan.feedback.other_mip == 0 && plan.feedback.other_layer == 1);
   CHECK(plan.feedback.width == 4 && plan.feedback.height == 4);
   req.dst_x = 1;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_DST_RANGE);
   CHECK(strcmp(plan.feedback_error.field, "DstX") == 0);

   /* 解码 2 到 7：目的界限是转码纹理第 0 级的宽 13。 */
   memset(&req, 0, sizeof(req));
   req.src = &fb;
   req.src_subresource = 2;
   req.dst = &r8;
   req.dst_subresource = 7;
   req.format = DXGI_FORMAT_R8_UINT;
   req.mode = D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073;
   req.dst_x = 5;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_OK);
   CHECK(plan.feedback.mip == 2 && plan.feedback.other_mip == 0 &&
         plan.feedback.other_layer == 1);
   CHECK(plan.feedback.width == 4 && plan.feedback.height == 4);
   CHECK(plan.feedback.dst_x == 5);
   req.dst_x = 10;
   err = d3d12_resolve_plan_make(&req, &plan);
   CHECK(err == D3D12_RESOLVE_ERR_DST_RANGE);
   CHECK(strcmp(plan.feedback_error.field, "DstX") == 0);
   CHECK(plan.feedback_error.value == 10);

   /* 带矩形的编码 7 到 2：源矩形按转码纹理第 0 级（宽 13）限制。 */
   {
      D3D12DDI_RECT rect = {9, 0, 13, 4};

      memset(&req, 0, sizeof(req));
      req.src = &r8;
      req.src_subresource = 7;
      req.dst = &fb;
      req.dst_subresource = 2;
      req.src_rect = &rect;
      req.format = DXGI_FORMAT_R8_UINT;
      req.mode = D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073;
      err = d3d12_resolve_plan_make(&req, &plan);
      CHECK(err == D3D12_RESOLVE_OK);
      CHECK(plan.feedback.has_rect && plan.feedback.src_x == 9 &&
            plan.feedback.src_y == 0);
      CHECK(plan.feedback.width == 4 && plan.feedback.height == 4);
      req.dst_x = 1;
      err = d3d12_resolve_plan_make(&req, &plan);
      CHECK(err == D3D12_RESOLVE_ERR_DST_RANGE);
      CHECK(strcmp(plan.feedback_error.field, "DstX") == 0);

      /* 带矩形的解码 7 到 9：源矩形按反馈图第 0 级（解码 13）限制。 */
      rect.left = 10;
      rect.right = 13;
      rect.bottom = 3;
      memset(&req, 0, sizeof(req));
      req.src = &fb;
      req.src_subresource = 7;
      req.dst = &r8;
      req.dst_subresource = 9;
      req.src_rect = &rect;
      req.format = DXGI_FORMAT_R8_UINT;
      req.mode = D3D12DDI_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK_0073;
      err = d3d12_resolve_plan_make(&req, &plan);
      CHECK(err == D3D12_RESOLVE_OK);
      CHECK(plan.feedback.mip == 0 && plan.feedback.layer == 1);
      CHECK(plan.feedback.other_mip == 2 && plan.feedback.other_layer == 1);
      CHECK(plan.feedback.width == 3 && plan.feedback.height == 3);
      req.dst_x = 1;
      err = d3d12_resolve_plan_make(&req, &plan);
      CHECK(err == D3D12_RESOLVE_ERR_DST_RANGE);
      CHECK(strcmp(plan.feedback_error.field, "DstX") == 0);
   }
}

/* 用例 40、41：拒绝原因短句逐个核对。 */
static void
test_error_names(void)
{
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_OK), "ok") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_MODE),
                "resolve mode out of range") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_FEEDBACK),
                "sampler feedback transcode") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_DIMENSION),
                "resolve dimension") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_SUBRESOURCE),
                "resolve subresource") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_PLANE),
                "resolve plane mismatch") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_SAMPLES),
                "resolve sample count") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_FORMAT),
                "resolve format") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_FORMAT_FAMILY),
                "resolve format family") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_INTEGER_AVERAGE),
                "resolve integer average") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_SRC_RECT),
                "resolve source rect") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_EXTENT),
                "resolve extent mismatch") == 0);
   CHECK(strcmp(d3d12_resolve_error_name(D3D12_RESOLVE_ERR_DST_RANGE),
                "resolve destination range") == 0);
   CHECK(strcmp(d3d12_resolve_error_name((enum d3d12_resolve_error)99),
                "unknown") == 0);
}

int
main(void)
{
   MS = tex(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, 4, RT_FLAG);
   SS = tex(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, 1, RT_FLAG);
   SS_SMALL = tex(DXGI_FORMAT_R8G8B8A8_UNORM, 32, 32, 1, 1, 1, RT_FLAG);
   SS_ARR = tex(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 2, 3, 1, RT_FLAG);
   MS_2 = MS;
   MS_SRGB = tex(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 64, 64, 1, 1, 4, RT_FLAG);
   SS_SRGB = tex(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 64, 64, 1, 1, 1, RT_FLAG);
   MS_TL = tex(DXGI_FORMAT_R8G8B8A8_TYPELESS, 64, 64, 1, 1, 4, RT_FLAG);
   SS_TL = tex(DXGI_FORMAT_R8G8B8A8_TYPELESS, 64, 64, 1, 1, 1, RT_FLAG);
   MS_BGRA = tex(DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, 1, 1, 4, RT_FLAG);
   MS_UINT = tex(DXGI_FORMAT_R32_UINT, 64, 64, 1, 1, 4, RT_FLAG);
   SS_UINT = tex(DXGI_FORMAT_R32_UINT, 64, 64, 1, 1, 1, RT_FLAG);
   MS_DS = tex(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 1, 4, DS_FLAG);
   SS_DS = tex(DXGI_FORMAT_D24_UNORM_S8_UINT, 64, 64, 1, 1, 1, DS_FLAG);
   /* TEX3D 是 MS 改成三维纹理（表 8）。 */
   TEX3D = MS;
   TEX3D.ResourceType = D3D12DDI_RT_TEXTURE3D;
   /* 转码的两组描述取自 d3d12_feedback_rules_test.c 的真实形状。 */
   FB_MIN = feedback_tex((DXGI_FORMAT)FB_MIN_MIP, 256, 256, 9, 1, 8, 8);
   FB_MIN_BUF = FB_MIN;
   R8_MIN = tex(DXGI_FORMAT_R8_UINT, 32, 32, 1, 1, 1, UAV_FLAG);
   BUFFER_MIN = transcode_buffer(32 * 32);
   FB_MR = feedback_tex((DXGI_FORMAT)FB_MIP_USED, 64, 64, 7, 2, 4, 4);
   R8_MR = tex(DXGI_FORMAT_R8_UINT, 16, 16, 7, 2, 1, UAV_FLAG);
   R8_NO_UAV = tex(DXGI_FORMAT_R8_UINT, 32, 32, 1, 1, 1, 0);
   R8_WRONG_MIPS = tex(DXGI_FORMAT_R8_UINT, 32, 32, 1, 2, 1, UAV_FLAG);

   test_modes();
   test_mode_rejects();
   test_subresource_rejects();
   test_sample_rejects();
   test_format_rejects();
   test_integer_and_planes();
   test_srgb();
   test_src_rect();
   test_dst_range();
   test_decompress();
   test_feedback_transcode();
   test_feedback_transcode_coverage();
   test_error_names();

   printf("d3d12_resolve_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
