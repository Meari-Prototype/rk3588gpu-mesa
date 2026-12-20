/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 格式能力的两个设备核心表入口与它们用到的纯函数（模块文档
 * rk3588gpu-win/docs/d3d12/textures/formats/）。
 *
 * pfnCheckFormatSupport 由后端表 format_features 一项交回的三组特性位换算成
 * D3D12DDI_FORMAT_SUPPORT_* 的按位或（VERTEX_BUFFER 一位例外，按取数格式的缓冲
 * 特性回答，见 d3d12_format_vertex_buffer_supported）；pfnCheckMultisampleQualityLevels
 * 按采样数在格式族内取交集，回答 1 或 0。两个入口的换算法与族内交集是纯函数，
 * 不访问设备，单测直接调用；入口只做设备、输出指针与格式的判定、后端调用与日志。
 *
 * 资源格式用 d3d12_format_resource_pipe：名字含 TYPELESS 的格式按族内代表查特性；
 * 能绑成深度模板的格式另查一次深度资源格式的特性，两个特性组一起换算（深度 DXGI
 * 格式只有深度组）。没有资源格式的取值回答 0。名单只有
 * DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM 一项回答 NOT_SUPPORTED，且只设这一位。
 *
 * 族内取交集只为多重采样质量与两个多重采样位服务：D3D12 的运行时要求同族格式的
 * 多重采样回答一致，宁可全族少报一档。族里只作采样视图的深度视图格式与名单内格式
 * 不参与比较。
 *
 * 位换算写成一张规则表（d3d12_format_support_rules），按 vkd3d-proton 的
 * d3d12_device_get_format_support：每条规则写明取哪一组特性、要哪几个特性位、
 * 哪几类格式不报。无类型母格式只报与类型无关的位；深度 DXGI 格式不报着色器
 * 用途；SHADER_SAMPLE 要线性过滤位，整数格式与读模板的视图不报；BLENDABLE 要
 * 颜色附件位与混合位，整数格式不报；两个多重采样位按 4 采样的族内交集答案；
 * UAV 两位另照 Mali 的图像格式规则排除压缩、深度模板、A8_UNORM 与无法创建资源的
 * 六个平面视频格式。DISPLAY 不按后端位回答：翻页模型交换链的六种缓冲格式
 * 一律报，其余格式不报（同 d3d12_displayable_format_ok）；MULTIPLANE_OVERLAY 同样
 * 只看格式，B8G8R8A8、B8G8R8X8 与 R8G8B8A8 三族的九个成员报（纯函数在
 * d3d12_present_rules.h）。TILED 不在规则表里，由平铺与保留资源模块判定，入口把
 * 判定结果并进回答（见下文）。
 * OUTPUT_MERGER_LOGIC_OP 要设备的逻辑运算能力（入口按内部设备的 gfx_caps.logic_op
 * 作参数传入），格式是纯 UINT 且已报渲染目标时置位。
 *
 * 视频位单独一个纯函数（d3d12_format_support_video_bits），按设备的三个"报出"
 * 判定（d3d12_video_rules.h，经 d3d12_video_caps_classes 取得）与公共层的格式
 * 构成回答；入口把它与普通位按位或。YUY2 的解码输出位另按"报出了收 YUY2 的解码
 * profile"（JPEG 的 4:2:2 两行）判，这是三类判定里的一位。NV12、P010 的普通位另
 * 并进各平面视图格式的图像特性（vkd3d-proton 的 vk_format_features_castable）。
 *
 * TILED 位与平铺资源的质量档由平铺与保留资源模块（d3d12_reserved.c）按后端的稀疏
 * 格式属性判定，本模块的两个入口把判定结果合入回答，不记进答复表：
 * - TILED：d3d12_reserved_format_tiled 判定。平铺层级不为 0，且后端回答格式能作
 *   单采样的稀疏驻留二维图像、块形状是与 D3D12 规则相同的标准块形状时，格式支持
 *   入口补上这一位。
 * - 质量档：Flags 带 TILED_RESOURCE 的查询由 d3d12_reserved_tiled_quality_levels
 *   回答。1 采样为 1 档；4 采样在 TILED 判定通过且后端报 sparseResidency4Samples
 *   时为 1 档；其余采样数为 0。
 *
 * 答复表：两个入口的答复按格式记在设备对象的答复表里（d3d12_device.h 的
 * format_answers）。一行在该格式第一次被任一入口查询时算出
 * （d3d12_format_answer_compute：不含视频位的格式支持位与 2、4、8、16、32 五档采样数
 * 的族内交集），之后两个入口都从表里取；视频位由格式支持入口每次按三类判定并上；
 * 多重采样质量入口的前五条判定（采样数、标志、格式类别与 v10 的 2 采样）只看参数，
 * 在查表之前判定。后端查询失败时这一行不记进表，本次按逐次计算在同样失败时的规则
 * 回答，下次重算。表不加锁，每行一个状态字，规则见 d3d12_format_answer_get。
 *
 * 日志：每个格式在本进程第一次算出一行时写一行关键行（d3d12_log_first，调用点
 * "format caps"、键是格式号），列出不含视频位的支持位与五档答案；每次查询的答复行
 * 只在详细开关下写详细行，不登记键。关键行立即写盘，逐次的答复写关键行会让运行时
 * 的一轮查询写两千多次盘。拒绝原因仍经 D3D12_LOG_ONCE 写，同一原因只写第一次、
 * 之后只计数。原因键由格式号与用途后缀写进调用方栈上的缓冲，日志模块登记时复制
 * 内容。
 *
 * 文档：D12-TEX-FMT
 *
 */

#include "d3d12_format_support.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_device.h"
#include "d3d12_format.h"
#include "d3d12_log.h"
#include "d3d12_present_rules.h"
#include "d3d12_reserved.h"
#include "d3d12_video_caps.h"
#include "d3d12_video_rules.h"

#include "util/format/u_format.h"

/* 平面视频格式的普通位取可转换平面视图格式的特性（vkd3d-proton 的
 * vk_format_features_castable），视频位取公共层的格式支持位与处理位。两份表都在
 * 公共层与 C 外壳里，本文件不另写一份。 */
#include "rockchip/vcore/VideoFormat.h"
#include "rockchip/vcore/vcore_c.h"

/* 原因键的长度上限：格式号、采样数、标志三个十进制数加用途后缀。 */
#define D3D12_FORMAT_KEY_LEN 48

/* 把原因键 "<a>:<b>:<c><what>" 写进调用方的缓冲 key（D3D12_FORMAT_KEY_LEN 字节），
 * 返回 key。 */
