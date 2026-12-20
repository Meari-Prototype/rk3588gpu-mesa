/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 纹理描述校验、子资源个数与最细一级 mip 字节数的单测（meson test，套件
 * d3d12，名称按被测模块的文档号；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_texture_rules.h（header-only，不建设备）。用例与模块
 * 文档 docs/d3d12/textures/texture-resources/design.md 的规则逐条对应：
 *   1. 描述的逐字段校验与每次拒绝的字段名、原值、原因与 HRESULT：
 *      ResourceType、Width、Height、DepthOrArraySize、MipLevels、Layout、
 *      Flags、CreateAtVirtualAddress。
 *   2. 三种维度各取上限与上限加一；MipLevels 取完整链与完整链加一。
 *   3. 标志逐位与组合：跨适配器、视频、受保护内容与加速结构各自拒绝；采样器
 *      反馈的两种不透明格式与带这一位的普通格式交给 d3d12_feedback_rules.h
 *      （组 13 逐个核对格式、采样数、布局、标志与 mip 区域）；深度模板与渲染
 *      目标、UAV、SIMULTANEOUS_ACCESS、三维的组合拒绝；未知位拒绝。
 *   4. Format 不在本校验核对：UNKNOWN、无类型、深度、116、191、192 与
 *      0xFFFFFFFF 都收下，能力在建资源入口核对。
 *   5. SampleDesc 在本校验不核对（多重采样规则另核）：Count 0～33 与
 *      Quality 的四个取值都收下。
 *   6. 多重采样的采样数与质量档（d3d12_texture_rules_sample_desc_valid）：
 *      采样数 0、1、2、3、4、8、16、32、33 与掩码 0x1F、0x1D；质量 0、1、
 *      0xFFFFFFFE、0xFFFFFFFF；一维、三维、带 mip、数组与深度格式 4 采样；
 *      4 倍 8×8 的 R32_UINT UAV（采样数逐个输入 1、2、4、8、16 与 3，各按掩码
 *      判定，兼带 ALLOW_DEPTH_STENCIL 的组合拒绝）；质量档归出的采样样式。
 *   7. 子资源个数：mip × 层 × 平面按 64 位算；三维的层数为 1；MipLevels
 *      为 0 按完整链；平面数两个带模板的深度族为 2、平面视频格式为 0。
 *   8. 最细一级 mip 的字节数：整块向上取整乘块字节；压缩族按 4×4 与
 *      8/16 字节；没有资源格式与平面视频格式回答 0。
 *   9. 大小上限：超过 32 位大小字段按 E_OUTOFMEMORY 拒绝并写出字节数。
 *  10. 视频平面格式（NV12、P010）的描述限制：只收二维、1 级 mip、单采样、偶宽高、
 *      UNDEFINED 或 ROW_MAJOR 布局与不带深度模板位；渲染目标与 UAV 位收下。
 *  11. 两个只供参考的标志：解码只供参考收 NV12 与 P010，编码只供参考只收
 *      NV12；两者都不收渲染目标、UAV 与 SIMULTANEOUS_ACCESS，两个标志不同
 *      时给。
 *  12. 两个查找表资源标志（1DLUT_ONLY、3DLUT_ONLY）：一维表是 TEXTURE1D，
 *      三维表是 TEXTURE3D 且三边相等、边长取 17、33、45、65 之一；维度不成立
 *      时字段写 Dimension；USE_TIGHT_ALIGNMENT（0x8000）是已知位，按普通纹理
 *      收下。
 *  13. 采样器反馈图（格式 189、190 或带 SAMPLER_FEEDBACK 位的描述）：两种格式
 *      各收一例（含 Depth 0 与 1、数组 2、区域 8×4）；尺寸与区域按
 *      d3d12_feedback_padded_extent() 的填充公式推出（256×256 区域 8×8、100×100
 *      区域 8×8、8×8 区域 4×4、64×16 区域 8×4）。拒绝：区域 2×4（宽小于 4）、6×8（不是
 *      2 的幂）、256×4 与 64×64（超过一半）、Depth 2、全 0；R8_UINT 带这一位
 *      （格式不是两种不透明格式）；带 ALLOW_RENDER_TARGET；采样数 4；三维与一维
 *      描述；缺 UAV 位、缺 SAMPLER_FEEDBACK 位；布局 ROW_MAJOR（反馈图要求
 *      UNKNOWN）与保留资源的 64 KiB 平铺布局（保留资源由平铺模块建，本驱动
 *      尚无那一条入口，64 KiB 布局在此按普通纹理的布局规则拒绝）；跨适配器
 *      共享照其余纹理拒绝。
 *
 * 输入说明：限制：纹理入口尚无实收参数，没有开发板实测的纹理描述。
 * 枚举按头文件的取值边界与"未定/未指定"取值输入；Format 的无类型与深度
 * 取值按 dxgiformat.h 逐个输入；维度上限取 d3d12.h 的常量（16384、2048）。
 * 两个查找表标志与四个边长取自 WDK 28000 头与查找表规范，开发板上同样未观测
 * 到（现装的运行时不启用查找表）。
 * 文档：D12-TEX-TRES
 */

#include "d3d12_texture_rules.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 本头文件的常量与头文件里枚举的取值。数值不对时先在这里失败。 */
_Static_assert(D3D12_TEXTURE_MAX_DIMENSION_1D == 16384,
               "the 1D dimension limit is 16384");
_Static_assert(D3D12_TEXTURE_MAX_DIMENSION_2D == 16384,
               "the 2D dimension limit is 16384");
_Static_assert(D3D12_TEXTURE_MAX_DIMENSION_3D == 2048,
               "the 3D dimension limit is 2048");
_Static_assert(D3D12_TEXTURE_MAX_ARRAY_SIZE == 2048,
               "the array size limit is 2048");
_Static_assert(D3D12_TEXTURE_MAX_SIZE == 0xFFFFFFFFull,
               "the texture size limit is UINT32_MAX");
_Static_assert((unsigned)D3D12DDI_RT_BUFFER == 1,
               "the buffer resource type is 1");
_Static_assert((unsigned)D3D12DDI_RT_TEXTURE1D == 2,
               "the 1D texture resource type is 2");
_Static_assert((unsigned)D3D12DDI_RT_TEXTURE2D == 3,
               "the 2D texture resource type is 3");
_Static_assert((unsigned)D3D12DDI_RT_TEXTURE3D == 4,
               "the 3D texture resource type is 4");
_Static_assert((unsigned)D3D12DDI_TL_UNDEFINED == 0,
               "UNDEFINED is the first texture layout");
_Static_assert((unsigned)D3D12DDI_TL_ROW_MAJOR == 1,
               "ROW_MAJOR is the second texture layout");
_Static_assert((unsigned)D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE == 2,
               "the first 64 KiB layout is 2");
_Static_assert((unsigned)D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE == 3,
               "the second 64 KiB layout is 3");
_Static_assert((unsigned)D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0 == 0x100,
               "the device-dependent layout is 0x100");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_NONE == 0,
               "the empty resource flag set is 0");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET == 0x1,
               "the render target flag is 0x1");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL == 0x2,
               "the depth stencil flag is 0x2");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER == 0x4,
               "the cross adapter flag is 0x4");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS == 0x8,
               "the simultaneous access flag is 0x8");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE == 0x10,
               "the shader resource flag is 0x10");
_Static_assert(D3D12_TEXTURE_FLAGS_KNOWN == 0x1FFFF,
               "the known resource flags are 0x1FFFF");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK == 0x800,
               "the sampler feedback flag is 0x800");
_Static_assert((unsigned)DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE == 189,
               "SAMPLER_FEEDBACK_MIN_MIP_OPAQUE is 189");
_Static_assert((unsigned)DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE ==
                  190,
               "SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE is 190");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY ==
                  0x4000,
               "the video process 3DLUT flag is 0x4000");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT ==
                  0x8000,
               "the tight-alignment flag is 0x8000, a known texture flag");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY ==
                  0x10000,
               "the video process 1DLUT flag is 0x10000");
_Static_assert((unsigned)DXGI_FORMAT_D32_FLOAT_S8X24_UINT == 20,
               "the first depth format is 20");
_Static_assert((unsigned)DXGI_FORMAT_D32_FLOAT == 40,
               "D32_FLOAT is 40");
_Static_assert((unsigned)DXGI_FORMAT_D24_UNORM_S8_UINT == 45,
               "D24_UNORM_S8_UINT is 45");
_Static_assert((unsigned)DXGI_FORMAT_D16_UNORM == 55,
               "D16_UNORM is 55");
_Static_assert((unsigned)DXGI_FORMAT_BC1_TYPELESS == 70,
               "BC1_TYPELESS is 70");
