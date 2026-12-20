/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 纹理视图的纯函数（模块文档 rk3588gpu-win/docs/d3d12/textures/texture-views/）。
 *
 * SRV、UAV、RTV、DSV 四种描述的 DDI 结构换算成一组视图参数，并逐项核对：维度
 * 与资源维度相容、资源标志、同族格式、mip 与层（三维是 z 片）的范围、平面切片、
 * 分量映射的解码、DSV 的只读标志、纹理 UAV 的计数器。视图参数是前端对象与
 * 描述符写入的输入，也是纹理对象里视图缓存的键：资源的地址、视图类别、DXGI
 * 格式、维度、mip 与层的范围、平面、分量映射、DSV 只读标志与最小 LOD 逐项
 * 相同即命中同一个 PanVK 视图。SRV 的 ResourceMinLODClamp 按 vkd3d-proton 在
 * 视图上钳制：换成 24.8 定点进键，建视图时写进纹理描述的 Minimum LOD
 * （texture-views/design.md 的"规则"）。
 *
 * 全部是 static inline，不做系统调用、不读模块状态、不分配内存、不写日志。
 * 拒绝时经 struct d3d12_texture_rules_error 交出第一个不合格的字段、原值与原因
 * 短语（英文，调用方直接写进日志行），HRESULT 固定为 E_INVALIDARG；调用方按
 * tasks/process.md 第 4 节写出对象、字段与取值，同一原因只写第一次。
 *
 * 资源一侧只看描述（D3D12DDIARG_CREATERESOURCE_0109）：资源类型、格式、宽高、
 * 层数、mip 级数与资源标志。资源是否真的建出不在本头文件核对。空视图
 * （hDrvResource 为空）由描述符入口写成空描述，不经过本头文件。
 *
 * 只依赖 D3D12 DDI 头（经 d3d12_adapter.h 一并引入）与 d3d12_format.h 的格式族
 * 和平面数、d3d12_texture_rules.h 的 mip 解析与错误结构、d3d12_layout_rules.h 的
 * 资源可用视图格式；不含 PanVK 与 kmod 的头文件，x64 档在电脑上单测。
 *
 * 文档：D12-TEX-TVIEW
 */

#ifndef D3D12_TEXTURE_VIEW_RULES_H
#define D3D12_TEXTURE_VIEW_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_format.h"
#include "d3d12_layout_rules.h"
#include "d3d12_texture_rules.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* 分量映射的编码：每个分量占 3 位，四个分量从低到高排列；第 12 位恒置，避免
 * 清零的内存被当作"四个分量都取自内存分量 0"（与
 * D3D12DDI_SHADER_COMPONENT_MAPPING_MASK、_SHIFT、
 * _ALWAYS_SET_BIT_AVOIDING_ZEROMEM_MISTAKES 与
 * D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING 的取值相同，下面的 static_assert
 * 逐项核对；缺这一位的描述运行时拒绝）。 */
#define D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_MASK 0x7u
#define D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_SHIFT 3u
#define D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET (1u << 12)
#define D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ENCODED_BITS 0x1FFFu
#define D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY 0x1688u

/* 分量映射的取值：0～3 取自内存的分量 0～3，4 强制 0、5 强制 1。6 与 7 没有
 * 定义，编码里出现时拒绝。 */
#define D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_0 4u
#define D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_1 5u
#define D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_MAX 5u

/* 多平面图像（两个平面的视频格式 NV12、P010）的两个平面 aspect。取值与 Vulkan
 * 的 VK_IMAGE_ASPECT_PLANE_0_BIT、VK_IMAGE_ASPECT_PLANE_1_BIT 相同
 * （d3d12_texture_panvk.c 用编译期断言核对）。设备头 d3d12_device.h 的
 * D3D12_IMAGE_ASPECT_* 只有颜色、深度与模板三位，平面两位放在这里：只有纹理视图
 * 与纹理拷贝传给后端的 aspect 用到它们。 */
#define D3D12_IMAGE_ASPECT_PLANE_0 0x10u
#define D3D12_IMAGE_ASPECT_PLANE_1 0x20u

/* 视图类别。视图参数里按这一项回答资源在 descriptor 记录里取哪一份载荷：SRV
 * 取 PanVK 的纹理描述，UAV 取存储描述，RTV、DSV 写各自的 56 字节记录。 */
enum d3d12_texture_view_class {
   D3D12_TEXTURE_VIEW_CLASS_SRV = 0,
   D3D12_TEXTURE_VIEW_CLASS_UAV = 1,
   D3D12_TEXTURE_VIEW_CLASS_RTV = 2,
   D3D12_TEXTURE_VIEW_CLASS_DSV = 3,
};

/* 一次视图换算的结果，同时是视图缓存的键。资源的地址取描述里的
 * hDrvResource.pDrvPrivate：同一个纹理上的视图都指向同一个资源对象。
 *
 *   - resource：资源对象的地址，见上；
 *   - view_class：enum d3d12_texture_view_class；
 *   - format：视图的 DXGI 格式，须与资源格式同族；
 *   - dimension：D3D12DDI_RESOURCE_DIMENSION，纹理视图只取 1D、2D、3D、CUBE
 *     四个取值；一维与二维的数组视图与单层视图同用一个维度，层数由 layer_count
 *     区分；
 *   - base_mip、mip_count：SRV、UAV 的 mip 范围；RTV、DSV 只有一级，base_mip
 *     是 MipSlice、mip_count 为 1；
 *   - base_layer、layer_count：一维与二维的数组层范围、立方的面范围（每立方
 *     六个面）、三维的 z 片范围（UAV 与 RTV 的 FirstW/WSize；SRV 的三维视图
 *     没有 z 范围，记 0 与 1）。三维的 z 片范围在建视图时按类别换算：RTV 建成
 *     二维数组视图、层取 z 片，UAV 建成三维视图、z 片交给存储描述
 *     （d3d12_texture_view.c 的 d3d12_texture_view_image_params）；
 *   - plane：平面切片，0 是颜色或深度、1 是带模板深度格式的模板平面；两个平面的
 *     视频格式（NV12、P010）的平面 0 是亮度、平面 1 是色度，视图的 aspect 按它取
 *     平面 0、1 两位；一维、三维、立方与 DSV 没有这个字段，记 0（DSV 的视图格式
 *     决定它看哪些平面）；
 *   - component_mapping：SRV 的 Shader4ComponentMapping 原值，其余类别为 0；
 *   - dsv_flags：DSV 的 D3D12DDI_CREATE_DEPTH_STENCIL_VIEW_FLAGS 原值，其余
 *     类别为 0；
 *   - min_lod_fixed：SRV 的最小 LOD，ResourceMinLODClamp 换成 24.8 定点
 *     （d3d12_texture_view_min_lod_fixed），按资源的 mip 号计；不高于视图第一级
 *     时记 0（不钳制），其余类别为 0。进缓存的键：最小 LOD 不同的视图是不同的
 *     PanVK 视图（纹理描述的 Minimum LOD 不同）。
 */
struct d3d12_texture_view_params {
   const void *resource;
   unsigned view_class;
   unsigned format;
   unsigned dimension;
   unsigned base_mip;
   unsigned mip_count;
   unsigned base_layer;
   unsigned layer_count;
   unsigned plane;
   unsigned component_mapping;
   unsigned dsv_flags;
   unsigned min_lod_fixed;
};