static const char *
d3d12_format_key(char key[D3D12_FORMAT_KEY_LEN], unsigned long a,
                 unsigned long b, unsigned long c, const char *what)
{
   snprintf(key, D3D12_FORMAT_KEY_LEN, "%lu:%lu:%lu%s", a, b, c,
            what ? what : "");
   return key;
}

/* 答复表一行的三种状态（struct d3d12_format_answer_row 的 state）。 */
enum {
   D3D12_FORMAT_ANSWER_EMPTY = 0,   /* 未算 */
   D3D12_FORMAT_ANSWER_FILLING = 1, /* 有一个线程正在写内容 */
   D3D12_FORMAT_ANSWER_READY = 2,   /* 内容已写好 */
};

/* 答复表每行五档答案对应的采样数，下标与 struct d3d12_format_answer 的 quality
 * 一致。4 采样（下标 1）另用于格式支持的两个多重采样位。 */
static const unsigned
   d3d12_format_answer_samples[D3D12_FORMAT_ANSWER_SAMPLE_COUNTS] = {
      2, 4, 8, 16, 32,
   };
#define D3D12_FORMAT_ANSWER_4_SAMPLES 1

/* 设备与后端表。两项都由前端在建设备之后调用；为空时写出对象、字段与取值，返回
 * NULL，调用方不写答案以外的输出。 */
static struct d3d12_device *
d3d12_format_device(D3D12DDI_HDEVICE hDevice, const char *entry,
                    unsigned format)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;

   if (dev == NULL) {
      D3D12_LOG_ONCE("no device",
                     "%s: invalid argument: hDevice is NULL, format %u, "
                     "answer 0",
                     entry, format);
      return NULL;
   }
   if (dev->backend == NULL || dev->backend->format_features == NULL) {
      D3D12_LOG_ONCE("no format features backend",
                     "%s: no format features backend: device %p, format %u, "
                     "answer 0",
                     entry, (void *)dev, format);
      return NULL;
   }
   return dev;
}

bool
d3d12_format_support_depth_stencil_bindable(DXGI_FORMAT format)
{
   switch (format) {
   case DXGI_FORMAT_R32G8X24_TYPELESS:
   case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
   case DXGI_FORMAT_R32_TYPELESS:
   case DXGI_FORMAT_D32_FLOAT:
   case DXGI_FORMAT_R24G8_TYPELESS:
   case DXGI_FORMAT_D24_UNORM_S8_UINT:
   case DXGI_FORMAT_R16_TYPELESS:
   case DXGI_FORMAT_D16_UNORM:
      return true;
   default:
      return false;
   }
}

bool
d3d12_format_support_depth_view_only(DXGI_FORMAT format)
{
   /* 名单只在格式表里：由格式本身决定平面的四个视图格式。 */
   return d3d12_format_view_plane(format) >= 0;
}

/* 平面视频格式的可转换平面视图格式（vkd3d-proton 的
 * vk_format_features_castable 对这两个格式把下面几个格式的特性并进来）。表只当
 * 候选：哪一个视图格式属于哪个平面由 d3d12_format_video_plane 按公共层的
 * vfmtFindView 回答，本表不重复那张表。P010 的 R32_UINT 只作色度的 UAV。 */
static const DXGI_FORMAT d3d12_format_plane_view_candidates[] = {
   DXGI_FORMAT_R8_UNORM,
   DXGI_FORMAT_R8_UINT,
   DXGI_FORMAT_R8G8_UNORM,
   DXGI_FORMAT_R8G8_UINT,
   DXGI_FORMAT_R16_UNORM,
   DXGI_FORMAT_R16_UINT,
   DXGI_FORMAT_R16G16_UNORM,
   DXGI_FORMAT_R16G16_UINT,
   DXGI_FORMAT_R32_UINT,
};

/* 平面视频格式的普通位：多平面资源格式本身的特性，加上各平面视图格式的特性
 * （两者都是平面 0 与平面 1 的可转换格式，vkd3d-proton 把两个平面的视图格式的
 * 特性并进同一组）。并进来的只有图像特性，缓冲特性仍只看多平面格式本身，与
 * vkd3d-proton 的 vk_format_features_castable 同一口径。 */
static bool
d3d12_format_query_plane_views(struct d3d12_device *dev, DXGI_FORMAT format,
                               const char *entry,
                               struct d3d12_format_features *color)
{
   char key[D3D12_FORMAT_KEY_LEN];
   unsigned i;

   for (i = 0; i < sizeof(d3d12_format_plane_view_candidates) /
                      sizeof(d3d12_format_plane_view_candidates[0]); i++) {
      DXGI_FORMAT view = d3d12_format_plane_view_candidates[i];
      enum pipe_format pipe;
      struct d3d12_format_features features;

      if (d3d12_format_video_plane(format, view) < 0)
         continue;
      pipe = d3d12_format_to_pipe(view);
      if (pipe == PIPE_FORMAT_NONE)
         continue;
      memset(&features, 0, sizeof(features));
      if (FAILED(dev->backend->format_features(dev, (uint32_t)pipe,
                                               &features))) {
         D3D12_LOG_ONCE(d3d12_format_key(key, (unsigned long)format,
                                         (unsigned long)pipe, 0,
                                         ":view-query"),
                        "%s: format %u: the backend failed to answer the "
                        "features of plane view pipe format %u, answer 0",
                        entry, (unsigned)format, (unsigned)pipe);
         return false;
      }
      color->optimal_tiling |= features.optimal_tiling;
   }
   return true;
}

/* 一个格式的两组特性。颜色资源格式与深度资源格式相同（两族无类型格式）时只查
 * 一次，交回的两组相等。没有资源格式时两组都是零值，调用方按 0 回答。 */
static bool
d3d12_format_query(struct d3d12_device *dev, DXGI_FORMAT format,
                   const char *entry, struct d3d12_format_features *color,
                   struct d3d12_format_features *depth)
{
   enum pipe_format color_pipe = d3d12_format_resource_pipe(format, false);
   enum pipe_format depth_pipe =
      d3d12_format_support_depth_stencil_bindable(format)
         ? d3d12_format_resource_pipe(format, true)
         : PIPE_FORMAT_NONE;
   char key[D3D12_FORMAT_KEY_LEN];