_Static_assert((unsigned)DXGI_FORMAT_B8G8R8X8_UNORM == 88,
               "B8G8R8X8_UNORM is 88");
_Static_assert((unsigned)DXGI_FORMAT_B8G8R8X8_TYPELESS == 92,
               "B8G8R8X8_TYPELESS is 92");
_Static_assert((unsigned)DXGI_FORMAT_BC6H_TYPELESS == 94,
               "BC6H_TYPELESS is 94");
_Static_assert((unsigned)DXGI_FORMAT_BC7_TYPELESS == 97,
               "BC7_TYPELESS is 97");
_Static_assert((unsigned)DXGI_FORMAT_A4B4G4R4_UNORM == 191,
               "the last named format is 191");
_Static_assert((unsigned)DXGI_FORMAT_FORCE_UINT == 0xFFFFFFFFu,
               "FORCE_UINT is 0xFFFFFFFF");
_Static_assert(D3D12_TEXTURE_SAMPLE_COUNT_1 == 0x1,
               "the 1-sample mask bit is 0x1");
_Static_assert(D3D12_TEXTURE_SAMPLE_COUNT_2 == 0x2,
               "the 2-sample mask bit is 0x2");
_Static_assert(D3D12_TEXTURE_SAMPLE_COUNT_4 == 0x4,
               "the 4-sample mask bit is 0x4");
_Static_assert(D3D12_TEXTURE_SAMPLE_COUNT_8 == 0x8,
               "the 8-sample mask bit is 0x8");
_Static_assert(D3D12_TEXTURE_SAMPLE_COUNT_16 == 0x10,
               "the 16-sample mask bit is 0x10");
_Static_assert(D3D12_TEXTURE_SAMPLE_COUNT_MAX == 16,
               "the largest sample count is 16");
_Static_assert(D3D12_TEXTURE_SAMPLE_QUALITY_DEFAULT == 0,
               "the default quality is 0");
_Static_assert(D3D12_TEXTURE_SAMPLE_QUALITY_STANDARD == 0xFFFFFFFFu,
               "the standard pattern is 0xFFFFFFFF");
_Static_assert(D3D12_TEXTURE_SAMPLE_QUALITY_CENTERED == 0xFFFFFFFEu,
               "the centered pattern is 0xFFFFFFFE");
_Static_assert(D3D12_TEXTURE_SAMPLE_STYLE_STANDARD == 0,
               "the standard sample style is 0");
_Static_assert(D3D12_TEXTURE_SAMPLE_STYLE_CENTERED == 1,
               "the centered sample style is 1");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 构造一个全部字段都合法的二维纹理描述，再按参数替换。 */
static D3D12DDIARG_CREATERESOURCE_0109
make_texture_desc(D3D12DDI_RESOURCE_TYPE type, uint64_t width, unsigned height,
                  unsigned depth_or_layers, unsigned mips, DXGI_FORMAT format)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = type;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = (UINT16)depth_or_layers;
   desc.MipLevels = (UINT16)mips;
   desc.Format = format;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   desc.CreateAtVirtualAddress = 0;
   return desc;
}

static void
check_accept(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   struct d3d12_texture_rules_error err = {"unchanged", 0x1234, "unchanged",
                                           (HRESULT)0xDEADBEEF};

   CHECK(d3d12_texture_rules_desc_valid(desc, &err) == 1);
   CHECK(strcmp(err.field, "unchanged") == 0);
   CHECK(err.value == 0x1234);
   CHECK(strcmp(err.reason, "unchanged") == 0);
   CHECK(err.hr == (HRESULT)0xDEADBEEF);
}

/* 拒绝的用例：字段、原值、原因与给出的 HRESULT 都核对。 */
static void
check_reject_hr(const D3D12DDIARG_CREATERESOURCE_0109 *desc, const char *field,
                unsigned long long value, const char *reason, HRESULT hr)
{
   struct d3d12_texture_rules_error err = {"", 0, "", 0};

   CHECK(d3d12_texture_rules_desc_valid(desc, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, field) == 0);
   CHECK(err.value == value);
   CHECK(err.reason != NULL && strcmp(err.reason, reason) == 0);
   CHECK(err.hr == hr);
}

/* 拒绝的用例：HRESULT 固定为 E_INVALIDARG。 */
static void
check_reject(const D3D12DDIARG_CREATERESOURCE_0109 *desc, const char *field,
             unsigned long long value, const char *reason)
{
   check_reject_hr(desc, field, value, reason, E_INVALIDARG);
}

/* 多重采样校验收下的用例：err 不被改动。 */
static void
check_sample_accept(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                    unsigned sample_counts)
{
   struct d3d12_texture_rules_error err = {"unchanged", 0x1234, "unchanged",
                                           (HRESULT)0xDEADBEEF};

   CHECK(d3d12_texture_rules_sample_desc_valid(desc, sample_counts, &err) == 1);
   CHECK(strcmp(err.field, "unchanged") == 0);
   CHECK(err.value == 0x1234);
   CHECK(strcmp(err.reason, "unchanged") == 0);
   CHECK(err.hr == (HRESULT)0xDEADBEEF);
}

/* 多重采样校验拒绝的用例：字段、原值、原因与 HRESULT 都核对。 */
static void
check_sample_reject(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                    unsigned sample_counts, const char *field,
                    unsigned long long value, const char *reason)
{
   struct d3d12_texture_rules_error err = {"", 0, "", 0};

   CHECK(d3d12_texture_rules_sample_desc_valid(desc, sample_counts, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, field) == 0);
   CHECK(err.value == value);
   CHECK(err.reason != NULL && strcmp(err.reason, reason) == 0);
   CHECK(err.hr == E_INVALIDARG);
}

/* 组 1：合法描述逐项收下。三种维度的上限取值、完整链级数、两种布局、已知
 * 标志位与组合、无类型与深度格式（带深度模板标志）、err 不被改动。 */