_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_MASK == 0x7,
               "a component mapping field is 3 bits");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_SHIFT == 3,
               "the component mapping fields are 3 bits apart");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET == 0x1000,
               "the always-set bit is 1 << 12");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ENCODED_BITS == 0x1FFF,
               "the four fields and the always-set bit are 13 bits");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY == 0x1688,
               "the identity mapping is 0x1688");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_0 == 4,
               "force 0 is the fifth component value");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_1 == 5,
               "force 1 is the sixth component value");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_MAX == 5,
               "component mappings stop at force 1");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_MASK ==
                 (unsigned)D3D12DDI_SHADER_COMPONENT_MAPPING_MASK,
               "the mapping mask equals the DDI mask");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_SHIFT ==
                 (unsigned)D3D12DDI_SHADER_COMPONENT_MAPPING_SHIFT,
               "the mapping shift equals the DDI shift");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET ==
                 (unsigned)D3D12DDI_SHADER_COMPONENT_MAPPING_ALWAYS_SET_BIT_AVOIDING_ZEROMEM_MISTAKES,
               "the always-set bit equals the DDI bit");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_IDENTITY ==
                 (unsigned)D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING,
               "the identity mapping equals the DDI default mapping");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_0 ==
                 (unsigned)D3D12DDI_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
               "force 0 equals the DDI force-0 value");
_Static_assert(D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_1 ==
                 (unsigned)D3D12DDI_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1,
               "force 1 equals the DDI force-1 value");
_Static_assert((unsigned)D3D12DDI_RD_BUFFER == 1, "BUFFER is 1");
_Static_assert((unsigned)D3D12DDI_RD_TEXTURE1D == 2, "TEXTURE1D is 2");
_Static_assert((unsigned)D3D12DDI_RD_TEXTURE2D == 3, "TEXTURE2D is 3");
_Static_assert((unsigned)D3D12DDI_RD_TEXTURE3D == 4, "TEXTURE3D is 4");
_Static_assert((unsigned)D3D12DDI_RD_TEXTURECUBE == 5, "TEXTURECUBE is 5");
_Static_assert((unsigned)D3D12DDI_CREATE_DSV_FLAG_NONE == 0, "NONE is 0");
_Static_assert((unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_DEPTH == 0x1,
               "READ_ONLY_DEPTH is 0x1");
_Static_assert((unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL == 0x2,
               "READ_ONLY_STENCIL is 0x2");
_Static_assert((unsigned)D3D12DDI_CREATE_DSV_FLAG_MASK == 0x3,
               "the DSV flags mask is 0x3");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET == 0x1,
               "RENDER_TARGET is 0x1");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL == 0x2,
               "DEPTH_STENCIL is 0x2");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS == 0x80,
               "UNORDERED_ACCESS is 0x80");
_Static_assert((unsigned)DXGI_FORMAT_UNKNOWN == 0, "UNKNOWN is 0");

/* 三维资源在一级 mip 上的 z 片数：每级减半，最少 1。resource 须是三维。 */
static inline unsigned
d3d12_texture_view_mip_depth(const D3D12DDIARG_CREATERESOURCE_0109 *resource,
                             unsigned mip)
{
   unsigned depth = resource->DepthOrArraySize;
   unsigned shrunk = mip < 32 ? depth >> mip : 0;

   return shrunk != 0 ? shrunk : 1;
}

/* 分量映射的解码：四个 3 位字段依次写进 components[0..3]。编码须带第 12 位、
 * 不带 13 位以上的位，且每个字段不超过 FORCE_VALUE_1（5）；否则返回 0，不改
 * components。components 为空时返回 0。调用方要写拒绝原因时另核（SRV 的换算
 * 函数分开判三种情形，各给一条原因）。 */
static inline int
d3d12_texture_view_component_mapping_decode(unsigned mapping,
                                            unsigned components[4])
{
   unsigned decoded[4];
   unsigned i;

   if (components == NULL)
      return 0;
   if ((mapping & D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET) == 0)
      return 0;
   if ((mapping & ~D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ENCODED_BITS) != 0)
      return 0;
   for (i = 0; i < 4; i++) {
      unsigned value = (mapping >> (D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_SHIFT * i)) &
                       D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_MASK;

      if (value > D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_MAX)
         return 0;
      decoded[i] = value;
   }
   for (i = 0; i < 4; i++)
      components[i] = decoded[i];
   return 1;
}

/* 视图格式固有的分量重排，按 D3D12 的分量映射取值（0～3 取内存分量，4、5 强制
 * 0 与 1）写进 out[0..3]，次序 R、G、B、A：
 *   - 两个模板视图格式：模板值在 G。Vulkan 的模板视图把模板值放在 R，重排为
 *     {0, R, 0, 0}；
 *   - B8G8R8X8_UNORM 与 B8G8R8X8_UNORM_SRGB：图像按 B8G8R8A8 建，A 固定为 1；
 *   - 其余格式：恒等。
 * 只用于 SRV：UAV、RTV、DSV 的分量映射必须是恒等。参考
 * vkd3d_set_view_swizzle_for_format
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:5570-5623]；A8_UNORM 在本
 * 驱动换成 Vulkan 的 A8 格式，不需要重排。 */
static inline void
d3d12_texture_view_format_swizzle(DXGI_FORMAT format, unsigned out[4])
{
   out[0] = 0;
   out[1] = 1;
   out[2] = 2;
   out[3] = 3;
   switch (format) {
   case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
   case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
      out[0] = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_0;
      out[1] = 0;
      out[2] = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_0;
      out[3] = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_0;
      break;
   case DXGI_FORMAT_B8G8R8X8_UNORM:
   case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
      out[3] = D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_FORCE_1;
      break;
   default:
      break;
   }
}

/* SRV 的分量映射：先取视图格式固有的重排，再按应用的 Shader4ComponentMapping
 * 合成，结果按同一套取值写进 out[0..3]。应用的第 i 个分量取内存分量 c（0～3）时
 * 结果取固有重排的第 c 项，强制 0 与 1 原样保留（vkd3d-proton 的
 * vk_component_mapping_compose [参考: ext-src/vkd3d-proton/libs/vkd3d/
 * resource.c:5699-5707、5779]）。映射不合法时返回 0，不改 out。 */
static inline int
d3d12_texture_view_srv_swizzle(DXGI_FORMAT format, unsigned mapping,
                               unsigned out[4])
{
   unsigned decoded[4], intrinsic[4];
   unsigned i;

   if (!d3d12_texture_view_component_mapping_decode(mapping, decoded))
      return 0;
   d3d12_texture_view_format_swizzle(format, intrinsic);
   for (i = 0; i < 4; i++)
      out[i] = decoded[i] <= 3 ? intrinsic[decoded[i]] : decoded[i];
   return 1;
}