   memset(color, 0, sizeof(*color));
   memset(depth, 0, sizeof(*depth));
   if (color_pipe != PIPE_FORMAT_NONE) {
      if (FAILED(dev->backend->format_features(dev, (uint32_t)color_pipe,
                                               color))) {
         D3D12_LOG_ONCE(d3d12_format_key(key, (unsigned long)format, 0, 0,
                                         ":query"),
                        "%s: format %u: the backend failed to answer the "
                        "features of pipe format %u, answer 0",
                        entry, (unsigned)format, (unsigned)color_pipe);
         return false;
      }
      if (d3d12_format_is_video_planar(format) &&
          !d3d12_format_query_plane_views(dev, format, entry, color))
         return false;
   }
   if (depth_pipe != PIPE_FORMAT_NONE) {
      if (depth_pipe == color_pipe) {
         *depth = *color;
      } else if (FAILED(dev->backend->format_features(
                    dev, (uint32_t)depth_pipe, depth))) {
         D3D12_LOG_ONCE(
            d3d12_format_key(key, (unsigned long)format, 0, 0, ":depth-query"),
            "%s: format %u: the backend failed to answer the features of "
            "depth pipe format %u, answer 0",
            entry, (unsigned)format, (unsigned)depth_pipe);
         return false;
      }
   }
   return true;
}

/* 一个格式有没有资源格式：颜色或深度资源格式至少一个能查到。 */
static bool
d3d12_format_has_resource(DXGI_FORMAT format)
{
   return d3d12_format_resource_pipe(format, false) != PIPE_FORMAT_NONE ||
          (d3d12_format_support_depth_stencil_bindable(format) &&
           d3d12_format_resource_pipe(format, true) != PIPE_FORMAT_NONE);
}

/* 没有任何质量档的格式（多重采样质量判定次序的第 4 条）：名单内格式、只作采样
 * 视图的深度视图与没有资源格式的取值。入口对它们在查表之前回答 0；答复表里它们
 * 的五档同样记 0、不按族查询，表里的答案因此与入口的回答一致。 */
static bool
d3d12_format_quality_never(DXGI_FORMAT format)
{
   return format == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM ||
          d3d12_format_support_depth_view_only(format) ||
          !d3d12_format_has_resource(format);
}

/* Mali 的图像格式规则：能当存储图像才报 UAV 两位。压缩格式、两族深度模板、四个
 * 只作采样视图的深度视图、A8_UNORM 与没有资源格式的六个平面视频格式不行。其余
 * 格式的可写性由后端交回的存储图像位回答。NV12 与 P010 的两个平面各有可写的视图
 * 格式（公共层 vfmtFindView 的 uav 列），不在排除之列。 */
static bool
d3d12_format_support_storage_image(DXGI_FORMAT format)
{
   struct d3d12_format_family_info family;

   switch (format) {
   case DXGI_FORMAT_A8_UNORM:
   case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
   case DXGI_FORMAT_D32_FLOAT:
   case DXGI_FORMAT_D16_UNORM:
   case DXGI_FORMAT_D24_UNORM_S8_UINT:
   case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      return false;
   default:
      break;
   }
   if (d3d12_format_support_depth_view_only(format) ||
       d3d12_format_plane_count(format) == 0)
      return false;

   d3d12_format_family(format, &family);
   switch (family.id) {
   case D3D12_FORMAT_FAMILY_R24G8:
   case D3D12_FORMAT_FAMILY_R32G8X24:
   case D3D12_FORMAT_FAMILY_BC1:
   case D3D12_FORMAT_FAMILY_BC2:
   case D3D12_FORMAT_FAMILY_BC3:
   case D3D12_FORMAT_FAMILY_BC4:
   case D3D12_FORMAT_FAMILY_BC5:
   case D3D12_FORMAT_FAMILY_BC6H:
   case D3D12_FORMAT_FAMILY_BC7:
      return false;
   default:
      break;
   }
   return true;
}

unsigned
d3d12_format_multisample_level(const struct d3d12_format_features *color,
                               const struct d3d12_format_features *depth,
                               unsigned sample_count)
{
   unsigned bit;

   switch (sample_count) {
   case 1:
      bit = 0x1u;
      break;
   case 2:
      bit = 0x2u;
      break;
   case 4:
      bit = 0x4u;
      break;
   case 8:
      bit = 0x8u;
      break;
   case 16:
      bit = 0x10u;
      break;
   default:
      return 0;
   }

   if (color != NULL &&
       (color->optimal_tiling & D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT) != 0 &&
       (color->sample_counts & bit) != 0)
      return 1;
   if (depth != NULL &&
       (depth->optimal_tiling &
        D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT) != 0 &&
       (depth->sample_counts & bit) != 0)
      return 1;
   return 0;
}

unsigned
d3d12_format_multisample_levels_intersect(const unsigned *answers,
                                          unsigned count)
{
   unsigned i;

   if (answers == NULL || count == 0)
      return 0;
   for (i = 0; i < count; i++) {
      if (answers[i] == 0)
         return 0;
   }
   return 1;
}

/* 顶点缓冲判定的实现：回答同 d3d12_format_vertex_buffer_supported，另把"后端缺项
 * 或查询失败"交给 *answered（置假），让答复表区分"不支持"与"这次没查到"。取数
 * 格式为 NONE 是确定的"不支持"，*answered 为真。 */
static bool
d3d12_format_vertex_buffer_query(struct d3d12_device *dev, DXGI_FORMAT format,
                                 const char *entry, bool *answered)
{
   enum pipe_format pipe = d3d12_format_vertex_pipe(format);
   char key[D3D12_FORMAT_KEY_LEN];
   struct d3d12_format_features features;
   HRESULT hr;

   *answered = true;
   /* 取数格式为 NONE：不在允许表里，回答假。能力查询对大量格式本来回答 0，
    * 这一分支不写日志。 */
   if (pipe == PIPE_FORMAT_NONE)
      return false;

   if (dev->backend == NULL || dev->backend->format_features == NULL) {
      D3D12_LOG_ONCE(d3d12_format_key(key, (unsigned long)format,
                                      (unsigned long)pipe, 0, ":vb-backend"),
                     "%s: format %u: no format features backend, vertex pipe "
                     "format %u, answer no",
                     entry, (unsigned)format, (unsigned)pipe);
      *answered = false;
      return false;
   }
   memset(&features, 0, sizeof(features));
   hr = dev->backend->format_features(dev, (uint32_t)pipe, &features);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE(
         d3d12_format_key(key, (unsigned long)format, (unsigned long)pipe, 0,
                          ":vb-query"),
         "%s: format %u: the backend failed to answer the features of vertex "
         "pipe format %u, hr 0x%08lx, answer no",
         entry, (unsigned)format, (unsigned)pipe, (unsigned long)hr);
      *answered = false;
      return false;
   }
   return (features.buffer & D3D12_FORMAT_FEATURE_VERTEX_BUFFER) != 0;
}

/* 顶点缓冲能力的唯一判定（见 d3d12_format_support.h）：按取数格式的缓冲特性
 * 回答，能力查询（经答复表）与建管线的元素判定两处调同一实现，保证同源。 */
