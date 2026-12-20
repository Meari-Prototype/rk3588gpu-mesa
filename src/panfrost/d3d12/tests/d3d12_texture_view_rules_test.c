/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 纹理视图的规则单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_texture_view_rules.h（header-only，不建设备、不建视图）。
 * 用例与模块文档 docs/d3d12/textures/texture-views/design.md 的"规则"逐条对应：
 *   1. SRV、UAV、RTV、DSV 四种描述的换算：资源地址、类别、格式、维度、mip 与
 *      层的范围、平面、分量映射、DSV 只读标志与最小 LOD。
 *   2. 每种视图维度的合法与越界：一维、二维、三维、立方（立方在 UAV 与 DSV
 *      上另按类别拒绝）；mip、层、三维 z 片与平面各取边界。
 *   3. 维度与资源维度相容：一维看一维、二维看二维、三维看三维、立方看二维；
 *      立方的三个资源条件（层数 6 的倍数、宽高相等、单采样）。
 *   4. 同族格式：资源与视图的族号相同；资源格式不属于任何族时只收同名格式；
 *      族外格式、UNKNOWN 与表外格式拒绝。
 *   5. 分量映射：0x1688、0、恒置位、强制 0 与 1、其余编码与两种非法取值。
 *   6. 深度与模板平面：PlaneSlice 0 与 1 的收与越界；DSV 的只读标志 0～3 与
 *      表外位，READ_ONLY_STENCIL 只对带模板的资源收。
 *   7. 最小 LOD：0、小数、NaN、负数、两个无穷与很大的数换成 24.8 定点；不高于
 *      视图第一级记 0，高过最后一级拒绝；缓存键比它；辅助字节全 0。
 *   8. 缓存键：同一描述逐项相同即相等，资源、格式、维度、范围、平面、映射与
 *      DSV 标志任一项不同即不等。
 *
 * 输入说明：限制：纹理与视图的入口尚无实收参数，没有开发板实测的视图
 * 描述。枚举按头文件的取值边界与"未定/未指定"取值输入：视图维度 0～7 与表外
 * 值，资源类型 0～5，视图格式取 UNKNOWN、无类型、四个深度格式、表外数与
 * FORCE_UINT，mip 取 0、1、15、16，层数取 0、1、6、2048、2049，宽高取 0、1、
 * 16384、16385，采样数取 0、1、2、3、4、8、16、32、33，DSV 标志取 0～3 与表
 * 外值。
 * 文档：D12-TEX-TVIEW
 */

#include "d3d12_texture_view_rules.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 本头文件的常量与头文件里枚举的取值。数值不对时先在这里失败。 */
_Static_assert((unsigned)D3D12DDI_RD_BUFFER == 1, "BUFFER is 1");
_Static_assert((unsigned)D3D12DDI_RD_TEXTURE1D == 2, "TEXTURE1D is 2");
_Static_assert((unsigned)D3D12DDI_RD_TEXTURE2D == 3, "TEXTURE2D is 3");
_Static_assert((unsigned)D3D12DDI_RD_TEXTURE3D == 4, "TEXTURE3D is 4");
_Static_assert((unsigned)D3D12DDI_RD_TEXTURECUBE == 5, "TEXTURECUBE is 5");
_Static_assert((unsigned)D3D12DDI_RD_RAYTRACING_ACCELERATION_STRUCTURE_0042 ==
                  6,
               "the acceleration structure is 6");
_Static_assert((unsigned)D3D12DDI_CREATE_DSV_FLAG_NONE == 0, "NONE is 0");
_Static_assert((unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH == 0x1,
               "READ_ONLY_DEPTH is 0x1");
_Static_assert((unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL == 0x2,
               "READ_ONLY_STENCIL is 0x2");
_Static_assert((unsigned)D3D12DDI_CREATE_DSV_FLAG_MASK == 0x3,
               "the mask is 0x3");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET == 0x1,
               "RENDER_TARGET is 0x1");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL == 0x2,
               "DEPTH_STENCIL is 0x2");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS == 0x80,
               "UNORDERED_ACCESS is 0x80");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY == 0x1688,
               "the identity mapping is 0x1688");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET == 0x1000,
               "the always-set bit is 1 << 12");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ENCODED_BITS == 0x1FFF,
               "the encoded bits are 13");
_Static_assert((unsigned)DXGI_FORMAT_UNKNOWN == 0, "UNKNOWN is 0");
_Static_assert((unsigned)DXGI_FORMAT_D32_FLOAT_S8X24_UINT == 20,
               "the first depth format is 20");
_Static_assert((unsigned)DXGI_FORMAT_D32_FLOAT == 40, "D32_FLOAT is 40");
_Static_assert((unsigned)DXGI_FORMAT_D24_UNORM_S8_UINT == 45,
               "D24_UNORM_S8_UINT is 45");
_Static_assert((unsigned)DXGI_FORMAT_D16_UNORM == 55, "D16_UNORM is 55");
_Static_assert((unsigned)DXGI_FORMAT_A8_UNORM == 65, "A8_UNORM is 65");
_Static_assert((unsigned)DXGI_FORMAT_BC1_TYPELESS == 70, "BC1_TYPELESS is 70");
_Static_assert((unsigned)DXGI_FORMAT_A4B4G4R4_UNORM == 191,
               "the last named format is 191");
_Static_assert((unsigned)DXGI_FORMAT_FORCE_UINT == 0xFFFFFFFFu,
               "FORCE_UINT is 0xFFFFFFFF");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 两个资源对象的假地址：视图参数里的资源一项只比较地址。 */
static int resource_a;
static int resource_b;

static D3D12DDI_HRESOURCE
handle_for(const void *address)
{
   D3D12DDI_HRESOURCE handle;

   handle.pDrvPrivate = (void *)(uintptr_t)address;
   return handle;
}

/* 构造一个纹理描述。所有字段都给合法值，调用方按需改标志与采样数。 */
static D3D12DDIARG_CREATERESOURCE_0109
make_resource(D3D12DDI_RESOURCE_TYPE type, uint64_t width, unsigned height,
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

/* 一维、4 层、3 级 mip 的颜色资源。 */
static D3D12DDIARG_CREATERESOURCE_0109
resource_1d(void)
{
   return make_resource(D3D12DDI_RT_TEXTURE1D, 4096, 1, 4, 3,
                        DXGI_FORMAT_R8G8B8A8_TYPELESS);
}

/* 二维 128×128、12 层、4 级 mip 的颜色资源。 */
static D3D12DDIARG_CREATERESOURCE_0109
resource_2d(void)
{
   return make_resource(D3D12DDI_RT_TEXTURE2D, 128, 128, 12, 4,
                        DXGI_FORMAT_R8G8B8A8_TYPELESS);
}

/* 二维 128×128、6 层、3 级 mip 的颜色资源（立方兼容）。 */
static D3D12DDIARG_CREATERESOURCE_0109
resource_cube(void)
{
   return make_resource(D3D12DDI_RT_TEXTURE2D, 128, 128, 12, 3,
                        DXGI_FORMAT_R8G8B8A8_TYPELESS);
}

/* 三维 128×128×16、4 级 mip 的颜色资源。 */
static D3D12DDIARG_CREATERESOURCE_0109
resource_3d(void)
{
   return make_resource(D3D12DDI_RT_TEXTURE3D, 128, 128, 16, 4,
                        DXGI_FORMAT_R8G8B8A8_UNORM);
}

/* 带模板的二维深度资源（2 个平面），带 ALLOW_DEPTH_STENCIL。 */
static D3D12DDIARG_CREATERESOURCE_0109
resource_depth_stencil(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                    DXGI_FORMAT_D24_UNORM_S8_UINT);

   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   return desc;
}

/* 只有深度平面的二维深度资源（1 个平面）。 */
static D3D12DDIARG_CREATERESOURCE_0109
resource_depth(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc =
      make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                    DXGI_FORMAT_D32_FLOAT);

   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   return desc;
}

/* 构造一条 SRV 描述，默认分量映射是 0x1688。 */
static D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002
make_srv(DXGI_FORMAT format, unsigned dimension)
{
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource = handle_for(&resource_a);
   desc.Format = format;
   desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
   desc.Shader4ComponentMapping = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY;
   return desc;
}

static D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002
make_uav(DXGI_FORMAT format, unsigned dimension)
{
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource = handle_for(&resource_a);
   desc.Format = format;
   desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
   return desc;
}

static D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002
make_rtv(DXGI_FORMAT format, unsigned dimension)
{
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource = handle_for(&resource_a);
   desc.Format = format;
   desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
   return desc;
}

static D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW
make_dsv(DXGI_FORMAT format, unsigned dimension, unsigned flags)
{
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW desc;

   memset(&desc, 0, sizeof(desc));
   desc.hDrvResource = handle_for(&resource_a);
   desc.Format = format;
   desc.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)dimension;
   desc.Flags = (D3D12DDI_CREATE_DEPTH_STENCIL_VIEW_FLAGS)flags;
   return desc;
}

/* 拒绝的用例：函数回 0，字段、原值、原因与 E_INVALIDARG 都核对，out 不被写。 */
static void
check_error(const struct d3d12_texture_rules_error *err, const char *field,
            unsigned long long value, const char *reason)
{
   CHECK(err->field != NULL && strcmp(err->field, field) == 0);
   CHECK(err->value == value);
   CHECK(err->reason != NULL && strcmp(err->reason, reason) == 0);
   CHECK(err->hr == E_INVALIDARG);
}

/* 拒绝的用例：函数回 0，字段、原值、原因与 E_INVALIDARG 都核对，out 不被写。
 * 调用方在自己的函数里声明 struct d3d12_texture_view_params params;
 * 这份 params 同时用作 out。 */