/* 资源一侧的核对：资源类型与视图维度相容、资源标志放这种视图、视图格式在资源
 * 可用的视图格式里、立方的资源条件。收下返回 1；拒绝返回 0，并写出第一个不合格的
 * 字段、原值与原因。次序固定：
 *
 *   1. 资源描述为空；
 *   2. 资源类型是三种纹理之一；
 *   3. 视图维度是四个纹理维度之一，且与资源类型相容（冲突与表外取值各一条
 *      原因）；UAV 没有立方视图，DSV 没有三维视图；
 *   4. 立方的资源条件：层数不少于 6、宽高相等、单采样（面范围另由
 *      d3d12_texture_view_cube_range_valid 核对）；
 *   5. 资源标志：RTV 要 ALLOW_RENDER_TARGET、DSV 要 ALLOW_DEPTH_STENCIL、
 *      UAV 要 ALLOW_UNORDERED_ACCESS；SRV 不看标志；
 *   6. 视图格式不是 UNKNOWN，且在资源可用的视图格式里：
 *      - 颜色资源按 d3d12_layout_rules_view_format_allowed（资源格式本身、可转换
 *        格式表或格式转换表的一行，与建图像的格式列表同一个函数）；
 *      - 两个平面的视频格式（NV12、P010）按公共层的视图兼容表 vfmtFindView
 *        （d3d12_texture_view_video_view_allowed）：格式须在表里，且这种视图类别
 *        那一列为真；
 *      - 带 ALLOW_DEPTH_STENCIL 的资源与 R24G8、R32G8X24 两个深度模板族的资源
 *        按格式族（深度模板视图按资源格式的深度代表建，图像不带格式列表）；
 *      不在其中时按原因分三种拒绝：带可转换格式表时"不在表里"，族外时"不在资源
 *      格式的族里"（资源格式不属于任何族时"只收同名格式"），族内时"转换规则不
 *      允许"；视频格式的格式不在表里或这一类视图不开时"不是该视频格式的平面
 *      格式"；
 *   7. DSV 的资源格式是深度模板族（R32、R16、R24G8、R32G8X24）。
 *
 * 文本规则的依据：维度与资源类型的相容照 D3D12 的视图规则（一维看一维、二维
 * 看二维、三维看三维、立方看二维）；立方的三个条件与建图像时加
 * CUBE_COMPATIBLE 的条件相同（layouts/ 的"建图像参数"）；格式族见 formats/
 * 的"格式族"。 */

/* 视频平面格式（NV12、P010）的视图格式：须在公共层的视图兼容表 vfmtFindView 里，
 * 且该视图类别那一列（SRV、RTV、UAV）为真，否则返回 0 并写原因。平面由视图格式
 * 决定，另由 d3d12_texture_view_video_plane_matches_format 核对。资源的格式不是
 * 视频平面格式时不看视图格式，返回 1。 */
static inline int
d3d12_texture_view_video_view_allowed(DXGI_FORMAT resource_format,
                                      unsigned view_class,
                                      DXGI_FORMAT view_format,
                                      struct d3d12_texture_rules_error *err)
{
   const struct VfmtViewEntry *entry;
   int allowed = 0;