bool
d3d12_format_vertex_buffer_supported(struct d3d12_device *dev,
                                     DXGI_FORMAT format, const char *entry)
{
   bool answered;

   return d3d12_format_vertex_buffer_query(dev, format, entry, &answered);
}

/* 位换算用到的格式类别，按位或。一个格式可以同属几类。 */
enum d3d12_format_support_class {
   /* 无类型母格式（d3d12_format_typeless）：只能当资源格式，不能当
    * 视图格式。 */
   D3D12_FORMAT_CLASS_TYPELESS = 1u << 0,
   /* 四个深度 DXGI 格式：只作深度模板视图，着色器读不到。 */
   D3D12_FORMAT_CLASS_DEPTH_TARGET = 1u << 1,
   /* 只作采样视图的深度视图（d3d12_format_support_depth_view_only）。 */
   D3D12_FORMAT_CLASS_VIEW_ONLY = 1u << 2,
   /* 读模板分量的两个视图格式：X24_TYPELESS_G8_UINT 与
    * X32_TYPELESS_G8X24_UINT。 */
   D3D12_FORMAT_CLASS_STENCIL_VIEW = 1u << 3,
   /* 纯整数格式（_UINT 与 _SINT）。 */
   D3D12_FORMAT_CLASS_INTEGER = 1u << 4,
   /* 无符号整数格式（_UINT）：逻辑运算只对这一类成立，带符号整数格式不报
    * OUTPUT_MERGER_LOGIC_OP 位。 */
   D3D12_FORMAT_CLASS_UINT = 1u << 5,
   /* 按 Mali 的图像格式规则不能当存储图像
    * （d3d12_format_support_storage_image 回答假）。 */
   D3D12_FORMAT_CLASS_NO_STORAGE = 1u << 6,
};

static unsigned
d3d12_format_support_class(DXGI_FORMAT format)
{
   enum pipe_format pipe = d3d12_format_to_pipe(format);
   unsigned cls = 0;

   if (d3d12_format_typeless(format))
      cls |= D3D12_FORMAT_CLASS_TYPELESS;
   switch (format) {
   case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
   case DXGI_FORMAT_D32_FLOAT:
   case DXGI_FORMAT_D24_UNORM_S8_UINT:
   case DXGI_FORMAT_D16_UNORM:
      cls |= D3D12_FORMAT_CLASS_DEPTH_TARGET;
      break;
   case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
   case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
      cls |= D3D12_FORMAT_CLASS_STENCIL_VIEW;
      break;
   default:
      break;
   }
   if (d3d12_format_support_depth_view_only(format))
      cls |= D3D12_FORMAT_CLASS_VIEW_ONLY;
   if (pipe != PIPE_FORMAT_NONE && util_format_is_pure_integer(pipe))
      cls |= D3D12_FORMAT_CLASS_INTEGER;
   if (pipe != PIPE_FORMAT_NONE && util_format_is_pure_uint(pipe))
      cls |= D3D12_FORMAT_CLASS_UINT;
   if (!d3d12_format_support_storage_image(format))
      cls |= D3D12_FORMAT_CLASS_NO_STORAGE;
   return cls;
}

/* 一条位换算规则取哪一组特性。 */
enum d3d12_format_support_source {
   D3D12_FORMAT_SOURCE_COLOR,  /* 颜色资源格式的最优 tiling 特性 */
   D3D12_FORMAT_SOURCE_DEPTH,  /* 深度资源格式的最优 tiling 特性 */
   D3D12_FORMAT_SOURCE_BUFFER, /* 颜色资源格式的缓冲特性 */
};

/* 一条位换算规则：source 一组特性含 need 的全部位、格式不属于 forbid 的任何
 * 一类、needs_multisample 为真时 4 采样的族内交集答案也成立，就报 bit。同一
 * bit 可以有几条规则，任一条成立即报。 */
struct d3d12_format_support_rule {
   UINT bit;
   enum d3d12_format_support_source source;
   uint64_t need;
   unsigned forbid;
   bool needs_multisample;
};

#define D3D12_FS_NOT_VIEW                                                    \
   (D3D12_FORMAT_CLASS_TYPELESS | D3D12_FORMAT_CLASS_VIEW_ONLY)
#define D3D12_FS_NOT_SHADER                                                  \
   (D3D12_FORMAT_CLASS_TYPELESS | D3D12_FORMAT_CLASS_DEPTH_TARGET)