#define CHECK_TEXTURE_VIEW_REJECT(function, desc_ptr, resource_ptr, field,     \
                                  value, reason)                             \
   do {                                                                      \
      struct d3d12_texture_rules_error err_ = {"", 0, "", 0};                \
                                                                              \
      memset(&params, 0xA5, sizeof(params));                                  \
      CHECK(function((desc_ptr), (resource_ptr), &params, &err_) == 0);       \
      check_error(&err_, field, value, reason);                               \
      CHECK(params.format == 0xA5A5A5A5u);                                    \
   } while (0)

/* 收下的 SRV：逐项核对换算出的视图参数。 */
static void
check_srv_accept(const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *desc,
                 const D3D12DDIARG_CREATERESOURCE_0109 *resource,
                 unsigned base_mip, unsigned mip_count, unsigned base_layer,
                 unsigned layer_count, unsigned plane)
{
   struct d3d12_texture_view_params params;
   struct d3d12_texture_rules_error err = {"unchanged", 0x1234, "unchanged",
                                           (HRESULT)0xDEADBEEF};

   memset(&params, 0, sizeof(params));
   CHECK(d3d12_texture_view_srv_params(desc, resource, &params, &err) == 1);
   CHECK(strcmp(err.field, "unchanged") == 0);
   CHECK(err.value == 0x1234);
   CHECK(strcmp(err.reason, "unchanged") == 0);
   CHECK(err.hr == (HRESULT)0xDEADBEEF);
   CHECK(params.resource ==
         (const void *)desc->hDrvResource.pDrvPrivate);
   CHECK(params.view_class == D3D12_TEXTURE_VIEW_CLASS_SRV);
   CHECK(params.format == (unsigned)desc->Format);
   CHECK(params.dimension == (unsigned)desc->ResourceDimension);
   CHECK(params.base_mip == base_mip);
   CHECK(params.mip_count == mip_count);
   CHECK(params.base_layer == base_layer);
   CHECK(params.layer_count == layer_count);
   CHECK(params.plane == plane);
   CHECK(params.component_mapping == desc->Shader4ComponentMapping);
   CHECK(params.dsv_flags == 0);
}

/* 收下的 UAV。 */
static void
check_uav_accept(const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *desc,
                 const D3D12DDIARG_CREATERESOURCE_0109 *resource,
                 unsigned base_mip, unsigned base_layer, unsigned layer_count,
                 unsigned plane)
{
   struct d3d12_texture_view_params params;
   struct d3d12_texture_rules_error err = {"unchanged", 0x1234, "unchanged",
                                           (HRESULT)0xDEADBEEF};

   memset(&params, 0, sizeof(params));
   CHECK(d3d12_texture_view_uav_params(desc, resource, &params, &err) == 1);
   CHECK(params.resource ==
         (const void *)desc->hDrvResource.pDrvPrivate);
   CHECK(params.view_class == D3D12_TEXTURE_VIEW_CLASS_UAV);
   CHECK(params.format == (unsigned)desc->Format);
   CHECK(params.dimension == (unsigned)desc->ResourceDimension);
   CHECK(params.base_mip == base_mip);
   CHECK(params.mip_count == 1);
   CHECK(params.base_layer == base_layer);
   CHECK(params.layer_count == layer_count);
   CHECK(params.plane == plane);
   CHECK(params.component_mapping == 0);
   CHECK(params.dsv_flags == 0);
}

/* 收下的 RTV。 */
static void
check_rtv_accept(const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *desc,
                 const D3D12DDIARG_CREATERESOURCE_0109 *resource,
                 unsigned base_mip, unsigned base_layer, unsigned layer_count,
                 unsigned plane)
{
   struct d3d12_texture_view_params params;
   struct d3d12_texture_rules_error err = {"unchanged", 0x1234, "unchanged",
                                           (HRESULT)0xDEADBEEF};

   memset(&params, 0, sizeof(params));
   CHECK(d3d12_texture_view_rtv_params(desc, resource, &params, &err) == 1);
   CHECK(params.resource ==
         (const void *)desc->hDrvResource.pDrvPrivate);
   CHECK(params.view_class == D3D12_TEXTURE_VIEW_CLASS_RTV);
   CHECK(params.format == (unsigned)desc->Format);
   CHECK(params.dimension == (unsigned)desc->ResourceDimension);
   CHECK(params.base_mip == base_mip);
   CHECK(params.mip_count == 1);
   CHECK(params.base_layer == base_layer);
   CHECK(params.layer_count == layer_count);
   CHECK(params.plane == plane);
   CHECK(params.component_mapping == 0);
   CHECK(params.dsv_flags == 0);
}

/* 收下的 DSV。 */
static void
check_dsv_accept(const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *desc,
                 const D3D12DDIARG_CREATERESOURCE_0109 *resource,
                 unsigned base_mip, unsigned base_layer, unsigned layer_count)
{
   struct d3d12_texture_view_params params;
   struct d3d12_texture_rules_error err = {"unchanged", 0x1234, "unchanged",
                                           (HRESULT)0xDEADBEEF};

   memset(&params, 0, sizeof(params));
   CHECK(d3d12_texture_view_dsv_params(desc, resource, &params, &err) == 1);
   CHECK(params.resource ==
         (const void *)desc->hDrvResource.pDrvPrivate);
   CHECK(params.view_class == D3D12_TEXTURE_VIEW_CLASS_DSV);
   CHECK(params.format == (unsigned)desc->Format);
   CHECK(params.dimension == (unsigned)desc->ResourceDimension);
   CHECK(params.base_mip == base_mip);
   CHECK(params.mip_count == 1);
   CHECK(params.base_layer == base_layer);
   CHECK(params.layer_count == layer_count);
   CHECK(params.plane == 0);
   CHECK(params.component_mapping == 0);
   CHECK(params.dsv_flags == (unsigned)desc->Flags);
}

/* 组 1：SRV 的合法用例与每种维度的范围换算。 */
static void
case_srv_accept(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 res;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;

   /* 一维：全部级数与层。 */
   res = resource_1d();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE1D);
   srv.Tex1D.MostDetailedMip = 0;
   srv.Tex1D.MipLevels = 3;
   srv.Tex1D.FirstArraySlice = 0;
   srv.Tex1D.ArraySize = 4;
   check_srv_accept(&srv, &res, 0, 3, 0, 4, 0);

   /* 一维：子范围。 */
   srv.Tex1D.MostDetailedMip = 1;
   srv.Tex1D.MipLevels = 2;
   srv.Tex1D.FirstArraySlice = 2;
   srv.Tex1D.ArraySize = 2;
   check_srv_accept(&srv, &res, 1, 2, 2, 2, 0);

   /* 二维：子范围、视图格式取同族另一成员。 */
   res = resource_2d();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MostDetailedMip = 1;
   srv.Tex2D.MipLevels = 3;
   srv.Tex2D.FirstArraySlice = 1;
   srv.Tex2D.ArraySize = 3;
   check_srv_accept(&srv, &res, 1, 3, 1, 3, 0);

   /* 二维深度：深度平面（0）与模板平面（1）。 */
   res = resource_depth_stencil();
   srv = make_srv(DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   srv.Tex2D.PlaneSlice = 0;
   check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);
   srv.Tex2D.PlaneSlice = 1;
   check_srv_accept(&srv, &res, 0, 1, 0, 1, 1);

   /* 二维：只有深度平面的资源，平面只有 0。 */
   res = resource_depth();
   srv = make_srv(DXGI_FORMAT_D32_FLOAT, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   srv.Tex2D.PlaneSlice = 0;
   check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);

   /* 三维：mip 范围；z 范围不在 SRV 描述里，记 0 与 1。 */
   res = resource_3d();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE3D);
   srv.Tex3D.MostDetailedMip = 1;
   srv.Tex3D.MipLevels = 3;
   check_srv_accept(&srv, &res, 1, 3, 0, 1, 0);

   /* 立方：一个立方与两个立方。层数须是 6 的倍数。 */
   res = resource_cube();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
   srv.TexCube.MostDetailedMip = 0;
   srv.TexCube.MipLevels = 3;
   srv.TexCube.First2DArrayFace = 0;
   srv.TexCube.NumCubes = 1;
   check_srv_accept(&srv, &res, 0, 3, 0, 6, 0);
   srv.TexCube.First2DArrayFace = 6;
   srv.TexCube.NumCubes = 1;
   check_srv_accept(&srv, &res, 0, 3, 6, 6, 0);
   srv.TexCube.First2DArrayFace = 0;
   srv.TexCube.NumCubes = 2;
   check_srv_accept(&srv, &res, 0, 3, 0, 12, 0);

   /* 立方：7 层与 8 层的二维数组（不是 6 的倍数）从第 1 面起一个立方；7 层
    * 从第 2 面起越界。 */
   res = make_resource(D3D12DDI_RT_TEXTURE2D, 128, 128, 7, 1,
                       DXGI_FORMAT_R8G8B8A8_TYPELESS);
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
   srv.TexCube.MipLevels = 1;
   srv.TexCube.First2DArrayFace = 1;
   srv.TexCube.NumCubes = 1;
   check_srv_accept(&srv, &res, 0, 1, 1, 6, 0);
   res.DepthOrArraySize = 8;
   check_srv_accept(&srv, &res, 0, 1, 1, 6, 0);
   {
      struct d3d12_texture_view_params params;

      res.DepthOrArraySize = 7;
      srv.TexCube.First2DArrayFace = 2;
      CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                                "NumCubes", 1,
                                "with First2DArrayFace does not fit in the "
                                "resource's array layers (6 faces per cube)");
   }

   /* 视图格式集合（D3D12 的格式转换规则，与建图像的格式列表同一个函数）：
    * 有类型的 R8G8B8A8_UNORM 资源收 UINT、SINT、_SRGB，不收 SNORM（族内但
    * 规则不允许）；带可转换格式表的资源收表内的族外格式。 */
   res = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                       DXGI_FORMAT_R8G8B8A8_UNORM);
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UINT, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);
   srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
   check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);
   {
      static const DXGI_FORMAT castable[] = {DXGI_FORMAT_R32_UINT,
                                             DXGI_FORMAT_R8G8B8A8_SNORM};
      struct d3d12_texture_view_params params;

      srv.Format = DXGI_FORMAT_R8G8B8A8_SNORM;
      CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                                "Format",
                                (unsigned)DXGI_FORMAT_R8G8B8A8_SNORM,
                                "is in the resource format's family but the "
                                "format casting rules do not allow it for this "
                                "resource format");
      res.pCastableFormats = castable;
      res.NumCastableFormats = 2;
      check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);
      srv.Format = DXGI_FORMAT_R32_UINT;
      check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);
      srv.Format = DXGI_FORMAT_R8G8B8A8_UINT;
      CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                                "Format",
                                (unsigned)DXGI_FORMAT_R8G8B8A8_UINT,
                                "is neither the resource's format nor one of "
                                "its castable formats");
   }

   /* 资源格式不属于任何族：视图只收同名格式。 */
   res = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                       DXGI_FORMAT_A8_UNORM);
   srv = make_srv(DXGI_FORMAT_A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);

   /* 资源 MipLevels 为 0 按完整链：16384 的二维是 15 级。 */
   res = make_resource(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, 0,
                       DXGI_FORMAT_R8G8B8A8_UNORM);
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 15;
   srv.Tex2D.ArraySize = 1;
   check_srv_accept(&srv, &res, 0, 15, 0, 1, 0);
}