static void
case_desc_accept(void)
{
   static const unsigned counts[] = {0, 1, 2, 3, 4, 8, 16, 32, 33, 0xFFFFFFFFu};
   static const unsigned qualities[] = {0, 1, 0xFFFFFFFEu, 0xFFFFFFFFu};
   static const unsigned barriers[] = {
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED,
      D3D12DDI_BARRIER_LAYOUT_COMMON,
      D3D12DDI_BARRIER_LAYOUT_GENERIC_READ,
      D3D12DDI_BARRIER_LAYOUT_UNORDERED_ACCESS,
   };
   /* dxgiformat.h 里的无类型取值，按枚举顺序；两个带模板深度族的成员
    * 不在此列，经组 5 的块字节数输入。 */
   static const DXGI_FORMAT typeless[] = {
      DXGI_FORMAT_R32G32B32A32_TYPELESS,
      DXGI_FORMAT_R32G32B32_TYPELESS,
      DXGI_FORMAT_R16G16B16A16_TYPELESS,
      DXGI_FORMAT_R32G32_TYPELESS,
      DXGI_FORMAT_R32G8X24_TYPELESS,
      DXGI_FORMAT_R10G10B10A2_TYPELESS,
      DXGI_FORMAT_R8G8B8A8_TYPELESS,
      DXGI_FORMAT_R16G16_TYPELESS,
      DXGI_FORMAT_R32_TYPELESS,
      DXGI_FORMAT_R24G8_TYPELESS,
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
      DXGI_FORMAT_BC7_TYPELESS,
   };
   static const DXGI_FORMAT depths[] = {
      DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
      DXGI_FORMAT_D32_FLOAT,
      DXGI_FORMAT_D24_UNORM_S8_UINT,
      DXGI_FORMAT_D16_UNORM,
   };
   /* Format 不在本校验核对：UNKNOWN、表内空档、A4B4G4R4_UNORM 与超出表长
    * 的数。 */
   static const DXGI_FORMAT unchecked_formats[] = {
      DXGI_FORMAT_UNKNOWN,
      (DXGI_FORMAT)116,
      DXGI_FORMAT_A4B4G4R4_UNORM,
      (DXGI_FORMAT)192,
      DXGI_FORMAT_FORCE_UINT,
   };
   static const unsigned accept_flags[] = {
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
      D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS,
      D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
      D3D12DDI_RESOURCE_FLAG_0041_ONLY_NON_RT_DS_TEXTURE_PLACEMENT,
      D3D12DDI_RESOURCE_FLAG_0041_ONLY_RT_DS_TEXTURE_PLACEMENT,
      D3D12DDI_RESOURCE_FLAG_0041_4MB_ALIGNED,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
         D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
         D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
         D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
         D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
         D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
         D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT,
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
         D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
   };
   D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT row_major;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned i;

   /* 三种维度各取上限：一维与二维 16384、三维三边 2048、数组 2048。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16384, 1, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16384, 1, 2048, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 2048, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 2048, 2048, 2048, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);

   /* MipLevels 为 0 按完整链收下；给出的级数等于完整链也收下。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, 15,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 2048, 2048, 2048, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 2048, 2048, 2048, 12,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16384, 1, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_accept(&desc);

   /* 布局收 UNDEFINED 与 ROW_MAJOR；行主序的约束指针不参与校验。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.pRowMajorLayout = &row_major;
   check_accept(&desc);

   /* 已知标志位与组合逐个收下；三维带 RT 与 UAV 也收下（建图像参数里换成
    * 2D 数组兼容位）。 */
   for (i = 0; i < sizeof(accept_flags) / sizeof(accept_flags[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               DXGI_FORMAT_R8G8B8A8_UNORM);
      desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)accept_flags[i];
      check_accept(&desc);
   }
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 64, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   check_accept(&desc);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
   check_accept(&desc);

   /* 无类型格式逐个收下；深度格式带深度模板标志收下；R32_TYPELESS 与
    * R24G8_TYPELESS 不带标志也收下（族内有颜色代表）。 */
   for (i = 0; i < sizeof(typeless) / sizeof(typeless[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               typeless[i]);
      check_accept(&desc);
   }
   for (i = 0; i < sizeof(depths) / sizeof(depths[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               depths[i]);
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
      check_accept(&desc);
   }
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R32_TYPELESS);
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R24G8_TYPELESS);
   check_accept(&desc);

   /* Format 不在本校验核对：UNKNOWN、116、192 与 0xFFFFFFFF 都收下。 */
   for (i = 0; i < sizeof(unchecked_formats) / sizeof(unchecked_formats[0]);
        i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               unchecked_formats[i]);
      check_accept(&desc);
   }

   /* SampleDesc 在本校验不核对（多重采样规则另核）：Count 与 Quality 的
    * 边界取值都收下。 */
   for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               DXGI_FORMAT_R8G8B8A8_UNORM);
      desc.SampleDesc.Count = counts[i];
      check_accept(&desc);
   }
   for (i = 0; i < sizeof(qualities) / sizeof(qualities[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               DXGI_FORMAT_R8G8B8A8_UNORM);
      desc.SampleDesc.Quality = qualities[i];
      check_accept(&desc);
   }

   /* InitialBarrierLayout 不参与校验，取值由调用方记一行。 */
   for (i = 0; i < sizeof(barriers) / sizeof(barriers[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                               DXGI_FORMAT_R8G8B8A8_UNORM);
      desc.InitialBarrierLayout = (D3D12DDI_BARRIER_LAYOUT)barriers[i];
      check_accept(&desc);
   }
}

/* 组 2：每次拒绝的字段名、原值、原因与 E_INVALIDARG。 */
static void
case_desc_reject(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   /* 描述指针为空；err 为空时也只回 0。 */
   CHECK(d3d12_texture_rules_desc_valid(NULL, NULL) == 0);
   {
      struct d3d12_texture_rules_error err = {"", 0, "", 0};
      CHECK(d3d12_texture_rules_desc_valid(NULL, &err) == 0);
      CHECK(strcmp(err.field, "desc") == 0);
      CHECK(err.value == 0);
      CHECK(strcmp(err.reason, "is NULL") == 0);
      CHECK(err.hr == E_INVALIDARG);
   }

   /* ResourceType 只收三种纹理；缓冲、表外的 0 与 5 都拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_BUFFER, 65536, 1, 1, 1,
                            DXGI_FORMAT_UNKNOWN);
   check_reject(&desc, "ResourceType", D3D12DDI_RT_BUFFER,
                "is not a texture type");
   desc = make_texture_desc((D3D12DDI_RESOURCE_TYPE)0, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "ResourceType", 0, "is not a texture type");
   desc.ResourceType = (D3D12DDI_RESOURCE_TYPE)5;
   check_reject(&desc, "ResourceType", 5, "is not a texture type");
   desc.ResourceType = (D3D12DDI_RESOURCE_TYPE)0xFFFF;
   check_reject(&desc, "ResourceType", 0xFFFF, "is not a texture type");

   /* 一维：Width 在 1..16384，Height 只为 1。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 0, 1, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Width", 0, "is not in 1..16384");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16385, 1, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Width", 16385, "is not in 1..16384");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 0x100000000ull, 1, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Width", 0x100000000ull, "is not in 1..16384");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16384, 0, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Height", 0, "is not 1");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16384, 2, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Height", 2, "is not 1");

   /* 二维：宽高在 1..16384。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 0, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Width", 0, "is not in 1..16384");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16385, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Width", 16385, "is not in 1..16384");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 0, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Height", 0, "is not in 1..16384");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 16385, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Height", 16385, "is not in 1..16384");

   /* 三维：三边与深度在 1..2048。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 0, 256, 256, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Width", 0, "is not in 1..2048");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 2049, 256, 256, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Width", 2049, "is not in 1..2048");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 2049, 256, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "Height", 2049, "is not in 1..2048");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 0, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "DepthOrArraySize", 0, "depth is not in 1..2048");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 2049, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "DepthOrArraySize", 2049, "depth is not in 1..2048");

   /* 数组层数：一维与二维在 1..2048。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 0, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "DepthOrArraySize", 0, "array size is not in 1..2048");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 2049, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "DepthOrArraySize", 2049,
                "array size is not in 1..2048");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16384, 1, 2049, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "DepthOrArraySize", 2049,
                "array size is not in 1..2048");

   /* MipLevels 超过完整链：二维 16384 的完整链是 15，三维 2048 的是 12，
    * 小纹理按自己的完整链。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, 16,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "MipLevels", 16, "exceeds the full mip chain");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, 0xFFFF,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "MipLevels", 0xFFFF, "exceeds the full mip chain");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 2048, 2048, 2048, 13,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "MipLevels", 13, "exceeds the full mip chain");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16384, 1, 1, 16,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "MipLevels", 16, "exceeds the full mip chain");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 8, 8, 1, 5,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_reject(&desc, "MipLevels", 5, "exceeds the full mip chain");

   /* Layout 收 UNDEFINED 与 ROW_MAJOR；两种 64 KiB 交错、设备相关交错与
    * 表外的数都拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   check_reject(&desc, "Layout", D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE,
                "is a 64 KiB tile swizzle layout");
   desc.Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
   check_reject(&desc, "Layout", D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE,
                "is a 64 KiB tile swizzle layout");
   desc.Layout = D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0;
   check_reject(&desc, "Layout", D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,
                "is a device-dependent swizzle layout");
   desc.Layout = (D3D12DDI_TEXTURE_LAYOUT)4;
   check_reject(&desc, "Layout", 4, "is not UNDEFINED or ROW_MAJOR");
   desc.Layout = (D3D12DDI_TEXTURE_LAYOUT)0xFFFF;
   check_reject(&desc, "Layout", 0xFFFF, "is not UNDEFINED or ROW_MAJOR");

   /* 未知位拒绝：0x20000 以上没有定义的位、0x20000 与已知位的组合都算未知位。
    * 0x4000、0x8000 与 0x10000 已是已知位，它们的用途由组 12 与纹理的紧密对齐
    * 用例核对。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x20000;
   check_reject(&desc, "Flags", 0x20000, "has unknown bits");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x3FFFF;
   check_reject(&desc, "Flags", 0x3FFFF, "has unknown bits");

   /* 跨适配器纹理只在报告了行主序纹理的驱动上出现，本驱动把
    * SupportsRowMajorTexture 报假，按原因拒绝；其余用途位的拒绝各自写出归属。 */
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER;
   check_reject(&desc, "Flags", 0x4,
                "needs SupportsRowMajorTexture, which this driver does not "
                "report: the runtime only hands cross-adapter textures to a "
                "driver that reports it");
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY;
   check_reject(&desc, "Flags", 0x20,
                "the video decode reference-only flag is only supported on "
                "NV12 and P010");
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION;
   check_reject(&desc, "Flags", 0x40,
                "content-protected resources are not supported");
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK;
   check_reject(&desc, "Format", (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM,
                "is not SAMPLER_FEEDBACK_MIN_MIP_OPAQUE or "
                "SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE");
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY;
   check_reject(&desc, "Flags", 0x1000,
                "the video encode reference-only flag is only supported on "
                "NV12");
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE;
   check_reject(&desc, "Flags", 0x2000,
                "raytracing acceleration structures are not supported");

   /* 深度模板的组合：与渲染目标、UAV、SIMULTANEOUS_ACCESS、三维都拒绝。 */
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   check_reject(&desc, "Flags", 0x3,
                "combines ALLOW_RENDER_TARGET and ALLOW_DEPTH_STENCIL");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
   check_reject(&desc, "Flags", 0x82,
                "combines ALLOW_DEPTH_STENCIL and ALLOW_UNORDERED_ACCESS: "
                "resources that enable unordered access cannot also allow "
                "creation of depth stencil views");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
      D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
   check_reject(&desc, "Flags", 0x92,
                "combines ALLOW_DEPTH_STENCIL and ALLOW_UNORDERED_ACCESS: "
                "resources that enable unordered access cannot also allow "
                "creation of depth stencil views");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
      D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS);
   check_reject(&desc, "Flags", 0xA,
                "combines ALLOW_DEPTH_STENCIL and SIMULTANEOUS_ACCESS");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 64, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   check_reject(&desc, "ResourceType", D3D12DDI_RT_TEXTURE3D,
                "with ALLOW_DEPTH_STENCIL is not supported");

   /* CreateAtVirtualAddress 非 0：纹理不能按给定地址建，三种纹理各一遍；原因
    * 短语写明只有堆与缓冲可以。表外的 ResourceType 在更早的 ResourceType 检查
    * 处就拒绝，走不到这一条。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 256, 1, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.CreateAtVirtualAddress = 1;
   check_reject(&desc, "CreateAtVirtualAddress", 1,
                "is not 0 (only heaps and buffers can be created at a given "
                "GPU virtual address)");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.CreateAtVirtualAddress = 0x100000000ull;
   check_reject(&desc, "CreateAtVirtualAddress", 0x100000000ull,
                "is not 0 (only heaps and buffers can be created at a given "
                "GPU virtual address)");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 4, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.CreateAtVirtualAddress = 0x1FFFF0000ull;
   check_reject(&desc, "CreateAtVirtualAddress", 0x1FFFF0000ull,
                "is not 0 (only heaps and buffers can be created at a given "
                "GPU virtual address)");
   /* 表外的 ResourceType：先按 ResourceType 拒绝，原因与取值照旧。 */
   desc = make_texture_desc((D3D12DDI_RESOURCE_TYPE)5, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.CreateAtVirtualAddress = 0x110000000ull;
   check_reject(&desc, "ResourceType", 5, "is not a texture type");

   /* err 为空时拒绝也只回 0。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
   CHECK(d3d12_texture_rules_desc_valid(&desc, NULL) == 0);
}

/* 组 3：完整 mip 链的级数。 */
static void
case_full_mip_count(void)
{
   CHECK(d3d12_texture_rules_full_mip_count(1, 1, 1) == 1);
   CHECK(d3d12_texture_rules_full_mip_count(2, 1, 1) == 2);
   CHECK(d3d12_texture_rules_full_mip_count(3, 1, 1) == 2);
   CHECK(d3d12_texture_rules_full_mip_count(4, 1, 1) == 3);
   CHECK(d3d12_texture_rules_full_mip_count(5, 3, 2) == 3);
   CHECK(d3d12_texture_rules_full_mip_count(8, 8, 1) == 4);
   CHECK(d3d12_texture_rules_full_mip_count(16384, 1, 1) == 15);
   CHECK(d3d12_texture_rules_full_mip_count(1, 16384, 1) == 15);
   CHECK(d3d12_texture_rules_full_mip_count(16384, 16384, 1) == 15);
   CHECK(d3d12_texture_rules_full_mip_count(2048, 2048, 2048) == 12);
   CHECK(d3d12_texture_rules_full_mip_count(16385, 1, 1) == 15);
   CHECK(d3d12_texture_rules_full_mip_count(65536, 1, 1) == 17);
   CHECK(d3d12_texture_rules_full_mip_count(0, 0, 0) == 1);
}

/* 组 4：子资源个数 = mip × 层 × 平面，按 64 位算。 */
static void
case_subresource_count(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   /* MipLevels 为 0 按完整链：二维 16384 是 15 级，三维 2048 是 12 级。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 15);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 2048, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 30720);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16384, 1, 2048, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 30720);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 2048, 2048, 2048, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 12);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 8, 8, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 4);

   /* 三维的层数为 1；给出的 MipLevels 原样相乘。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 512, 512, 512, 10,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 10);

   /* 平面数：两个带模板的深度族为 2。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 2048, 2048, 1, 0,
                            DXGI_FORMAT_D24_UNORM_S8_UINT);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 24);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 3, 2,
                            DXGI_FORMAT_R32G8X24_TYPELESS);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 12);

   /* 压缩格式与数组层。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 6, 4,
                            DXGI_FORMAT_BC1_UNORM);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 24);

   /* 平面视频格式：NV12、P010 两平面，子资源数 = mips × layers × 2；P016 等六个
    * 无法创建资源，回答 0；表外的数按 1 个平面。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 2, 3,
                            DXGI_FORMAT_420_OPAQUE);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 0);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 2, 3,
                            DXGI_FORMAT_NV12);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 12);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 2, 3,
                            (DXGI_FORMAT)116);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 6);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 2, 3,
                            DXGI_FORMAT_FORCE_UINT);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 6);

   /* 64 位相乘不截断：65535 × 65535 × 1 超过 32 位。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 65535, 65535,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 4294836225ull);

   /* 数组层数：三维按 1，其余按 DepthOrArraySize。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 256, 256, 2048, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_layer_count(&desc) == 1);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 7, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_layer_count(&desc) == 7);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 256, 1, 9, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_layer_count(&desc) == 9);
}

/* 组 5：最细一级 mip 的字节数与块的几何。 */
static void
case_mip0_bytes(void)
{
   struct d3d12_texture_rules_block block;
   static const DXGI_FORMAT planar_video[] = {
      DXGI_FORMAT_NV12,
      DXGI_FORMAT_P010,
      DXGI_FORMAT_P016,
      DXGI_FORMAT_420_OPAQUE,
      DXGI_FORMAT_NV11,
      DXGI_FORMAT_P208,
      DXGI_FORMAT_V208,
      DXGI_FORMAT_V408,
   };
   unsigned i;

   /* 非压缩格式：整块向上取整乘块字节。128×128 的 R8G8B8A8 恰好 64 KiB，
    * 多一行就超过。 */
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R8G8B8A8_UNORM, false,
                                        1, 1) == 4);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R8G8B8A8_UNORM, false,
                                        128, 128) == 65536);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R8G8B8A8_UNORM, false,
                                        128, 129) == 66048);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R8G8B8A8_UNORM, false,
                                        16384, 1) == 65536);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R8G8B8A8_UNORM, false,
                                        16384, 16384) == 1073741824ull);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R32G32B32A32_FLOAT, false,
                                        16384, 16384) == 4294967296ull);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R32G32B32_FLOAT, false,
                                        100, 100) == 120000);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R16_UNORM, false,
                                        16, 16) == 512);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R8_UNORM, false,
                                        16, 16) == 256);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_A8_UNORM, false,
                                        16, 16) == 256);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_B4G4R4A4_UNORM, false,
                                        16, 16) == 512);

   /* 压缩族：块 4×4；BC1 与 BC4 一个块 8 字节，其余 16 字节；按整块向上
    * 取整（17×17 是 5×5 个块）。 */
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC1_UNORM, false,
                                        16, 16) == 128);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC1_UNORM, false,
                                        17, 17) == 200);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC1_UNORM, false,
                                        32, 8) == 128);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC1_UNORM, false,
                                        16384, 16384) == 134217728ull);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC1_UNORM_SRGB, false,
                                        16, 16) == 128);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC4_UNORM, false,
                                        16, 16) == 128);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC4_SNORM, false,
                                        16, 16) == 128);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC2_UNORM, false,
                                        16, 16) == 256);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC3_UNORM, false,
                                        16, 16) == 256);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC5_UNORM, false,
                                        16, 16) == 256);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC6H_UF16, false,
                                        16, 16) == 256);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC7_UNORM, false,
                                        16, 16) == 256);

   /* 无类型格式按族内代表回答。R10G10B10A2 族逐像素 4 字节，没有 4×4 块。 */
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R10G10B10A2_TYPELESS, false,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R8G8B8A8_TYPELESS, false,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R32_TYPELESS, false,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R32_TYPELESS, true,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R16_TYPELESS, false,
                                        16, 16) == 512);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC1_TYPELESS, false,
                                        16, 16) == 128);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_BC7_TYPELESS, false,
                                        16, 16) == 256);

   /* 深度 DXGI 格式带标志时按深度代表回答，不带时没有资源格式。 */
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_D16_UNORM, true,
                                        16, 16) == 512);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_D16_UNORM, false,
                                        16, 16) == 0);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_D32_FLOAT, true,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_D32_FLOAT, false,
                                        16, 16) == 0);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_D24_UNORM_S8_UINT, true,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_D24_UNORM_S8_UINT, false,
                                        16, 16) == 0);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
                                        true, 16, 16) == 2048);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
                                        false, 16, 16) == 0);

   /* 两个带模板的深度族与标志无关：R24G8 族 4 字节、R32G8X24 族 8 字节。 */
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R24G8_TYPELESS, false,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R24G8_TYPELESS, true,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
                                        false, 16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_X24_TYPELESS_G8_UINT,
                                        false, 16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R32G8X24_TYPELESS, false,
                                        16, 16) == 2048);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R32G8X24_TYPELESS, true,
                                        16, 16) == 2048);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
                                        false, 16, 16) == 2048);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_X32_TYPELESS_G8X24_UINT,
                                        false, 16, 16) == 2048);

   /* B8G8R8X8 三个取值按同名代表的 4 字节回答。 */
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_B8G8R8X8_UNORM, false,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,
                                        false, 16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_B8G8R8X8_TYPELESS, false,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_B8G8R8A8_UNORM, false,
                                        16, 16) == 1024);

   /* 没有资源格式的取值：UNKNOWN、XR_BIAS、表内空档与表外的数回答 0。 */
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_UNKNOWN, false,
                                        16, 16) == 0);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM,
                                        false, 16, 16) == 0);
   CHECK(d3d12_texture_rules_mip0_bytes((DXGI_FORMAT)116, false,
                                        16, 16) == 0);
   /* A4B4G4R4_UNORM 是表里的最后一个取值，按同名 pipe 格式填，每个元素 2 字节
    * （vkd3d-proton utils.c 的格式表：VK_FORMAT_R4G4B4A4_UNORM_PACK16，2 字节）。 */
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_A4B4G4R4_UNORM, false,
                                        16, 16) == 512);
   CHECK(d3d12_texture_rules_mip0_bytes((DXGI_FORMAT)192, false,
                                        16, 16) == 0);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_FORCE_UINT, false,
                                        16, 16) == 0);

   /* 平面视频格式返回 0；单平面打包视频格式（YUY2、AYUV）按公共层平面 0 的
    * R8G8B8A8_UNORM 取样别名返回每纹素 4 字节。 */
   for (i = 0; i < sizeof(planar_video) / sizeof(planar_video[0]); i++) {
      CHECK(d3d12_texture_rules_mip0_bytes(planar_video[i], false,
                                           16, 16) == 0);
   }
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_AYUV, false,
                                        16, 16) == 1024);
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_YUY2, false,
                                        16, 16) == 1024);

   /* 块的几何：压缩族 4×4，其余 1×1；没有资源格式或两平面视频格式时字节数为 0，
    * 单平面打包视频格式（AYUV、YUY2）为 4 字节。 */
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_AYUV, false, &block);
   CHECK(block.bytes == 4 && block.width == 1 && block.height == 1);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_YUY2, false, &block);
   CHECK(block.bytes == 4 && block.width == 1 && block.height == 1);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_NV12, false, &block);
   CHECK(block.bytes == 0 && block.width == 1 && block.height == 1);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_P010, false, &block);
   CHECK(block.bytes == 0 && block.width == 1 && block.height == 1);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_BC1_UNORM, false, &block);
   CHECK(block.bytes == 8 && block.width == 4 && block.height == 4);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_BC1_TYPELESS, false, &block);
   CHECK(block.bytes == 8 && block.width == 4 && block.height == 4);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_BC7_UNORM, false, &block);
   CHECK(block.bytes == 16 && block.width == 4 && block.height == 4);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_BC4_UNORM, false, &block);
   CHECK(block.bytes == 8 && block.width == 4 && block.height == 4);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_R8G8B8A8_UNORM, false,
                                      &block);
   CHECK(block.bytes == 4 && block.width == 1 && block.height == 1);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_D24_UNORM_S8_UINT, true,
                                      &block);
   CHECK(block.bytes == 4 && block.width == 1 && block.height == 1);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_D24_UNORM_S8_UINT, false,
                                      &block);
   CHECK(block.bytes == 0 && block.width == 1 && block.height == 1);
   d3d12_texture_rules_block_geometry(DXGI_FORMAT_UNKNOWN, false, &block);
   CHECK(block.bytes == 0 && block.width == 1 && block.height == 1);
}