/* 位换算表，按 vkd3d-proton 的 d3d12_device_get_format_support
 * （libs/vkd3d/device.c 的 d3d12_device_get_format_support 函数，"Rendering
 * and shader usage features are not set for typeless formats" 一段起）：
 *
 * - 无类型母格式只报与类型无关的位：渲染、着色器、缓冲与 UAV 各位都不报。
 *   本表只剩 DISPLAY 与 MULTIPLANE_OVERLAY 两位（在表外按格式回答）可报给它们。
 * - 深度 DXGI 格式不报着色器用途（"Do not report any shader usage flags for
 *   actual depth-stencil view formats"）：SHADER_SAMPLE、SHADER_GATHER、
 *   MULTISAMPLE_LOAD 与 UAV 两位都不报；渲染目标由深度附件位回答。
 * - SHADER_SAMPLE 要采样图像位加线性过滤位，读模板分量的视图不报：DDI 定义是
 *   "format can be sampled with any filter in shaders"（d3d12umddi.h 的
 *   D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE）；PanVK 对整数格式不报线性过滤位。
 *   整数格式另在 forbid 里排除，不依赖后端少报这一位。
 * - BLENDABLE 要颜色附件位与混合位，整数格式不报。vkd3d-proton 只看混合位；
 *   PanVK 给所有能当渲染目标的格式都报混合位（panvk_physical_device.c 的
 *   get_image_plane_format_features），整数格式因此会被报成可混合。"整数格式
 *   不可混合"一条的依据不是 vkd3d-proton，而是 D3D 与 Vulkan 的混合规则：
 *   D3D11.3 功能规范 17.5 "Blending Precision" 只对浮点与定点渲染目标规定混合
 *   运算，17.7 "Logic Ops" 把整数（UINT）渲染目标交给逻辑运算、与浮点混合
 *   分开叙述；Vulkan 规范写明 "Blending is only defined for floating-point,
 *   UNORM, SNORM, and sRGB formats"（chapters/framebuffer.adoc 的 Blending 一节
 *   开头）。DDI 另要求"can only be set if format can be
 *   renderTarget"（d3d12umddi.h 的 D3D12DDI_FORMAT_SUPPORT_BLENDABLE），因此
 *   同时要颜色附件位。
 * - UAV 两位要存储图像位，另按 Mali 的图像格式规则排除（NO_STORAGE 一类）。
 *
 * 只作采样视图的深度视图不报渲染、混合、多重采样与缓冲位，着色器位仍然按深度
 * 资源格式的特性回答（vkd3d-proton 对这类格式不算深度模板视图格式）。两个多重
 * 采样位按 4 采样的族内交集答案，这一口径与 pfnCheckMultisampleQualityLevels
 * 一致；vkd3d-proton 按颜色附件位与采样数掩码报，本驱动不照搬，因为 D3D12 的
 * 运行时要求同族格式的多重采样回答一致。
 *
 * VERTEX_BUFFER 一位不在规则表里：D3D 的顶点缓冲格式另有允许表，按取数格式的
 * 缓冲特性回答（d3d12_format_vertex_buffer_supported，规则表管不到它的允许表
 * 与"能力回答与建管线判定同源"），入口把判定结果作参数传给
 * d3d12_format_support_bits。无类型母格式与深度 DXGI 格式不在允许表里，它们的
 * 排除由允许表本身成立。
 *
 * OUTPUT_MERGER_LOGIC_OP 一位同样不在规则表里：它要设备的逻辑运算能力，调用方
 * 按内部设备的 gfx_caps.logic_op 作参数传入。规则是纯 UINT 格式且已报
 * RENDERTARGET，照 vkd3d-proton 的同一条件（"logicOp && format type is UINT"，
 * 见 [参考: ext-src/vkd3d-proton/libs/vkd3d/device.c:4415-4416]）；D3D11.3 功能
 * 规范 17.7 "Logic Ops" 只把逻辑运算交给整数渲染目标，带符号的整数格式不报。
 *
 * NV12 与 P010 在 vkd3d-proton 的表里是无类型格式，却仍然报渲染与着色器用途位
 * （"Rendering and shader usage features are not set for typeless formats, but
 * they are reported for video formats for some reason"
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/device.c:4382-4384]）。本驱动不把这两个
 * 格式记成无类型（d3d12_format_typeless 只列 22 个母格式），这一例外自然成立，
 * 不另加分支。 */
static const struct d3d12_format_support_rule d3d12_format_support_rules[] = {
   { D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE, D3D12_FORMAT_SOURCE_COLOR,
     D3D12_FORMAT_FEATURE_SAMPLED_IMAGE |
        D3D12_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR,
     D3D12_FS_NOT_SHADER | D3D12_FORMAT_CLASS_STENCIL_VIEW |
        D3D12_FORMAT_CLASS_INTEGER,
     false },
   { D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER, D3D12_FORMAT_SOURCE_COLOR,
     D3D12_FORMAT_FEATURE_SAMPLED_IMAGE, D3D12_FS_NOT_SHADER, false },
   { D3D12DDI_FORMAT_SUPPORT_RENDERTARGET, D3D12_FORMAT_SOURCE_COLOR,
     D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT, D3D12_FS_NOT_VIEW, false },
   { D3D12DDI_FORMAT_SUPPORT_RENDERTARGET, D3D12_FORMAT_SOURCE_DEPTH,
     D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT, D3D12_FS_NOT_VIEW, false },
   { D3D12DDI_FORMAT_SUPPORT_BLENDABLE, D3D12_FORMAT_SOURCE_COLOR,
     D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |
        D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND,
     D3D12_FS_NOT_VIEW | D3D12_FORMAT_CLASS_INTEGER, false },
   { D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET,
     D3D12_FORMAT_SOURCE_COLOR, 0, D3D12_FS_NOT_VIEW, true },
   { D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD, D3D12_FORMAT_SOURCE_COLOR,
     D3D12_FORMAT_FEATURE_SAMPLED_IMAGE,
     D3D12_FS_NOT_VIEW | D3D12_FORMAT_CLASS_DEPTH_TARGET, true },
   { D3D12DDI_FORMAT_SUPPORT_BUFFER, D3D12_FORMAT_SOURCE_BUFFER,
     D3D12_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER, D3D12_FS_NOT_VIEW, false },
   { D3D12DDI_FORMAT_SUPPORT_UAV_WRITES, D3D12_FORMAT_SOURCE_COLOR,
     D3D12_FORMAT_FEATURE_STORAGE_IMAGE,
     D3D12_FS_NOT_VIEW | D3D12_FORMAT_CLASS_DEPTH_TARGET |
        D3D12_FORMAT_CLASS_NO_STORAGE,
     false },
   { D3D12DDI_FORMAT_SUPPORT_UAV_READS, D3D12_FORMAT_SOURCE_COLOR,
     D3D12_FORMAT_FEATURE_STORAGE_IMAGE,
     D3D12_FS_NOT_VIEW | D3D12_FORMAT_CLASS_DEPTH_TARGET |
        D3D12_FORMAT_CLASS_NO_STORAGE,
     false },
};

UINT
d3d12_format_support_bits(DXGI_FORMAT format,
                          const struct d3d12_format_features *color,
                          const struct d3d12_format_features *depth,
                          bool multisample_rendertarget, bool vertex_buffer,
                          bool logic_op)
{
   const uint64_t source_bits[] = {
      [D3D12_FORMAT_SOURCE_COLOR] = color != NULL ? color->optimal_tiling : 0,
      [D3D12_FORMAT_SOURCE_DEPTH] = depth != NULL ? depth->optimal_tiling : 0,
      [D3D12_FORMAT_SOURCE_BUFFER] = color != NULL ? color->buffer : 0,
   };
   unsigned cls;
   UINT bits = 0;
   size_t i;

   if (format == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM)
      return D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED;

   cls = d3d12_format_support_class(format);
   for (i = 0; i < sizeof(d3d12_format_support_rules) /
                      sizeof(d3d12_format_support_rules[0]); i++) {
      const struct d3d12_format_support_rule *rule =
         &d3d12_format_support_rules[i];

      if ((cls & rule->forbid) != 0)
         continue;
      if ((source_bits[rule->source] & rule->need) != rule->need)
         continue;
      if (rule->needs_multisample && !multisample_rendertarget)
         continue;
      bits |= rule->bit;
   }
   /* VERTEX_BUFFER 不走规则表：调用方按 d3d12_format_vertex_buffer_supported
    * 的判定传入。允许表以外的格式（无类型母格式、深度 DXGI 格式、表外的数）
    * 判定为假，原有的排除由此自然成立。 */
   if (vertex_buffer)
      bits |= D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER;
   /* 逻辑运算只用在无符号整数的渲染目标上：设备的逻辑运算能力与格式的两项都
    * 成立才报这一位，不看混合位（整数格式本来就不报 BLENDABLE）。 */
   if (logic_op && (cls & D3D12_FORMAT_CLASS_UINT) != 0 &&
       (bits & D3D12DDI_FORMAT_SUPPORT_RENDERTARGET) != 0)
      bits |= D3D12DDI_FORMAT_SUPPORT_OUTPUT_MERGER_LOGIC_OP;
   /* DISPLAY 不看后端特性：能不能交给显示控制器扫描由内核与显示控制器决定，
    * 本驱动只按翻页模型交换链的缓冲格式报。运行时不拿这一位判断建不建得出，
    * 它按交换链的四种缓冲格式去建，本驱动也只收这四种及它们的 _SRGB 视图
    * （可显示资源的判定）。 */
   if (d3d12_displayable_format_ok((unsigned)format))
      bits |= D3D12DDI_FORMAT_SUPPORT_DISPLAY;
   /* MULTIPLANE_OVERLAY 与 DISPLAY 一样只看格式：三族的九个成员报，其余格式不
    * 报（同 D3D 用户态驱动的 OverlayFormat）。这一位只说格式本身，能不能叠由内核
    * 的叠加能力与逐平面核对回答。 */
   if (d3d12_present_mpo_overlay_format((unsigned)format))
      bits |= D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY;
   return bits;
}