/* 组 2：SRV 的拒绝。 */
static void
case_srv_reject(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 res, other;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   struct d3d12_texture_view_params params;

   res = resource_2d();

   /* 空指针。 */
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   {
      struct d3d12_texture_rules_error err = {"", 0, "", 0};

      CHECK(d3d12_texture_view_srv_params(&srv, &res, NULL, &err) == 0);
      check_error(&err, "out", 0, "is NULL");
   }
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, NULL, &res, "desc",
                             0, "is NULL");
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, NULL,
                "resource", 0, "is NULL");
   srv.hDrvResource = handle_for(NULL);
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "hDrvResource", 0, "is NULL");

   /* 资源类型：缓冲、0 与表外值。 */
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   other = make_resource(D3D12DDI_RT_BUFFER, 64, 1, 1, 1,
                         DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "ResourceType", 1, "is not a texture type");
   other = make_resource((D3D12DDI_RESOURCE_TYPE)0, 64, 64, 1, 1,
                         DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "ResourceType", 0, "is not a texture type");
   other = make_resource((D3D12DDI_RESOURCE_TYPE)5, 64, 64, 1, 1,
                         DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "ResourceType", 5, "is not a texture type");

   /* 视图维度：缓冲、0、6、7 与表外值。 */
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_BUFFER);
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ResourceDimension", 1, "is not a texture dimension");
   srv.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)0;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ResourceDimension", 0, "is not a texture dimension");
   srv.ResourceDimension =
      D3D12DDI_RD_RAYTRACING_ACCELERATION_STRUCTURE_0042;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ResourceDimension", 6, "is not a texture dimension");
   srv.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)7;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ResourceDimension", 7, "is not a texture dimension");
   srv.ResourceDimension = (D3D12DDI_RESOURCE_DIMENSION)0xFFFFFFFFu;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ResourceDimension", 0xFFFFFFFFu, "is not a texture dimension");

   /* 维度与资源维度不符。 */
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE1D);
   srv.Tex1D.MipLevels = 1;
   srv.Tex1D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ResourceDimension", 2,
                "does not match the resource's texture type");
   other = resource_1d();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "ResourceDimension", 3,
                "does not match the resource's texture type");
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE3D);
   srv.Tex3D.MipLevels = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ResourceDimension", 4,
                "does not match the resource's texture type");
   other = resource_3d();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "ResourceDimension", 3,
                "does not match the resource's texture type");
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
   srv.TexCube.MipLevels = 1;
   srv.TexCube.NumCubes = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "ResourceDimension", 5,
                "does not match the resource's texture type");

   /* 立方的三个资源条件：层数不少于 6（[参考: vkd3d-proton resource.c:866-869]）、宽高
    * 相等、单采样。 */
   other = make_resource(D3D12DDI_RT_TEXTURE2D, 128, 128, 5, 1,
                         DXGI_FORMAT_R8G8B8A8_UNORM);
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
   srv.TexCube.MipLevels = 1;
   srv.TexCube.NumCubes = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "DepthOrArraySize", 5, "is less than 6 for a cube view");
   other = make_resource(D3D12DDI_RT_TEXTURE2D, 128, 96, 12, 1,
                         DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "Width", 128,
                "is not equal to Height for a cube view");
   other = make_resource(D3D12DDI_RT_TEXTURE2D, 128, 128, 12, 1,
                         DXGI_FORMAT_R8G8B8A8_UNORM);
   other.SampleDesc.Count = 2;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "SampleDesc.Count", 2, "is not 1 for a cube view");

   /* 格式：UNKNOWN、族外、表外与两个资源族不同的组合。 */
   res = resource_2d();
   srv = make_srv(DXGI_FORMAT_UNKNOWN, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Format", 0, "is DXGI_FORMAT_UNKNOWN");
   srv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Format", 2, "is not in the resource format's family");
   srv.Format = (DXGI_FORMAT)116;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Format", 116, "is not in the resource format's family");
   srv.Format = DXGI_FORMAT_A4B4G4R4_UNORM;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Format", 191, "is not in the resource format's family");
   srv.Format = (DXGI_FORMAT)192;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Format", 192, "is not in the resource format's family");
   srv.Format = DXGI_FORMAT_FORCE_UINT;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Format", 0xFFFFFFFFu,
                "is not in the resource format's family");

   /* 资源格式不在族里：视图只能取同名格式。 */
   other = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                         DXGI_FORMAT_A8_UNORM);
   srv = make_srv(DXGI_FORMAT_R8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &other,
                "Format", (unsigned)DXGI_FORMAT_R8_UNORM,
                "is not the resource's format and the resource format is not "
                "in a family");

   /* mip 范围：起点越界、个数越界、0 与两个表外值。 */
   res = resource_2d();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MostDetailedMip = 4;
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "MipLevels", 1,
                "with MostDetailedMip does not fit in the resource's mip chain");
   srv.Tex2D.MostDetailedMip = 3;
   srv.Tex2D.MipLevels = 2;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "MipLevels", 2,
                "with MostDetailedMip does not fit in the resource's mip chain");
   srv.Tex2D.MostDetailedMip = 0;
   srv.Tex2D.MipLevels = 0;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "MipLevels", 0,
                "with MostDetailedMip does not fit in the resource's mip chain");
   srv.Tex2D.MipLevels = 5;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "MipLevels", 5,
                "with MostDetailedMip does not fit in the resource's mip chain");
   srv.Tex2D.MipLevels = 0xFFFFFFFFu;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "MipLevels", 0xFFFFFFFFu,
                "with MostDetailedMip does not fit in the resource's mip chain");

   /* 层范围：起点越界、个数越界、0 与两个表外值。 */
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.FirstArraySlice = 12;
   srv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ArraySize", 1,
                "with FirstArraySlice does not fit in the resource's array "
                "layers");
   srv.Tex2D.FirstArraySlice = 10;
   srv.Tex2D.ArraySize = 3;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ArraySize", 3,
                "with FirstArraySlice does not fit in the resource's array "
                "layers");
   srv.Tex2D.FirstArraySlice = 0;
   srv.Tex2D.ArraySize = 0;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ArraySize", 0,
                "with FirstArraySlice does not fit in the resource's array "
                "layers");
   srv.Tex2D.ArraySize = 0xFFFFFFFFu;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "ArraySize", 0xFFFFFFFFu,
                "with FirstArraySlice does not fit in the resource's array "
                "layers");

   /* 立方的面范围：NumCubes 0 与越界。 */
   res = resource_cube();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
   srv.TexCube.MipLevels = 1;
   srv.TexCube.First2DArrayFace = 0;
   srv.TexCube.NumCubes = 0;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "NumCubes", 0,
                "with First2DArrayFace does not fit in the resource's array "
                "layers (6 faces per cube)");
   srv.TexCube.NumCubes = 3;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "NumCubes", 3,
                "with First2DArrayFace does not fit in the resource's array "
                "layers (6 faces per cube)");
   srv.TexCube.First2DArrayFace = 6;
   srv.TexCube.NumCubes = 2;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "NumCubes", 2,
                "with First2DArrayFace does not fit in the resource's array "
                "layers (6 faces per cube)");

   /* 平面：带模板的资源只有 0 与 1；单平面资源只有 0；表外值。 */
   res = resource_depth_stencil();
   srv = make_srv(DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   srv.Tex2D.PlaneSlice = 2;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "PlaneSlice", 2, "is not inside the resource's planes");
   srv.Tex2D.PlaneSlice = 0xFFFFFFFFu;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "PlaneSlice", 0xFFFFFFFFu,
                "is not inside the resource's planes");
   res = resource_depth();
   srv.Format = DXGI_FORMAT_D32_FLOAT;
   srv.Tex2D.PlaneSlice = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "PlaneSlice", 1, "is not inside the resource's planes");

   /* 分量映射：缺恒置位、表外位、分量 6 与 7。 */
   res = resource_2d();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   srv.Shader4ComponentMapping = 0;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Shader4ComponentMapping", 0,
                "does not have the always-set bit 0x1000 avoiding zeroed "
                "memory");
   srv.Shader4ComponentMapping = 0x2000u;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Shader4ComponentMapping", 0x2000u,
                "has bits above the 13 encoded bits");
   srv.Shader4ComponentMapping = 0x1000u | 6u;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Shader4ComponentMapping", 0x1000u | 6u,
                "has a component value other than 0..5 (memory 0-3, force 0/1)");
   srv.Shader4ComponentMapping = 0x1000u | (7u << 9);
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                "Shader4ComponentMapping", 0x1000u | (7u << 9),
                "has a component value other than 0..5 (memory 0-3, force 0/1)");
}