/* 组 6：图像大小的 32 位上限。 */
static void
case_size_limit(void)
{
   struct d3d12_texture_rules_error err;

   CHECK(d3d12_texture_rules_size_in_bounds(0, NULL) == 1);
   CHECK(d3d12_texture_rules_size_in_bounds(0xFFFFFFFFull, NULL) == 1);

   err.field = "";
   err.value = 0;
   err.reason = "";
   err.hr = 0;
   CHECK(d3d12_texture_rules_size_in_bounds(0x100000000ull, &err) == 0);
   CHECK(strcmp(err.field, "size") == 0);
   CHECK(err.value == 0x100000000ull);
   CHECK(strcmp(err.reason, "exceeds the 32-bit texture size field") == 0);
   CHECK(err.hr == E_OUTOFMEMORY);
   CHECK(d3d12_texture_rules_size_in_bounds(~(uint64_t)0, NULL) == 0);

   /* 与 mip0 字节数合用：16384² 的 R32G32B32A32 恰好超出 32 位字段，
    * 拒绝时写出的就是字节数。 */
   CHECK(d3d12_texture_rules_mip0_bytes(DXGI_FORMAT_R32G32B32A32_FLOAT, false,
                                        16384, 16384) == 4294967296ull);
   err.value = 0;
   CHECK(d3d12_texture_rules_size_in_bounds(4294967296ull, &err) == 0);
   CHECK(err.value == 4294967296ull);
}