/* 11_1 的格式表要求报 OUTPUT_MERGER_LOGIC_OP 位的 11 种可渲染 UINT 格式
 * （[参考: ext-src/ms-win32-dxgi-formats-fl111/
 * format-support-for-direct3d-11-1-feature-level-hardware.md]，11_0 到 11_1 只多
 * 这 11 种格式的这一项）。格式表的渲染目标一列对它们为必需，逐项判定在适配器上
 * 没有设备可取颜色附件位，按这一张表判。 */
static const DXGI_FORMAT d3d12_format_support_logic_op_formats[] = {
   DXGI_FORMAT_R32G32B32A32_UINT,
   DXGI_FORMAT_R32G32B32_UINT,
   DXGI_FORMAT_R16G16B16A16_UINT,
   DXGI_FORMAT_R32G32_UINT,
   DXGI_FORMAT_R10G10B10A2_UINT,
   DXGI_FORMAT_R8G8B8A8_UINT,
   DXGI_FORMAT_R16G16_UINT,
   DXGI_FORMAT_R32_UINT,
   DXGI_FORMAT_R8G8_UINT,
   DXGI_FORMAT_R16_UINT,
   DXGI_FORMAT_R8_UINT,
};

unsigned
d3d12_format_support_logic_op_count(bool logic_op_available)
{
   unsigned count = 0;
   size_t i;

   if (!logic_op_available)
      return 0;
   for (i = 0; i < sizeof(d3d12_format_support_logic_op_formats) /
                       sizeof(d3d12_format_support_logic_op_formats[0]);
        i++) {
      if ((d3d12_format_support_class(
              d3d12_format_support_logic_op_formats[i]) &
           D3D12_FORMAT_CLASS_UINT) != 0)
         count++;
   }
   return count;
}

/* 计算一种格式的 D3D12 视频支持位。
 * 调用条件：任意上下文，纯函数（三类判定经 d3d12_video_caps_classes 取得，单一来源在
 * d3d12_video_rules.h）。
 * 返回值：D3D12DDI_FORMAT_SUPPORT_* 中四个视频位的按位或；classes 为 NULL 时返回 0。
 * 公共层 VideoFormat.h 的 info_yuy2 在 D3D11 一侧是 rkjpegd 的解码输出格式，D3D12
 * 的 JPEG 4:2:2 两项也收 YUY2，因此 YUY2 的 DECODER_OUTPUT 位按本设备报出的解码
 * profile 判：第三个实参取三类判定里的"报出了收 YUY2 的 profile"（JPEG 的 4:2:2
 * 两行至少一行报出）。四位分别取各自的单一来源：
 * - DECODER_OUTPUT：调用 vfmtIsDecoderOutputForDevice，decode_profile_reported 取
 *   三类判定的解码报出位、yuy2_profile_reported 取 decode_yuy2_reported（该函数只
 *   对 YUY2 看这一个实参，其余格式只按解码报出位判）；
 * - VIDEO_PROCESSOR_INPUT 与 VIDEO_PROCESSOR_OUTPUT：本设备报告视频处理时，仅取
 *   vcore_c_vp_format_support_bits（1 为输入、2 为输出）换算结果，不叠加 VideoFormat.h
 *   的同义位；
 * - VIDEO_ENCODER：本设备报告视频编码且格式为 NV12 时置位（编码库仅接受 NV12 输入）。 */
UINT
d3d12_format_support_video_bits(DXGI_FORMAT format,
                                const struct d3d12_video_classes *classes)
{
   UINT bits = 0;

   if (classes == NULL)
      return 0;

   if (vfmtIsDecoderOutputForDevice((uint32_t)format, classes->decode_reported,
                                    classes->decode_yuy2_reported))
      bits |= D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT;

   if (classes->process_reported) {
      uint32_t vp = vcore_c_vp_format_support_bits((uint32_t)format);

      if ((vp & 0x1u) != 0u)
         bits |= D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT;
      if ((vp & 0x2u) != 0u)
         bits |= D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;
   }

   if (classes->encode_reported && format == DXGI_FORMAT_NV12)
      bits |= D3D12DDI_FORMAT_SUPPORT_VIDEO_ENCODER;

   return bits;
}

/* 族内取交集后的五档多重采样答案（采样数见 d3d12_format_answer_samples），写进
 * levels。族内只作采样视图的深度视图与名单内格式不参与比较；不在任何族里的格式
 * 只看自己。每个参与比较的成员只查一次特性，五档都由这一次的特性求出，每一档的
 * 答案与按该采样数单独查一遍族内成员相同。查询失败时返回假、levels 全 0，原因由
 * 查询写出。 */