/* 组 3：UAV 的合法与拒绝。 */
static void
case_uav(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 res;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   struct d3d12_texture_view_params params;

   /* 一维、二维与三维：合法范围。资源带 ALLOW_UNORDERED_ACCESS。 */
   res = resource_2d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   uav = make_uav(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   uav.Tex2D.MipSlice = 2;
   uav.Tex2D.FirstArraySlice = 3;
   uav.Tex2D.ArraySize = 4;
   check_uav_accept(&uav, &res, 2, 3, 4, 0);

   /* 32 位无类型资源带 UAV 标志：R32_UINT 的 UAV 收（D3D11 功能规范
    * 5.3.9.5）；同一资源不带 UAV 标志时 R32_UINT 不在视图格式集合里。 */
   uav.Format = DXGI_FORMAT_R32_UINT;
   check_uav_accept(&uav, &res, 2, 3, 4, 0);
   uav.Format = DXGI_FORMAT_R32_FLOAT;
   check_uav_accept(&uav, &res, 2, 3, 4, 0);
   uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;

   /* 二维深度：模板平面的 UAV。 */
   res = resource_depth_stencil();
   res.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL |
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
   uav = make_uav(DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12DDI_RD_TEXTURE2D);
   uav.Tex2D.MipSlice = 0;
   uav.Tex2D.FirstArraySlice = 0;
   uav.Tex2D.ArraySize = 1;
   uav.Tex2D.PlaneSlice = 1;
   check_uav_accept(&uav, &res, 0, 0, 1, 1);

   /* 三维：MipSlice 与 W 范围，每级 z 片减半。 */
   res = resource_3d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   uav = make_uav(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE3D);
   uav.Tex3D.MipSlice = 0;
   uav.Tex3D.FirstW = 4;
   uav.Tex3D.WSize = 8;
   check_uav_accept(&uav, &res, 0, 4, 8, 0);
   uav.Tex3D.MipSlice = 1;
   uav.Tex3D.FirstW = 2;
   uav.Tex3D.WSize = 4;
   check_uav_accept(&uav, &res, 1, 2, 4, 0);

   /* 4 倍 R32_UINT 的 UAV 资源：DDI 的 Tex2D 一支同时表达 API 的 TEXTURE2D 与
    * TEXTURE2DMS（数组同理），采样数在资源上。MipSlice 0、PlaneSlice 0 收下；
    * MipSlice 1 拒绝（多重采样图像只有一级 mip）；ArraySize 超出资源层数按原有
    * 规则拒绝。 */
   {
      D3D12DDIARG_CREATERESOURCE_0109 msaa =
         make_resource(D3D12DDI_RT_TEXTURE2D, 8, 8, 3, 1,
                       DXGI_FORMAT_R32_UINT);

      msaa.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
      msaa.SampleDesc.Count = 4;
      uav = make_uav(DXGI_FORMAT_R32_UINT, D3D12DDI_RD_TEXTURE2D);
      uav.Tex2D.MipSlice = 0;
      uav.Tex2D.FirstArraySlice = 1;
      uav.Tex2D.ArraySize = 2;
      uav.Tex2D.PlaneSlice = 0;
      check_uav_accept(&uav, &msaa, 0, 1, 2, 0);

      uav.Tex2D.MipSlice = 1;
      CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &msaa,
                   "MipSlice", 1,
                   "is not 0 on a UAV of a multisampled texture: a "
                   "multisampled image has one mip level");
      uav.Tex2D.MipSlice = 0;
      uav.Tex2D.FirstArraySlice = 2;
      uav.Tex2D.ArraySize = 2;
      CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &msaa,
                   "ArraySize", 2,
                   "with FirstArraySlice does not fit in the resource's array "
                   "layers");
   }

   /* 一维。 */
   res = resource_1d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   uav = make_uav(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE1D);
   uav.Tex1D.MipSlice = 1;
   uav.Tex1D.FirstArraySlice = 1;
   uav.Tex1D.ArraySize = 2;
   check_uav_accept(&uav, &res, 1, 1, 2, 0);

   /* 拒绝：立方维度、缺 UAV 标志、mip 与范围、平面、格式。 */
   res = resource_cube();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   uav = make_uav(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "ResourceDimension", 5, "a UAV does not have a cube view");
   res = resource_2d();
   uav = make_uav(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   uav.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "Flags", 0,
                "the resource was not created with ALLOW_UNORDERED_ACCESS");

   /* 缓冲维度：带计数器的 UAV 走缓冲视图的路径，本头文件只收纹理维度。 */
   uav.ResourceDimension = D3D12DDI_RD_BUFFER;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "ResourceDimension", 1, "is not a texture dimension");

   res = resource_2d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   uav = make_uav(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   uav.Tex2D.MipSlice = 4;
   uav.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "MipSlice", 4, "is not inside the resource's mip chain");
   uav.Tex2D.MipSlice = 0;
   uav.Tex2D.FirstArraySlice = 12;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "ArraySize", 1,
                "with FirstArraySlice does not fit in the resource's array "
                "layers");
   uav.Tex2D.FirstArraySlice = 0;
   uav.Tex2D.PlaneSlice = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "PlaneSlice", 1, "is not inside the resource's planes");
   uav.Tex2D.PlaneSlice = 0;
   uav.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "Format", 2, "is not in the resource format's family");

   /* 三维的 W 范围：WSize 0、起点越界、这一级 mip 的 z 片不够。 */
   res = resource_3d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   uav = make_uav(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE3D);
   uav.Tex3D.MipSlice = 0;
   uav.Tex3D.FirstW = 0;
   uav.Tex3D.WSize = 0;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "WSize", 0,
                "with FirstWSlice does not fit in the resource's depth at "
                "MipSlice");
   uav.Tex3D.WSize = 8;
   uav.Tex3D.FirstW = 16;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "WSize", 8,
                "with FirstWSlice does not fit in the resource's depth at "
                "MipSlice");
   uav.Tex3D.MipSlice = 1;
   uav.Tex3D.FirstW = 6;
   uav.Tex3D.WSize = 4;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_uav_params, &uav, &res,
                "WSize", 4,
                "with FirstWSlice does not fit in the resource's depth at "
                "MipSlice");
}

/* 组 4：RTV 的合法与拒绝。 */
static void
case_rtv(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 res;
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 rtv;
   struct d3d12_texture_view_params params;

   /* 二维：资源的 ALLOW_RENDER_TARGET，子范围与平面 0。 */
   res = resource_2d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   rtv = make_rtv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   rtv.Tex2D.MipSlice = 2;
   rtv.Tex2D.FirstArraySlice = 2;
   rtv.Tex2D.ArraySize = 3;
   check_rtv_accept(&rtv, &res, 2, 2, 3, 0);

   /* 一维。 */
   res = resource_1d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   rtv = make_rtv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE1D);
   rtv.Tex1D.MipSlice = 1;
   rtv.Tex1D.FirstArraySlice = 0;
   rtv.Tex1D.ArraySize = 4;
   check_rtv_accept(&rtv, &res, 1, 0, 4, 0);

   /* 三维：W 范围。 */
   res = resource_3d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   rtv = make_rtv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE3D);
   rtv.Tex3D.MipSlice = 0;
   rtv.Tex3D.FirstW = 2;
   rtv.Tex3D.WSize = 4;
   check_rtv_accept(&rtv, &res, 0, 2, 4, 0);
   rtv.Tex3D.MipSlice = 1;
   rtv.Tex3D.FirstW = 0;
   rtv.Tex3D.WSize = 8;
   check_rtv_accept(&rtv, &res, 1, 0, 8, 0);

   /* 立方。 */
   res = resource_cube();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   rtv = make_rtv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
   rtv.TexCube.MipSlice = 0;
   rtv.TexCube.FirstArraySlice = 6;
   rtv.TexCube.ArraySize = 6;
   check_rtv_accept(&rtv, &res, 0, 6, 6, 0);

   /* 拒绝：缺 RT 标志、mip 与层、平面、族外格式、W 范围。 */
   res = resource_2d();
   rtv = make_rtv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   rtv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_rtv_params, &rtv, &res,
                "Flags", 0,
                "the resource was not created with ALLOW_RENDER_TARGET");
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   rtv.Tex2D.MipSlice = 4;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_rtv_params, &rtv, &res,
                "MipSlice", 4, "is not inside the resource's mip chain");
   rtv.Tex2D.MipSlice = 0;
   rtv.Tex2D.FirstArraySlice = 12;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_rtv_params, &rtv, &res,
                "ArraySize", 1,
                "with FirstArraySlice does not fit in the resource's array "
                "layers");
   rtv.Tex2D.FirstArraySlice = 0;
   rtv.Tex2D.PlaneSlice = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_rtv_params, &rtv, &res,
                "PlaneSlice", 1, "is not inside the resource's planes");
   rtv.Tex2D.PlaneSlice = 0;
   rtv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_rtv_params, &rtv, &res,
                "Format", 2, "is not in the resource format's family");

   res = resource_3d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   rtv = make_rtv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE3D);
   rtv.Tex3D.MipSlice = 0;
   rtv.Tex3D.FirstW = 0;
   rtv.Tex3D.WSize = 20;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_rtv_params, &rtv, &res,
                "WSize", 20,
                "with FirstWSlice does not fit in the resource's depth at "
                "MipSlice");
}