/* 组 7：多重采样的采样数与质量档（msaa/ 的规则）。掩码 0x1F 是 v12 起的
 * 回答（含 2 采样），0x1D 是 v10 的回答（1、4、8、16，没有 2 采样）。 */
static void
case_sample_desc(void)
{
   static const unsigned counts[] = {0, 1, 2, 3, 4, 8, 16, 32, 33};
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned i;

   /* 单采样：与格式的掩码无关，掩码 0 也收；三个质量档收下。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   check_sample_accept(&desc, 0);
   check_sample_accept(&desc, 0x1f);
   desc.SampleDesc.Quality = D3D12_TEXTURE_SAMPLE_QUALITY_STANDARD;
   check_sample_accept(&desc, 0);
   desc.SampleDesc.Quality = D3D12_TEXTURE_SAMPLE_QUALITY_CENTERED;
   check_sample_accept(&desc, 0);

   /* 质量档 1 不在三个取值里，单采样与多重采样都拒绝。 */
   desc.SampleDesc.Quality = 1;
   check_sample_reject(&desc, 1, "SampleDesc.Quality", 1,
                       "is not 0, 0xffffffff (standard) or "
                       "0xfffffffe (centered)");
   desc.SampleDesc.Count = 4;
   check_sample_reject(&desc, 0x1f, "SampleDesc.Quality", 1,
                       "is not 0, 0xffffffff (standard) or "
                       "0xfffffffe (centered)");

   /* 采样数逐个：掩码 0x1F 收 1、2、4、8、16；0、3、32、33 拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
      desc.SampleDesc.Count = counts[i];
      switch (counts[i]) {
      case 1:
      case 2:
      case 4:
      case 8:
      case 16:
         check_sample_accept(&desc, 0x1f);
         break;
      default:
         check_sample_reject(&desc, 0x1f, "SampleDesc.Count", counts[i],
                             "is not in the format's sample-count mask");
         break;
      }
   }

   /* v10 的掩码不含 2 采样：2 拒绝，4、8、16 照收。 */
   for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
      desc.SampleDesc.Count = counts[i];
      switch (counts[i]) {
      case 1:
      case 4:
      case 8:
      case 16:
         check_sample_accept(&desc, 0x1d);
         break;
      default:
         check_sample_reject(&desc, 0x1d, "SampleDesc.Count", counts[i],
                             "is not in the format's sample-count mask");
         break;
      }
   }

   /* 掩码为 0：任何大于 1 的采样数都拒绝。 */
   desc.SampleDesc.Count = 4;
   check_sample_reject(&desc, 0, "SampleDesc.Count", 4,
                       "is not in the format's sample-count mask");

   /* 4 采样下三个质量档都收下。 */
   desc.SampleDesc.Quality = D3D12_TEXTURE_SAMPLE_QUALITY_DEFAULT;
   check_sample_accept(&desc, 0x1f);
   desc.SampleDesc.Quality = D3D12_TEXTURE_SAMPLE_QUALITY_STANDARD;
   check_sample_accept(&desc, 0x1f);
   desc.SampleDesc.Quality = D3D12_TEXTURE_SAMPLE_QUALITY_CENTERED;
   check_sample_accept(&desc, 0x1f);

   /* 数组层：二维、层数 6、1 级 mip 收下。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 6, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   check_sample_accept(&desc, 0x1f);

   /* 一维与三维的多重采样拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 64, 1, 1, 1,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   check_sample_reject(&desc, 0x1f, "SampleDesc.Count", 4,
                       "a multisampled texture is 2D");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 64, 64, 8, 1,
                            DXGI_FORMAT_R8_UNORM);
   desc.SampleDesc.Count = 4;
   check_sample_reject(&desc, 0x1f, "SampleDesc.Count", 4,
                       "a multisampled texture is 2D");

   /* 带 mip：2 级与完整链（64×64 是 7 级）拒绝；1×1 的完整链是 1 级，收下。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 2,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   check_sample_reject(&desc, 0x1f, "MipLevels", 2,
                       "a multisampled texture has 1 mip level "
                       "(0 means the full chain)");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   check_sample_reject(&desc, 0x1f, "MipLevels", 0,
                       "a multisampled texture has 1 mip level "
                       "(0 means the full chain)");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1, 1, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.SampleDesc.Count = 4;
   check_sample_accept(&desc, 0x1f);

   /* 深度格式 4 采样：深度资源格式的掩码含 4 采样时收下。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                            DXGI_FORMAT_D24_UNORM_S8_UINT);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   desc.SampleDesc.Count = 4;
   check_sample_accept(&desc, 0x1d);

   /* 4 倍、8×8、R32_UINT、ALLOW_UNORDERED_ACCESS：采样数按格式查询的掩码判定。
    * 逐个输入 SDK 的五个取值与一个不支持的值（3）；掩码取开发板实测的 v10 一组
    * 0x1d（1、4、8、16）。 */
   {
      static const unsigned uav_counts[] = {1, 2, 4, 8, 16, 3};

      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 8, 8, 1, 1,
                               DXGI_FORMAT_R32_UINT);
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
      for (i = 0; i < sizeof(uav_counts) / sizeof(uav_counts[0]); i++) {
         desc.SampleDesc.Count = uav_counts[i];
         switch (uav_counts[i]) {
         case 1:
         case 4:
         case 8:
         case 16:
            check_sample_accept(&desc, 0x1d);
            break;
         default:
            check_sample_reject(&desc, 0x1d, "SampleDesc.Count",
                                uav_counts[i],
                                "is not in the format's sample-count mask");
            break;
         }
      }
      desc.SampleDesc.Count = 4;
      check_sample_accept(&desc, 0x1f);

      /* 同一描述同时带 ALLOW_DEPTH_STENCIL：描述校验拒绝，原因串含
       * ALLOW_DEPTH_STENCIL 与规范原文（可写多重采样资源不能建深度模板视图）。 */
      desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
         D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
         D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
      check_reject(&desc, "Flags", 0x82,
                   "combines ALLOW_DEPTH_STENCIL and ALLOW_UNORDERED_ACCESS: "
                   "resources that enable unordered access cannot also allow "
                   "creation of depth stencil views");
      {
         struct d3d12_texture_rules_error e = {"", 0, "", 0};

         CHECK(d3d12_texture_rules_desc_valid(&desc, &e) == 0);
         CHECK(e.reason != NULL &&
               strstr(e.reason, "ALLOW_DEPTH_STENCIL") != NULL);
      }
   }

   /* 质量档归出的采样样式：0 与标准样式是标准，中心样式是中心。 */
   CHECK(d3d12_texture_rules_sample_style(
            D3D12_TEXTURE_SAMPLE_QUALITY_DEFAULT) ==
         D3D12_TEXTURE_SAMPLE_STYLE_STANDARD);
   CHECK(d3d12_texture_rules_sample_style(
            D3D12_TEXTURE_SAMPLE_QUALITY_STANDARD) ==
         D3D12_TEXTURE_SAMPLE_STYLE_STANDARD);
   CHECK(d3d12_texture_rules_sample_style(
            D3D12_TEXTURE_SAMPLE_QUALITY_CENTERED) ==
         D3D12_TEXTURE_SAMPLE_STYLE_CENTERED);
}