static bool
d3d12_format_multisample_family(struct d3d12_device *dev, DXGI_FORMAT format,
                                const char *entry, unsigned char *levels)
{
   struct d3d12_format_family_info family;
   struct d3d12_format_features color;
   struct d3d12_format_features depth;
   unsigned answers[D3D12_FORMAT_ANSWER_SAMPLE_COUNTS][8];
   unsigned n = 0;
   unsigned i;
   unsigned s;

   memset(levels, 0, D3D12_FORMAT_ANSWER_SAMPLE_COUNTS);
   d3d12_format_family(format, &family);
   if (family.id == D3D12_FORMAT_FAMILY_NONE) {
      if (!d3d12_format_query(dev, format, entry, &color, &depth))
         return false;
      for (s = 0; s < D3D12_FORMAT_ANSWER_SAMPLE_COUNTS; s++)
         levels[s] = (unsigned char)d3d12_format_multisample_level(
            &color, &depth, d3d12_format_answer_samples[s]);
      return true;
   }

   for (i = 0; i < family.member_count && n < 8; i++) {
      DXGI_FORMAT member = family.members[i];

      if (member == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM ||
          d3d12_format_support_depth_view_only(member))
         continue;
      if (!d3d12_format_query(dev, member, entry, &color, &depth))
         return false;
      for (s = 0; s < D3D12_FORMAT_ANSWER_SAMPLE_COUNTS; s++)
         answers[s][n] = d3d12_format_multisample_level(
            &color, &depth, d3d12_format_answer_samples[s]);
      n++;
   }
   for (s = 0; s < D3D12_FORMAT_ANSWER_SAMPLE_COUNTS; s++)
      levels[s] = (unsigned char)d3d12_format_multisample_levels_intersect(
         answers[s], n);
   return true;
}

/* 算一个格式的一行答复，不读不写答复表。
 * - 支持位（不含视频位）：格式自身的两组特性按规则表换算；两个多重采样位按 4 采样
 *   的族内交集（只作采样视图的深度视图与无类型母格式不报）；VERTEX_BUFFER 按顶点
 *   缓冲判定；OUTPUT_MERGER_LOGIC_OP 按内部设备的逻辑运算能力与格式的两项判。视频
 *   位不进表，由格式支持入口每次按三类判定并上：这一行也可能由多重采样质量入口
 *   算出，那条路径不读适配器的视频事实。
 * - 五档答案：族内交集；没有任何质量档的格式（d3d12_format_quality_never）记 0，
 *   不按族查询。
 * 返回真表示每一步都查到了，答复可以记进表。返回假表示有一步后端查询失败，out
 * 里是这一次按失败规则给出的答案（与逐次计算在同样失败时的回答相同）：格式自身
 * 查不到时支持位与五档都为 0，*own_ok 置假（格式支持入口据此回答 0、不并视频位）；
 * 族内交集查不到时五档为 0、支持位不报两个多重采样位；取数格式查不到时不报
 * VERTEX_BUFFER。后两种失败时 *own_ok 为真。 */
static bool
d3d12_format_answer_compute(struct d3d12_device *dev, DXGI_FORMAT format,
                            const char *entry, struct d3d12_format_answer *out,
                            bool *own_ok)
{
   struct d3d12_format_features color;
   struct d3d12_format_features depth;
   struct d3d12_gfx_caps gfx_caps;
   bool family_ok = true;
   bool vb_ok;
   bool multisample_rendertarget;
   bool vertex_buffer;
   bool logic_op = false;

   memset(out, 0, sizeof(*out));
   *own_ok = d3d12_format_query(dev, format, entry, &color, &depth);
   if (!*own_ok)
      return false;

   /* 逻辑运算位要内部设备的 logicOp 特性。取不到图形能力（后端的 gfx_caps 未装
    * 或返回假）时按不支持回答，格式的答复表仍然记下这一行；能力在建设备时定下，
    * 之后不再变。 */
   memset(&gfx_caps, 0, sizeof(gfx_caps));
   if (dev->backend->gfx_caps != NULL &&
       dev->backend->gfx_caps(dev, &gfx_caps))
      logic_op = gfx_caps.logic_op;

   if (!d3d12_format_quality_never(format))
      family_ok =
         d3d12_format_multisample_family(dev, format, entry, out->quality);

   /* 4 采样能不能当渲染目标或深度模板目标按族内交集回答，两个多重采样位与它同一
    * 口径：运行时要求格式支持位与质量档一致。 */
   multisample_rendertarget =
      !d3d12_format_support_depth_view_only(format) &&
      !d3d12_format_typeless(format) &&
      out->quality[D3D12_FORMAT_ANSWER_4_SAMPLES] != 0;

   /* 顶点缓冲位按取数格式的缓冲特性回答（允许表与建管线的元素判定同一份判定）。
    * 取数格式为 NONE 的格式不问后端。 */
   vertex_buffer = d3d12_format_vertex_buffer_query(dev, format, entry, &vb_ok);

   out->support = d3d12_format_support_bits(format, &color, &depth,
                                            multisample_rendertarget,
                                            vertex_buffer, logic_op);
   return family_ok && vb_ok;
}

/* 取一个格式的答复，dev 已核过非空、后端表有 format_features。
 *
 * 表外的格式号（不小于 D3D12_FORMAT_ANSWER_COUNT）每次照逐次计算。表内的格式号
 * 按这一行的状态字（0 未算、1 正在写、2 已写好）：
 * - 以 InterlockedCompareExchange(&state, 0, 0) 读状态（全屏障），读到 2 时直接
 *   取这一行的内容；
 * - 否则自己算一行。后端查询失败时不记进表，下次重算；
 * - 算成时以 InterlockedCompareExchange(&state, 1, 0) 认领这一行：认领成功的线程
 *   写内容，再以 InterlockedExchange(&state, 2) 置"已算"（全屏障，内容先于状态
 *   可见），然后写这一格式的关键行；认领失败（另一线程正在写或已写好）时用自己算
 *   出的答案回答，答案与那个线程的相同。
 * 两个线程同时算同一行时都查后端，允许重复计算；内容只有一个线程写，读取方只在
 * 状态为 2 之后读，没有对同一内容的并发读写。
 * 返回假表示格式自身的特性这一次没有查到（out 全 0，原因已写出）：格式支持入口
 * 此时回答 0，不再按三类判定并视频位，与逐次计算时查询失败即返回的做法相同。
 * 其余情况（含取自表、族内交集或取数格式查不到）返回真。 */