/* 组 5：DSV 的合法与拒绝。 */
static void
case_dsv(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 res;
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW dsv;
   struct d3d12_texture_view_params params;

   /* 二维：带模板的资源，四个只读标志组合都收；平面固定 0。 */
   res = resource_depth_stencil();
   dsv = make_dsv(DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12DDI_RD_TEXTURE2D,
                  D3D12DDI_CREATE_DSV_FLAG_NONE);
   dsv.Tex2D.MipSlice = 0;
   dsv.Tex2D.FirstArraySlice = 0;
   dsv.Tex2D.ArraySize = 1;
   check_dsv_accept(&dsv, &res, 0, 0, 1);
   dsv.Flags = D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH;
   check_dsv_accept(&dsv, &res, 0, 0, 1);
   dsv.Flags = D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL;
   check_dsv_accept(&dsv, &res, 0, 0, 1);
   dsv.Flags = (D3D12DDI_CREATE_DEPTH_STENCIL_VIEW_FLAGS)(
      D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH |
      D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL);
   check_dsv_accept(&dsv, &res, 0, 0, 1);
   dsv.Flags = D3D12DDI_CREATE_DSV_FLAG_NONE;

   /* 只有深度平面：只收 READ_ONLY_DEPTH。 */
   res = resource_depth();
   dsv = make_dsv(DXGI_FORMAT_D32_FLOAT, D3D12DDI_RD_TEXTURE2D,
                  D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH);
   dsv.Tex2D.MipSlice = 0;
   dsv.Tex2D.FirstArraySlice = 0;
   dsv.Tex2D.ArraySize = 1;
   check_dsv_accept(&dsv, &res, 0, 0, 1);

   /* 一维与立方。 */
   res = make_resource(D3D12DDI_RT_TEXTURE1D, 512, 1, 1, 1,
                       DXGI_FORMAT_D32_FLOAT);
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   dsv = make_dsv(DXGI_FORMAT_D32_FLOAT, D3D12DDI_RD_TEXTURE1D,
                  D3D12DDI_CREATE_DSV_FLAG_NONE);
   dsv.Tex1D.MipSlice = 0;
   dsv.Tex1D.FirstArraySlice = 0;
   dsv.Tex1D.ArraySize = 1;
   check_dsv_accept(&dsv, &res, 0, 0, 1);
   res = resource_cube();
   res.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   dsv = make_dsv(DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12DDI_RD_TEXTURECUBE,
                  D3D12DDI_CREATE_DSV_FLAG_NONE);
   dsv.TexCube.MipSlice = 0;
   dsv.TexCube.FirstArraySlice = 6;
   dsv.TexCube.ArraySize = 6;
   check_dsv_accept(&dsv, &res, 0, 6, 6);

   /* 拒绝：三维视图、缺 DS 标志、只读模板位在只有深度的资源上、表外标志、
    * 族外格式与颜色族、mip 与层。 */
   res = resource_3d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   dsv = make_dsv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE3D,
                  D3D12DDI_CREATE_DSV_FLAG_NONE);
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_dsv_params, &dsv, &res,
                "ResourceDimension", 4, "a DSV does not have a 3D view");

   res = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                       DXGI_FORMAT_D32_FLOAT);
   dsv = make_dsv(DXGI_FORMAT_D32_FLOAT, D3D12DDI_RD_TEXTURE2D,
                  D3D12DDI_CREATE_DSV_FLAG_NONE);
   dsv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_dsv_params, &dsv, &res,
                "Flags", 0,
                "the resource was not created with ALLOW_DEPTH_STENCIL");
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   dsv.Flags = D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_dsv_params, &dsv, &res,
                "Flags", 2,
                "asks for a read-only stencil but the resource has no stencil "
                "plane");
   dsv.Flags = (D3D12DDI_CREATE_DEPTH_STENCIL_VIEW_FLAGS)4;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_dsv_params, &dsv, &res,
                "Flags", 4,
                "has bits other than READ_ONLY_DEPTH (0x1) and "
                "READ_ONLY_STENCIL (0x2)");
   dsv.Flags = (D3D12DDI_CREATE_DEPTH_STENCIL_VIEW_FLAGS)0xFFFFFFFFu;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_dsv_params, &dsv, &res,
                "Flags", 0xFFFFFFFFu,
                "has bits other than READ_ONLY_DEPTH (0x1) and "
                "READ_ONLY_STENCIL (0x2)");
   dsv.Flags = D3D12DDI_CREATE_DSV_FLAG_NONE;
   dsv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_dsv_params, &dsv, &res,
                "Format", 28, "is not in the resource format's family");

   res = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                       DXGI_FORMAT_R8G8B8A8_UNORM);
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   dsv = make_dsv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D,
                  D3D12DDI_CREATE_DSV_FLAG_NONE);
   dsv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_dsv_params, &dsv, &res,
                "Format", 28,
                "the resource format is not a depth-stencil family");

   res = resource_depth_stencil();
   dsv = make_dsv(DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12DDI_RD_TEXTURE2D,
                  D3D12DDI_CREATE_DSV_FLAG_NONE);
   dsv.Tex2D.MipSlice = 1;
   dsv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_dsv_params, &dsv, &res,
                "MipSlice", 1, "is not inside the resource's mip chain");
   dsv.Tex2D.MipSlice = 0;
   dsv.Tex2D.FirstArraySlice = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_dsv_params, &dsv, &res,
                "ArraySize", 1,
                "with FirstArraySlice does not fit in the resource's array "
                "layers");
}

/* 组 6：无类型与深度格式逐个输入；mip、层、宽高与采样数的边界取值。 */
static void
case_formats_and_bounds(void)
{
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
   static const DXGI_FORMAT depth[] = {
      DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
      DXGI_FORMAT_D32_FLOAT,
      DXGI_FORMAT_D24_UNORM_S8_UINT,
      DXGI_FORMAT_D16_UNORM,
   };
   static const unsigned sample_counts[] = {0, 1, 2, 3, 4, 8, 16, 32, 33};
   D3D12DDIARG_CREATERESOURCE_0109 res;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   struct d3d12_texture_view_params params;
   unsigned i;

   /* 全部无类型格式：资源与视图同名，落在族里（两个带模板的族是 2 平面，
    * 视图看深度平面 0）。 */
   for (i = 0; i < sizeof(typeless) / sizeof(typeless[0]); i++) {
      res = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1, typeless[i]);
      srv = make_srv(typeless[i], D3D12DDI_RD_TEXTURE2D);
      srv.Tex2D.MipLevels = 1;
      srv.Tex2D.ArraySize = 1;
      srv.Tex2D.PlaneSlice = 0;
      check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);
   }

   /* 四个深度格式：带 DS 标志的资源。两个带模板的族另收模板平面；只有深度
    * 平面的两个格式在平面 1 拒绝。 */
   for (i = 0; i < sizeof(depth) / sizeof(depth[0]); i++) {
      res = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1, depth[i]);
      res.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
      srv = make_srv(depth[i], D3D12DDI_RD_TEXTURE2D);
      srv.Tex2D.MipLevels = 1;
      srv.Tex2D.ArraySize = 1;
      check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);

      srv.Tex2D.PlaneSlice = 1;
      if (depth[i] == DXGI_FORMAT_D24_UNORM_S8_UINT ||
          depth[i] == DXGI_FORMAT_D32_FLOAT_S8X24_UINT) {
         check_srv_accept(&srv, &res, 0, 1, 0, 1, 1);
      } else {
         struct d3d12_texture_rules_error err = {"", 0, "", 0};
         struct d3d12_texture_view_params out;

         memset(&out, 0xA5, sizeof(out));
         CHECK(d3d12_texture_view_srv_params(&srv, &res, &out, &err) == 0);
         check_error(&err, "PlaneSlice", 1,
                     "is not inside the resource's planes");
         CHECK(out.format == 0xA5A5A5A5u);
      }
   }

   /* mip 取 0、1、15、16 的资源：资源 MipLevels 0 按完整链，16 级与视图
    * 个数都按原值。 */
   {
      static const unsigned mips[] = {0, 1, 15, 16};

      for (i = 0; i < sizeof(mips) / sizeof(mips[0]); i++) {
         unsigned full = mips[i] != 0
                            ? mips[i]
                            : d3d12_texture_rules_full_mip_count(16384, 16384,
                                                                 1);

         res = make_resource(D3D12DDI_RT_TEXTURE2D, 16384, 16384, 1, mips[i],
                             DXGI_FORMAT_R8G8B8A8_UNORM);
         srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
         srv.Tex2D.MipLevels = full;
         srv.Tex2D.ArraySize = 1;
         check_srv_accept(&srv, &res, 0, full, 0, 1, 0);
         srv.Tex2D.MipLevels = full + 1;
         CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                      "MipLevels", full + 1,
                      "with MostDetailedMip does not fit in the resource's "
                      "mip chain");
      }
   }

   /* 层数取 0、1、6、2048、2049：资源给的层数就是上限。 */
   {
      static const unsigned layers[] = {0, 1, 6, 2048, 2049};

      for (i = 0; i < sizeof(layers) / sizeof(layers[0]); i++) {
         res = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, layers[i], 1,
                             DXGI_FORMAT_R8G8B8A8_UNORM);
         srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
         srv.Tex2D.MipLevels = 1;
         srv.Tex2D.FirstArraySlice = 0;
         srv.Tex2D.ArraySize = layers[i];
         if (layers[i] == 0) {
            CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
               "ArraySize", 0,
               "with FirstArraySlice does not fit in the resource's array "
               "layers");
         } else {
            check_srv_accept(&srv, &res, 0, 1, 0, layers[i], 0);
            srv.Tex2D.ArraySize = layers[i] + 1;
            CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
               "ArraySize", layers[i] + 1,
               "with FirstArraySlice does not fit in the resource's array "
               "layers");
         }
      }
   }

   /* 立方视图与宽高、采样数的边界：宽高相等是量，采样数只有 1 收。 */
   {
      static const unsigned widths[] = {0, 1, 16384, 16385};

      for (i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
         res = make_resource(D3D12DDI_RT_TEXTURE2D, widths[i], widths[i], 6, 1,
                             DXGI_FORMAT_R8G8B8A8_UNORM);
         srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
         srv.TexCube.MipLevels = 1;
         srv.TexCube.NumCubes = 1;
         check_srv_accept(&srv, &res, 0, 1, 0, 6, 0);
      }
      res = make_resource(D3D12DDI_RT_TEXTURE2D, 16385, 16384, 6, 1,
                          DXGI_FORMAT_R8G8B8A8_UNORM);
      srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
      srv.TexCube.MipLevels = 1;
      srv.TexCube.NumCubes = 1;
      CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                   "Width", 16385,
                   "is not equal to Height for a cube view");
   }
   for (i = 0; i < sizeof(sample_counts) / sizeof(sample_counts[0]); i++) {
      res = make_resource(D3D12DDI_RT_TEXTURE2D, 128, 128, 6, 1,
                          DXGI_FORMAT_R8G8B8A8_UNORM);
      res.SampleDesc.Count = sample_counts[i];
      srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
      srv.TexCube.MipLevels = 1;
      srv.TexCube.NumCubes = 1;
      if (sample_counts[i] == 1) {
         check_srv_accept(&srv, &res, 0, 1, 0, 6, 0);
      } else {
         CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
            "SampleDesc.Count", sample_counts[i],
            "is not 1 for a cube view");
      }
   }

   /* 三维的 z 片：资源深度取 0、1、6、2048、2049，WSize 以这一级 mip 的
    * 片数为上限。 */
   {
      static const unsigned depths[] = {0, 1, 6, 2048, 2049};

      for (i = 0; i < sizeof(depths) / sizeof(depths[0]); i++) {
         res = make_resource(D3D12DDI_RT_TEXTURE3D, 64, 64, depths[i], 1,
                             DXGI_FORMAT_R8G8B8A8_UNORM);
         res.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
         /* 深度 0 的 z 片上限按 1（每级最少 1 片）；其余按资源给的深度。 */
         {
            D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 rtv =
               make_rtv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE3D);
            unsigned w_size = depths[i] != 0 ? depths[i] : 1;

            rtv.Tex3D.MipSlice = 0;
            rtv.Tex3D.FirstW = 0;
            rtv.Tex3D.WSize = w_size;
            check_rtv_accept(&rtv, &res, 0, 0, w_size, 0);
            rtv.Tex3D.WSize = w_size + 1;
            CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_rtv_params, &rtv, &res,
               "WSize", w_size + 1,
               "with FirstWSlice does not fit in the resource's depth at "
               "MipSlice");
         }
      }
   }
}