   if (!d3d12_format_is_video_planar(resource_format))
      return 1;
   entry = vfmtFindView((uint32_t)resource_format, (uint32_t)view_format);
   if (entry != NULL) {
      switch (view_class) {
      case D3D12_TEXTURE_VIEW_CLASS_SRV:
         allowed = entry->srv;
         break;
      case D3D12_TEXTURE_VIEW_CLASS_RTV:
         allowed = entry->rtv;
         break;
      case D3D12_TEXTURE_VIEW_CLASS_UAV:
         allowed = entry->uav;
         break;
      default:
         allowed = 0;
         break;
      }
   }
   if (!allowed) {
      d3d12_texture_rules_reject(err, "Format", (unsigned)view_format,
                                 "is not a view format of a plane of this "
                                 "video format for this view class (the plane "
                                 "formats are listed next to the resource "
                                 "format)",
                                 E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 压缩资源的非压缩视图只许 1 级 mip、1 层：Vulkan 规定按块压缩的资源建非压缩
 * 格式的视图时 MipLevels 与 ArraySize 都为 1 [参考: ext-src/DirectX-Specs/d3d/
 * VulkanOn12.md:145]；PanVK 对这种视图把宽高按块换算，并断言视图只有一级
 * （src/panfrost/lib/pan_texture.c）。资源格式压缩、视图格式非压缩时核对；其余
 * 组合收下。三维视图的第三维是深度不是数组层，只核 mip 一级。 */
static inline int
d3d12_texture_view_block_cast_range_valid(
   const D3D12DDIARG_CREATERESOURCE_0109 *resource, DXGI_FORMAT format,
   unsigned dimension, unsigned mip_count, unsigned layer_count,
   struct d3d12_texture_rules_error *err)
{
   if (!d3d12_layout_rules_format_is_compressed(resource->Format) ||
       d3d12_layout_rules_format_is_compressed(format))
      return 1;
   if (mip_count != 1) {
      d3d12_texture_rules_reject(
         err, "MipLevels", mip_count,
         "a view of a compressed resource with an uncompressed format must "
         "have one mip level and one array slice",
         E_INVALIDARG);
      return 0;
   }
   if (dimension != D3D12DDI_RD_TEXTURE3D && layer_count != 1) {
      d3d12_texture_rules_reject(
         err, "ArraySize", layer_count,
         "a view of a compressed resource with an uncompressed format must "
         "have one mip level and one array slice",
         E_INVALIDARG);
      return 0;
   }
   return 1;
}

static inline int
d3d12_texture_view_resource_valid(
   const D3D12DDIARG_CREATERESOURCE_0109 *resource, unsigned view_class,
   unsigned dimension, DXGI_FORMAT format,
   struct d3d12_texture_rules_error *err)
{
   struct d3d12_format_family_info resource_family, view_family;
   unsigned type, flags;
   bool depth_stencil, allowed;

   if (resource == NULL) {
      d3d12_texture_rules_reject(err, "resource", 0, "is NULL", E_INVALIDARG);
      return 0;
   }

   type = (unsigned)resource->ResourceType;
   if (type != D3D12DDI_RT_TEXTURE1D && type != D3D12DDI_RT_TEXTURE2D &&
       type != D3D12DDI_RT_TEXTURE3D) {
      d3d12_texture_rules_reject(err, "ResourceType", type,
                                 "is not a texture type", E_INVALIDARG);
      return 0;
   }

   switch (dimension) {
   case D3D12DDI_RD_BUFFER:
      d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                 "is not a texture dimension", E_INVALIDARG);
      return 0;
   case D3D12DDI_RD_TEXTURE1D:
      if (type != D3D12DDI_RT_TEXTURE1D) {
         d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                    "does not match the resource's texture "
                                    "type", E_INVALIDARG);
         return 0;
      }
      break;
   case D3D12DDI_RD_TEXTURE2D:
      if (type != D3D12DDI_RT_TEXTURE2D) {
         d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                    "does not match the resource's texture "
                                    "type", E_INVALIDARG);
         return 0;
      }
      break;
   case D3D12DDI_RD_TEXTURE3D:
      if (view_class == D3D12_TEXTURE_VIEW_CLASS_DSV) {
         d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                    "a DSV does not have a 3D view",
                                    E_INVALIDARG);
         return 0;
      }
      if (type != D3D12DDI_RT_TEXTURE3D) {
         d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                    "does not match the resource's texture "
                                    "type", E_INVALIDARG);
         return 0;
      }
      break;
   case D3D12DDI_RD_TEXTURECUBE:
      if (view_class == D3D12_TEXTURE_VIEW_CLASS_UAV) {
         d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                    "a UAV does not have a cube view",
                                    E_INVALIDARG);
         return 0;
      }
      if (type != D3D12DDI_RT_TEXTURE2D) {
         d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                    "does not match the resource's texture "
                                    "type", E_INVALIDARG);
         return 0;
      }
      if (resource->DepthOrArraySize < 6) {
         d3d12_texture_rules_reject(err, "DepthOrArraySize",
                                    resource->DepthOrArraySize,
                                    "is less than 6 for a cube view",
                                    E_INVALIDARG);
         return 0;
      }
      if (resource->Width != (uint64_t)resource->Height) {
         d3d12_texture_rules_reject(err, "Width", resource->Width,
                                    "is not equal to Height for a cube view",
                                    E_INVALIDARG);
         return 0;
      }
      if (resource->SampleDesc.Count != 1) {
         d3d12_texture_rules_reject(err, "SampleDesc.Count",
                                    resource->SampleDesc.Count,
                                    "is not 1 for a cube view", E_INVALIDARG);
         return 0;
      }
      break;
   default:
      d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                 "is not a texture dimension", E_INVALIDARG);
      return 0;
   }

   flags = (unsigned)resource->Flags;
   switch (view_class) {
   case D3D12_TEXTURE_VIEW_CLASS_RTV:
      if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) == 0) {
         d3d12_texture_rules_reject(err, "Flags", flags,
                                    "the resource was not created with "
                                    "ALLOW_RENDER_TARGET", E_INVALIDARG);
         return 0;
      }
      break;
   case D3D12_TEXTURE_VIEW_CLASS_DSV:
      if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) == 0) {
         d3d12_texture_rules_reject(err, "Flags", flags,
                                    "the resource was not created with "
                                    "ALLOW_DEPTH_STENCIL", E_INVALIDARG);
         return 0;
      }
      break;
   case D3D12_TEXTURE_VIEW_CLASS_UAV:
      if ((flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) ==
          0) {
         d3d12_texture_rules_reject(err, "Flags", flags,
                                    "the resource was not created with "
                                    "ALLOW_UNORDERED_ACCESS", E_INVALIDARG);
         return 0;
      }
      break;
   case D3D12_TEXTURE_VIEW_CLASS_SRV:
      break;
   default:
      d3d12_texture_rules_reject(err, "view class", view_class,
                                 "is not a known view class", E_INVALIDARG);
      return 0;
   }

   if (format == DXGI_FORMAT_UNKNOWN) {
      d3d12_texture_rules_reject(err, "Format", (unsigned)format,
                                 "is DXGI_FORMAT_UNKNOWN", E_INVALIDARG);
      return 0;
   }

   d3d12_format_family(resource->Format, &resource_family);
   d3d12_format_family(format, &view_family);
   depth_stencil = d3d12_layout_rules_depth_stencil_resource(resource);
   allowed = !depth_stencil &&
             d3d12_layout_rules_view_format_allowed(resource, format);
   /* 视频平面格式（NV12、P010）的视图格式取公共层的视图兼容表：描述里没有可转换
    * 格式表，格式转换表也没有这两行，通用的核对会把 R8、R8G8 一类平面格式全部
    * 拒掉。本函数只核格式与视图类别，平面切片另核。 */
   if (d3d12_format_is_video_planar(resource->Format)) {
      if (!d3d12_texture_view_video_view_allowed(resource->Format, view_class,
                                                 format, err))
         return 0;
   } else if (!allowed) {
      if (!depth_stencil && resource->NumCastableFormats != 0 &&
          resource->pCastableFormats != NULL) {
         d3d12_texture_rules_reject(err, "Format", (unsigned)format,
                                    "is neither the resource's format nor "
                                    "one of its castable formats",
                                    E_INVALIDARG);
         return 0;
      }
      if (resource_family.id == D3D12_FORMAT_FAMILY_NONE) {
         if (format != resource->Format) {
            d3d12_texture_rules_reject(err, "Format", (unsigned)format,
                                       "is not the resource's format and the "
                                       "resource format is not in a family",
                                       E_INVALIDARG);
            return 0;
         }
      } else if (view_family.id != resource_family.id) {
         d3d12_texture_rules_reject(err, "Format", (unsigned)format,
                                    "is not in the resource format's family",
                                    E_INVALIDARG);
         return 0;
      } else if (!depth_stencil) {
         d3d12_texture_rules_reject(err, "Format", (unsigned)format,
                                    "is in the resource format's family but "
                                    "the format casting rules do not allow "
                                    "it for this resource format",
                                    E_INVALIDARG);
         return 0;
      }
   }

   if (view_class == D3D12_TEXTURE_VIEW_CLASS_DSV) {
      switch (resource_family.id) {
      case D3D12_FORMAT_FAMILY_R32:
      case D3D12_FORMAT_FAMILY_R16:
      case D3D12_FORMAT_FAMILY_R24G8:
      case D3D12_FORMAT_FAMILY_R32G8X24:
         break;
      default:
         d3d12_texture_rules_reject(err, "Format", (unsigned)resource->Format,
                                    "the resource format is not a "
                                    "depth-stencil family", E_INVALIDARG);
         return 0;
      }
   }

   return 1;
}

/* mip 范围（SRV 的 MostDetailedMip + MipLevels）。base 与 count 都要落在资源
 * 的 mip 链里，count 至少 1。 */