/* 描述的 mip 解析：MipLevels 原值；0 按完整链，三维的深度参与最宽一边，一维与
 * 二维的数组层不参与。 */
static void
case_mip_levels(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 64, 1, 3,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_mip_levels(&desc) == 3);
   desc.MipLevels = 0;
   CHECK(d3d12_texture_rules_mip_levels(&desc) == 9);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 8, 8, 2048, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_mip_levels(&desc) == 4);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 8, 8, 2048, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_mip_levels(&desc) == 12);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 16384, 1, 4, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_mip_levels(&desc) == 15);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1, 1, 1, 0,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(d3d12_texture_rules_mip_levels(&desc) == 1);
}

/* 组 10：视频平面格式（NV12、P010）的描述限制。两种格式只收二维、1 级 mip、
 * 单采样、偶宽高、UNDEFINED 或 ROW_MAJOR 布局与不带深度模板位的描述；渲染目标与
 * UAV 位收下。每一项拒绝核对字段、原值与 HRESULT（都回 E_INVALIDARG）。1920×1080
 * 的完整链是 11 级（log2(1920) + 1），MipLevels 为 0 时按它解析，解析后不是 1 级
 * 即拒绝。
 *
 * 布局的两种取值来自运行时：开发板上运行时给视频平面纹理交 Layout=1
 * （D3D12DDI_TL_ROW_MAJOR，与 D3D12DDI_TL_UNDEFINED 并列收下）；两种 64 KiB 平铺与
 * 设备自选布局按原值拒绝，原因写原值。 */
static void
case_video_planar(void)
{
   static const DXGI_FORMAT formats[] = {DXGI_FORMAT_NV12, DXGI_FORMAT_P010};
   struct d3d12_texture_rules_error err;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned i;

   for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
      const DXGI_FORMAT format = formats[i];

      /* 收下的三种：1 级 mip 的普通纹理、渲染目标、UAV（平面视图可以是 RTV 与
       * UAV），以及带数组层。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 1, 1, format);
      CHECK(d3d12_texture_rules_desc_valid(&desc, &err));

      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1, format);
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
      CHECK(d3d12_texture_rules_desc_valid(&desc, &err));

      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1, format);
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
      CHECK(d3d12_texture_rules_desc_valid(&desc, &err));

      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 3, 1, format);
      CHECK(d3d12_texture_rules_desc_valid(&desc, &err));

      /* 三维。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 320, 240, 4, 1, format);
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "ResourceType") == 0);
      CHECK(err.value == (unsigned long long)D3D12DDI_RT_TEXTURE3D);
      CHECK(err.hr == E_INVALIDARG);

      /* MipLevels 为 0：1920×1080 的完整链是 11 级，解析后不是 1 级。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 1, 0, format);
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "MipLevels") == 0);
      CHECK(err.value == 0);
      CHECK(err.hr == E_INVALIDARG);

      /* MipLevels 为 2。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 2, format);
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "MipLevels") == 0);
      CHECK(err.value == 2);
      CHECK(err.hr == E_INVALIDARG);

      /* 采样数 4。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1, format);
      desc.SampleDesc.Count = 4;
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "SampleDesc.Count") == 0);
      CHECK(err.value == 4);
      CHECK(err.hr == E_INVALIDARG);

      /* 奇数宽与奇数高各一例：4:2:0 的色度平面半宽半高。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1921, 1080, 1, 1, format);
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "Width") == 0);
      CHECK(err.value == 1921);
      CHECK(err.hr == E_INVALIDARG);

      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1081, 1, 1, format);
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "Height") == 0);
      CHECK(err.value == 1081);
      CHECK(err.hr == E_INVALIDARG);

      /* 带深度模板位。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1, format);
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "Flags") == 0);
      CHECK(err.value ==
            (unsigned long long)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
      CHECK(err.hr == E_INVALIDARG);

      /* 行主序布局：运行时给视频平面纹理的就是它（开发板实测 Layout=1），收下；
       * 布局仍由驱动按公共层定。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1, format);
      desc.Layout = D3D12DDI_TL_ROW_MAJOR;
      CHECK(d3d12_texture_rules_desc_valid(&desc, &err));

      /* 两种 64 KiB 平铺与设备自选布局不收：平面内的排法不按行排列。建立入口的
       * 通用 Layout 一段先于视频一段执行，这里核对的是那一支（原因写原值）。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1, format);
      desc.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "Layout") == 0);
      CHECK(err.value ==
            (unsigned long long)D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE);
      CHECK(err.hr == E_INVALIDARG);

      desc.Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "Layout") == 0);
      CHECK(err.value ==
            (unsigned long long)D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE);
      CHECK(err.hr == E_INVALIDARG);

      desc.Layout = D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0;
      CHECK(!d3d12_texture_rules_desc_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "Layout") == 0);
      CHECK(err.value ==
            (unsigned long long)D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0);
      CHECK(err.hr == E_INVALIDARG);

      /* 视频一段自己也拒绝平铺布局，原因写出原值（直接调用它核对，建立入口不会
       * 走到这里）。 */
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1, format);
      desc.Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
      CHECK(!d3d12_texture_rules_video_planar_valid(&desc, &err));
      CHECK(err.field != NULL && strcmp(err.field, "Layout") == 0);
      CHECK(err.value ==
            (unsigned long long)D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE);
      CHECK(err.hr == E_INVALIDARG);
   }
}