/* 组 7：分量映射的取值与解码。 */
static void
case_component_mapping(void)
{
   static const unsigned accepted[] = {
      D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY,
      0x1000u, /* (0,0,0,0) */
      0x1001u, /* (1,0,0,0) */
      0x1004u, /* (force 0,0,0,0) */
      0x1020u, /* (0,force 0,0,0) */
      0x1053u, /* (3,2,1,0) */
      0x1249u, /* (1,1,1,1) */
      0x1492u, /* (2,2,2,2) */
      0x1924u, /* (force 0 ×4) */
      0x1B6Du, /* (force 1 ×4) */
   };
   static const unsigned expected[][4] = {
      {0, 1, 2, 3}, {0, 0, 0, 0}, {1, 0, 0, 0}, {4, 0, 0, 0},
      {0, 4, 0, 0}, {3, 2, 1, 0}, {1, 1, 1, 1}, {2, 2, 2, 2},
      {4, 4, 4, 4}, {5, 5, 5, 5},
   };
   static const unsigned invalid[] = {
      0x0000u, /* 缺恒置位 */
      0x2000u, /* 13 位以上 */
      0x1000u | 6u,
      0x1000u | (7u << 9),
      0x1FFFu, /* 四个分量都是 7 */
   };
   D3D12DDIARG_CREATERESOURCE_0109 res;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   struct d3d12_texture_view_params params;
   unsigned components[4];
   unsigned i;

   res = resource_2d();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;

   for (i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
      srv.Shader4ComponentMapping = accepted[i];
      check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);
      CHECK(d3d12_texture_view_component_mapping_decode(accepted[i],
                                                        components) == 1);
      CHECK(components[0] == expected[i][0]);
      CHECK(components[1] == expected[i][1]);
      CHECK(components[2] == expected[i][2]);
      CHECK(components[3] == expected[i][3]);
   }

   for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
      memset(components, 0xA5, sizeof(components));
      CHECK(d3d12_texture_view_component_mapping_decode(invalid[i],
                                                        components) == 0);
      CHECK(components[0] == 0xA5A5A5A5u);
      srv.Shader4ComponentMapping = invalid[i];
      if (invalid[i] == 0) {
         CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
            "Shader4ComponentMapping", invalid[i],
            "does not have the always-set bit 0x1000 avoiding zeroed memory");
      } else if ((invalid[i] & ~0x1FFFu) != 0) {
         CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
            "Shader4ComponentMapping", invalid[i],
            "has bits above the 13 encoded bits");
      } else {
         CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
            "Shader4ComponentMapping", invalid[i],
            "has a component value other than 0..5 (memory 0-3, force 0/1)");
      }
   }
}

/* 组 7b：视图格式看的平面、二维 PlaneSlice 与视图格式的一致性、SRV 的固有
 * 重排与合成（参考 vkd3d-proton 的 vkd3d_set_view_swizzle_for_format 与
 * vk_component_mapping_compose）。 */
static void
case_format_plane_and_swizzle(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 res;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   struct d3d12_texture_view_params params;
   unsigned out[4];

   CHECK(d3d12_format_view_plane(DXGI_FORMAT_X24_TYPELESS_G8_UINT) ==
         1);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) ==
         1);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_R24_UNORM_X8_TYPELESS) ==
         0);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS) ==
         0);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_D24_UNORM_S8_UINT) == -1);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_R8G8B8A8_UNORM) == -1);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_UNKNOWN) == -1);
   CHECK(d3d12_format_view_plane(DXGI_FORMAT_FORCE_UINT) == -1);

   /* R24G8_TYPELESS 的深度模板资源：X24 的 SRV 在平面 1 收、平面 0 拒；R24
    * 的 SRV 在平面 0 收、平面 1 拒。 */
   res = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 1, 1,
                       DXGI_FORMAT_R24G8_TYPELESS);
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   srv = make_srv(DXGI_FORMAT_X24_TYPELESS_G8_UINT, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   srv.Tex2D.PlaneSlice = 1;
   check_srv_accept(&srv, &res, 0, 1, 0, 1, 1);
   srv.Tex2D.PlaneSlice = 0;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                             "PlaneSlice", 0,
                             "does not select the plane that the view format "
                             "reads (stencil formats read plane 1, depth-only "
                             "formats read plane 0)");
   srv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
   check_srv_accept(&srv, &res, 0, 1, 0, 1, 0);
   srv.Tex2D.PlaneSlice = 1;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                             "PlaneSlice", 1,
                             "does not select the plane that the view format "
                             "reads (stencil formats read plane 1, depth-only "
                             "formats read plane 0)");

   /* 立方的模板视图没有平面切片：照收，aspect 由格式决定（d3d12_texture_view.c）。 */
   res = make_resource(D3D12DDI_RT_TEXTURE2D, 64, 64, 6, 1,
                       DXGI_FORMAT_R32G8X24_TYPELESS);
   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL;
   srv = make_srv(DXGI_FORMAT_X32_TYPELESS_G8X24_UINT,
                  D3D12DDI_RD_TEXTURECUBE);
   srv.TexCube.MipLevels = 1;
   srv.TexCube.NumCubes = 1;
   check_srv_accept(&srv, &res, 0, 1, 0, 6, 0);

   /* 固有重排：模板 {0, R, 0, 0}、B8G8R8X8 的 A 为 1、其余恒等。 */
   d3d12_texture_view_format_swizzle(DXGI_FORMAT_X24_TYPELESS_G8_UINT, out);
   CHECK(out[0] == 4 && out[1] == 0 && out[2] == 4 && out[3] == 4);
   d3d12_texture_view_format_swizzle(DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, out);
   CHECK(out[0] == 4 && out[1] == 0 && out[2] == 4 && out[3] == 4);
   d3d12_texture_view_format_swizzle(DXGI_FORMAT_B8G8R8X8_UNORM, out);
   CHECK(out[0] == 0 && out[1] == 1 && out[2] == 2 && out[3] == 5);
   d3d12_texture_view_format_swizzle(DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, out);
   CHECK(out[3] == 5);
   d3d12_texture_view_format_swizzle(DXGI_FORMAT_B8G8R8X8_TYPELESS, out);
   CHECK(out[0] == 0 && out[1] == 1 && out[2] == 2 && out[3] == 3);
   d3d12_texture_view_format_swizzle(DXGI_FORMAT_R8G8B8A8_UNORM, out);
   CHECK(out[0] == 0 && out[1] == 1 && out[2] == 2 && out[3] == 3);

   /* 合成：恒等映射得到固有重排；应用读 .g（映射 {1,1,1,1}）在模板格式上得到
    * 模板值（R）；强制 0 与 1 原样保留；非法映射回 0 不写 out。 */
   CHECK(d3d12_texture_view_srv_swizzle(
            DXGI_FORMAT_X24_TYPELESS_G8_UINT,
            D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY, out) == 1);
   CHECK(out[0] == 4 && out[1] == 0 && out[2] == 4 && out[3] == 4);
   CHECK(d3d12_texture_view_srv_swizzle(
            DXGI_FORMAT_X24_TYPELESS_G8_UINT,
            D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET | (1u << 0) |
               (1u << 3) | (1u << 6) | (1u << 9),
            out) == 1);
   CHECK(out[0] == 0 && out[1] == 0 && out[2] == 0 && out[3] == 0);
   CHECK(d3d12_texture_view_srv_swizzle(
            DXGI_FORMAT_B8G8R8X8_UNORM,
            D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET | (3u << 0) |
               (4u << 3) | (5u << 6) | (0u << 9),
            out) == 1);
   CHECK(out[0] == 5 && out[1] == 4 && out[2] == 5 && out[3] == 0);
   out[0] = 9;
   CHECK(d3d12_texture_view_srv_swizzle(DXGI_FORMAT_R8G8B8A8_UNORM, 0, out) ==
         0);
   CHECK(out[0] == 9);
}