static inline int
d3d12_texture_view_mip_levels_valid(unsigned base, unsigned count,
                                    unsigned mips,
                                    struct d3d12_texture_rules_error *err)
{
   if (count == 0 || base >= mips || (uint64_t)base + count > mips) {
      d3d12_texture_rules_reject(err, "MipLevels", count,
                                 "with MostDetailedMip does not fit in the "
                                 "resource's mip chain", E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 单级 mip（UAV、RTV、DSV 的 MipSlice）。 */
static inline int
d3d12_texture_view_mip_slice_valid(unsigned mip, unsigned mips,
                                   struct d3d12_texture_rules_error *err)
{
   if (mip >= mips) {
      d3d12_texture_rules_reject(err, "MipSlice", mip,
                                 "is not inside the resource's mip chain",
                                 E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 数组层范围（一维与二维的 FirstArraySlice + ArraySize，立方的面按
 * FirstArraySlice + ArraySize 或 First2DArrayFace + NumCubes * 6）。 */
static inline int
d3d12_texture_view_layer_range_valid(unsigned base, unsigned count,
                                     unsigned layers,
                                     struct d3d12_texture_rules_error *err)
{
   if (count == 0 || base >= layers || (uint64_t)base + count > layers) {
      d3d12_texture_rules_reject(err, "ArraySize", count,
                                 "with FirstArraySlice does not fit in the "
                                 "resource's array layers", E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 立方的面范围：First2DArrayFace + NumCubes × 6。 */
static inline int
d3d12_texture_view_cube_range_valid(unsigned base, unsigned cubes,
                                    unsigned layers,
                                    struct d3d12_texture_rules_error *err)
{
   if (cubes == 0 || base >= layers ||
       (uint64_t)cubes * 6 > layers - (uint64_t)base) {
      d3d12_texture_rules_reject(err, "NumCubes", cubes,
                                 "with First2DArrayFace does not fit in the "
                                 "resource's array layers (6 faces per cube)",
                                 E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 三维的 z 片范围（UAV 与 RTV 的 FirstWSlice + WSize）。上限是这一级 mip 的
 * z 片数（每级减半），不是资源的总深度。 */
static inline int
d3d12_texture_view_w_range_valid(unsigned base, unsigned count, unsigned depth,
                                 struct d3d12_texture_rules_error *err)
{
   if (count == 0 || base >= depth || (uint64_t)base + count > depth) {
      d3d12_texture_rules_reject(err, "WSize", count,
                                 "with FirstWSlice does not fit in the "
                                 "resource's depth at MipSlice", E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 平面切片。只有一个平面的资源只收 0，带模板深度格式收 0（深度）或 1（模板）。 */
static inline int
d3d12_texture_view_plane_valid(unsigned plane, unsigned plane_count,
                               struct d3d12_texture_rules_error *err)
{
   if (plane >= plane_count) {
      d3d12_texture_rules_reject(err, "PlaneSlice", plane,
                                 "is not inside the resource's planes",
                                 E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 二维视图的平面切片与视图格式一致：视图格式只看一个平面时
 * （d3d12_format_view_plane 返回 0 或 1），PlaneSlice 须是那个平面。
 * 视图的 aspect 由视图格式决定，PlaneSlice 只作这一项核对。视频平面格式的两个
 * 平面由视图格式决定，不用本函数（见
 * d3d12_texture_view_video_plane_matches_format）。 */
static inline int
d3d12_texture_view_plane_matches_format(unsigned plane, DXGI_FORMAT format,
                                        struct d3d12_texture_rules_error *err)
{
   int format_plane = d3d12_format_view_plane(format);

   if (format_plane >= 0 && plane != (unsigned)format_plane) {
      d3d12_texture_rules_reject(err, "PlaneSlice", plane,
                                 "does not select the plane that the view "
                                 "format reads (stencil formats read plane "
                                 "1, depth-only formats read plane 0)",
                                 E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 视频平面格式的二维视图：PlaneSlice 须等于视图格式读的平面
 * （d3d12_format_video_plane 的回答；NV12 的 R8 视图读平面 0、R8G8 视图读平面
 * 1，P010 的 R16 视图读平面 0、R16G16 与 R32_UINT 视图读平面 1）。视图格式已由
 * d3d12_texture_view_video_view_allowed 核对在表里，这里的回答不会是 -1。资源的
 * 格式不是视频平面格式时不看平面切片，返回 1。 */
static inline int
d3d12_texture_view_video_plane_matches_format(
   unsigned plane, DXGI_FORMAT resource_format, DXGI_FORMAT view_format,
   struct d3d12_texture_rules_error *err)
{
   int format_plane;

   if (!d3d12_format_is_video_planar(resource_format))
      return 1;
   format_plane = d3d12_format_video_plane(resource_format, view_format);
   if (format_plane >= 0 && plane != (unsigned)format_plane) {
      d3d12_texture_rules_reject(err, "PlaneSlice", plane,
                                 "does not select the video plane that the "
                                 "view format reads (the luma formats read "
                                 "plane 0, the chroma formats read plane 1)",
                                 E_INVALIDARG);
      return 0;
   }
   return 1;
}

/* 视图的宽高：视频平面格式的视图取平面的尺寸（vfmtPlaneExtent，色度平面半宽
 * 半高），其余资源就是传进来的尺寸。width 与 height 是该 mip 的尺寸（纹素）；
 * 平面号超出格式的平面数时原样交出。 */
static inline void
d3d12_texture_view_plane_extent(DXGI_FORMAT format, unsigned plane,
                                uint32_t width, uint32_t height,
                                uint32_t *out_width, uint32_t *out_height)
{
   const struct VfmtInfo *info = vfmtGetInfo((uint32_t)format);
   uint32_t plane_width, plane_height;

   if (out_width == NULL || out_height == NULL)
      return;
   *out_width = width;
   *out_height = height;
   if (info == NULL || info->num_planes != 2u)
      return;
   if (vfmtPlaneExtent(info, width, height, plane, &plane_width, &plane_height)) {
      *out_width = plane_width;
      *out_height = plane_height;
   }
}

/* 24.8 定点里的 1.0：最小 LOD 的定点值除以它就是 mip 号。 */
#define D3D12_TEXTURE_VIEW_MIN_LOD_ONE 256u

/* 定点值的上限：高于任何资源的最后一级（D3D12 最多 16 级 mip），避免很大的
 * 浮点数换算时溢出。 */
#define D3D12_TEXTURE_VIEW_MIN_LOD_MAX (65536u * D3D12_TEXTURE_VIEW_MIN_LOD_ONE)

/* ResourceMinLODClamp 换成 24.8 定点，按四舍五入、远离 0 取整（vkd3d-proton 的
 * vkd3d_float_to_fixed_24_8 [参考: ext-src/vkd3d-proton/include/private/
 * vkd3d_common.h:300-305]）。NaN、负数与 0 返回 0（不钳制）：这类取值在
 * ResourceMinLODClamp 的有效域外，D3D 的 min/max 浮点规则遇 NaN 取另一个操作数
 * [推断：参考对 NaN 用 lroundf，结果未定义，这里与 D3D11 路径的
 * pan_min_lod_view_space 同一取法]；正无穷与很大的数回上限，按高过最后一级
 * 处理。 */
static inline unsigned
d3d12_texture_view_min_lod_fixed(float clamp)
{
   if (!(clamp > 0.0f))
      return 0;
   if (clamp >= (float)(D3D12_TEXTURE_VIEW_MIN_LOD_MAX /
                        D3D12_TEXTURE_VIEW_MIN_LOD_ONE))
      return D3D12_TEXTURE_VIEW_MIN_LOD_MAX;
   return (unsigned)(clamp * (float)D3D12_TEXTURE_VIEW_MIN_LOD_ONE + 0.5f);
}

/* SRV 的最小 LOD（参考 vkd3d_setup_texture_view
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:5786-5812]）：钳制值是资源的
 * 绝对 mip 号，不受 MostDetailedMip 影响。
 *   - 定点值高过视图最后一级（base + count - 1）：这一视图只会取到视图范围外的
 *     级，参考写空描述；本函数拒绝（字段 ResourceMinLODClamp，取值为定点值），
 *     调用方按拒绝写空描述；
 *   - 定点值不高于视图第一级：钳制不起作用，*out_fixed 记 0；
 *   - 其余：*out_fixed 记定点值，建视图时写进纹理描述的 Minimum LOD。 */
static inline int
d3d12_texture_view_min_lod_valid(float clamp, unsigned base, unsigned count,
                                 unsigned *out_fixed,
                                 struct d3d12_texture_rules_error *err)
{
   unsigned fixed = d3d12_texture_view_min_lod_fixed(clamp);
   uint64_t last = ((uint64_t)base + count - 1) * D3D12_TEXTURE_VIEW_MIN_LOD_ONE;

   if ((uint64_t)fixed > last) {
      d3d12_texture_rules_reject(err, "ResourceMinLODClamp", fixed,
                                 "(24.8 fixed point) is above the view's last "
                                 "mip level, the view reads as empty",
                                 E_INVALIDARG);
      return 0;
   }
   *out_fixed = (uint64_t)fixed > (uint64_t)base * D3D12_TEXTURE_VIEW_MIN_LOD_ONE
                   ? fixed
                   : 0;
   return 1;
}

/* SRV 描述到视图参数。收下返回 1 并写 *out；拒绝返回 0，不写 *out，并写出第一个
 * 不合格的字段、原值、原因与 E_INVALIDARG。次序：
 *
 *   1. desc 为空、out 为空、hDrvResource 为空；
 *   2. 资源的核对（d3d12_texture_view_resource_valid）；
 *   3. mip 范围；
 *   3b. 最小 LOD：ResourceMinLODClamp 高过视图最后一级时拒绝，调用方按拒绝写
 *      空描述（d3d12_texture_view_min_lod_valid）；
 *   4. 层（立方的面）范围；
 *   4b. 压缩资源的非压缩视图：mip 只有一级、非三维视图的层只有一层；
 *   5. 平面切片（只对二维）：在资源的平面数之内，且与视图格式看的平面一致
 *      （d3d12_texture_view_plane_matches_format；
 *      d3d12_texture_view_video_plane_matches_format）；
 *   6. 分量映射：不带 13 位以上的位、带恒置位、每个字段不超过 5。
 *
 * MipLevels、ArraySize 与 NumCubes 按运行时的显式个数核对，0 与"取剩余"
 * 的写法都不收：DDI 结构给的是个数，PanVK 的建视图入口也按显式个数校验
 * （image-interop 的"内部接口"）[推断：运行时把 API 的 -1 解析成个数]。
 */
static inline int
d3d12_texture_view_srv_params(
   const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *desc,
   const D3D12DDIARG_CREATERESOURCE_0109 *resource,
   struct d3d12_texture_view_params *out,
   struct d3d12_texture_rules_error *err)
{
   struct d3d12_texture_view_params params;
   unsigned components[4];
   unsigned dimension, mips, layers, plane_count;
   DXGI_FORMAT format;
   float clamp = 0.0f;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (out == NULL) {
      d3d12_texture_rules_reject(err, "out", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (desc->hDrvResource.pDrvPrivate == NULL) {
      d3d12_texture_rules_reject(err, "hDrvResource", 0, "is NULL",
                                 E_INVALIDARG);
      return 0;
   }

   dimension = (unsigned)desc->ResourceDimension;
   format = desc->Format;
   if (!d3d12_texture_view_resource_valid(
          resource, D3D12_TEXTURE_VIEW_CLASS_SRV, dimension, format, err))
      return 0;

   mips = d3d12_texture_rules_mip_levels(resource);
   layers = d3d12_texture_rules_layer_count(resource);
   plane_count = d3d12_format_plane_count(resource->Format);

   memset(&params, 0, sizeof(params));
   params.resource = desc->hDrvResource.pDrvPrivate;
   params.view_class = D3D12_TEXTURE_VIEW_CLASS_SRV;
   params.format = (unsigned)format;
   params.dimension = dimension;

   switch (dimension) {
   case D3D12DDI_RD_TEXTURE1D:
      params.base_mip = desc->Tex1D.MostDetailedMip;
      params.mip_count = desc->Tex1D.MipLevels;
      params.base_layer = desc->Tex1D.FirstArraySlice;
      params.layer_count = desc->Tex1D.ArraySize;
      clamp = desc->Tex1D.ResourceMinLODClamp;
      break;
   case D3D12DDI_RD_TEXTURE2D:
      params.base_mip = desc->Tex2D.MostDetailedMip;
      params.mip_count = desc->Tex2D.MipLevels;
      params.base_layer = desc->Tex2D.FirstArraySlice;
      params.layer_count = desc->Tex2D.ArraySize;
      params.plane = desc->Tex2D.PlaneSlice;
      clamp = desc->Tex2D.ResourceMinLODClamp;
      break;
   case D3D12DDI_RD_TEXTURE3D:
      params.base_mip = desc->Tex3D.MostDetailedMip;
      params.mip_count = desc->Tex3D.MipLevels;
      params.base_layer = 0;
      params.layer_count = 1;
      clamp = desc->Tex3D.ResourceMinLODClamp;
      break;
   case D3D12DDI_RD_TEXTURECUBE:
      params.base_mip = desc->TexCube.MostDetailedMip;
      params.mip_count = desc->TexCube.MipLevels;
      params.base_layer = desc->TexCube.First2DArrayFace;
      params.layer_count = desc->TexCube.NumCubes * 6;
      clamp = desc->TexCube.ResourceMinLODClamp;
      break;
   default:
      /* 资源一侧的核对已经把表外的维度拒掉。 */
      d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                 "is not a texture dimension", E_INVALIDARG);
      return 0;
   }

   if (!d3d12_texture_view_mip_levels_valid(params.base_mip, params.mip_count,
                                            mips, err))
      return 0;
   if (!d3d12_texture_view_min_lod_valid(clamp, params.base_mip,
                                         params.mip_count,
                                         &params.min_lod_fixed, err))
      return 0;

   if (dimension == D3D12DDI_RD_TEXTURECUBE) {
      if (!d3d12_texture_view_cube_range_valid(params.base_layer,
                                               desc->TexCube.NumCubes, layers,
                                               err))
         return 0;
   } else if (dimension != D3D12DDI_RD_TEXTURE3D) {
      if (!d3d12_texture_view_layer_range_valid(params.base_layer,
                                                params.layer_count, layers,
                                                err))
         return 0;
   }

   if (!d3d12_texture_view_block_cast_range_valid(
          resource, format, dimension, params.mip_count, params.layer_count,
          err))
      return 0;

   if (dimension == D3D12DDI_RD_TEXTURE2D &&
       (!d3d12_texture_view_plane_valid(params.plane, plane_count, err) ||
        !d3d12_texture_view_plane_matches_format(params.plane, format, err) ||
        !d3d12_texture_view_video_plane_matches_format(
           params.plane, resource->Format, format, err)))
      return 0;

   if ((desc->Shader4ComponentMapping &
        ~D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ENCODED_BITS) != 0) {
      d3d12_texture_rules_reject(err, "Shader4ComponentMapping",
                                 desc->Shader4ComponentMapping,
                                 "has bits above the 13 encoded bits",
                                 E_INVALIDARG);
      return 0;
   }
   if ((desc->Shader4ComponentMapping &
        D3D12_TEXTURE_VIEW_COMPONENT_MAPPING_ALWAYS_SET) == 0) {
      d3d12_texture_rules_reject(err, "Shader4ComponentMapping",
                                 desc->Shader4ComponentMapping,
                                 "does not have the always-set bit 0x1000 "
                                 "avoiding zeroed memory", E_INVALIDARG);
      return 0;
   }
   if (!d3d12_texture_view_component_mapping_decode(
          desc->Shader4ComponentMapping, components)) {
      d3d12_texture_rules_reject(err, "Shader4ComponentMapping",
                                 desc->Shader4ComponentMapping,
                                 "has a component value other than 0..5 "
                                 "(memory 0-3, force 0/1)", E_INVALIDARG);
      return 0;
   }
   params.component_mapping = desc->Shader4ComponentMapping;

   *out = params;
   return 1;
}

/* UAV 描述到视图参数。收下返回 1 并写 *out；拒绝返回 0，不写 *out。
 *
 * 与 SRV 不同的三项：没有分量映射与最小 LOD；维度没有立方（运行时不把 UAV 设
 * 成立方，DDI 的注释写明）；mip 只有一级（MipSlice），三维的 z 范围取
 * FirstWSlice + WSize。
 *
 * 计数器的位置：DDI 的 _0002 结构把 hDrvCounterResource 放在缓冲那一支联合体
 * 的第一个字段，纹理三支的第一个 8 字节是 MipSlice 与 FirstArraySlice，两种
 * 字段共用同一段内存。因此纹理维度上看不到计数器：那几个字节是 mip 与层的
 * 起点，按指针读会把任何 MipSlice 或 FirstArraySlice 非 0 的合法视图当成带计数
 * 器。带计数器的 UAV 只可能是缓冲维度（运行时应已拒绝带计数器的纹理 UAV，
 * 缓冲维度的计数器由 buffer-views/ 的"UAV 计数器"处理），本函数在维度为缓冲
 * 时按"不是纹理维度"拒绝。
 *
 * 多重采样资源的 UAV：DDI 的纹理二维一支（Tex2D）同时表达 API 的
 * D3D12_UAV_DIMENSION_TEXTURE2D、TEXTURE2DARRAY、TEXTURE2DMS 与
 * TEXTURE2DMSARRAY，采样数由资源的 SampleDesc.Count 区分，视图描述里没有采样数
 * 字段。这类视图的 MipSlice 必须为 0：多重采样图像只有一级 mip（采样数的规则），
 * 非 0 没有对应的子资源，写原因拒绝。层范围与 PlaneSlice 与普通二维 UAV 相同。 */
static inline int
d3d12_texture_view_uav_params(
   const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *desc,
   const D3D12DDIARG_CREATERESOURCE_0109 *resource,
   struct d3d12_texture_view_params *out,
   struct d3d12_texture_rules_error *err)
{
   struct d3d12_texture_view_params params;
   unsigned dimension, mips, layers, plane_count, depth;
   DXGI_FORMAT format;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (out == NULL) {
      d3d12_texture_rules_reject(err, "out", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (desc->hDrvResource.pDrvPrivate == NULL) {
      d3d12_texture_rules_reject(err, "hDrvResource", 0, "is NULL",
                                 E_INVALIDARG);
      return 0;
   }

   dimension = (unsigned)desc->ResourceDimension;
   format = desc->Format;
   if (!d3d12_texture_view_resource_valid(
          resource, D3D12_TEXTURE_VIEW_CLASS_UAV, dimension, format, err))
      return 0;

   mips = d3d12_texture_rules_mip_levels(resource);
   layers = d3d12_texture_rules_layer_count(resource);
   plane_count = d3d12_format_plane_count(resource->Format);

   memset(&params, 0, sizeof(params));
   params.resource = desc->hDrvResource.pDrvPrivate;
   params.view_class = D3D12_TEXTURE_VIEW_CLASS_UAV;
   params.format = (unsigned)format;
   params.dimension = dimension;
   params.mip_count = 1;
   params.layer_count = 1;

   switch (dimension) {
   case D3D12DDI_RD_TEXTURE1D:
      params.base_mip = desc->Tex1D.MipSlice;
      params.base_layer = desc->Tex1D.FirstArraySlice;
      params.layer_count = desc->Tex1D.ArraySize;
      break;
   case D3D12DDI_RD_TEXTURE2D:
      params.base_mip = desc->Tex2D.MipSlice;
      params.base_layer = desc->Tex2D.FirstArraySlice;
      params.layer_count = desc->Tex2D.ArraySize;
      params.plane = desc->Tex2D.PlaneSlice;
      break;
   case D3D12DDI_RD_TEXTURE3D:
      params.base_mip = desc->Tex3D.MipSlice;
      params.base_layer = desc->Tex3D.FirstW;
      params.layer_count = desc->Tex3D.WSize;
      break;
   default:
      d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                 "is not a texture dimension", E_INVALIDARG);
      return 0;
   }

   /* 多重采样资源的 UAV 只有一级 mip，MipSlice 由运行时交 0；非 0 没有对应的
    * 子资源，写原因拒绝。这一项先于 mip 链的核对：多重采样图像的 mip 链只有一级，
    * 先核链会把它写成"不在 mip 链里"，指不出采样数这一项。 */
   if (resource->SampleDesc.Count > 1 && params.base_mip != 0) {
      d3d12_texture_rules_reject(
         err, "MipSlice", params.base_mip,
         "is not 0 on a UAV of a multisampled texture: a multisampled image has "
         "one mip level",
         E_INVALIDARG);
      return 0;
   }
   if (!d3d12_texture_view_mip_slice_valid(params.base_mip, mips, err))
      return 0;

   if (dimension == D3D12DDI_RD_TEXTURE3D) {
      depth = d3d12_texture_view_mip_depth(resource, params.base_mip);
      if (!d3d12_texture_view_w_range_valid(params.base_layer,
                                           params.layer_count, depth, err))
         return 0;
   } else if (!d3d12_texture_view_layer_range_valid(
                 params.base_layer, params.layer_count, layers, err)) {
      return 0;
   }

   if (!d3d12_texture_view_block_cast_range_valid(
          resource, format, dimension, params.mip_count, params.layer_count,
          err))
      return 0;

   if (dimension == D3D12DDI_RD_TEXTURE2D &&
       (!d3d12_texture_view_plane_valid(params.plane, plane_count, err) ||
        !d3d12_texture_view_video_plane_matches_format(
           params.plane, resource->Format, format, err)))
      return 0;

   *out = params;
   return 1;
}

/* RTV 描述到视图参数。收下返回 1 并写 *out；拒绝返回 0，不写 *out。
 *
 * 只有一级 mip（MipSlice），没有分量映射与最小 LOD。二维带 PlaneSlice（视频
 * 平面格式的平面须是视图格式读的那个平面）；三维的 z 范围取 FirstWSlice + WSize
 * （每级减半）；立方按面（FirstArraySlice + ArraySize）。资源须带
 * ALLOW_RENDER_TARGET。 */
static inline int
d3d12_texture_view_rtv_params(
   const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *desc,
   const D3D12DDIARG_CREATERESOURCE_0109 *resource,
   struct d3d12_texture_view_params *out,
   struct d3d12_texture_rules_error *err)
{
   struct d3d12_texture_view_params params;
   unsigned dimension, mips, layers, plane_count, depth;
   DXGI_FORMAT format;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (out == NULL) {
      d3d12_texture_rules_reject(err, "out", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (desc->hDrvResource.pDrvPrivate == NULL) {
      d3d12_texture_rules_reject(err, "hDrvResource", 0, "is NULL",
                                 E_INVALIDARG);
      return 0;
   }

   dimension = (unsigned)desc->ResourceDimension;
   format = desc->Format;
   if (!d3d12_texture_view_resource_valid(
          resource, D3D12_TEXTURE_VIEW_CLASS_RTV, dimension, format, err))
      return 0;

   mips = d3d12_texture_rules_mip_levels(resource);
   layers = d3d12_texture_rules_layer_count(resource);
   plane_count = d3d12_format_plane_count(resource->Format);

   memset(&params, 0, sizeof(params));
   params.resource = desc->hDrvResource.pDrvPrivate;
   params.view_class = D3D12_TEXTURE_VIEW_CLASS_RTV;
   params.format = (unsigned)format;
   params.dimension = dimension;
   params.mip_count = 1;
   params.layer_count = 1;

   switch (dimension) {
   case D3D12DDI_RD_TEXTURE1D:
      params.base_mip = desc->Tex1D.MipSlice;
      params.base_layer = desc->Tex1D.FirstArraySlice;
      params.layer_count = desc->Tex1D.ArraySize;
      break;
   case D3D12DDI_RD_TEXTURE2D:
      params.base_mip = desc->Tex2D.MipSlice;
      params.base_layer = desc->Tex2D.FirstArraySlice;
      params.layer_count = desc->Tex2D.ArraySize;
      params.plane = desc->Tex2D.PlaneSlice;
      break;
   case D3D12DDI_RD_TEXTURE3D:
      params.base_mip = desc->Tex3D.MipSlice;
      params.base_layer = desc->Tex3D.FirstW;
      params.layer_count = desc->Tex3D.WSize;
      break;
   case D3D12DDI_RD_TEXTURECUBE:
      params.base_mip = desc->TexCube.MipSlice;
      params.base_layer = desc->TexCube.FirstArraySlice;
      params.layer_count = desc->TexCube.ArraySize;
      break;
   default:
      d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                 "is not a texture dimension", E_INVALIDARG);
      return 0;
   }

   if (!d3d12_texture_view_mip_slice_valid(params.base_mip, mips, err))
      return 0;

   if (dimension == D3D12DDI_RD_TEXTURE3D) {
      depth = d3d12_texture_view_mip_depth(resource, params.base_mip);
      if (!d3d12_texture_view_w_range_valid(params.base_layer,
                                           params.layer_count, depth, err))
         return 0;
   } else if (!d3d12_texture_view_layer_range_valid(
                 params.base_layer, params.layer_count, layers, err)) {
      return 0;
   }

   if (dimension == D3D12DDI_RD_TEXTURE2D &&
       (!d3d12_texture_view_plane_valid(params.plane, plane_count, err) ||
        !d3d12_texture_view_plane_matches_format(params.plane, format, err) ||
        !d3d12_texture_view_video_plane_matches_format(
           params.plane, resource->Format, format, err)))
      return 0;

   *out = params;
   return 1;
}

/* DSV 描述到视图参数。收下返回 1 并写 *out；拒绝返回 0，不写 *out。
 *
 * 只有一级 mip，没有平面切片字段：平面固定 0，视图格式的 aspect 决定它看深度
 * 还是深度与模板（R24G8 与 R32G8X24 两族带模板，其余深度族只有深度）。只读
 * 标志收 0x1、0x2 与 0x3，其他位拒绝；READ_ONLY_STENCIL 只对带模板的资源收
 * （只有深度平面的资源上它没有意义）。资源须带 ALLOW_DEPTH_STENCIL，格式须在
 * 深度模板族里。DSV 没有三维视图。 */
static inline int
d3d12_texture_view_dsv_params(
   const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *desc,
   const D3D12DDIARG_CREATERESOURCE_0109 *resource,
   struct d3d12_texture_view_params *out,
   struct d3d12_texture_rules_error *err)
{
   struct d3d12_texture_view_params params;
   unsigned dimension, mips, layers, plane_count, flags;
   DXGI_FORMAT format;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (out == NULL) {
      d3d12_texture_rules_reject(err, "out", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (desc->hDrvResource.pDrvPrivate == NULL) {
      d3d12_texture_rules_reject(err, "hDrvResource", 0, "is NULL",
                                 E_INVALIDARG);
      return 0;
   }

   dimension = (unsigned)desc->ResourceDimension;
   format = desc->Format;
   if (!d3d12_texture_view_resource_valid(
          resource, D3D12_TEXTURE_VIEW_CLASS_DSV, dimension, format, err))
      return 0;

   mips = d3d12_texture_rules_mip_levels(resource);
   layers = d3d12_texture_rules_layer_count(resource);
   plane_count = d3d12_format_plane_count(resource->Format);
   flags = (unsigned)desc->Flags;

   if ((flags & ~(unsigned)D3D12DDI_CREATE_DSV_FLAG_MASK) != 0) {
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "has bits other than READ_ONLY_DEPTH (0x1) "
                                 "and READ_ONLY_STENCIL (0x2)", E_INVALIDARG);
      return 0;
   }
   if ((flags & (unsigned)D3D12DDI_CREATE_DSV_FLAG_READ_ONLY_STENCIL) != 0 &&
       plane_count < 2) {
      d3d12_texture_rules_reject(err, "Flags", flags,
                                 "asks for a read-only stencil but the "
                                 "resource has no stencil plane", E_INVALIDARG);
      return 0;
   }

   memset(&params, 0, sizeof(params));
   params.resource = desc->hDrvResource.pDrvPrivate;
   params.view_class = D3D12_TEXTURE_VIEW_CLASS_DSV;
   params.format = (unsigned)format;
   params.dimension = dimension;
   params.mip_count = 1;
   params.layer_count = 1;
   params.dsv_flags = flags;

   switch (dimension) {
   case D3D12DDI_RD_TEXTURE1D:
      params.base_mip = desc->Tex1D.MipSlice;
      params.base_layer = desc->Tex1D.FirstArraySlice;
      params.layer_count = desc->Tex1D.ArraySize;
      break;
   case D3D12DDI_RD_TEXTURE2D:
      params.base_mip = desc->Tex2D.MipSlice;
      params.base_layer = desc->Tex2D.FirstArraySlice;
      params.layer_count = desc->Tex2D.ArraySize;
      break;
   case D3D12DDI_RD_TEXTURECUBE:
      params.base_mip = desc->TexCube.MipSlice;
      params.base_layer = desc->TexCube.FirstArraySlice;
      params.layer_count = desc->TexCube.ArraySize;
      break;
   default:
      d3d12_texture_rules_reject(err, "ResourceDimension", dimension,
                                 "is not a texture dimension", E_INVALIDARG);
      return 0;
   }

   if (!d3d12_texture_view_mip_slice_valid(params.base_mip, mips, err))
      return 0;
   if (!d3d12_texture_view_layer_range_valid(params.base_layer,
                                             params.layer_count, layers, err))
      return 0;

   *out = params;
   return 1;
}

/* 两个视图参数是否指向同一个 PanVK 视图。逐项比较资源、类别、格式、维度、
 * mip 与层的范围、平面、分量映射、DSV 只读标志与最小 LOD（定点值）。任一为空
 * 时返回 0（没有视图可命中）。 */
static inline int
d3d12_texture_view_params_equal(const struct d3d12_texture_view_params *a,
                                const struct d3d12_texture_view_params *b)
{
   if (a == NULL || b == NULL)
      return 0;

   return a->resource == b->resource && a->view_class == b->view_class &&
          a->format == b->format && a->dimension == b->dimension &&
          a->base_mip == b->base_mip && a->mip_count == b->mip_count &&
          a->base_layer == b->base_layer &&
          a->layer_count == b->layer_count && a->plane == b->plane &&
          a->component_mapping == b->component_mapping &&
          a->dsv_flags == b->dsv_flags &&
          a->min_lod_fixed == b->min_lod_fixed;
}

#endif /* D3D12_TEXTURE_VIEW_RULES_H */