/* 组 11：两个只供参考的标志。解码只供参考收 NV12 与 P010（布局与普通视频纹理
 * 相同），编码只供参考只收 NV12（编码只收 NV12 输入）；两者都不收渲染目标、UAV
 * 与 SIMULTANEOUS_ACCESS，两个标志不同时给。每一项拒绝核对字段、原值、原因与
 * HRESULT。 */
static void
case_video_reference_only(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   /* 解码只供参考：NV12 与 P010 收下。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 1, 1,
                            DXGI_FORMAT_NV12);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY;
   check_accept(&desc);

   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 3, 1,
                            DXGI_FORMAT_P010);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY;
   check_accept(&desc);

   /* 单平面视频格式与非视频格式拒绝：解码参考帧是 4:2:0 的两平面纹理。字段与
    * 取值按描述里的标志写（与附加标志的拒绝同一口径），原因短语写清格式。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1,
                            DXGI_FORMAT_YUY2);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY;
   check_reject(&desc, "Flags", 0x20,
                "the video decode reference-only flag is only supported on "
                "NV12 and P010");

   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1,
                            DXGI_FORMAT_B8G8R8A8_UNORM);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY;
   check_reject(&desc, "Flags", 0x20,
                "the video decode reference-only flag is only supported on "
                "NV12 and P010");

   /* 解码只供参考与三个附加标志的组合逐个拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1,
                            DXGI_FORMAT_NV12);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY |
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   check_reject(&desc, "Flags", 0x21,
                "a video decode reference-only texture has no "
                "ALLOW_RENDER_TARGET flag");

   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY |
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
   check_reject(&desc, "Flags", 0xA0,
                "a video decode reference-only texture has no "
                "ALLOW_UNORDERED_ACCESS flag");

   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY |
      D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS);
   check_reject(&desc, "Flags", 0x28,
                "a video decode reference-only texture has no "
                "SIMULTANEOUS_ACCESS flag");

   /* 一张纹理不能同时是解码参考帧与编码重建帧。 */
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY |
      D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY);
   check_reject(&desc, "Flags", 0x1020,
                "combines the video decode and the video encode "
                "reference-only flags");

   /* 编码只供参考：NV12 收下，P010 拒绝（编码只收 NV12 输入）。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 1, 1,
                            DXGI_FORMAT_NV12);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY;
   check_accept(&desc);

   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1,
                            DXGI_FORMAT_P010);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY;
   check_reject(&desc, "Flags", 0x1000,
                "the video encode reference-only flag is only supported on "
                "NV12");

   /* 编码只供参考与三个附加标志的组合逐个拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 320, 240, 1, 1,
                            DXGI_FORMAT_NV12);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY |
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   check_reject(&desc, "Flags", 0x1001,
                "a video encode reference-only texture has no "
                "ALLOW_RENDER_TARGET flag");

   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY |
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
   check_reject(&desc, "Flags", 0x1080,
                "a video encode reference-only texture has no "
                "ALLOW_UNORDERED_ACCESS flag");

   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY |
      D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS);
   check_reject(&desc, "Flags", 0x1008,
                "a video encode reference-only texture has no "
                "SIMULTANEOUS_ACCESS flag");
}

/* 组 12：两个查找表资源标志。一维表是 TEXTURE1D，三维表是 TEXTURE3D 且三边
 * 相等、边长取 17、33、45、65 之一。这两个标志不改变布局：资源按普通纹理的规则
 * 收下与拒绝。一维表的宽度（Native1DLUTSize = 1024）与两张表的格式由每帧的
 * 参数核对，不在本校验。USE_TIGHT_ALIGNMENT（0x8000）与三维表标志一起给时仍收下
 * （紧密对齐只是放置提示，不改变布局）。维度不成立时字段写 Dimension，三边不等或
 * 边长不在四个取值里时写 Width。 */
static void
case_lut_resource_flags(void)
{
   static const unsigned sides[] = {17, 33, 45, 65};
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned i;

   /* 三维表：四个边长各收一例。格式取 R16G16B16A16_FLOAT，三维表的一种；
    * 33³ 是用例表指定的那一例。 */
   for (i = 0; i < sizeof(sides) / sizeof(sides[0]); i++) {
      desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, sides[i], sides[i],
                               sides[i], 1, DXGI_FORMAT_R16G16B16A16_FLOAT);
      desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
         D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY;
      check_accept(&desc);
   }

   /* 三边不等：33×33×32 拒绝，字段写三边共用的 Width。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 33, 33, 32, 1,
                            DXGI_FORMAT_R16G16B16A16_FLOAT);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY;
   check_reject(&desc, "Width", 33,
                "is not the cube side: the VIDEO_PROCESS_3DLUT_ONLY flag needs "
                "equal width, height and depth");

   /* 三边相等但边长不是四个取值之一：32³ 拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 32, 32, 32, 1,
                            DXGI_FORMAT_R16G16B16A16_FLOAT);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY;
   check_reject(&desc, "Width", 32,
                "is not 17, 33, 45 or 65: the VIDEO_PROCESS_3DLUT_ONLY flag "
                "needs one of the 3DLUT cube sizes");

   /* 三维表的标志只在 TEXTURE3D 上：二维拒绝，三维表带一维表的标志也拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 33, 33, 1, 1,
                            DXGI_FORMAT_R16G16B16A16_FLOAT);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY;
   check_reject(&desc, "Dimension", D3D12DDI_RT_TEXTURE2D,
                "is not a 3D texture: the VIDEO_PROCESS_3DLUT_ONLY flag "
                "needs a 3D texture");
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 33, 33, 33, 1,
                            DXGI_FORMAT_R16G16B16A16_FLOAT);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY;
   check_reject(&desc, "Dimension", D3D12DDI_RT_TEXTURE3D,
                "is not a 1D texture: the VIDEO_PROCESS_1DLUT_ONLY flag "
                "needs a 1D texture");

   /* 一维表：宽 1024 的 R10G10B10A2 与 R16_FLOAT（带间隔曲线的那一种）收下。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 1024, 1, 1, 1,
                            DXGI_FORMAT_R10G10B10A2_UNORM);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY;
   check_accept(&desc);
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE1D, 1024, 1, 1, 1,
                            DXGI_FORMAT_R16_FLOAT);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY;
   check_accept(&desc);

   /* 一维表的标志只在 TEXTURE1D 上：二维拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1024, 1, 1, 1,
                            DXGI_FORMAT_R10G10B10A2_UNORM);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY;
   check_reject(&desc, "Dimension", D3D12DDI_RT_TEXTURE2D,
                "is not a 1D texture: the VIDEO_PROCESS_1DLUT_ONLY flag "
                "needs a 1D texture");

   /* 两个标志同时给：没有一种维度同时满足，一维表一支先判。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 1024, 1024, 1, 1,
                            DXGI_FORMAT_R16G16B16A16_FLOAT);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY |
      D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY);
   check_reject(&desc, "Dimension", D3D12DDI_RT_TEXTURE2D,
                "is not a 1D texture: the VIDEO_PROCESS_1DLUT_ONLY flag "
                "needs a 1D texture");

   /* USE_TIGHT_ALIGNMENT（0x8000）与三维表标志一起给：0x8000 已是已知位，
    * 33³ 的立方与格式都成立，收下。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE3D, 33, 33, 33, 1,
                            DXGI_FORMAT_R16G16B16A16_FLOAT);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0xC000;
   check_accept(&desc);
}

/* 反馈图的描述：全部字段按开发板的形状（二维、单采样、UNKNOWN 布局、UAV 与
 * SAMPLER_FEEDBACK 位），mip 区域的三维按参数。 */