/* 组 8：最小 LOD 与缓存键。最小 LOD 按 vkd3d-proton 在视图上钳制
 * （[参考: vkd3d-proton resource.c:5786-5812]）：ResourceMinLODClamp 换成 24.8 定点进键；不高于视图
 * 第一级时记 0；高过视图最后一级时拒绝（调用方写空描述）。 */
static void
case_params_and_min_lod(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 res;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv, srv2;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 rtv;
   D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW dsv;
   struct d3d12_texture_view_params a, b, c;
   struct d3d12_texture_view_params params;
   unsigned i;

   /* 定点换算：0、小数、四舍五入、NaN、负数、两个无穷与很大的数。 */
   CHECK(d3d12_texture_view_min_lod_fixed(0.0f) == 0);
   CHECK(d3d12_texture_view_min_lod_fixed(1.0f) == 256);
   CHECK(d3d12_texture_view_min_lod_fixed(1.5f) == 384);
   CHECK(d3d12_texture_view_min_lod_fixed(0.001f) == 0);
   CHECK(d3d12_texture_view_min_lod_fixed(0.002f) == 1);
   CHECK(d3d12_texture_view_min_lod_fixed(-1.0f) == 0);
   {
      static const unsigned specials[] = {0x7FC00000u, 0x7F800000u,
                                          0xFF800000u, 0x7F7FFFFFu};
      float value;

      memcpy(&value, &specials[0], sizeof(value));
      CHECK(d3d12_texture_view_min_lod_fixed(value) == 0);
      memcpy(&value, &specials[1], sizeof(value));
      CHECK(d3d12_texture_view_min_lod_fixed(value) ==
            D3D12_TEXTURE_VIEW_MIN_LOD_MAX);
      memcpy(&value, &specials[2], sizeof(value));
      CHECK(d3d12_texture_view_min_lod_fixed(value) == 0);
      memcpy(&value, &specials[3], sizeof(value));
      CHECK(d3d12_texture_view_min_lod_fixed(value) ==
            D3D12_TEXTURE_VIEW_MIN_LOD_MAX);
   }

   /* 四级 mip 的资源、整链 SRV：钳制值 0、1、1.5 收下；3（最后一级）收下；
    * 3.5 与正无穷高过最后一级，拒绝；NaN 按 0。 */
   res = resource_2d();
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 4;
   srv.Tex2D.ArraySize = 1;
   {
      static const struct {
         float clamp;
         unsigned fixed;
      } accept[] = {{0.0f, 0}, {1.0f, 256}, {1.5f, 384}, {3.0f, 768}};

      for (i = 0; i < sizeof(accept) / sizeof(accept[0]); i++) {
         srv.Tex2D.ResourceMinLODClamp = accept[i].clamp;
         memset(&a, 0, sizeof(a));
         CHECK(d3d12_texture_view_srv_params(&srv, &res, &a, NULL) == 1);
         CHECK(a.min_lod_fixed == accept[i].fixed);
      }
   }
   srv.Tex2D.ResourceMinLODClamp = 3.5f;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                             "ResourceMinLODClamp", 896,
                             "(24.8 fixed point) is above the view's last mip "
                             "level, the view reads as empty");
   {
      unsigned bits = 0x7F800000u;
      float value;

      memcpy(&value, &bits, sizeof(value));
      srv.Tex2D.ResourceMinLODClamp = value;
      CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                                "ResourceMinLODClamp",
                                D3D12_TEXTURE_VIEW_MIN_LOD_MAX,
                                "(24.8 fixed point) is above the view's last "
                                "mip level, the view reads as empty");
      bits = 0x7FC00000u;
      memcpy(&value, &bits, sizeof(value));
      srv.Tex2D.ResourceMinLODClamp = value;
      memset(&a, 0, sizeof(a));
      CHECK(d3d12_texture_view_srv_params(&srv, &res, &a, NULL) == 1);
      CHECK(a.min_lod_fixed == 0);
   }

   /* 钳制值是绝对 mip 号：视图从第 1 级起两级时，1 不高于第一级记 0，1.5 记
    * 384，2.5 高过最后一级（2）拒绝。一维、三维、立方同样读各自的字段。 */
   srv.Tex2D.MostDetailedMip = 1;
   srv.Tex2D.MipLevels = 2;
   srv.Tex2D.ResourceMinLODClamp = 1.0f;
   CHECK(d3d12_texture_view_srv_params(&srv, &res, &a, NULL) == 1);
   CHECK(a.min_lod_fixed == 0);
   srv.Tex2D.ResourceMinLODClamp = 1.5f;
   CHECK(d3d12_texture_view_srv_params(&srv, &res, &a, NULL) == 1);
   CHECK(a.min_lod_fixed == 384);
   srv.Tex2D.ResourceMinLODClamp = 2.5f;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                             "ResourceMinLODClamp", 640,
                             "(24.8 fixed point) is above the view's last mip "
                             "level, the view reads as empty");
   {
      D3D12DDIARG_CREATERESOURCE_0109 r1 = resource_1d();
      D3D12DDIARG_CREATERESOURCE_0109 r3 = resource_3d();
      D3D12DDIARG_CREATERESOURCE_0109 rc = resource_cube();

      srv2 = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE1D);
      srv2.Tex1D.MipLevels = 3;
      srv2.Tex1D.ArraySize = 1;
      srv2.Tex1D.ResourceMinLODClamp = 1.25f;
      CHECK(d3d12_texture_view_srv_params(&srv2, &r1, &a, NULL) == 1);
      CHECK(a.min_lod_fixed == 320);
      srv2 = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE3D);
      srv2.Tex3D.MipLevels = 4;
      srv2.Tex3D.ResourceMinLODClamp = 2.0f;
      CHECK(d3d12_texture_view_srv_params(&srv2, &r3, &a, NULL) == 1);
      CHECK(a.min_lod_fixed == 512);
      srv2 = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURECUBE);
      srv2.TexCube.MipLevels = 3;
      srv2.TexCube.NumCubes = 1;
      srv2.TexCube.ResourceMinLODClamp = 0.5f;
      CHECK(d3d12_texture_view_srv_params(&srv2, &rc, &a, NULL) == 1);
      CHECK(a.min_lod_fixed == 128);
   }

   /* 缓存键：同一描述相等；最小 LOD 不同不相等（写在纹理描述里）。 */
   srv = make_srv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 4;
   srv.Tex2D.ArraySize = 1;
   srv.Tex2D.ResourceMinLODClamp = 1.5f;
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   CHECK(d3d12_texture_view_srv_params(&srv, &res, &a, NULL) == 1);
   CHECK(d3d12_texture_view_srv_params(&srv, &res, &b, NULL) == 1);
   CHECK(d3d12_texture_view_params_equal(&a, &b) == 1);
   srv2 = srv;
   srv2.Tex2D.ResourceMinLODClamp = 3.0f;
   CHECK(d3d12_texture_view_srv_params(&srv2, &res, &b, NULL) == 1);
   CHECK(d3d12_texture_view_params_equal(&a, &b) == 0);

   /* 资源不同：不相等。 */
   srv2 = srv;
   srv2.hDrvResource = handle_for(&resource_b);
   CHECK(d3d12_texture_view_srv_params(&srv2, &res, &c, NULL) == 1);
   CHECK(d3d12_texture_view_params_equal(&a, &c) == 0);
   CHECK(d3d12_texture_view_params_equal(&a, NULL) == 0);
   CHECK(d3d12_texture_view_params_equal(NULL, &a) == 0);

   /* 格式与 mip 范围不同：不相等。 */
   srv2 = srv;
   srv2.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
   CHECK(d3d12_texture_view_srv_params(&srv2, &res, &b, NULL) == 1);
   CHECK(d3d12_texture_view_params_equal(&a, &b) == 0);
   srv2 = srv;
   srv2.Tex2D.MostDetailedMip = 1;
   srv2.Tex2D.MipLevels = 1;
   srv2.Tex2D.ResourceMinLODClamp = 0.0f;
   CHECK(d3d12_texture_view_srv_params(&srv2, &res, &b, NULL) == 1);
   CHECK(b.base_mip == 1 && b.mip_count == 1);
   CHECK(d3d12_texture_view_params_equal(&a, &b) == 0);

   /* 类别与 DSV 只读标志：不相等。 */
   res = resource_depth_stencil();
   dsv = make_dsv(DXGI_FORMAT_D24_UNORM_S8_UINT, D3D12DDI_RD_TEXTURE2D,
                  D3D12DDI_CREATE_DSV_FLAG_NONE);
   dsv.Tex2D.ArraySize = 1;
   memset(&b, 0, sizeof(b));
   CHECK(d3d12_texture_view_dsv_params(&dsv, &res, &b, NULL) == 1);
   CHECK(d3d12_texture_view_params_equal(&a, &b) == 0);
   CHECK(b.min_lod_fixed == 0);
   dsv.Flags = D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH;
   CHECK(d3d12_texture_view_dsv_params(&dsv, &res, &c, NULL) == 1);
   CHECK(d3d12_texture_view_params_equal(&b, &c) == 0);
   dsv.Flags = D3D12DDI_CREATE_DSV_FLAG_NONE;

   /* 三类视图的最小 LOD 键为 0。纹理视图记录的辅助字节全为 0 由
    * d3d12_buffer_view_test.c 按写进描述符堆的记录核对。 */
   res = resource_2d();
   res.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   uav = make_uav(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   uav.Tex2D.ArraySize = 1;
   memset(&b, 0, sizeof(b));
   CHECK(d3d12_texture_view_uav_params(&uav, &res, &b, NULL) == 1);
   CHECK(b.min_lod_fixed == 0);

   res.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   rtv = make_rtv(DXGI_FORMAT_R8G8B8A8_UNORM, D3D12DDI_RD_TEXTURE2D);
   rtv.Tex2D.ArraySize = 1;
   memset(&b, 0, sizeof(b));
   CHECK(d3d12_texture_view_rtv_params(&rtv, &res, &b, NULL) == 1);
   CHECK(b.min_lod_fixed == 0);

   res = resource_depth();
   dsv = make_dsv(DXGI_FORMAT_D32_FLOAT, D3D12DDI_RD_TEXTURE2D,
                  D3D12DDI_CREATE_DSV_FLAG_NONE);
   dsv.Tex2D.ArraySize = 1;
   memset(&b, 0, sizeof(b));
   CHECK(d3d12_texture_view_dsv_params(&dsv, &res, &b, NULL) == 1);
   CHECK(b.min_lod_fixed == 0);
}