static bool
d3d12_format_answer_get(struct d3d12_device *dev, DXGI_FORMAT format,
                        const char *entry, struct d3d12_format_answer *out)
{
   struct d3d12_format_answer_row *row;
   char key[D3D12_FORMAT_KEY_LEN];
   bool own_ok;

   if ((unsigned)format >= D3D12_FORMAT_ANSWER_COUNT) {
      (void)d3d12_format_answer_compute(dev, format, entry, out, &own_ok);
      return own_ok;
   }

   row = &dev->format_answers[(unsigned)format];
   if (InterlockedCompareExchange(&row->state, D3D12_FORMAT_ANSWER_EMPTY,
                                  D3D12_FORMAT_ANSWER_EMPTY) ==
       D3D12_FORMAT_ANSWER_READY) {
      *out = row->answer;
      return true;
   }

   if (!d3d12_format_answer_compute(dev, format, entry, out, &own_ok))
      return own_ok;
   if (InterlockedCompareExchange(&row->state, D3D12_FORMAT_ANSWER_FILLING,
                                  D3D12_FORMAT_ANSWER_EMPTY) !=
       D3D12_FORMAT_ANSWER_EMPTY)
      return true;
   row->answer = *out;
   InterlockedExchange(&row->state, D3D12_FORMAT_ANSWER_READY);

   /* 本进程每个格式只写一行关键行；别的设备再算同一格式时只在详细开关下写。 */
   d3d12_log_first("format caps",
                   d3d12_format_key(key, (unsigned long)format, 0, 0, ""),
                   "format caps: format %u: support 0x%x (without video bits), "
                   "quality levels 2:%u 4:%u 8:%u 16:%u 32:%u (device %p, "
                   "first asked by %s)",
                   (unsigned)format, (unsigned)out->support,
                   (unsigned)out->quality[0], (unsigned)out->quality[1],
                   (unsigned)out->quality[2], (unsigned)out->quality[3],
                   (unsigned)out->quality[4], (void *)dev, entry);
   return true;
}

void APIENTRY
d3d12_format_check_support(D3D12DDI_HDEVICE hDevice, DXGI_FORMAT Format,
                           UINT *pFormatSupport)
{
   struct d3d12_device *dev;
   struct d3d12_format_answer answer;
   struct d3d12_video_classes classes;
   UINT bits;

   if (pFormatSupport == NULL) {
      D3D12_LOG_ONCE("null output",
                     "pfnCheckFormatSupport: invalid argument: "
                     "pFormatSupport is NULL, format %u, nothing written",
                     (unsigned)Format);
      return;
   }
   *pFormatSupport = 0;

   dev = d3d12_format_device(hDevice, "pfnCheckFormatSupport", (unsigned)Format);
   if (dev == NULL)
      return;

   /* 格式自身的特性没有查到：回答 0（*pFormatSupport 已清零），不判视频位，原因
    * 已由查询写出。 */
   if (!d3d12_format_answer_get(dev, Format, "pfnCheckFormatSupport", &answer))
      return;
   /* 视频位按本设备的三类判定回答，与 FEATURE_AREA 同一份判定；普通位里不含
    * 视频位，两处按位或。判定的输入（适配器上的视频事实）只读一次，这里每次只
    * 按已读的事实判定，不进内核、不写盘。 */
   bits = answer.support;
   d3d12_video_caps_classes(dev, &classes);
   bits |= d3d12_format_support_video_bits(Format, &classes);
   /* 平铺位（d3d12_reserved.c）：层级不为 0 且格式能作稀疏驻留二维图像时补上。
    * 运行时在层级不为 0 时自己也会补这一位，驱动如实回答。 */
   if (d3d12_reserved_format_tiled(dev, Format))
      bits |= (UINT)D3D12DDI_FORMAT_SUPPORT_TILED;
   *pFormatSupport = bits;
   d3d12_log_verbose("pfnCheckFormatSupport: format %u -> 0x%x",
                     (unsigned)Format, (unsigned)bits);
}

void APIENTRY
d3d12_format_check_multisample_quality_levels(
   D3D12DDI_HDEVICE hDevice, DXGI_FORMAT Format, UINT SampleCount,
   D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS Flags, UINT *pNumQualityLevels)
{
   struct d3d12_device *dev;
   struct d3d12_format_answer answer;
   unsigned s;

   if (pNumQualityLevels == NULL) {
      D3D12_LOG_ONCE("null output",
                     "pfnCheckMultisampleQualityLevels: invalid argument: "
                     "pNumQualityLevels is NULL, format %u samples %u flags "
                     "0x%x, nothing written",
                     (unsigned)Format, (unsigned)SampleCount,
                     (unsigned)Flags);
      return;
   }
   *pNumQualityLevels = 0;

   dev = d3d12_format_device(hDevice, "pfnCheckMultisampleQualityLevels",
                             (unsigned)Format);
   if (dev == NULL)
      return;

   /* 以下五条只看参数、格式与架构，在查表之前判定。
    * 1 采样恒有 1 档，与多重采样能力无关；0、不是 2 的幂或大于 32 没有质量档。 */
   if (SampleCount == 1) {
      *pNumQualityLevels = 1;
      goto note;
   }
   if (SampleCount == 0 || SampleCount > 32 ||
       (SampleCount & (SampleCount - 1)) != 0)
      goto note;

   /* 平铺资源的质量档（d3d12_reserved.c）：按格式的平铺支持与 PanVK 的
    * sparseResidency4Samples 回答，为 0 时写出格式、采样数与 Flags。1 采样在上
    * 面的第一条已回答。 */
   if (((unsigned)Flags &
        (unsigned)D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_TILED_RESOURCE) != 0) {
      *pNumQualityLevels = d3d12_reserved_tiled_quality_levels(
         dev, Format, SampleCount, (unsigned)Flags);
      goto note;
   }
   if (d3d12_format_quality_never(Format))
      goto note;

   /* v10 没有 2 采样：PanVK 从 v12 起才回答这一档。写出原因一次，回答 0。 */
   if (SampleCount == 2 && dev->arch_funcs != NULL &&
       dev->arch_funcs->arch == D3D12_ARCH_V10) {
      D3D12_LOG_ONCE("v10 two samples",
                     "pfnCheckMultisampleQualityLevels: format %u samples 2 "
                     "flags 0x%x -> 0: v10 (Mali-G610) has no 2-sample counts "
                     "(1, 4, 8 and 16 are answered)",
                     (unsigned)Format, (unsigned)Flags);
      goto note;
   }

   /* 其余：族内交集，取自答复表。走到这里的采样数是 2～32 之间的 2 的幂，正好
    * 是表里的五档之一。 */
   /* 格式自身没有查到时 answer 全 0，回答 0，与族内交集查询失败时相同。 */
   (void)d3d12_format_answer_get(dev, Format,
                                 "pfnCheckMultisampleQualityLevels", &answer);
   for (s = 0; s < D3D12_FORMAT_ANSWER_SAMPLE_COUNTS; s++) {
      if (d3d12_format_answer_samples[s] == SampleCount)
         *pNumQualityLevels = answer.quality[s];
   }

note:
   d3d12_log_verbose("pfnCheckMultisampleQualityLevels: format %u samples %u "
                     "flags 0x%x -> %u",
                     (unsigned)Format, (unsigned)SampleCount, (unsigned)Flags,
                     (unsigned)*pNumQualityLevels);
}