static D3D12DDIARG_CREATERESOURCE_0109
make_feedback_desc(DXGI_FORMAT format, uint64_t width, unsigned height,
                   unsigned mips, unsigned layers, unsigned rw, unsigned rh,
                   unsigned rd)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      make_texture_desc(D3D12DDI_RT_TEXTURE2D, width, height, layers, mips,
                        format);

   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
      D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK);
   desc.SamplerFeedbackMipRegion.Width = rw;
   desc.SamplerFeedbackMipRegion.Height = rh;
   desc.SamplerFeedbackMipRegion.Depth = rd;
   return desc;
}

/* 组 13：采样器反馈图。两种不透明格式与带 SAMPLER_FEEDBACK 位的普通格式在
 * 标志段整份交给 d3d12_feedback_rules.h；这里核对本文件的路由与第一条拒绝
 * 的字段、原值、原因，规则本身由 d3d12_feedback_rules_test 逐项核对。尺寸与
 * 区域按 d3d12_feedback_padded_extent() 的填充公式推出。 */
static void
case_sampler_feedback(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned long long flags;
   unsigned type;

   /* 收下：MinMip 256×256 区域 8×8 的 9 级 mip（填充尺寸按填充公式）。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   check_accept(&desc);

   /* mip 区域深度 0 与 1 都收下（深度为 0 或 1，SFB 规范）。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 0);
   check_accept(&desc);

   /* MipRegionUsed 100×100 区域 8×8、7 级 mip、数组 2（填充尺寸按填充公式）；
    * 子资源个数按 D3D 口径是 mip × 层 = 14。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE,
                             100, 100, 7, 2, 8, 8, 1);
   check_accept(&desc);
   CHECK(d3d12_texture_rules_mip_levels(&desc) == 7);
   CHECK(d3d12_texture_rules_layer_count(&desc) == 2);
   CHECK(d3d12_texture_rules_subresource_count(&desc) == 14);

   /* 最小区域 4×4 与不对称的 8×4（填充尺寸按填充公式）。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 8, 8,
                             1, 1, 4, 4, 1);
   check_accept(&desc);
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 64, 16,
                             1, 1, 8, 4, 1);
   check_accept(&desc);

   /* 带 SHADER_RESOURCE 位同样收下：反馈图的建图像用途由驱动固定，应用的
    * 资源标志只须有 UAV 与 SAMPLER_FEEDBACK 两位。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      desc.Flags | D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE);
   check_accept(&desc);

   /* 区域 2×4：宽小于 4。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 2, 4, 1);
   check_reject(&desc, "SamplerFeedbackMipRegion.Width", 2,
                "mip region width/height is less than 4");

   /* 区域 4×2：高小于 4。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 4, 2, 1);
   check_reject(&desc, "SamplerFeedbackMipRegion.Height", 2,
                "mip region width/height is less than 4");

   /* 区域 6×8：6 不是 2 的幂。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 6, 8, 1);
   check_reject(&desc, "SamplerFeedbackMipRegion.Width", 6,
                "mip region width is not a power of two");

   /* 区域 256×4：宽超过配对纹理的一半。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 256, 4, 1);
   check_reject(&desc, "SamplerFeedbackMipRegion.Width", 256,
                "mip region width is larger than half the texture width");

   /* 100×100 的区域 64×64：超过配对宽的一半。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE,
                             100, 100, 7, 1, 64, 64, 1);
   check_reject(&desc, "SamplerFeedbackMipRegion.Width", 64,
                "mip region width is larger than half the texture width");

   /* 区域深度 2（深度只收 0 或 1）。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 4, 4, 2);
   check_reject(&desc, "SamplerFeedbackMipRegion.Depth", 2,
                "mip region depth is greater than 1");

   /* 头文件里"未定"的取值：区域全 0。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 0, 0, 0);
   check_reject(&desc, "SamplerFeedbackMipRegion.Width", 0,
                "mip region width/height is less than 4");

   /* 普通格式误带 SAMPLER_FEEDBACK 位：按 Feedback 规则里的 Format 拒绝，
    * 不落入普通纹理路径。 */
   desc = make_feedback_desc(DXGI_FORMAT_R8_UINT, 256, 256, 1, 1, 4, 4, 1);
   check_reject(&desc, "Format", (unsigned)DXGI_FORMAT_R8_UINT,
                "is not SAMPLER_FEEDBACK_MIN_MIP_OPAQUE or "
                "SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE");

   /* 两种不透明格式不带 SAMPLER_FEEDBACK 位（只给 UAV）：反馈图按格式识别，
    * 收下。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   check_accept(&desc);

   /* 开发板实测：系统自带的运行时对两种反馈图交下 Flags=0x98
    * （SIMULTANEOUS_ACCESS | SHADER_RESOURCE | UNORDERED_ACCESS），不带
    * SAMPLER_FEEDBACK。格式 189 256×256、9 级、1 层、区域 8×8×1；格式 190
    * 100×100、7 级、2 层、区域 8×8×1；两组都收下。带 0x800 的同一组
    * （Flags=0x898）同样收下。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x98;
   check_accept(&desc);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x898;
   check_accept(&desc);
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE,
                             100, 100, 7, 2, 8, 8, 1);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x98;
   check_accept(&desc);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x898;
   check_accept(&desc);

   /* 0x98 之外的组合照旧：再加 CROSS_ADAPTER 按跨适配器一条拒绝。 */
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x9C;
   check_reject(&desc, "Flags", 0x9C,
                "needs SupportsRowMajorTexture, which this driver does not "
                "report: the runtime only hands cross-adapter textures to a "
                "driver that reports it");

   /* 普通格式 28 带 0x800（与运行时给反馈图的其余位同用）仍按 Format 拒绝。 */
   desc = make_texture_desc(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 9,
                            DXGI_FORMAT_R8G8B8A8_UNORM);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x898;
   check_reject(&desc, "Format", (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM,
                "is not SAMPLER_FEEDBACK_MIN_MIP_OPAQUE or "
                "SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE");

   /* 带 SAMPLER_FEEDBACK 位而不带 UAV：按 Flags 拒绝。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK;
   flags = (unsigned long long)(unsigned)desc.Flags;
   check_reject(&desc, "Flags", flags,
                "a sampler feedback map needs ALLOW_UNORDERED_ACCESS");

   /* 带 ALLOW_RENDER_TARGET：反馈图没有渲染目标或深度模板用途。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      desc.Flags | D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   flags = (unsigned long long)(unsigned)desc.Flags;
   check_reject(&desc, "Flags", flags,
                "a sampler feedback map has no ALLOW_RENDER_TARGET or "
                "ALLOW_DEPTH_STENCIL flag");

   /* 采样数 4：反馈图是单采样。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.SampleDesc.Count = 4;
   check_reject(&desc, "SampleDesc.Count", 4,
                "a sampler feedback map is single-sampled");

   /* 三维与一维描述：反馈图是二维。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.ResourceType = D3D12DDI_RT_TEXTURE3D;
   type = (unsigned)D3D12DDI_RT_TEXTURE3D;
   check_reject(&desc, "ResourceType", type,
                "a sampler feedback map is a 2D texture");
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             1, 9, 1, 8, 8, 1);
   desc.ResourceType = D3D12DDI_RT_TEXTURE1D;
   desc.Height = 1;
   type = (unsigned)D3D12DDI_RT_TEXTURE1D;
   check_reject(&desc, "ResourceType", type,
                "a sampler feedback map is a 2D texture");

   /* 布局 ROW_MAJOR：反馈图要求 UNKNOWN。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   check_reject(&desc, "Layout", D3D12DDI_TL_ROW_MAJOR,
                "a sampler feedback map has texture layout UNKNOWN");

   /* 保留资源要求的 64 KiB 平铺布局：保留资源的建立入口在平铺模块，本驱动
    * 还没有那一条；描述在这里按普通纹理的布局规则拒绝（反馈图不能是保留
    * 资源，SFB 第 229 行）。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   check_reject(&desc, "Layout", D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE,
                "is a 64 KiB tile swizzle layout");

   /* 跨适配器共享：反馈图不能共享，照其余纹理在同一位拒绝。 */
   desc = make_feedback_desc(DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE, 256,
                             256, 9, 1, 8, 8, 1);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      desc.Flags | D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER);
   flags = (unsigned long long)(unsigned)desc.Flags;
   check_reject(&desc, "Flags", flags,
                "needs SupportsRowMajorTexture, which this driver does not "
                "report: the runtime only hands cross-adapter textures to a "
                "driver that reports it");
}

int
main(void)
{
   case_mip_levels();
   case_desc_accept();
   case_desc_reject();
   case_sample_desc();
   case_full_mip_count();
   case_subresource_count();
   case_mip0_bytes();
   case_size_limit();
   case_video_planar();
   case_video_reference_only();
   case_lut_resource_flags();
   case_sampler_feedback();

   printf("d3d12_texture_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