/* 视频平面格式（NV12、P010）的平面视图：视图格式须在公共层的
 * 视图兼容表里且该类别开；PlaneSlice 须等于视图格式读的平面。尺寸取
 * 探针与 mesa 实际使用的 320×240 与 1920×1080；格式号 103、104 是开发板
 * 上运行时查格式支持时原样传入的两个取值。 */
static void
case_video_plane_views(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 nv12, p010;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav;
   D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 rtv;
   struct d3d12_texture_view_params params;

   CHECK((unsigned)DXGI_FORMAT_NV12 == 103u);
   CHECK((unsigned)DXGI_FORMAT_P010 == 104u);

   /* NV12 320×240、三层、单级 mip，带渲染目标与无序访问两个
    * 标志（RTV 与 UAV 各核一个）。 */
   nv12 = make_resource(D3D12DDI_RT_TEXTURE2D, 320, 240, 3, 1,
                        DXGI_FORMAT_NV12);
   nv12.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;

   /* SRV 收：亮度 R8 平面 0；色度 R8G8 平面 1；数组第 1～2 层。 */
   srv = make_srv(DXGI_FORMAT_R8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   check_srv_accept(&srv, &nv12, 0, 1, 0, 1, 0);
   srv = make_srv(DXGI_FORMAT_R8G8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   srv.Tex2D.PlaneSlice = 1;
   check_srv_accept(&srv, &nv12, 0, 1, 0, 1, 1);
   srv = make_srv(DXGI_FORMAT_R8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 2;
   srv.Tex2D.FirstArraySlice = 1;
   check_srv_accept(&srv, &nv12, 0, 1, 1, 2, 0);

   /* SRV 拒：亮度格式配平面 1；资源格式本身不是平面的视图
    * 格式。 */
   srv = make_srv(DXGI_FORMAT_R8_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   srv.Tex2D.PlaneSlice = 1;
   CHECK_TEXTURE_VIEW_REJECT(
      d3d12_texture_view_srv_params, &srv, &nv12, "PlaneSlice", 1,
      "does not select the video plane that the view format reads (the "
      "luma formats read plane 0, the chroma formats read plane 1)");
   srv = make_srv(DXGI_FORMAT_NV12, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   CHECK_TEXTURE_VIEW_REJECT(
      d3d12_texture_view_srv_params, &srv, &nv12, "Format",
      (unsigned)DXGI_FORMAT_NV12,
      "is not a view format of a plane of this video format for this "
      "view class (the plane formats are listed next to the resource "
      "format)");

   /* UAV 收 R8_UINT 平面 0；RTV 收 R8G8_UNORM 平面 1。 */
   uav = make_uav(DXGI_FORMAT_R8_UINT, D3D12DDI_RD_TEXTURE2D);
   uav.Tex2D.ArraySize = 1;
   check_uav_accept(&uav, &nv12, 0, 0, 1, 0);
   rtv = make_rtv(DXGI_FORMAT_R8G8_UNORM, D3D12DDI_RD_TEXTURE2D);
   rtv.Tex2D.ArraySize = 1;
   rtv.Tex2D.PlaneSlice = 1;
   check_rtv_accept(&rtv, &nv12, 0, 0, 1, 1);

   /* P010 1920×1080：UAV 的 R32_UINT 平面 1 收；SRV 的 R32_UINT 拒
    * （兼容表里 R32_UINT 只作 UAV）。 */
   p010 = make_resource(D3D12DDI_RT_TEXTURE2D, 1920, 1080, 1, 1,
                        DXGI_FORMAT_P010);
   p010.Flags = D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   uav = make_uav(DXGI_FORMAT_R32_UINT, D3D12DDI_RD_TEXTURE2D);
   uav.Tex2D.ArraySize = 1;
   uav.Tex2D.PlaneSlice = 1;
   check_uav_accept(&uav, &p010, 0, 0, 1, 1);
   srv = make_srv(DXGI_FORMAT_R32_UINT, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   srv.Tex2D.PlaneSlice = 1;
   CHECK_TEXTURE_VIEW_REJECT(
      d3d12_texture_view_srv_params, &srv, &p010, "Format",
      (unsigned)DXGI_FORMAT_R32_UINT,
      "is not a view format of a plane of this video format for this "
      "view class (the plane formats are listed next to the resource "
      "format)");
}

/* 组 11：压缩资源的非压缩视图只许 1 级 mip、1 层（VulkanOn12.md 的
 * "Format List Casting"）。资源是 BC1_UNORM 256×256、9 级 mip，表
 * {R32G32_UINT}；另有一个 4 层的二维数组形状。视图格式是资源格式本身（压缩）时
 * 不受这一条限制。 */
static void
case_compressed_cast(void)
{
   static const DXGI_FORMAT r32g32_uint[] = {DXGI_FORMAT_R32G32_UINT};
   static const char *const reason =
      "a view of a compressed resource with an uncompressed format must have "
      "one mip level and one array slice";
   D3D12DDIARG_CREATERESOURCE_0109 res;
   D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 srv;
   struct d3d12_texture_view_params params;
   struct d3d12_texture_rules_error err;

   res = make_resource(D3D12DDI_RT_TEXTURE2D, 256, 256, 1, 9,
                       DXGI_FORMAT_BC1_UNORM);
   res.pCastableFormats = r32g32_uint;
   res.NumCastableFormats = 1;

   srv = make_srv(DXGI_FORMAT_R32G32_UINT, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 1;
   CHECK(d3d12_texture_view_srv_params(&srv, &res, &params, &err) == 1);

   srv.Tex2D.MipLevels = 2;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                             "MipLevels", 2, reason);

   /* 起点在中间的 mip、一级：收下。 */
   srv.Tex2D.MostDetailedMip = 3;
   srv.Tex2D.MipLevels = 1;
   CHECK(d3d12_texture_view_srv_params(&srv, &res, &params, &err) == 1);

   /* 4 层的二维数组：ArraySize 2 拒绝、1 收下。 */
   res = make_resource(D3D12DDI_RT_TEXTURE2D, 256, 256, 4, 9,
                       DXGI_FORMAT_BC1_UNORM);
   res.pCastableFormats = r32g32_uint;
   res.NumCastableFormats = 1;
   srv = make_srv(DXGI_FORMAT_R32G32_UINT, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 1;
   srv.Tex2D.ArraySize = 2;
   CHECK_TEXTURE_VIEW_REJECT(d3d12_texture_view_srv_params, &srv, &res,
                             "ArraySize", 2, reason);
   srv.Tex2D.ArraySize = 1;
   CHECK(d3d12_texture_view_srv_params(&srv, &res, &params, &err) == 1);

   /* 视图格式是资源格式本身（压缩）：多级多层的视图不受这一条限制。 */
   srv = make_srv(DXGI_FORMAT_BC1_UNORM, D3D12DDI_RD_TEXTURE2D);
   srv.Tex2D.MipLevels = 2;
   srv.Tex2D.ArraySize = 2;
   CHECK(d3d12_texture_view_srv_params(&srv, &res, &params, &err) == 1);
}

int
main(void)
{
   case_srv_accept();
   case_srv_reject();
   case_uav();
   case_rtv();
   case_dsv();
   case_formats_and_bounds();
   case_component_mapping();
   case_format_plane_and_swizzle();
   case_params_and_min_lod();
   case_video_plane_views();
   case_compressed_cast();

   printf("d3d12_texture_view_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
