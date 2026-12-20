/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 纹理对象的实现（模块文档 rk3588gpu-win/docs/d3d12/textures/texture-resources/）。
 *
 * 一个纹理是一个 PanVK 图像，按偏移绑在某个堆的内存对象（VkDeviceMemory）上。
 * 对象与缓冲共用 struct d3d12_resource（d3d12_resource.h）：共用的字段由资源模块
 * 填，纹理特有的字段在本文件填。显存归堆，纹理不持有分配。
 *
 * 建立次序：校验纹理描述（纯函数头 d3d12_texture_rules.h）→ 核对采样数与质量档
 * （多重采样的规则，采样数大于 1 时向后端问资源格式的采样数掩码）→ 核对行主序描述
 * 的行距与片距（行主序规则，texture-cpu-access/）→ 判堆已建出 → CPU 可见堆上的深度
 * 模板纹理与多重采样纹理按不支持的布局拒绝 → 按放置方式与堆的 CPU 属性挑允许的布局类别 → 换算建
 * 图像参数 → 后端查询大小、对齐、布局类别与平面数 → 核对 32 位大小字段 → 按放置对齐
 * 与堆的大小核对偏移 → 按渲染目标、深度模板标志核对堆的类别位 → 后端建图像并绑定 →
 * 行主序描述按图像的实际布局核对行距与片距 → 记下。提交纹理的偏移固定为 0；放置
 * 纹理的偏移取 ReuseBufferGPUVA.BaseAddress.UMD.Offset。布局、修饰符与大小由 PanVK
 * 决定，本文件不自算。
 *
 * 可显示资源（交换链缓冲）走同一条路，差别只在布局类别的来源：掩码取可显示计划的
 * 两个掩码之一，线性路线的行距取计划的行距，建成之后另按子资源布局核对布局与行距
 * 与计划相同（d3d12_displayable.c），并把计划记进纹理对象供后续查询。计划、开关
 * 档位与分配的两级私有数据都在 d3d12_displayable.c，本文件只按它换算参数。
 *
 * 视频平面格式（NV12、P010）的纹理走第三条路（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/resources/）：布局类别的掩码是
 * D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR，建图像参数由
 * d3d12_layout_rules_video_params 换算（两个平面的偏移、同一个行距、层距都取
 * 公共层的 vfmtComputeD3d12Layout），分配大小与对齐不按上面的放置规则回答（按
 * 64 KiB 对齐，大小取布局的总大小），建成之后按平面核对 PanVK 交回的子资源布局，
 * 不同时拆掉图像返回 E_FAIL，成功时把布局记进纹理对象并写一行布局行。
 *
 * 提交纹理另有共享描述（d3d12_shared.h）：建图像按计划记下的修饰符经显式修饰符
 * 路线建（保证与算计划时查询选出的修饰符相同），建成之后按后端交回的子资源核
 * 修饰符类别、mip 0 行距与整幅大小，与计划按同一口径相同；核对不符或核不了时
 * 把堆对象的共享记录标成不可按布局打开，资源照建。内嵌堆、放置纹理与可显示
 * 资源没有这一份，布局类别按不共享纹理的规则挑。
 *
 * 失败时对象保持为零值：运行时的拆除路径会仍然调 pfnDestroyHeapAndResource，
 * 零值让它什么也不做。提交纹理在建图像这一步失败由调用方拆掉刚建的堆；放置纹理
 * 失败不改变已有的堆。
 *
 * 销毁时先拆这张纹理的视图缓存（d3d12_texture_view.c），再放 PanVK 图像，写
 * 一行关键行。图像按它在建立时交回的句柄原样交回后端；视图缓存的建立成功之后
 * 初始化，载荷的寿命跟随资源（模块文档 texture-views/ 的"视图缓存"）。
 *
 * 日志：每个拒绝写出对象、字段与取值，按"只写一次再计数"登记；建成行与销毁行
 * 写出纹理、堆、维数、尺寸、mip、采样数、格式、布局类别、平面数、偏移、大小、
 * 对齐、Flags、GPU 地址与堆的分配句柄。
 *
 * 五个资源查询的纹理分支在本文件：分配信息按布局模块的规则合成（每种放置方式各
 * 查询一次后端，取最大者；每次查询先归成可用或三类失败之一；仅线性掩码查询失败时
 * 只说明不能放进 CPU 可见堆，跳过；仅线性查询成功、且在 CPU 可见堆上建得出的描述
 * 不论形状——一维、二维、三维、多级 mip 与数组——都写 Layout=ROW_MAJOR，
 * d3d12_layout_rules_alloc_layout；运行时把这个回答填回建立入口的描述时不填
 * pRowMajorLayout，建立入口只对应用显式要的行主序描述取仅线性掩码），已建资源
 * 的分配信息按建立时记下的布局、大小与对齐回答（实际布局是线性的纹理不论形状
 * 都写 ROW_MAJOR，AFBC 与 u-interleaved 写 UNDEFINED），子资源信息把下标拆成
 * 平面、mip 与层再经后端查该子资源的布局（下标拆分与后端查询和 AFBC 头部区间共用
 * d3d12_texture_subresource_lookup；详细开关打开时另写一行驱动一侧看到的这块映射
 * 内存，供核对运行时的读写）。地址查询与分配句柄查询由资源模块直接回答：纹理在
 * D3D12 里没有可用的 GPU 虚拟地址，分配句柄取所在堆的。另有一个只读查询回答一个
 * 子资源的 AFBC 头部区间，区间从子资源起点到载荷起点，供屏障与清除模块把头部写成
 * 纯色编码或检查别名内存。
 *
 * 文档：D12-TEX-TRES
 */

#include "d3d12_texture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_feedback_rules.h"
#include "d3d12_format.h"
#include "d3d12_format_support.h"
#include "d3d12_heap.h"
#include "d3d12_heap_rules.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_resource_rules.h"
#include "d3d12_shared.h"
#include "d3d12_shared_rules.h"
#include "d3d12_texture_rules.h"
#include "d3d12_texture_view.h"
#include "d3d12_video_enc_layout.h"
#include "d3d12_video_res.h"

#include "util/format/u_format.h"

#include "../lib/pan_format.h"
#include "../lib/pan_layout.h"
#include "../lib/pan_wddm_shared_layout.h"

/* PanVK 选出的布局类别的名字，供日志用。 */
static const char *
d3d12_texture_layout_name(unsigned layout)
{
   switch (layout) {
   case D3D12_IMAGE_LAYOUT_LINEAR:
      return "linear";
   case D3D12_IMAGE_LAYOUT_U_INTERLEAVED:
      return "u-interleaved";
   case D3D12_IMAGE_LAYOUT_AFBC:
      return "afbc";
   default:
      return "unknown";
   }
}

/* 资源类型的名字，供日志用。 */
static const char *
d3d12_texture_type_name(D3D12DDI_RESOURCE_TYPE type)
{
   switch (type) {
   case D3D12DDI_RT_TEXTURE1D:
      return "1D";
   case D3D12DDI_RT_TEXTURE2D:
      return "2D";
   case D3D12DDI_RT_TEXTURE3D:
      return "3D";
   default:
      return "unknown";
   }
}

/* 堆的类别位放不放这个纹理：带渲染目标或深度模板标志的纹理要
 * D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES，其余的纹理要
 * D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES。判定与缓冲共用 d3d12_resource_rules.h
 * 的 d3d12_resource_heap_allows_category：堆层级 2 的三类位可以同时出现在一个
 * 堆里，只看需要的那一位在不在。收下返回 1；拒绝返回 0，并把整份标志值写进 err。 */
static int
d3d12_texture_heap_allows(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                          D3D12DDI_HEAP_FLAGS heap_flags,
                          struct d3d12_texture_rules_error *err)
{
   struct d3d12_resource_rules_error resource_err = {NULL, 0, NULL};

   if (d3d12_resource_heap_allows_category(
          heap_flags, d3d12_resource_placement_category(desc), &resource_err))
      return 1;

   d3d12_texture_rules_reject(err, resource_err.field, resource_err.value,
                              resource_err.reason, E_INVALIDARG);
   return 0;
}

/* 放置偏移要核对的分配对齐。分配信息按运行时的 AlignmentRestriction 有两组答案
 * （小资源与缺省，d3d12_layout_rules_alignment）；建立入口不知道运行时查询时
 * 给的那一组，因此按其中较小的一组核对：偏移满足小资源那一组就满足缺省那一组，
 * 运行时按分配信息放下的两种偏移都收。 */
static unsigned
d3d12_texture_placement_alignment(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc, uint64_t mip0_bytes)
{
   if (desc->SampleDesc.Count > 1)
      return d3d12_layout_rules_alignment(
         desc, mip0_bytes, D3D12_LAYOUT_ALIGNMENT_DEFAULT);
   return d3d12_layout_rules_alignment(
      desc, mip0_bytes, D3D12_LAYOUT_ALIGNMENT_SMALL);
}

/* 行主序描述的行距与片距核对：图像建出之后，按平面 0 的 mip 0、层 0 的布局
 * 核对 pRowMajorLayout 给的行距与片距。对不上说明 PanVK 的线性布局与运行时
 * 算出的布局不同，应用按自己的行距读写会错位，此时拆掉图像并拒绝。
 *
 * 布局只有一份：行距、片距最终由 PanVK 的线性布局决定（texture-cpu-access/
 * design.md 的"行主序描述"）；1003 回答的 PitchAlignment 与
 * DepthPitchAlignment 取同一组对齐，运行时算出的行距与片距因此与 PanVK 的
 * 缺省线性布局相同，正常路径的这一次核对通过。 */
static HRESULT
d3d12_texture_row_major_pitch_check(
   struct d3d12_device *dev, const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   void *image)
{
   const D3D12DDIARG_ROW_MAJOR_RESOURCE_LAYOUT *layout = desc->pRowMajorLayout;
   struct d3d12_texture_subresource_info sub;
   HRESULT hr;

   hr = dev->backend->image_subresource(dev, image, 0, 0, 0, &sub);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("row major subresource failed",
                     "pfnCreateHeapAndResource: querying the layout of a "
                     "row-major texture failed: format %u, %llux%u, RowPitch=%u, "
                     "SlicePitch=%u, HRESULT 0x%08x, the image is destroyed and "
                     "the texture is not created, return 0x%08x",
                     (unsigned)desc->Format, (unsigned long long)desc->Width,
                     (unsigned)desc->Height, layout->RowPitch,
                     layout->SlicePitch, (unsigned)hr, (unsigned)hr);
      return hr;
   }
   if (sub.row_pitch != layout->RowPitch ||
       sub.depth_pitch != layout->SlicePitch) {
      D3D12_LOG_ONCE("row major pitch",
                     "pfnCreateHeapAndResource: the row-major layout of format "
                     "%u, %llux%u cannot be produced: the image has row pitch "
                     "%llu and slice pitch %llu, the resource desc asks "
                     "RowPitch=%u and SlicePitch=%u, the image is destroyed and "
                     "the texture is not created, return E_NOTIMPL "
                     "(0x80000001)",
                     (unsigned)desc->Format, (unsigned long long)desc->Width,
                     (unsigned)desc->Height,
                     (unsigned long long)sub.row_pitch,
                     (unsigned long long)sub.depth_pitch, layout->RowPitch,
                     layout->SlicePitch);
      return E_NOTIMPL;
   }
   return S_OK;
}

/* 分配大小：后端交回的图像字节数按放置对齐向上取整。 */
static uint64_t
d3d12_texture_size_rounded(uint64_t size, unsigned alignment)
{
   return (size + alignment - 1) / alignment * alignment;
}

/* 视频纹理的分配大小：公共层布局的总大小与后端交回的大小取大者，按对齐向上取整。
 * 布局的总大小按对齐高度算，后端按平面高度算，两者可以只差几十行；取大者保证分配
 * 装得下按布局寻址的每一个平面与层（视频单元按布局取参考帧）。 */
static uint64_t
d3d12_texture_video_size(const struct d3d12_video_res_layout *layout,
                         uint64_t backend_size, unsigned alignment)
{
   uint64_t size = layout->total_size > backend_size ? layout->total_size
                                                     : backend_size;

   return d3d12_texture_size_rounded(size, alignment);
}

/* 视频纹理建成之后按平面核对 PanVK 交回的子资源布局：各平面在第 0 层的偏移与
 * 行距、层数大于 1 时每个平面的层距与第 1 层的偏移，都与公共层的布局逐项比
 * （两平面的格式有两个平面，YUY2 与 AYUV 是单平面）。不同时写一行（平面、字段
 * 与两边的值）并返回 E_FAIL——这是驱动内部的不一致，不是应用参数的错，调用方拆掉
 * 刚建的图像。写法照可显示资源的 d3d12_displayable_verify_image。 */
static HRESULT
d3d12_texture_verify_video_image(
   struct d3d12_device *dev, const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   void *image, const struct d3d12_video_res_layout *layout)
{
   char key[160];
   const struct VfmtInfo *info = vfmtGetInfo((uint32_t)desc->Format);
   unsigned planes = info != NULL ? info->num_planes : 2u;

   for (unsigned plane = 0; plane < planes; plane++) {
      struct d3d12_texture_subresource_info sub;
      HRESULT hr;

      hr = dev->backend->image_subresource(dev, image, plane, 0, 0, &sub);
      if (FAILED(hr)) {
         snprintf(key, sizeof(key), "video subresource %u", plane);
         D3D12_LOG_ONCE(key,
                        "pfnCreateHeapAndResource: querying the layout of "
                        "video texture plane %u failed: format %u, %llux%u, "
                        "layers %u, HRESULT 0x%08x, the image is destroyed and "
                        "the texture is not created, return E_FAIL "
                        "(0x80004005)",
                        plane, (unsigned)desc->Format,
                        (unsigned long long)desc->Width, desc->Height,
                        layout->layers, (unsigned)hr);
         return E_FAIL;
      }

      if (sub.offset != layout->plane_offset[plane]) {
         snprintf(key, sizeof(key), "video offset %u", plane);
         D3D12_LOG_ONCE(key,
                        "pfnCreateHeapAndResource: the video layout of format "
                        "%u, %llux%u cannot be produced: plane %u offset is "
                        "%llu, the layout asks %llu, the image is destroyed "
                        "and the texture is not created, return E_FAIL "
                        "(0x80004005)",
                        (unsigned)desc->Format,
                        (unsigned long long)desc->Width, desc->Height, plane,
                        (unsigned long long)sub.offset,
                        (unsigned long long)layout->plane_offset[plane]);
         return E_FAIL;
      }
      if (sub.row_pitch != layout->row_pitch) {
         snprintf(key, sizeof(key), "video row pitch %u", plane);
         D3D12_LOG_ONCE(key,
                        "pfnCreateHeapAndResource: the video layout of format "
                        "%u, %llux%u cannot be produced: plane %u row pitch is "
                        "%llu, the layout asks %llu, the image is destroyed "
                        "and the texture is not created, return E_FAIL "
                        "(0x80004005)",
                        (unsigned)desc->Format,
                        (unsigned long long)desc->Width, desc->Height, plane,
                        (unsigned long long)sub.row_pitch,
                        (unsigned long long)layout->row_pitch);
         return E_FAIL;
      }

      if (layout->layers <= 1)
         continue;

      if (sub.array_pitch != layout->array_stride) {
         snprintf(key, sizeof(key), "video array pitch %u", plane);
         D3D12_LOG_ONCE(key,
                        "pfnCreateHeapAndResource: the video layout of format "
                        "%u, %llux%u cannot be produced: plane %u layer pitch "
                        "is %llu, the layout asks %llu, the image is destroyed "
                        "and the texture is not created, return E_FAIL "
                        "(0x80004005)",
                        (unsigned)desc->Format,
                        (unsigned long long)desc->Width, desc->Height, plane,
                        (unsigned long long)sub.array_pitch,
                        (unsigned long long)layout->array_stride);
         return E_FAIL;
      }

      hr = dev->backend->image_subresource(dev, image, plane, 0, 1, &sub);
      if (FAILED(hr)) {
         snprintf(key, sizeof(key), "video subresource %u layer 1", plane);
         D3D12_LOG_ONCE(key,
                        "pfnCreateHeapAndResource: querying the layout of "
                        "video texture plane %u layer 1 failed: format %u, "
                        "%llux%u, HRESULT 0x%08x, the image is destroyed and "
                        "the texture is not created, return E_FAIL "
                        "(0x80004005)",
                        plane, (unsigned)desc->Format,
                        (unsigned long long)desc->Width, desc->Height,
                        (unsigned)hr);
         return E_FAIL;
      }
      if (sub.offset != layout->plane_offset[plane] + layout->array_stride) {
         snprintf(key, sizeof(key), "video layer 1 offset %u", plane);
         D3D12_LOG_ONCE(key,
                        "pfnCreateHeapAndResource: the video layout of format "
                        "%u, %llux%u cannot be produced: plane %u layer 1 "
                        "offset is %llu, the layout asks %llu, the image is "
                        "destroyed and the texture is not created, return "
                        "E_FAIL (0x80004005)",
                        (unsigned)desc->Format,
                        (unsigned long long)desc->Width, desc->Height, plane,
                        (unsigned long long)sub.offset,
                        (unsigned long long)(layout->plane_offset[plane] +
                                             layout->array_stride));
         return E_FAIL;
      }
   }
   return S_OK;
}

/* 分配大小与放置校验用的 mip 0 字节数。调用前描述已校验。 */
static uint64_t
d3d12_texture_mip0_bytes(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   bool depth_stencil =
      ((unsigned)desc->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;

   return d3d12_texture_rules_mip0_bytes(desc->Format, depth_stencil,
                                         desc->Width, desc->Height);
}

/* 反馈图的种类：两种不透明格式各一种，其余格式不是反馈图。描述已由
 * d3d12_texture_rules_desc_valid 经 d3d12_feedback_desc_valid 核过。 */
static unsigned
d3d12_texture_feedback_kind(DXGI_FORMAT format)
{
   switch (format) {
   case DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE:
      return D3D12_TEXTURE_FEEDBACK_KIND_MIN_MIP;
   case DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE:
      return D3D12_TEXTURE_FEEDBACK_KIND_MIP_REGION_USED;
   default:
      return D3D12_TEXTURE_FEEDBACK_KIND_NONE;
   }
}

/* 反馈图的布局类别掩码：只允许 u-interleaved 与线性，不用 AFBC（反馈图的
 * 布局由驱动定，本驱动取这两类）；CPU 可见堆只有线性。行主序描述不会走到
 * 这里（反馈图的描述校验要求 Layout 为 UNKNOWN）。 */
static unsigned
d3d12_texture_feedback_layout_mask(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc, bool heap_cpu_visible)
{
   return d3d12_layout_rules_layout_mask(desc, true, heap_cpu_visible) &
          D3D12_IMAGE_LAYOUT_MASK_NO_AFBC;
}

/* 反馈图的建图像参数。两种不透明格式在普通格式表里没有 pipe 格式，这里换
 * 成私有的 R32G32_UINT 图像：宽高是 d3d12_feedback_padded_extent 的填充尺寸
 * （0 级区域数按 16 对齐、低 4 位换成区域宽高的对数），1 级 mip，层数是原
 * 描述的数组大小，用途固定为存储、采样、拷贝源与目的（应用的资源标志里未必
 * 有 SHADER_RESOURCE，转码要按采样图像读）。建立标志位与可转换格式表清零：
 * 不用立方兼容位，也不按可变格式建。layout_mask 由
 * d3d12_texture_feedback_layout_mask 回答。 */
static void
d3d12_texture_feedback_params(const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                              unsigned layout_mask,
                              struct d3d12_image_params *params)
{
   uint64_t padded_width, padded_height;

   d3d12_feedback_padded_extent(
      desc->Width, desc->Height, desc->SamplerFeedbackMipRegion.Width,
      desc->SamplerFeedbackMipRegion.Height, &padded_width, &padded_height);

   d3d12_layout_rules_image_params(desc, layout_mask, params);
   params->type = D3D12DDI_RT_TEXTURE2D;
   params->format = PIPE_FORMAT_R32G32_UINT;
   params->width = padded_width;
   params->height = (unsigned)padded_height;
   params->depth_or_layers = desc->DepthOrArraySize;
   params->mip_levels = 1;
   params->sample_count = 1;
   params->usage = D3D12_IMAGE_USAGE_TRANSFER_SRC |
                   D3D12_IMAGE_USAGE_TRANSFER_DST |
                   D3D12_IMAGE_USAGE_SAMPLED | D3D12_IMAGE_USAGE_STORAGE;
   params->create_flags = 0;
   params->castable_formats = NULL;
   params->castable_format_count = 0;
}

/* 一次后端查询交回的量是否可用：大小与平面数非 0，布局落在三类之内（组合也
 * 不拒）。建立入口与分配信息查询共用这一个口径。 */
static bool
d3d12_texture_query_result_valid(const struct d3d12_texture_info *info)
{
   unsigned categories = D3D12_IMAGE_LAYOUT_LINEAR |
                         D3D12_IMAGE_LAYOUT_U_INTERLEAVED |
                         D3D12_IMAGE_LAYOUT_AFBC;

   return info->size != 0 && info->plane_count != 0 && info->layout != 0 &&
          (info->layout & ~categories) == 0;
}

/* 描述里的可转换格式表复制进纹理对象：视图规则按资源描述里的这张表核对视图
 * 格式（d3d12_layout_rules_view_formats），运行时给的表只在建立入口这一次调用
 * 里有效。没有表时返回 S_OK、*out 为空；内存不足返回 E_OUTOFMEMORY。 */
static HRESULT
d3d12_texture_copy_castable_formats(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc, DXGI_FORMAT **out)
{
   DXGI_FORMAT *copy;

   *out = NULL;
   if (desc->NumCastableFormats == 0 || desc->pCastableFormats == NULL)
      return S_OK;
   copy = (DXGI_FORMAT *)malloc(sizeof(*copy) * desc->NumCastableFormats);
   if (copy == NULL)
      return E_OUTOFMEMORY;
   memcpy(copy, desc->pCastableFormats,
          sizeof(*copy) * desc->NumCastableFormats);
   *out = copy;
   return S_OK;
}

/* SampleDesc 的核对（msaa/ 的规则）：采样数大于 1 时先按资源格式的 pipe 取格式
 * 能力的采样数掩码（后端表的 format_features 一项，二维最优图像的回答），再交给
 * 纯函数核采样数、维度、mip 与质量档。单采样不查询后端，减少一次后端调用。
 *
 * 带 ALLOW_UNORDERED_ACCESS 的多重采样资源另核存储图像特性：带存储用途的格式
 * 查询只在格式能作存储图像时才报这组采样数（PanVK 的
 * GetPhysicalDeviceImageFormatProperties2 对含存储用途的查询按存储特性回答），
 * 格式没有存储图像特性时建图像会因用途被拒，这里按同一条件提前拒绝并写出格式号。
 *
 * 没有掩码时无从判定：后端表缺席或查询失败按拒绝写原因，2 以上的采样数一律收
 * 不下。掩码不含 2 采样时同样拒绝，v10 的掩码只有 1、4、8、16（formats/design.md
 * 的"能力来源"）。 */
static int
d3d12_texture_sample_desc_check(struct d3d12_device *dev,
                                const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                struct d3d12_texture_rules_error *err)
{
   struct d3d12_format_features features;
   enum pipe_format format;
   bool depth_stencil;
   unsigned sample_counts = 0;
   HRESULT hr;

   if (desc->SampleDesc.Count > 1) {
      depth_stencil =
         ((unsigned)desc->Flags &
          (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
      if (dev == NULL || dev->backend == NULL ||
          dev->backend->format_features == NULL) {
         d3d12_texture_rules_reject(
            err, "SampleDesc.Count", desc->SampleDesc.Count,
            "cannot be checked: this build has no format features backend",
            E_FAIL);
         return 0;
      }
      format = d3d12_format_resource_pipe(desc->Format, depth_stencil);
      hr = dev->backend->format_features(dev, (uint32_t)format, &features);
      if (FAILED(hr)) {
         d3d12_texture_rules_reject(
            err, "SampleDesc.Count", desc->SampleDesc.Count,
            "cannot be checked: the format features query failed", hr);
         return 0;
      }
      if (((unsigned)desc->Flags &
           (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) != 0 &&
          (features.optimal_tiling & D3D12_FORMAT_FEATURE_STORAGE_IMAGE) == 0) {
         d3d12_texture_rules_reject(
            err, "Format", (unsigned long long)desc->Format,
            "has no storage image feature: a multisampled texture with "
            "ALLOW_UNORDERED_ACCESS needs a storage image view, and the format "
            "query with the storage usage reports no sample counts for it",
            E_INVALIDARG);
         return 0;
      }
      sample_counts = features.sample_counts;
   }

   return d3d12_texture_rules_sample_desc_valid(desc, sample_counts, err);
}

/* 可转换格式表的拒绝行。同一原因（原因串）只写第一次。entry 是入口名；
 * allocation 为真时写出分配信息入口的后果（ResourceDataSize 写成 UINT64_MAX），
 * 否则写建立的 E_INVALIDARG。对象是表里的第 index 项或资源格式本身，格式名取
 * pipe 格式的名字，没有对应项时写 none。 */
static void
d3d12_texture_log_castable_reject(
   const char *entry, bool allocation,
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   const struct d3d12_layout_rules_castable_error *cast_err)
{
   const bool depth_stencil = d3d12_layout_rules_depth_stencil_resource(desc);
   const char *resource_format = util_format_name(
      d3d12_format_resource_pipe(desc->Format, depth_stencil));
   const char *result =
      allocation ? "ResourceDataSize is written as UINT64_MAX "
                   "(0xffffffffffffffff)"
                 : "return E_INVALIDARG (0x80070057)";

   if (cast_err->field != NULL) {
      D3D12_LOG_ONCE(
         cast_err->reason,
         "%s: castable format list rejected: %s=%u (%s): %s; resource "
         "Format=%u (%s), Flags=0x%x, NumCastableFormats=%u, %s",
         entry, cast_err->field, (unsigned)cast_err->format,
         util_format_name(cast_err->pipe), cast_err->reason,
         (unsigned)desc->Format, resource_format, (unsigned)desc->Flags,
         (unsigned)desc->NumCastableFormats, result);
      return;
   }
   D3D12_LOG_ONCE(
      cast_err->reason,
      "%s: castable format list rejected: pCastableFormats[%u]=%u (%s): %s; "
      "resource Format=%u (%s), Flags=0x%x, NumCastableFormats=%u, %s",
      entry, cast_err->index, (unsigned)cast_err->format,
      util_format_name(cast_err->pipe), cast_err->reason,
      (unsigned)desc->Format, resource_format, (unsigned)desc->Flags,
      (unsigned)desc->NumCastableFormats, result);
}

HRESULT
d3d12_texture_desc_check(struct d3d12_device *dev,
                         const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   struct d3d12_texture_rules_error err;
   struct d3d12_layout_rules_castable_error cast_err;
   char key[160];

   if (!d3d12_texture_rules_desc_valid(desc, &err) ||
       !d3d12_texture_sample_desc_check(dev, desc, &err) ||
       !d3d12_layout_rules_row_major_valid(desc, &err)) {
      /* 同一字段可以有几种原因，按"字段: 原因"登记，每种原因各写第一次。 */
      snprintf(key, sizeof(key), "%s: %s", err.field, err.reason);
      D3D12_LOG_ONCE(key,
                     "pfnCreateHeapAndResource: texture desc rejected: "
                     "ResourceType=%u, %s=%llu (%s), return 0x%08x",
                     (unsigned)desc->ResourceType, err.field, err.value,
                     err.reason, (unsigned)err.hr);
      return err.hr;
   }
   if (!d3d12_layout_rules_castable_valid(desc, &cast_err)) {
      d3d12_texture_log_castable_reject("pfnCreateHeapAndResource", false, desc,
                                        &cast_err);
      return E_INVALIDARG;
   }
   return S_OK;
}

bool
d3d12_texture_is_created(const struct d3d12_texture_state *state)
{
   return state != NULL && state->image != NULL;
}

bool
d3d12_texture_is_feedback(const struct d3d12_resource *resource)
{
   return resource != NULL && d3d12_resource_is_created(resource) &&
          d3d12_feedback_is_format(resource->desc.Format);
}

bool
d3d12_texture_feedback_info(const struct d3d12_resource *resource,
                            struct d3d12_texture_feedback *out)
{
   if (out == NULL || !d3d12_texture_is_feedback(resource))
      return false;

   out->kind = d3d12_texture_feedback_kind(resource->desc.Format);
   out->region_width = resource->desc.SamplerFeedbackMipRegion.Width;
   out->region_height = resource->desc.SamplerFeedbackMipRegion.Height;
   out->region_depth = resource->desc.SamplerFeedbackMipRegion.Depth;
   d3d12_feedback_padded_extent(resource->desc.Width, resource->desc.Height,
                                out->region_width, out->region_height,
                                &out->padded_width, &out->padded_height);
   return true;
}

const struct d3d12_displayable_plan *
d3d12_texture_displayable_plan(const struct d3d12_resource *resource)
{
   if (resource == NULL || !d3d12_resource_is_created(resource))
      return NULL;
   if (resource->texture.displayable.displayable == 0)
      return NULL;
   return &resource->texture.displayable;
}

/* 视频格式的名字，供布局行用。 */
static const char *
d3d12_texture_video_format_name(DXGI_FORMAT format)
{
   switch (format) {
   case DXGI_FORMAT_NV12:
      return "NV12";
   case DXGI_FORMAT_P010:
      return "P010";
   case DXGI_FORMAT_YUY2:
      return "YUY2";
   case DXGI_FORMAT_AYUV:
      return "AYUV";
   default:
      return "unknown";
   }
}

/* 视频纹理的种类：按描述里的两个只供参考标志定。格式与标志组合的合法性已由
 * d3d12_texture_rules_desc_valid 核过（解码只供参考收 NV12 与 P010，编码只供
 * 参考只收 NV12，两个标志不同时给）。 */
static unsigned
d3d12_texture_video_kind(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   if ((desc->Flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY) !=
       0)
      return D3D12_VIDEO_RES_KIND_DECODE_REF;
   if (desc->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY)
      return D3D12_VIDEO_RES_KIND_ENCODE_REF;
   return D3D12_VIDEO_RES_KIND_PLAIN;
}

/* 视频纹理建成时的布局行。每种（格式、宽高、层数、种类）只写第一次、之后只计数
 * （d3d12_log_first 的登记表按本函数名与下面这个键区分）；键不带资源指针：同一部
 * 影片每帧建一张同尺寸的纹理时仍然只写一行。上板按这一行与脚本的期望逐项比对。 */
static void
d3d12_texture_log_video_layout(const struct d3d12_resource *resource,
                               const struct d3d12_video_res_layout *layout)
{
   const char *format = d3d12_texture_video_format_name(layout->format);
   const char *kind = d3d12_video_res_kind_name(layout->kind);
   char key[128];

   snprintf(key, sizeof(key), "video %s %ux%u layers=%u kind=%s", format,
            layout->width, layout->height, layout->layers, kind);

   if (layout->recon_slice_bytes != 0) {
      d3d12_log_first(
         __func__, key,
         "video texture %p format=%s %ux%u layers=%u kind=%s "
         "row_pitch=%llu aligned_height=%u plane1_offset=%llu slice=%llu "
         "array_stride=%llu total=%llu recon_slice=%llu",
         (const void *)resource, format, layout->width, layout->height,
         layout->layers, kind, (unsigned long long)layout->row_pitch,
         layout->aligned_height, (unsigned long long)layout->plane_offset[1],
         (unsigned long long)layout->slice_size,
         (unsigned long long)layout->array_stride,
         (unsigned long long)layout->total_size,
         (unsigned long long)layout->recon_slice_bytes);
      return;
   }

   d3d12_log_first(
      __func__, key,
      "video texture %p format=%s %ux%u layers=%u kind=%s "
      "row_pitch=%llu aligned_height=%u plane1_offset=%llu slice=%llu "
      "array_stride=%llu total=%llu",
      (const void *)resource, format, layout->width, layout->height,
      layout->layers, kind, (unsigned long long)layout->row_pitch,
      layout->aligned_height, (unsigned long long)layout->plane_offset[1],
      (unsigned long long)layout->slice_size,
      (unsigned long long)layout->array_stride,
      (unsigned long long)layout->total_size);
}

/* 显式修饰符路线在查询、参数核对或建图失败时退回普通布局：写一条关键行（形状
 * 与 HRESULT，同一 HRESULT 只写第一次），把堆对象的共享记录标成不可按布局打开，
 * 换回普通布局掩码的建图像参数。调用方把 explicit_route 清 0 后重走一遍查询与
 * 建立。描述块在建分配时已交给运行时，那份不能重写；这一份是建纹理与同设备
 * 打开时读的记录，标成不可打开即"描述块不带资源"的同一语义。任何一步都不因
 * 共享计划使创建失败：只有退回后的普通布局也失败时创建才失败。 */
static void
d3d12_texture_explicit_fallback(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   const D3D12DDIARG_CREATEHEAP_0001 *heap_desc, bool committed,
   const struct d3d12_heap_shared *shared, HRESULT hr, unsigned *layout_mask,
   struct d3d12_image_params *params)
{
   const unsigned depth = desc->ResourceType == D3D12DDI_RT_TEXTURE3D
                             ? (unsigned)desc->DepthOrArraySize
                             : 1u;
   char key[32];

   snprintf(key, sizeof(key), "explicit modifier 0x%08x", (unsigned)hr);
   D3D12_LOG_ONCE(key,
                  "pfnCreateHeapAndResource: texture %s "
                  "%llux%ux%u, mips %u, samples %u, format %u (%s): the "
                  "explicit-modifier query failed (HRESULT 0x%08x); the "
                  "texture uses the normal layout and the shared description "
                  "carries no resource",
                  d3d12_texture_type_name(desc->ResourceType),
                  (unsigned long long)desc->Width, desc->Height, depth,
                  d3d12_texture_rules_mip_levels(desc),
                  desc->SampleDesc.Count, (unsigned)desc->Format,
                  util_format_name(d3d12_format_resource_pipe(
                     (DXGI_FORMAT)desc->Format,
                     ((unsigned)desc->Flags &
                      (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0)),
                  (unsigned)hr);

   /* 只把描述这个资源的记录标成不可打开：同一堆里另放的资源没有自己的资源级
    * 私有数据，那份记录是别的资源的，标掉会让那个资源的共享描述失效。 */
   if (d3d12_shared_record_is_resource(shared, desc, committed))
      d3d12_shared_mark_not_openable(shared);
   *layout_mask = d3d12_layout_rules_layout_mask(
      desc, committed, d3d12_heap_cpu_visible(heap_desc));
   d3d12_layout_rules_image_params(desc, *layout_mask, params);
}

/* 布局选择的读数行：对象、描述里的 Layout 原值、pRowMajorLayout 与实际取的掩码。
 * 默认堆上的单采样颜色纹理此前因运行时填回的 ROW_MAJOR 按线性建，这一行是上板
 * 判据读的布局证据（见 rk3588gpu-win/docs/d3d12/textures/texture-cpu-access/testing.md 的
 * "开发板上的检查"）。同一原因只写第一次，之后只计数。 */
static void
d3d12_texture_log_layout_choice(const struct d3d12_resource *resource,
                                const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                bool heap_cpu_visible, unsigned layout_mask)
{
   const char *key;
   const char *reason;

   if (heap_cpu_visible) {
      key = "layout choice: CPU-visible heap";
      reason = "the heap is CPU-visible: only a linear image gives CPU access "
               "the subresource offsets, row pitch and slice pitch";
   } else if (d3d12_layout_rules_explicit_row_major(desc)) {
      key = "layout choice: application row-major";
      reason = "the application asked for a row-major layout "
               "(pRowMajorLayout is set): the image is linear";
   } else if (desc->Layout == D3D12DDI_TL_ROW_MAJOR) {
      key = "layout choice: row-major filled back";
      reason = "the descriptor is row-major without pRowMajorLayout: the "
               "runtime filled back the ROW_MAJOR the allocation info answered, "
               "the application did not ask for it, the normal layout rules "
               "apply";
   } else {
      key = "layout choice: normal";
      reason = "the descriptor is not row-major: the normal layout rules apply";
   }

   d3d12_log_first(__func__, key,
                   "pfnCreateHeapAndResource: texture %p: descriptor Layout=%u "
                   "pRowMajorLayout=%p, layout mask 0x%x: %s",
                   (const void *)resource, (unsigned)desc->Layout,
                   (const void *)desc->pRowMajorLayout, layout_mask, reason);
}

HRESULT
d3d12_texture_create_at(struct d3d12_device *dev, struct d3d12_heap *heap,
                        const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                        bool committed, uint64_t offset,
                        struct d3d12_resource *resource,
                        const struct d3d12_displayable_plan *displayable)
{
   const D3D12DDIARG_CREATEHEAP_0001 *heap_desc;
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   struct d3d12_texture_rules_error err;
   struct d3d12_texture_state *state;
   struct d3d12_video_res_layout video;
   const struct d3d12_heap_shared *shared;
   bool is_video;
   bool is_feedback;
   bool explicit_route = false;
   unsigned layout_mask;
   unsigned alignment;
   uint64_t mip0_bytes;
   uint64_t row_pitch_value = 0;
   uint64_t size;
   uint64_t address;
   uint64_t backend_address = 0;
   uint64_t heap_size;
   void *image = NULL;
   DXGI_FORMAT *castable_formats = NULL;
   HRESULT hr;

   if (dev == NULL || resource == NULL || desc == NULL) {
      D3D12_LOG_ONCE("null argument",
                     "pfnCreateHeapAndResource: texture: invalid argument: "
                     "device=%p, resource=%p, resource desc=%p, return "
                     "E_INVALIDARG (0x80070057)",
                     (void *)dev, (void *)resource, (const void *)desc);
      return E_INVALIDARG;
   }

   hr = d3d12_texture_desc_check(dev, desc);
   if (FAILED(hr))
      return hr;

   /* 采样器反馈图（两种不透明格式）：描述已在上面经 feedback 规则核过（标志
    * 与 mip 区域），建图像参数、对齐与记录另走一支。 */
   is_feedback = d3d12_feedback_is_format(desc->Format);

   if (heap == NULL || !d3d12_heap_is_created(heap)) {
      D3D12_LOG_ONCE("heap not created",
                     "pfnCreateHeapAndResource: placing a texture requires a "
                     "created heap: hHeap=%p, format %u, %llux%u, return "
                     "E_INVALIDARG (0x80070057)",
                     (void *)heap, (unsigned)desc->Format,
                     (unsigned long long)desc->Width, (unsigned)desc->Height);
      return E_INVALIDARG;
   }
   heap_desc = d3d12_heap_desc(heap);
   shared = d3d12_heap_shared(heap);

   /* 可映射堆只建线性布局：线性图像无法创建的描述（深度模板、多重采样）按
    * 不支持的布局拒绝（E_NOTIMPL），不向后端查询，拒绝行写出原因。判定在
    * d3d12_layout_rules_cpu_visible_unsupported，分配信息的 Layout 也用它。 */
   if (d3d12_heap_cpu_visible(heap_desc)) {
      const char *reason = d3d12_layout_rules_cpu_visible_unsupported(desc);

      if (reason != NULL) {
         D3D12_LOG_ONCE(reason,
                        "pfnCreateHeapAndResource: texture in heap %p "
                        "rejected: format %u, %llux%u, SampleDesc.Count=%u, "
                        "Flags=0x%08x: the texture %s, the heap's "
                        "CPUPageProperty=%u, return E_NOTIMPL (0x80000001)",
                        (void *)heap, (unsigned)desc->Format,
                        (unsigned long long)desc->Width,
                        (unsigned)desc->Height,
                        (unsigned)desc->SampleDesc.Count,
                        (unsigned)desc->Flags, reason,
                        (unsigned)heap_desc->CPUPageProperty);
         return E_NOTIMPL;
      }
   }

   if (dev->backend == NULL || dev->backend->image_query == NULL ||
       dev->backend->image_create == NULL) {
      D3D12_LOG_ONCE("no image backend",
                     "pfnCreateHeapAndResource: this build has no image query "
                     "or create backend, heap=%p, format %u, %llux%u, offset=%llu "
                     "is not created, return E_FAIL (0x80004005)",
                     (void *)heap, (unsigned)desc->Format,
                     (unsigned long long)desc->Width, (unsigned)desc->Height,
                     (unsigned long long)offset);
      return E_FAIL;
   }

   /* 行主序描述要按 pRowMajorLayout 的行距与片距建，建出后按图像的实际布局
    * 核对，因此另要子资源与销毁两项后端。 */
   if (desc->pRowMajorLayout != NULL &&
       (dev->backend->image_subresource == NULL ||
        dev->backend->image_destroy == NULL)) {
      D3D12_LOG_ONCE("no row major backend",
                     "pfnCreateHeapAndResource: a row-major texture needs the "
                     "image subresource and destroy backends, this build has "
                     "subresource=%s and destroy=%s, heap=%p, format %u, "
                     "%llux%u is not created, return E_FAIL (0x80004005)",
                     dev->backend->image_subresource != NULL ? "a backend"
                                                              : "NULL",
                     dev->backend->image_destroy != NULL ? "a backend" : "NULL",
                     (void *)heap, (unsigned)desc->Format,
                     (unsigned long long)desc->Width, (unsigned)desc->Height);
      return E_FAIL;
   }

   /* 视频格式的纹理按公共层的布局建（显式线性修饰符带各平面的偏移、行距与层距），
    * 建成后按平面核对子资源布局，因此也要子资源与销毁两项后端。可显示资源不会
    * 走到这条分支（描述里没有视频格式）。 */
   is_video = displayable == NULL && d3d12_format_is_video(desc->Format);
   if (is_video && (dev->backend->image_subresource == NULL ||
                    dev->backend->image_destroy == NULL)) {
      D3D12_LOG_ONCE("no video backend",
                     "pfnCreateHeapAndResource: a video texture needs the "
                     "image subresource and destroy backends, this build has "
                     "subresource=%s and destroy=%s, heap=%p, format %u, "
                     "%llux%u is not created, return E_FAIL (0x80004005)",
                     dev->backend->image_subresource != NULL ? "a backend"
                                                              : "NULL",
                     dev->backend->image_destroy != NULL ? "a backend" : "NULL",
                     (void *)heap, (unsigned)desc->Format,
                     (unsigned long long)desc->Width, (unsigned)desc->Height);
      return E_FAIL;
   }

   /* 布局类别：采样器反馈图按私有的 R32G32_UINT 图像参数走单独一支（不用
    * AFBC，CPU 可见堆只有线性）；可显示资源按计划的两个可显示掩码之一建（修饰符
    * 由 PanVK 按掩码指定，显示控制器才能扫描），行距在 d3d12_displayable.c 换算
    * 参数时填进 row_pitch；视频格式按唯一的一条视频线性掩码建，平面偏移、行距
    * 与层距取公共层的布局；行主序描述带运行时交来的布局时按它记下的行距建
    * （显式线性修饰符，见下一条分支）；其余纹理按提交与放置的规则挑（提交纹理
    * 与带 RT、DS 的放置纹理按 PanVK 的选择，不带 RT、DS 的放置纹理不用 AFBC，
    * CPU 可见堆与应用显式要的行主序描述只允许线性）。提交纹理另有共享描述时按
    * 计划记下的修饰符经显式修饰符路线建，保证与算计划时查询选出的那一个相同。 */
   if (is_feedback) {
      layout_mask = d3d12_texture_feedback_layout_mask(
         desc, d3d12_heap_cpu_visible(heap_desc));
      d3d12_texture_feedback_params(desc, layout_mask, &params);
   } else if (displayable != NULL) {
      d3d12_displayable_image_params(displayable, desc, &params);
      layout_mask = params.layout_mask;
   } else if (is_video) {
      unsigned kind = d3d12_texture_video_kind(desc);
      uint64_t recon_slice_bytes = 0;
      /* 编码只供参考先按编码库算重建帧字节数：交给 PanVK 的层距与记下的布局都
       * 取放大后的层大小；库拒绝这个宽高（尺寸界）时写原因行拒绝，不按未放
       * 大的布局偷建。 */
      if (kind == D3D12_VIDEO_RES_KIND_ENCODE_REF) {
         int code = d3d12_video_enc_recon_slice_bytes(
            (unsigned)desc->Width, desc->Height, &recon_slice_bytes);

         if (code != 0) {
            D3D12_LOG_ONCE(
               venc_h264_layout_reason_name((uint32_t)code),
               "pfnCreateHeapAndResource: encode reference-only texture "
               "rejected: the encoder library rejects this size for the recon "
               "frame: format %u, %llux%u, Flags=0x%08x, reason=%s (code %u), "
               "return E_INVALIDARG (0x80070057)",
               (unsigned)desc->Format, (unsigned long long)desc->Width,
               desc->Height, (unsigned)desc->Flags,
               venc_h264_layout_reason_name((uint32_t)code),
               (uint32_t)code);
            return E_INVALIDARG;
         }
      }
      d3d12_layout_rules_video_params(desc, recon_slice_bytes, &params);
      layout_mask = params.layout_mask;
      /* 编码只供参考的字节数已在上面取到，这里的填法必成功。 */
      d3d12_video_res_layout_fill(desc->Format, (uint32_t)desc->Width,
                                  desc->Height,
                                  d3d12_texture_rules_layer_count(desc),
                                  kind, &video);
   } else if (d3d12_layout_rules_explicit_row_major(desc) &&
              d3d12_shared_row_major_pitch(desc, &row_pitch_value, NULL)) {
      /* 应用显式要的行主序描述按运行时交来的行距建：显式线性修饰符带一项平面
       * 布局（行距取 d3d12_shared_row_major_pitch 交出的值），PanVK 按它落位，
       * 片距由行距与块行数决定，与计划同一个函数。没有布局表时描述里的
       * `ROW_MAJOR` 是运行时按分配信息回答填回的，走下面通用分支按放置方式选
       * 布局。 */
      layout_mask = D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER;
      d3d12_layout_rules_image_params(desc, layout_mask, &params);
      params.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
      params.row_pitch = row_pitch_value;
      explicit_route = true;
      d3d12_texture_log_layout_choice(resource, desc,
                                      d3d12_heap_cpu_visible(heap_desc),
                                      layout_mask);
   } else if (shared != NULL && shared->explicit_route &&
              d3d12_shared_record_is_resource(shared, desc, committed)) {
      /* 共享描述记下的修饰符：按只含这一个修饰符的列表或显式线性建，PanVK
       * 建出的修饰符与算计划时查询选出的那一个相同。行距不交（线性按自然布局），
       * 与共用布局函数算出的那一份一致。
       *
       * 只有计划里后端对这一形状与修饰符答过"能用显式修饰符"的记录才走这条
       * （explicit_route）；描述块带不了的修饰符（AFBC 的其它变体）、缓冲与只建堆
       * 的记录、视频与行主序的计划都不置这一项，按下面通用分支的掩码建。记录还
       * 必须描述的就是这个资源：放进同一个堆的另一个资源没有自己的计划，后端没有
       * 对它的形状回答过，不能借用别的资源的修饰符。 */
      layout_mask = D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER;
      d3d12_layout_rules_image_params(desc, layout_mask, &params);
      params.modifier = shared->modifier;
      params.row_pitch = 0;
      explicit_route = true;
   } else {
      layout_mask = d3d12_layout_rules_layout_mask(
         desc, committed, d3d12_heap_cpu_visible(heap_desc));
      d3d12_layout_rules_image_params(desc, layout_mask, &params);
      d3d12_texture_log_layout_choice(resource, desc,
                                      d3d12_heap_cpu_visible(heap_desc),
                                      layout_mask);
   }

   /* 显式修饰符路线的查询或建立失败时退回普通布局重走一遍（下面每个失败点都
    * 判 explicit_route）：共享计划不让纹理挡在创建外，只有普通布局也失败时创建
    * 才失败。 */
query:
   hr = dev->backend->image_query(dev, &params, &info);
   if (FAILED(hr)) {
      if (explicit_route) {
         d3d12_texture_explicit_fallback(desc, heap_desc, committed, shared, hr,
                                         &layout_mask, &params);
         explicit_route = false;
         goto query;
      }
      D3D12_LOG_ONCE("image query failed",
                     "pfnCreateHeapAndResource: querying a texture in heap %p "
                     "failed: format %u (%s), %llux%ux%u, mips %u, samples %u, "
                     "layout mask 0x%x, HRESULT 0x%08x, return 0x%08x",
                     (void *)heap, (unsigned)desc->Format,
                     util_format_name(params.format),
                     (unsigned long long)params.width, params.height,
                     params.depth_or_layers, params.mip_levels,
                     params.sample_count, layout_mask, (unsigned)hr,
                     (unsigned)hr);
      return hr;
   }
   if (!d3d12_texture_query_result_valid(&info)) {
      if (explicit_route) {
         d3d12_texture_explicit_fallback(desc, heap_desc, committed, shared,
                                         E_FAIL, &layout_mask, &params);
         explicit_route = false;
         goto query;
      }
      D3D12_LOG_ONCE("image query result",
                     "pfnCreateHeapAndResource: the backend returned an "
                     "unusable texture query result for format %u: size=%llu, "
                     "planes=%u, layout=0x%x, return E_FAIL (0x80004005)",
                     (unsigned)desc->Format, (unsigned long long)info.size,
                     info.plane_count, info.layout);
      return E_FAIL;
   }

   if (!d3d12_texture_rules_size_in_bounds(info.size, &err)) {
      if (explicit_route) {
         d3d12_texture_explicit_fallback(desc, heap_desc, committed, shared,
                                         err.hr, &layout_mask, &params);
         explicit_route = false;
         goto query;
      }
      D3D12_LOG_ONCE(err.field,
                     "pfnCreateHeapAndResource: texture size rejected: %s=%llu "
                     "(%s), format %u, %llux%u, return 0x%08x",
                     err.field, err.value, err.reason, (unsigned)desc->Format,
                     (unsigned long long)desc->Width, (unsigned)desc->Height,
                     (unsigned)err.hr);
      return err.hr;
   }
   /* 视频纹理的分配按公共层的布局定，布局的总大小同样要装进 32 位大小字段。 */
   if (is_video &&
       !d3d12_texture_rules_size_in_bounds(video.total_size, &err)) {
      D3D12_LOG_ONCE(err.field,
                     "pfnCreateHeapAndResource: video texture size rejected: "
                     "%s=%llu (%s), format %u, %llux%u, layers %u, return "
                     "0x%08x",
                     err.field, err.value, err.reason, (unsigned)desc->Format,
                     (unsigned long long)desc->Width, (unsigned)desc->Height,
                     video.layers, (unsigned)err.hr);
      return err.hr;
   }

   mip0_bytes = d3d12_texture_mip0_bytes(desc);
   /* 采样器反馈图按 64 KiB 对齐：图像的大小由 PanVK 按私有 R32G32_UINT 图像
    * 回答，运行时按 CheckResourceAllocationInfo 的同一对齐放偏移。其余纹理按
    * 放置规则的两组对齐取较小的一组。 */
   alignment = is_feedback
                  ? D3D12_LAYOUT_ALIGNMENT_DEFAULT
                  : d3d12_texture_placement_alignment(desc, mip0_bytes);
   /* 后端交回的对齐大于前端按放置规则算出的对齐时，按前端对齐放下的偏移与
    * 分配大小不满足图像对内存对象的对齐要求，拒绝。 */
   if (info.alignment > alignment) {
      if (explicit_route) {
         d3d12_texture_explicit_fallback(desc, heap_desc, committed, shared,
                                         E_FAIL, &layout_mask, &params);
         explicit_route = false;
         goto query;
      }
      D3D12_LOG_ONCE("image alignment",
                     "pfnCreateHeapAndResource: texture in heap %p rejected: "
                     "image alignment=%llu is larger than the placement "
                     "alignment=%u, format %u, return E_FAIL (0x80004005)",
                     (void *)heap, (unsigned long long)info.alignment,
                     alignment, (unsigned)desc->Format);
      return E_FAIL;
   }
   /* 视频纹理的大小另按公共层的布局算：后端按平面高度、布局按对齐高度，布局的
    * 总大小可能更大，两者取大者再按对齐向上取整（与分配信息入口同一口径）。 */
   size = is_video
             ? d3d12_texture_video_size(&video, info.size, alignment)
             : d3d12_texture_size_rounded(info.size, alignment);
   heap_size = d3d12_heap_byte_size(heap);

   /* 安置校验的三项次序固定：对齐、偏移加大小、堆的类别位。三项都不合格时
    * err 由 reject 或这里的置空说明。 */
   err.field = NULL;
   if ((offset & (uint64_t)(alignment - 1)) != 0) {
      d3d12_texture_rules_reject(&err, "ReuseBufferGPUVA.BaseAddress.UMD.Offset",
                                 offset, "is not aligned to the texture "
                                 "allocation alignment", E_INVALIDARG);
   } else if (offset > heap_size || size > heap_size - offset) {
      d3d12_texture_rules_reject(&err, "ReuseBufferGPUVA.BaseAddress.UMD.Offset",
                                 offset, "offset plus size exceeds the heap",
                                 E_INVALIDARG);
   } else if (!d3d12_texture_heap_allows(desc, heap_desc->Flags, &err)) {
      /* 原因由 d3d12_texture_heap_allows 写好。 */
   } else {
      err.field = NULL;
   }
   if (err.field != NULL) {
      if (explicit_route) {
         d3d12_texture_explicit_fallback(desc, heap_desc, committed, shared,
                                         err.hr, &layout_mask, &params);
         explicit_route = false;
         goto query;
      }
      D3D12_LOG_ONCE(err.field,
                     "pfnCreateHeapAndResource: texture placement rejected: "
                     "%s=%llu (%s), heap=%p size=%llu, alignment=%u, "
                     "image size=%llu, return 0x%08x",
                     err.field, err.value, err.reason, (void *)heap,
                     (unsigned long long)heap_size, alignment,
                     (unsigned long long)info.size, (unsigned)err.hr);
      return err.hr;
   }

   address = d3d12_resource_gpu_va(d3d12_heap_address(heap), offset);
   hr = dev->backend->image_create(dev, &params, d3d12_heap_memory(heap),
                                   offset, &image, &backend_address);
   if (FAILED(hr) || image == NULL) {
      if (explicit_route) {
         /* 建图像失败时先放掉可能交回的句柄，再退回普通布局重走查询与建立：
          * 显式修饰符路线不让共享计划把纹理挡在创建外。 */
         if (image != NULL && dev->backend->image_destroy != NULL)
            dev->backend->image_destroy(dev, image);
         image = NULL;
         d3d12_texture_explicit_fallback(desc, heap_desc, committed, shared,
                                         FAILED(hr) ? hr : E_FAIL, &layout_mask,
                                         &params);
         explicit_route = false;
         goto query;
      }
      D3D12_LOG_ONCE("image create failed",
                     "pfnCreateHeapAndResource: creating a texture in heap %p "
                     "at offset=%llu size=%llu failed (HRESULT 0x%08x, image "
                     "is %s), format %u (%s), return 0x%08x",
                     (void *)heap, (unsigned long long)offset,
                     (unsigned long long)size,
                     (unsigned)(FAILED(hr) ? hr : E_FAIL),
                     image == NULL ? "NULL" : "valid",
                     (unsigned)desc->Format, util_format_name(params.format),
                     (unsigned)(FAILED(hr) ? hr : E_FAIL));
      return FAILED(hr) ? hr : E_FAIL;
   }

   /* 后端交回的地址应与堆地址加偏移相同；不同时只写一行，仍以计算值为准
    * （两者的一致性由 PanVK 一侧的绑定保证）。 */
   if (backend_address != address) {
      D3D12_LOG_ONCE("texture address differs",
                     "pfnCreateHeapAndResource: the backend returned texture "
                     "address 0x%016llx for heap %p offset=%llu, the heap "
                     "address plus offset is 0x%016llx; the computed address "
                     "is used",
                     (unsigned long long)backend_address, (void *)heap,
                     (unsigned long long)offset,
                     (unsigned long long)address);
   }

   /* 共享描述：核建成图像的修饰符类别与 mip 0 行距、整幅大小与计划按同一口径
    * 相同；布局类别 4 的记录改比计划记的三项（修饰符、平面数与整幅大小），比较
    * 对象是建这张图像所用那一次查询的回答 info。核对不符或核不了时不挡资源创建：
    * 堆对象的共享记录被标成不可按布局打开，图像与资源仍然建好，本函数仍按成功
    * 路径继续。 */
   if (shared != NULL) {
      hr = d3d12_shared_verify_image(dev, image, desc, committed, shared, &info);
      if (FAILED(hr)) {
         if (dev->backend->image_destroy != NULL)
            dev->backend->image_destroy(dev, image);
         return hr;
      }
   }

   /* 行主序描述：按图像的实际线性布局核对 pRowMajorLayout 的行距与片距。
    * 对不上时拆掉刚建的图像，对象保持为零值（调用方按相反次序收尾）。 */
   if (desc->pRowMajorLayout != NULL) {
      hr = d3d12_texture_row_major_pitch_check(dev, desc, image);
      if (FAILED(hr)) {
         dev->backend->image_destroy(dev, image);
         return hr;
      }
   }

   /* 可显示资源：核对实际的布局与行距与计划相同（修饰符路线由子资源的 AFBC
    * 头部区间判）。不符时拆掉刚建的图像，对象保持为零值，分配由调用方拆堆收回。 */
   if (displayable != NULL) {
      hr = d3d12_displayable_verify_image(dev, image, displayable);
      if (FAILED(hr)) {
         dev->backend->image_destroy(dev, image);
         return hr;
      }
   }

   /* 视频平面格式：按平面核对图像的实际子资源布局与公共层的布局（偏移、行距、
    * 层距与第 1 层的偏移）。不同时拆掉刚建的图像并返回 E_FAIL，对象保持为零值：
    * 两侧不一致时视频单元会写到别处，建资源时就要拦下。 */
   if (is_video) {
      hr = d3d12_texture_verify_video_image(dev, desc, image, &video);
      if (FAILED(hr)) {
         dev->backend->image_destroy(dev, image);
         return hr;
      }
   }

   /* 可转换格式表复制进纹理对象：视图规则按它核对视图格式。复制失败时拆掉刚建
    * 的图像，对象保持为零值。 */
   hr = d3d12_texture_copy_castable_formats(desc, &castable_formats);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("castable formats copy",
                     "pfnCreateHeapAndResource: copying NumCastableFormats=%u "
                     "castable formats of a texture in heap %p failed, format "
                     "%u, the image is destroyed and the texture is not "
                     "created, return E_OUTOFMEMORY (0x8007000e)",
                     (unsigned)desc->NumCastableFormats, (void *)heap,
                     (unsigned)desc->Format);
      if (dev->backend->image_destroy != NULL)
         dev->backend->image_destroy(dev, image);
      return E_OUTOFMEMORY;
   }

   resource->type = desc->ResourceType;
   resource->desc = *desc;
   /* 可转换格式表指向纹理对象自己的副本，随纹理销毁释放。行主序布局表的行距与
    * 片距在 image_create 之后按图像的实际布局核对过，对象里不留这个指针。 */
   resource->desc.pCastableFormats = castable_formats;
   resource->desc.NumCastableFormats =
      castable_formats != NULL ? desc->NumCastableFormats : 0;
   resource->desc.pRowMajorLayout = NULL;
   resource->size = size;
   resource->offset = offset;
   resource->address = address;
   resource->heap = heap;

   state = &resource->texture;
   state->image = image;
   state->format = desc->Format;
   state->plane_count = info.plane_count;
   state->layout = info.layout;
   state->sample_count = desc->SampleDesc.Count;
   state->sample_quality = desc->SampleDesc.Quality;
   state->sample_style =
      d3d12_texture_rules_sample_style(desc->SampleDesc.Quality);
   state->subresource_count = d3d12_texture_rules_subresource_count(desc);
   state->allocation_alignment = alignment;
   state->initial_barrier_layout =
      d3d12_resource_initial_barrier_layout(desc);
   /* 可显示资源记下建法计划：呈现、显示模式与直接翻转按它查询。视频纹理记下
    * 布局：解码、编码与视频处理的模块按它取行距、平面偏移与层距。反馈图的
    * 种类、mip 区域与填充宽高不另存：资源描述已记下格式、宽高与区域，取用时
    * 由 d3d12_texture_feedback_info 算出。 */
   if (displayable != NULL)
      state->displayable = *displayable;
   if (is_video)
      d3d12_video_res_cache_set(&state->video, &video);
   d3d12_texture_view_table_init(&state->views, resource, image);

   d3d12_log("pfnCreateHeapAndResource: texture %p created in heap %p: "
             "type %s, %llux%ux%u, mips %u, samples %u, format %u (%s), "
             "layout %s, planes %u, offset=%llu, size=%llu, alignment=%u, "
             "Flags=0x%08x, GPU address=0x%016llx, hAllocation=0x%08x",
             (void *)resource, (void *)heap,
             d3d12_texture_type_name(desc->ResourceType),
             (unsigned long long)params.width, params.height,
             params.depth_or_layers, params.mip_levels, params.sample_count,
             (unsigned)desc->Format, util_format_name(params.format),
             d3d12_texture_layout_name(info.layout), info.plane_count,
             (unsigned long long)offset, (unsigned long long)size, alignment,
             (unsigned)desc->Flags, (unsigned long long)address,
             (unsigned)d3d12_heap_allocation(heap));
   /* 建成行之后另写一行可显示资源的建法：格式、宽高、布局、行距、私有标志、
    * 分配的 PRIMARY 位、分配句柄与开关档位（模块文档
    * present/displayable/reference.md 的"日志行"）。 */
   if (displayable != NULL) {
      d3d12_displayable_log_resource(displayable, d3d12_heap_allocation(heap),
                                     d3d12_heap_alloc_priv_flags(heap),
                                     resource);
   }
   /* 视频纹理的布局行：上板时按它与脚本的期望逐项比对（模块文档
    * video/d3d12-video/resources/ 的"日志行"）。每种（格式、宽高、层数、种类）
    * 只写第一次，之后只计数：同一部影片每帧建一张同尺寸的纹理，逐张写会占满
    * 日志。 */
   if (is_video)
      d3d12_texture_log_video_layout(resource, &video);
   /* 反馈图的建成行：原描述的宽高、mip 数、层数与 mip 区域，以及私有图像的
    * 填充宽高与布局类别。同一形状只写第一次，之后只在详细开关下写：应用每帧
    * 建同尺寸的反馈图时不占满日志。 */
   if (is_feedback) {
      char key[192];

      snprintf(key, sizeof(key),
               "feedback %llux%u mips %u layers %u region %ux%ux%u",
               (unsigned long long)desc->Width, (unsigned)desc->Height,
               (unsigned)desc->MipLevels, (unsigned)desc->DepthOrArraySize,
               (unsigned)desc->SamplerFeedbackMipRegion.Width,
               (unsigned)desc->SamplerFeedbackMipRegion.Height,
               (unsigned)desc->SamplerFeedbackMipRegion.Depth);
      d3d12_log_first(
         __func__, key,
         "pfnCreateHeapAndResource: sampler feedback texture %p: paired "
         "%llux%u mips %u layers %u format %u, mip region %ux%ux%u, "
         "R32G32_UINT image %llux%u, 1 mip, layout %s",
         (const void *)resource, (unsigned long long)desc->Width,
         (unsigned)desc->Height, (unsigned)desc->MipLevels,
         (unsigned)desc->DepthOrArraySize, (unsigned)desc->Format,
         (unsigned)desc->SamplerFeedbackMipRegion.Width,
         (unsigned)desc->SamplerFeedbackMipRegion.Height,
         (unsigned)desc->SamplerFeedbackMipRegion.Depth,
         (unsigned long long)params.width, (unsigned)params.height,
         d3d12_texture_layout_name(info.layout));
   }
   return S_OK;
}

void
d3d12_texture_destroy(struct d3d12_device *dev,
                      struct d3d12_resource *resource)
{
   void *image;
   D3D12DDI_GPU_VIRTUAL_ADDRESS address;
   unsigned format;
   unsigned sample_count;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyHeapAndResource: invalid argument: hDevice is "
                     "NULL, the texture is not released");
      return;
   }
   if (!d3d12_resource_is_created(resource)) {
      /* 没有建出的纹理：失败路径上运行时会调本入口，这里不动作。 */
      return;
   }
   image = resource->texture.image;
   address = resource->address;
   format = (unsigned)resource->texture.format;
   sample_count = resource->texture.sample_count;

   /* 视图在图像之前拆：视图的描述指向图像的平面，图像拆掉之后视图不可再用
    * （模块文档 texture-views/ 的"所有权与次序"）。这一步也放在图像销毁入口的
    * 检查之前：后端缺席时同样要释放表里的条目数组。 */
   d3d12_texture_view_table_destroy(dev, &resource->texture.views);
   /* 可转换格式表的副本只给视图规则用，视图拆完即可释放。 */
   free((void *)resource->desc.pCastableFormats);
   resource->desc.pCastableFormats = NULL;
   resource->desc.NumCastableFormats = 0;

   if (dev->backend == NULL || dev->backend->image_destroy == NULL) {
      D3D12_LOG_ONCE("no image destroy",
                     "pfnDestroyHeapAndResource: this build has no image "
                     "destroy backend, texture %p address=0x%016llx is not "
                     "released",
                     image, (unsigned long long)address);
      return;
   }

   dev->backend->image_destroy(dev, image);

   d3d12_log("pfnDestroyHeapAndResource: texture %p destroyed: heap %p, "
             "offset=%llu, size=%llu, GPU address=0x%016llx, format %u, "
             "samples %u",
             (void *)resource, (void *)resource->heap,
             (unsigned long long)resource->offset,
             (unsigned long long)resource->size,
             (unsigned long long)address, format, sample_count);
   memset(resource, 0, sizeof(*resource));
}

/* ---- 打开方：在打开的堆上按共享计划建纹理 -------------------------------- */

static const char *
d3d12_texture_open_route_name(enum d3d12_shared_layout_route route);

/* 打开方的拒绝：对象（分配与内核资源句柄）、计划的路线、修饰符、mip 级数与层数、
 * 字段、取值与原因，一行写全；同一原因只写第一次（key 是不含取值的静态短语）。
 * plan 可以为空（入参为空时），此时路线一段不写。
 *
 * 返回码一律 E_OUTOFMEMORY，不按失败的性质分成 E_INVALIDARG 等：运行时打开共享
 * 资源时只把 S_OK 与 E_OUTOFMEMORY 原样交回应用，其余返回值都移除设备（依据见
 * d3d12_shared_rules.h 的 d3d12_shared_reject）。失败的性质由这一行的字段与原因
 * 说明。 */
static void
d3d12_texture_open_reject(struct d3d12_heap *heap, D3DKMT_HANDLE h_km,
                          const struct d3d12_shared_open_plan *plan,
                          const char *key, const char *field,
                          unsigned long long value, const char *reason)
{
   char route[160] = "";

   if (plan != NULL)
      snprintf(route, sizeof(route),
               " route=%s modifier=0x%016llx mips=%u layers=%u",
               d3d12_texture_open_route_name(plan->route),
               (unsigned long long)plan->layout.modifier,
               plan->resource.mip_levels, plan->resource.depth_or_array_size);
   D3D12_LOG_ONCE(key != NULL ? key : field,
                  "pfnOpenHeapAndResource: opened texture rejected: "
                  "hAllocation=0x%08x hKMResource=0x%08x%s: %s=%llu (%s), "
                  "return E_OUTOFMEMORY (0x8007000e)",
                  heap != NULL ? (unsigned)d3d12_heap_allocation(heap) : 0u,
                  (unsigned)h_km, route, field != NULL ? field : "texture",
                  value,
                  reason != NULL ? reason : "the open arguments are not usable");
}

/* 一行像素的最小字节数：线性、u-interleaved 与视频的行距至少覆盖一整行像素；
 * AFBC 的行距是可共享布局表的 WSI 口径（超级块列数 × 超级块载荷字节 ÷ 超级块
 * 高，见 pan_wddm_shared_desc.h），不按一行像素的字节数比。
 *
 * 视频平面格式按每样本字节数（NV12 为 1、P010 为 2）；其余格式按格式的块几何
 * （压缩格式的块宽与块字节）。没有资源格式的取值返回 0，表示不核这一条。 */
static uint64_t
d3d12_texture_open_min_row_pitch(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   struct d3d12_texture_rules_block block;
   bool depth_stencil =
      ((unsigned)desc->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
   uint64_t bytes_per_sample;

   if (d3d12_format_is_video(desc->Format)) {
      switch (desc->Format) {
      case DXGI_FORMAT_NV12:
         bytes_per_sample = 1;
         break;
      case DXGI_FORMAT_P010:
         bytes_per_sample = 2;
         break;
      default:
         return 0;
      }
      return desc->Width * bytes_per_sample;
   }

   d3d12_texture_rules_block_geometry(desc->Format, depth_stencil, &block);
   if (block.bytes == 0 || block.width == 0)
      return 0;
   return ((desc->Width + block.width - 1) / block.width) * block.bytes;
}

/* 建成之后的布局核对。不合格时写一行原因（对象、字段、记录值、本进程的值）并回假。
 *
 * 类别 4 路线（同一组建图参数重建，含一维、三维与多采样纹理）：建成后查询交回的
 * 修饰符、平面数与整幅大小取第一处与描述块不相等的项拒绝，三项都相等即通过。这三项
 * 是同一组参数在同一架构上必然相同的量，不相等说明两侧的建图参数或装载的驱动版本
 * 不同，按布局读写会错位。共用布局函数的比较不适用：那条路线要求描述块记下的行距与
 * 偏移与本进程算出的一致，类别 4 的描述块不记这三项。
 *
 * 视频线性路线：行距、平面偏移与层距由建图像参数照创建方记下的值给定，不按共用
 * 布局函数重算；这里只核建成的修饰符与平面数与计划相同。
 *
 * 其余路线分两步，两步合起来说明"建成的图像就是描述块或头部记的那份布局"：
 *   1. 建成的图像与共用布局函数对同一组属性算出的布局逐级逐平面相同（后端查询交回
 *      的 shared_layout_match）。本进程不能直接读 PanVK 图像的布局，共用布局函数
 *      就是它的布局；不相同时（例如多重采样）本进程按共用函数换算的行距与偏移
 *      都不可信，拒绝；
 *   2. 按同一组属性用 pan_wddm_shared_layout_recompute 重算六项事实（修饰符取建成
 *      的修饰符，显式行距取建图像时交给后端的那个），描述块来源交
 *      pan_wddm_shared_layout_check，头部来源交 pan_wddm_shared_layout_check_head：
 *      三个打开方共用的同一组比较。 */
static bool
d3d12_texture_open_check_layout(struct d3d12_device *dev, struct d3d12_heap *heap,
                                D3DKMT_HANDLE h_km,
                                const struct d3d12_shared_open_plan *plan,
                                const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                                const struct d3d12_image_params *params,
                                const struct d3d12_texture_info *info)
{
   struct pan_wddm_shared_layout_facts facts;
   struct pan_wddm_shared_diff diff;
   char reason[320];
   const bool depth_stencil =
      ((unsigned)desc->Flags &
       (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0;
   const unsigned arch = dev->arch_funcs != NULL ? dev->arch_funcs->arch : 0;
   bool have_facts;
   bool ok;

   if (plan->route == D3D12_SHARED_ROUTE_SAME_PARAMS) {
      const char *field = NULL;
      unsigned long long value = 0;

      if (info->modifier != plan->layout.modifier) {
         field = "modifier";
         value = (unsigned long long)info->modifier;
      } else if (info->plane_count != plan->layout.plane_count) {
         field = "plane_count";
         value = info->plane_count;
      } else if (info->size != plan->layout.image_size) {
         field = "image_size";
         value = (unsigned long long)info->size;
      }
      if (field != NULL) {
         snprintf(reason, sizeof(reason),
                  "the built image has modifier 0x%016llx, %u planes, %llu "
                  "bytes; the shared description records modifier 0x%016llx, "
                  "%u planes, %llu bytes",
                  (unsigned long long)info->modifier, info->plane_count,
                  (unsigned long long)info->size,
                  (unsigned long long)plan->layout.modifier,
                  plan->layout.plane_count,
                  (unsigned long long)plan->layout.image_size);
         d3d12_texture_open_reject(heap, h_km, plan,
                                   "open texture rebuild layout", field, value,
                                   reason);
         return false;
      }
      return true;
   }

   if (plan->route == D3D12_SHARED_ROUTE_VIDEO_LINEAR) {
      if (info->modifier != plan->layout.modifier ||
          info->plane_count != plan->layout.plane_count) {
         snprintf(reason, sizeof(reason),
                  "the built video image has modifier 0x%016llx and %u planes, "
                  "the shared private data records 0x%016llx and %u planes",
                  (unsigned long long)info->modifier, info->plane_count,
                  (unsigned long long)plan->layout.modifier,
                  plan->layout.plane_count);
         d3d12_texture_open_reject(heap, h_km, plan,
                                   "open texture video layout", "modifier",
                                   info->modifier, reason);
         return false;
      }
      return true;
   }

   if (!info->shared_layout_match) {
      snprintf(reason, sizeof(reason),
               "the built image layout differs from the layout the shared "
               "layout function gives for the same attributes (first "
               "difference: %s)",
               info->shared_layout_diff != NULL ? info->shared_layout_diff
                                                : "not reported");
      d3d12_texture_open_reject(heap, h_km, plan,
                                "open texture shared layout match",
                                "shared_layout_match", 0, reason);
      return false;
   }

   have_facts = pan_wddm_shared_layout_recompute(
      arch, d3d12_format_resource_pipe(desc->Format, depth_stencil),
      MALI_TEXTURE_DIMENSION_2D, (unsigned)desc->Width, desc->Height,
      desc->DepthOrArraySize, desc->MipLevels, info->modifier,
      info->plane_count, (uint32_t)params->row_pitch, &facts);
   ok = plan->from_desc
           ? pan_wddm_shared_layout_check(&plan->desc, &facts, &diff)
           : pan_wddm_shared_layout_check_head(plan->head.modifier,
                                               plan->head.pitch,
                                               plan->alloc_size, &facts, &diff);
   /* 重算失败时只有修饰符与平面数两项可比；比过这两项之后的差异来自"算不出"，
    * 原因照实写（共用布局函数自己已写出被拒的字段）。 */
   if (!have_facts && (ok || diff.item >= PAN_WDDM_SHARED_DIFF_ROW_PITCH)) {
      ok = false;
      diff.field = "format";
      diff.recorded = desc->Format;
      diff.local = 0;
      diff.reason = "the shared layout function cannot lay out the recorded "
                    "attributes (see the pan_wddm_shared_layout line above)";
   }
   if (!ok) {
      snprintf(reason, sizeof(reason),
               "the shared private data records %llu, the layout this process "
               "builds has %llu: %s",
               (unsigned long long)diff.recorded,
               (unsigned long long)diff.local,
               diff.reason != NULL ? diff.reason : "differs");
      d3d12_texture_open_reject(heap, h_km, plan, diff.reason, diff.field,
                                diff.recorded, reason);
      return false;
   }
   return true;
}

/* 打开计划的布局路线到建图像参数。
 *   - 显式线性：按计划的行距建显式线性修饰符，与 D3D 用户态驱动打开单 mip 共享
 *     表面的路线相同；
 *   - 隐式线性：修饰符列表只含线性，行距由 PanVK 按同一组属性算出；
 *   - AFBC 0x51：可显示 AFBC 掩码，修饰符由 PanVK 按这一掩码选出；只收单 mip、
 *     单层的表面（d3d12_shared_afbc_displayable）；
 *   - AFBC 显式修饰符：多 mip、多层等不满足可显示条件的 AFBC 描述块，显式修饰符
 *     掩码，列表只含描述块记下的修饰符，行距由 PanVK 按同一组属性算出；
 *   - u-interleaved：显式修饰符掩码，列表只含这一个修饰符，行距同上；
 *   - 视频线性：行距、平面数与色度起点取创建方记下的值，不按公式重算——创建方
 *     按解码对齐排出的布局与本进程按公式算出的可能不同；
 *   - 类别 4（同一组建图参数重建）：按还原的资源描述与堆的 CPU 可见性算普通掩码，
 *     与创建方建这张图时同一次查询、同一组参数；不交修饰符与行距，建成之后由布局
 *     核对要求三项与描述块相等。资源类型取描述块记的一维、二维或三维，多采样取
 *     描述块的采样数，因此这四种形状都走这一支。 */
static void
d3d12_texture_open_params(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   const struct d3d12_shared_open_plan *plan,
   struct d3d12_image_params *params)
{
   if (plan->route == D3D12_SHARED_ROUTE_SAME_PARAMS) {
      d3d12_layout_rules_image_params(
         desc,
         d3d12_layout_rules_layout_mask(
            desc, true,
            plan->heap.cpu_page_property !=
               PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE),
         params);
      return;
   }

   if (plan->route == D3D12_SHARED_ROUTE_VIDEO_LINEAR) {
      const DXGI_FORMAT *formats = NULL;
      unsigned count = 0;

      d3d12_layout_rules_image_params(
         desc, D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR, params);
      params->create_flags |=
         D3D12_IMAGE_CREATE_MUTABLE_FORMAT | D3D12_IMAGE_CREATE_EXTENDED_USAGE;
      d3d12_layout_rules_video_view_formats(desc->Format, &formats, &count);
      params->castable_formats = formats;
      params->castable_format_count = count;
      params->row_pitch = plan->layout.row_pitch;
      params->plane_count = plan->layout.plane_count;
      params->plane_offset[0] = 0;
      params->plane_offset[1] = plan->layout.plane1_offset;
      params->array_pitch = plan->layout.slice_pitch;
      return;
   }

   if (plan->route == D3D12_SHARED_ROUTE_AFBC_0X51) {
      d3d12_layout_rules_image_params(
         desc, D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC, params);
      return;
   }

   d3d12_layout_rules_image_params(
      desc, D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER, params);
   params->modifier = plan->layout.modifier;
   params->row_pitch = plan->route == D3D12_SHARED_ROUTE_EXPLICIT_LINEAR
                          ? plan->layout.row_pitch
                          : 0;
}

/* 布局路线的名字，供建成行与详细行。 */
static const char *
d3d12_texture_open_route_name(enum d3d12_shared_layout_route route)
{
   switch (route) {
   case D3D12_SHARED_ROUTE_EXPLICIT_LINEAR:
      return "explicit linear";
   case D3D12_SHARED_ROUTE_IMPLICIT_LINEAR:
      return "implicit linear";
   case D3D12_SHARED_ROUTE_AFBC_0X51:
      return "AFBC 0x51";
   case D3D12_SHARED_ROUTE_VIDEO_LINEAR:
      return "video linear";
   case D3D12_SHARED_ROUTE_U_INTERLEAVED:
      return "u-interleaved";
   case D3D12_SHARED_ROUTE_AFBC_EXPLICIT:
      return "AFBC explicit modifier";
   case D3D12_SHARED_ROUTE_SAME_PARAMS:
      return "D3D12 rebuild";
   default:
      return "unknown";
   }
}

HRESULT
d3d12_texture_open(struct d3d12_device *dev, struct d3d12_heap *heap,
                   const struct d3d12_shared_open_plan *plan,
                   D3DKMT_HANDLE h_km_resource,
                   struct d3d12_resource *resource)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   struct d3d12_image_params params;
   struct d3d12_texture_info info;
   struct d3d12_texture_rules_error rules_err;
   struct d3d12_texture_state *state;
   struct d3d12_video_res_layout video = { 0 };
   char reason[256];
   uint64_t address;
   uint64_t backend_address = 0;
   uint64_t size;
   void *image = NULL;
   HRESULT hr;

   if (dev == NULL || heap == NULL || plan == NULL || resource == NULL) {
      D3D12_LOG_ONCE("open texture null argument",
                     "pfnOpenHeapAndResource: invalid argument: device is %s, "
                     "heap is %s, plan is %s, resource is %s, the opened texture "
                     "is not built, return E_OUTOFMEMORY (0x8007000e)",
                     dev == NULL ? "NULL" : "valid",
                     heap == NULL ? "NULL" : "valid",
                     plan == NULL ? "NULL" : "valid",
                     resource == NULL ? "NULL" : "valid");
      return E_OUTOFMEMORY;
   }
   if (!d3d12_heap_is_created(heap)) {
      d3d12_texture_open_reject(heap, h_km_resource, plan, "open texture heap",
                                "hHeap", 0,
                                "the opened heap has not been built");
      return E_OUTOFMEMORY;
   }
   /* 本入口只建纹理；只建堆的打开与缓冲由调用方分派。 */
   if (!plan->has_resource || plan->resource.type == D3D12DDI_RT_BUFFER) {
      d3d12_texture_open_reject(
         heap, h_km_resource, plan, "open texture plan", "resource_type",
         plan->resource.type, "the open plan does not carry a texture");
      return E_OUTOFMEMORY;
   }
   /* 一维与三维纹理只按布局类别 4（同一组建图参数重建）打开：可共享布局表与
    * 显式修饰符路线都只表达二维，其余路线的坐标与行距口径都是按二维算的。 */
   if (plan->resource.type != D3D12DDI_RT_TEXTURE2D &&
       plan->route != D3D12_SHARED_ROUTE_SAME_PARAMS) {
      d3d12_texture_open_reject(
         heap, h_km_resource, plan, "open texture not 2D", "resource_type",
         plan->resource.type,
         "only a D3D12 rebuild description block opens a 1D or 3D texture");
      return E_OUTOFMEMORY;
   }
   if (dev->backend == NULL || dev->backend->image_create == NULL ||
       dev->backend->image_query == NULL ||
       dev->backend->image_subresource == NULL ||
       dev->backend->image_destroy == NULL) {
      d3d12_texture_open_reject(
         heap, h_km_resource, plan, "open texture backend", "backend", 0,
         "this build has no image create, query, subresource or destroy backend");
      return E_OUTOFMEMORY;
   }

   /* 描述块或头部还原出的资源描述。可转换格式表与行主序布局表都不进对象：
    * 打开的对象只按资源格式本身建视图。 */
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = (D3D12DDI_RESOURCE_TYPE)plan->resource.type;
   desc.Width = plan->resource.width;
   desc.Height = plan->resource.height;
   desc.DepthOrArraySize = (UINT16)plan->resource.depth_or_array_size;
   desc.MipLevels = (UINT16)plan->resource.mip_levels;
   desc.Format = (DXGI_FORMAT)plan->resource.format;
   desc.SampleDesc.Count = plan->resource.sample_count;
   desc.SampleDesc.Quality = plan->resource.sample_quality;
   desc.Layout = (D3D12DDI_TEXTURE_LAYOUT)plan->resource.layout;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)plan->resource.flags;

   hr = d3d12_texture_desc_check(dev, &desc);
   if (FAILED(hr)) {
      d3d12_texture_open_reject(
         heap, h_km_resource, plan, "open texture desc", "Texture", desc.Format,
         "the description restored from the shared private data is not usable "
         "(see the texture desc rejected line above)");
      return E_OUTOFMEMORY;
   }

   /* 计划的行距至少要装得下一行像素。AFBC 的行距（可显示与显式修饰符两条路线）
    * 是 WSI 口径，类别 4 的描述块不记行距（按同一组建图参数重建，行距由 PanVK 算），
    * 这两类都不按这一条核。 */
   if (plan->layout.layout_class != PAN_WDDM_SHARED_LAYOUT_AFBC &&
       plan->route != D3D12_SHARED_ROUTE_SAME_PARAMS) {
      uint64_t min_pitch = d3d12_texture_open_min_row_pitch(&desc);

      if (min_pitch != 0 && plan->layout.row_pitch < min_pitch) {
         snprintf(reason, sizeof(reason),
                  "the recorded row pitch is smaller than one row of pixels "
                  "(%llu < %llu bytes)",
                  (unsigned long long)plan->layout.row_pitch,
                  (unsigned long long)min_pitch);
         d3d12_texture_open_reject(heap, h_km_resource, plan,
                                   "open texture pitch below a row", "row_pitch",
                                   plan->layout.row_pitch, reason);
         return E_OUTOFMEMORY;
      }
   }

   memset(&params, 0, sizeof(params));
   d3d12_texture_open_params(&desc, plan, &params);

   hr = dev->backend->image_create(dev, &params, d3d12_heap_memory(heap), 0,
                                   &image, &backend_address);
   if (FAILED(hr) || image == NULL) {
      if (image != NULL)
         dev->backend->image_destroy(dev, image);
      /* HRESULT 按 32 位无符号写（0x80004005 不经符号扩展成 64 位）。 */
      snprintf(reason, sizeof(reason),
               "the backend could not create the image on the borrowed "
               "allocation: HRESULT 0x%08x%s",
               (unsigned)hr, image == NULL && SUCCEEDED(hr) ? ", no image" : "");
      d3d12_texture_open_reject(heap, h_km_resource, plan,
                                "open texture image create", "image_create",
                                (unsigned long long)(uint32_t)hr, reason);
      return E_OUTOFMEMORY;
   }

   /* 建成之后按同一组参数再查询一次：交回的修饰符、平面数与图像大小就是这张
    * 图像的实际布局。大小不能超过分配；修饰符、平面数与布局由下面的布局核对核。 */
   memset(&info, 0, sizeof(info));
   hr = dev->backend->image_query(dev, &params, &info);
   if (FAILED(hr) || !d3d12_texture_query_result_valid(&info)) {
      snprintf(reason, sizeof(reason),
               "the backend could not answer the layout of the built image: "
               "HRESULT 0x%08x%s",
               (unsigned)hr, SUCCEEDED(hr) ? ", the answer is not valid" : "");
      d3d12_texture_open_reject(heap, h_km_resource, plan,
                                "open texture image query", "image_query",
                                (unsigned long long)(uint32_t)hr, reason);
      goto fail;
   }
   if (info.size > plan->alloc_size) {
      snprintf(reason, sizeof(reason),
               "the built image takes %llu bytes, the allocation is %llu bytes",
               (unsigned long long)info.size,
               (unsigned long long)plan->alloc_size);
      d3d12_texture_open_reject(heap, h_km_resource, plan,
                                "open texture image size", "image_size",
                                info.size, reason);
      goto fail;
   }
   if (!d3d12_texture_rules_size_in_bounds(info.size, &rules_err)) {
      d3d12_texture_open_reject(heap, h_km_resource, plan,
                                "open texture size in bounds", rules_err.field,
                                rules_err.value, rules_err.reason);
      goto fail;
   }
   /* 布局核对（d3d12_texture_open_check_layout）：建成的图像与共用布局函数逐项
    * 相同，描述块或头部记的布局与之相同。 */
   if (!d3d12_texture_open_check_layout(dev, heap, h_km_resource, plan, &desc,
                                        &params, &info))
      goto fail;

   /* 资源大小：计划总长（描述块记的总长，头部来源为分配大小）与查询交回的实际
    * 要求中较大的一个，并以分配大小为上限。布局核对只要求两份总长按 4 KiB 取整
    * 后相同，描述块记的值可以比实际要求小不到 4 KiB（例如写者记的是不按页取整的
    * 总长）；资源大小是分配信息回答、子资源区间与 AFBC 头部区间核对的上界，不能
    * 小于图像实际占用。超过 4 KiB 的总长差异已由布局核对拒绝，这里取较大者不掩盖
    * 差异。查询交回的实际要求不超过分配（上面已核过），所以结果不小于它。 */
   size = MAX2(plan->layout.image_size, info.size);
   if (size > plan->alloc_size)
      size = plan->alloc_size;

   /* 视频线性路线：解码、编码与视频处理按纹理对象里的视频布局取行距、平面偏移与
    * 层距（d3d12_video_res_layout_get）。图像照创建方记下的行距与色度起点建成，
    * 视频布局取同一组值，不按本进程的布局函数重算。 */
   if (plan->route == D3D12_SHARED_ROUTE_VIDEO_LINEAR &&
       !d3d12_video_res_layout_recorded(
          desc.Format, (uint32_t)desc.Width, desc.Height,
          d3d12_texture_rules_layer_count(&desc), plan->layout.row_pitch,
          plan->layout.plane1_offset, plan->layout.slice_pitch, size,
          &video)) {
      snprintf(reason, sizeof(reason),
               "the recorded video layout (row pitch %llu, chroma offset %llu, "
               "slice pitch %llu, image size %llu) does not hold a %llux%u "
               "format %u texture",
               (unsigned long long)plan->layout.row_pitch,
               (unsigned long long)plan->layout.plane1_offset,
               (unsigned long long)plan->layout.slice_pitch,
               (unsigned long long)size, (unsigned long long)desc.Width,
               desc.Height, (unsigned)desc.Format);
      d3d12_texture_open_reject(heap, h_km_resource, plan,
                                "open texture video layout record",
                                "row_pitch", plan->layout.row_pitch, reason);
      goto fail;
   }

   address = d3d12_heap_address(heap);
   if (backend_address != address) {
      D3D12_LOG_ONCE("open texture address differs",
                     "pfnOpenHeapAndResource: the backend returned texture "
                     "address 0x%016llx for heap %p, the heap address is "
                     "0x%016llx; the heap address is used",
                     (unsigned long long)backend_address, (void *)heap,
                     (unsigned long long)address);
   }

   resource->type = desc.ResourceType;
   resource->desc = desc;
   resource->desc.pCastableFormats = NULL;
   resource->desc.NumCastableFormats = 0;
   resource->desc.pRowMajorLayout = NULL;
   resource->size = size;
   resource->offset = 0;
   resource->address = address;
   resource->heap = heap;
   resource->with_heap = true;

   state = &resource->texture;
   state->image = image;
   state->format = desc.Format;
   state->plane_count = info.plane_count;
   state->layout = info.layout;
   state->sample_count = desc.SampleDesc.Count;
   state->sample_quality = desc.SampleDesc.Quality;
   state->sample_style =
      d3d12_texture_rules_sample_style(desc.SampleDesc.Quality);
   state->subresource_count = d3d12_texture_rules_subresource_count(&desc);
   state->allocation_alignment =
      plan->heap.alignment != 0
         ? (unsigned)plan->heap.alignment
         : (unsigned)d3d12_texture_placement_alignment(
              &desc, d3d12_texture_mip0_bytes(&desc));
   state->initial_barrier_layout =
      d3d12_resource_initial_barrier_layout(&desc);
   state->opened = true;
   state->from_desc = plan->from_desc;
   if (plan->route == D3D12_SHARED_ROUTE_VIDEO_LINEAR)
      d3d12_video_res_cache_set(&state->video, &video);
   d3d12_texture_view_table_init(&state->views, resource, image);

   /* 挂到堆的资源链上，与 d3d12_resource_open 打开的缓冲同一位置。资源模块的
    * 链锁是它自己的私有状态，本文件取不到；打开期间堆对象还没有交给应用，运行时
    * 的拆除不会与这次挂链并发，挂上之后的其它访问都在资源模块的锁里。 */
   list_addtail(&resource->heap_link, d3d12_heap_resource_list(heap));

   /* 打开出的纹理按提交资源处理：建堆入口已把覆盖整个堆的那块分配的属主设成堆句柄，
    * 纹理建出之后改为这条打开出的资源的驱动句柄，与 d3d12_resource_open 打开的缓冲
    * 一致。上面的失败路径都已返回，不改属主。 */
   if (dev->backend != NULL && dev->backend->memory_set_log_owner != NULL)
      dev->backend->memory_set_log_owner(
         dev, d3d12_heap_memory(heap), (uint64_t)(uintptr_t)resource);

   d3d12_log_first(
      "pfnOpenHeapAndResource", "opened texture",
      "pfnOpenHeapAndResource: opened texture: hAllocation=0x%08x "
      "hKMResource=0x%08x source=%s texture=%p heap=%p route=%s "
      "modifier=0x%016llx %llux%u mip %u array %u format %u row pitch=%llu "
      "size=%llu allocation=%llu GPU address=0x%016llx",
      (unsigned)d3d12_heap_allocation(heap), (unsigned)h_km_resource,
      plan->from_desc ? "description block" : "head", (void *)resource,
      (void *)heap, d3d12_texture_open_route_name(plan->route),
      (unsigned long long)info.modifier, (unsigned long long)desc.Width,
      desc.Height, (unsigned)desc.MipLevels,
      (unsigned)plan->resource.depth_or_array_size, (unsigned)desc.Format,
      (unsigned long long)plan->layout.row_pitch, (unsigned long long)size,
      (unsigned long long)plan->alloc_size, (unsigned long long)address);
   /* 视频纹理的布局行与建纹理入口同一个函数：打开的纹理按创建方的布局记下，行里
    * 的行距与色度起点就是解码、编码与视频处理取到的值。 */
   if (plan->route == D3D12_SHARED_ROUTE_VIDEO_LINEAR)
      d3d12_texture_log_video_layout(resource, &video);
   d3d12_log_verbose(
      "pfnOpenHeapAndResource: opened texture detail: texture %p image %p "
      "layout=%s planes=%u, shared layout match=%s, the allocation is not "
      "released by this process",
      (void *)resource, image, d3d12_texture_layout_name(info.layout),
      info.plane_count, info.shared_layout_match ? "yes" : "no");
   return S_OK;

fail:
   dev->backend->image_destroy(dev, image);
   return E_OUTOFMEMORY;
}

/* ---- 五个资源查询的纹理分支 ----------------------------------------------- */

/* 分配信息的一次后端查询的结果：可用，或三类失败之一。 */
enum d3d12_texture_alloc_query {
   D3D12_TEXTURE_ALLOC_QUERY_OK = 0,
   D3D12_TEXTURE_ALLOC_QUERY_FAILED,    /* 后端查询失败 */
   D3D12_TEXTURE_ALLOC_QUERY_UNUSABLE,  /* 交回的量不可用 */
   D3D12_TEXTURE_ALLOC_QUERY_ALIGNMENT, /* 图像对齐大于放置对齐 */
};

/* 一次查询归类，并把原因连同取值写进 reason（可用时写空串）：查询失败写
 * HRESULT，结果不可用写大小、平面数与布局，对齐不满足写两个对齐。后端交回的
 * 对齐大于放置规则算出的对齐时，按放置规则放下的偏移不满足图像对内存对象的
 * 对齐要求，这样的描述无法创建资源。 */
static enum d3d12_texture_alloc_query
d3d12_texture_alloc_query_classify(HRESULT hr,
                                   const struct d3d12_texture_info *query,
                                   unsigned alignment, char *reason,
                                   size_t reason_size)
{
   reason[0] = '\0';
   if (FAILED(hr)) {
      snprintf(reason, reason_size,
               "the backend query failed (HRESULT 0x%08x)", (unsigned)hr);
      return D3D12_TEXTURE_ALLOC_QUERY_FAILED;
   }
   if (!d3d12_texture_query_result_valid(query)) {
      snprintf(reason, reason_size,
               "the backend returned an unusable result (size=%llu, planes=%u, "
               "layout=0x%x)",
               (unsigned long long)query->size, query->plane_count,
               query->layout);
      return D3D12_TEXTURE_ALLOC_QUERY_UNUSABLE;
   }
   if (query->alignment > alignment) {
      snprintf(reason, reason_size,
               "the image alignment=%llu is larger than the placement "
               "alignment=%u",
               (unsigned long long)query->alignment, alignment);
      return D3D12_TEXTURE_ALLOC_QUERY_ALIGNMENT;
   }
   return D3D12_TEXTURE_ALLOC_QUERY_OK;
}

/* 三类失败的原因键：同一类只写第一次。 */
static const char *
d3d12_texture_alloc_query_key(enum d3d12_texture_alloc_query result)
{
   switch (result) {
   case D3D12_TEXTURE_ALLOC_QUERY_FAILED:
      return "image query failed";
   case D3D12_TEXTURE_ALLOC_QUERY_UNUSABLE:
      return "unusable image query result";
   case D3D12_TEXTURE_ALLOC_QUERY_ALIGNMENT:
      return "image alignment";
   default:
      return "image query";
   }
}

void
d3d12_texture_check_allocation_info(
   struct d3d12_device *dev,
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   UINT32 alignment_restriction,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   struct d3d12_texture_rules_error err;
   struct d3d12_image_params params;
   struct d3d12_texture_info query;
   struct d3d12_video_res_layout video;
   unsigned masks[3];
   unsigned mask_count;
   unsigned alignment;
   unsigned i;
   uint64_t max_size = 0;
   uint64_t mip0_bytes;
   uint64_t recon_slice_bytes = 0;
   bool cpu_linear_ok = false;
   HRESULT hr;

   if (info == NULL) {
      D3D12_LOG_ONCE("null allocation info",
                     "pfnCheckResourceAllocationInfo: invalid argument: pInfo "
                     "is NULL, no allocation info is written");
      return;
   }
   /* 与缓冲同一份初值（d3d12_resource_rules.h）：无法给出的分支只改
    * ResourceDataSize，两个附加数据对齐仍是 1。 */
   d3d12_resource_allocation_info_unsupported(info);

   if (desc == NULL) {
      D3D12_LOG_ONCE("null resource desc",
                     "pfnCheckResourceAllocationInfo: invalid argument: "
                     "pResourceDesc is NULL, ResourceDataSize is written as "
                     "UINT64_MAX (0xffffffffffffffff)");
      return;
   }
   if (!d3d12_texture_rules_desc_valid(desc, &err)) {
      D3D12_LOG_ONCE(err.field,
                     "pfnCheckResourceAllocationInfo: texture desc rejected: "
                     "ResourceType=%u, %s=%llu (%s), ResourceDataSize is "
                     "written as UINT64_MAX (0xffffffffffffffff)",
                     (unsigned)desc->ResourceType, err.field, err.value,
                     err.reason);
      return;
   }
   if (!d3d12_texture_sample_desc_check(dev, desc, &err)) {
      D3D12_LOG_ONCE(err.field,
                     "pfnCheckResourceAllocationInfo: texture desc rejected: "
                     "ResourceType=%u, %s=%llu (%s), ResourceDataSize is "
                     "written as UINT64_MAX (0xffffffffffffffff)",
                     (unsigned)desc->ResourceType, err.field, err.value,
                     err.reason);
      return;
   }
   {
      struct d3d12_layout_rules_castable_error cast_err;

      if (!d3d12_layout_rules_castable_valid(desc, &cast_err)) {
         d3d12_texture_log_castable_reject("pfnCheckResourceAllocationInfo",
                                           true, desc, &cast_err);
         return;
      }
   }
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->image_query == NULL) {
      D3D12_LOG_ONCE("no image query backend",
                     "pfnCheckResourceAllocationInfo: this build has no image "
                     "query backend, texture format %u, %llux%u, ResourceDataSize "
                     "is written as UINT64_MAX (0xffffffffffffffff)",
                     (unsigned)desc->Format, (unsigned long long)desc->Width,
                     (unsigned)desc->Height);
      return;
   }

   /* 采样器反馈图：建图像参数与建立入口同一份（私有 R32G32_UINT 图像与填充
    * 尺寸），布局类别只有不用 AFBC 与仅线性（CPU 可见堆只有线性）两种，对齐
    * 固定 64 KiB。大小取各掩码查询的最大者按 64 KiB 取整，Layout 写原描述的
    * UNDEFINED：反馈图不做 CPU 读写，没有行主序布局。仅线性掩码查询失败只说明
    * 这一描述不能放进 CPU 可见堆，跳过；不用 AFBC 的掩码失败按拒绝回答。 */
   if (d3d12_feedback_is_format(desc->Format)) {
      unsigned feedback_masks[2];
      char feedback_reason[128];
      unsigned feedback_mask_count = 0;

      feedback_masks[feedback_mask_count++] = D3D12_IMAGE_LAYOUT_MASK_NO_AFBC;
      feedback_masks[feedback_mask_count++] = D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY;
      for (i = 0; i < feedback_mask_count; i++) {
         enum d3d12_texture_alloc_query result;

         d3d12_texture_feedback_params(desc, feedback_masks[i], &params);
         hr = dev->backend->image_query(dev, &params, &query);
         result = d3d12_texture_alloc_query_classify(
            hr, &query, D3D12_LAYOUT_ALIGNMENT_DEFAULT, feedback_reason,
            sizeof(feedback_reason));
         if (result == D3D12_TEXTURE_ALLOC_QUERY_OK) {
            if (query.size > max_size)
               max_size = query.size;
            continue;
         }
         if (feedback_masks[i] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY)
            continue;
         D3D12_LOG_ONCE(
            d3d12_texture_alloc_query_key(result),
            "pfnCheckResourceAllocationInfo: querying a sampler feedback "
            "texture with layout mask 0x%x failed: format %u, paired %llux%u "
            "mips %u layers %u, mip region %ux%ux%u, R32G32_UINT image %llux%u: "
            "%s, ResourceDataSize is written as UINT64_MAX "
            "(0xffffffffffffffff)",
            feedback_masks[i], (unsigned)desc->Format,
            (unsigned long long)desc->Width, (unsigned)desc->Height,
            (unsigned)desc->MipLevels, (unsigned)desc->DepthOrArraySize,
            (unsigned)desc->SamplerFeedbackMipRegion.Width,
            (unsigned)desc->SamplerFeedbackMipRegion.Height,
            (unsigned)desc->SamplerFeedbackMipRegion.Depth,
            (unsigned long long)params.width, (unsigned)params.height,
            feedback_reason);
         goto unsupported;
      }

      d3d12_resource_allocation_info_init(info);
      info->ResourceDataSize = d3d12_texture_size_rounded(
         max_size, D3D12_LAYOUT_ALIGNMENT_DEFAULT);
      info->ResourceDataAlignment = D3D12_LAYOUT_ALIGNMENT_DEFAULT;
      info->Layout = D3D12DDI_TL_UNDEFINED;
      if (!d3d12_texture_rules_size_in_bounds(info->ResourceDataSize, &err)) {
         D3D12_LOG_ONCE(
            err.field,
            "pfnCheckResourceAllocationInfo: sampler feedback texture size "
            "rejected: %s=%llu (%s), format %u, paired %llux%u, alignment=%u, "
            "ResourceDataSize is written as UINT64_MAX (0xffffffffffffffff)",
            err.field, err.value, err.reason, (unsigned)desc->Format,
            (unsigned long long)desc->Width, (unsigned)desc->Height,
            D3D12_LAYOUT_ALIGNMENT_DEFAULT);
         goto unsupported;
      }
      d3d12_log_verbose(
         "pfnCheckResourceAllocationInfo: sampler feedback texture format %u, "
         "paired %llux%u mips %u layers %u, mip region %ux%ux%u, R32G32_UINT "
         "image %llux%u -> size=%llu, alignment=%u, layout=%u (%u layout "
         "mask(s) queried)",
         (unsigned)desc->Format, (unsigned long long)desc->Width,
         (unsigned)desc->Height, (unsigned)desc->MipLevels,
         (unsigned)desc->DepthOrArraySize,
         (unsigned)desc->SamplerFeedbackMipRegion.Width,
         (unsigned)desc->SamplerFeedbackMipRegion.Height,
         (unsigned)desc->SamplerFeedbackMipRegion.Depth,
         (unsigned long long)params.width, (unsigned)params.height,
         (unsigned long long)info->ResourceDataSize,
         D3D12_LAYOUT_ALIGNMENT_DEFAULT, (unsigned)info->Layout,
         feedback_mask_count);
      return;
   }

   mip0_bytes = d3d12_texture_mip0_bytes(desc);
   alignment =
      d3d12_layout_rules_alignment(desc, mip0_bytes, alignment_restriction);
   /* 视频格式只有一种布局（显式线性，两平面的或单平面打包的），不按提交、放置
    * 与 CPU 可见三种掩码逐个试：三种放置方式下建出的图像是同一份布局，大小与
    * 对齐也一样。编码只供参考按编码库求重建帧字节数（层大小随之放大），库拒绝
    * 这个宽高时写原因行、大小按不支持回答（UINT64_MAX）；布局的总大小并入
    * max_size，使分配大小与建立入口按同一份布局算出的相同。 */
   if (d3d12_format_is_video(desc->Format)) {
      unsigned kind = d3d12_texture_video_kind(desc);

      if (kind == D3D12_VIDEO_RES_KIND_ENCODE_REF) {
         int code = d3d12_video_enc_recon_slice_bytes(
            (unsigned)desc->Width, desc->Height, &recon_slice_bytes);

         if (code != 0) {
            D3D12_LOG_ONCE(
               venc_h264_layout_reason_name((uint32_t)code),
               "pfnCheckResourceAllocationInfo: encode reference-only "
               "texture rejected: the encoder library rejects this size for "
               "the recon frame: format %u, %llux%u, Flags=0x%08x, "
               "reason=%s (code %u), ResourceDataSize is written as "
               "UINT64_MAX (0xffffffffffffffff)",
               (unsigned)desc->Format, (unsigned long long)desc->Width,
               desc->Height, (unsigned)desc->Flags,
               venc_h264_layout_reason_name((uint32_t)code),
               (uint32_t)code);
            return;
         }
      }
      if (d3d12_video_res_layout_fill(desc->Format, (uint32_t)desc->Width,
                                      desc->Height,
                                      d3d12_texture_rules_layer_count(desc),
                                      kind, &video) &&
          video.total_size > max_size)
         max_size = video.total_size;
      masks[0] = D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR;
      mask_count = 1;
   } else {
      mask_count = d3d12_layout_rules_alloc_masks(desc, masks);
   }
   for (i = 0; i < mask_count; i++) {
      bool cpu_mask = masks[i] == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY;
      enum d3d12_texture_alloc_query result;
      char reason[128];

      if (masks[i] == D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR)
         d3d12_layout_rules_video_params(desc, recon_slice_bytes, &params);
      else
         d3d12_layout_rules_image_params(desc, masks[i], &params);
      hr = dev->backend->image_query(dev, &params, &query);
      result = d3d12_texture_alloc_query_classify(hr, &query, alignment, reason,
                                                  sizeof(reason));
      if (result == D3D12_TEXTURE_ALLOC_QUERY_OK) {
         if (cpu_mask)
            cpu_linear_ok = true;
         if (query.size > max_size)
            max_size = query.size;
         continue;
      }

      /* 仅线性掩码（CPU 可见堆）不是第一个掩码时，失败只说明这一描述不能放进
       * CPU 可见堆（深度模板、多重采样在 PanVK 上都是这样）：跳过它，分配信息
       * 按其余放置方式回答，Layout 不写 ROW_MAJOR。这不是对运行时的拒绝，只在
       * 详细开关打开时写一行。第一个掩码（含行主序描述唯一的仅线性掩码）失败
       * 时按拒绝处理：三类失败各用一个原因键，写同一行。 */
      if (cpu_mask && i != 0) {
         d3d12_log_verbose("pfnCheckResourceAllocationInfo: texture format %u "
                           "(%s), %llux%ux%u, mips %u, samples %u, "
                           "Flags=0x%08x: layout mask 0x%x (CPU-visible heap): "
                           "%s, the texture cannot be placed "
                           "in a CPU-visible heap; the allocation info covers "
                           "the other placements",
                           (unsigned)desc->Format,
                           util_format_name(params.format),
                           (unsigned long long)params.width, params.height,
                           params.depth_or_layers, params.mip_levels,
                           params.sample_count, (unsigned)desc->Flags,
                           masks[i], reason);
         continue;
      }
      D3D12_LOG_ONCE(d3d12_texture_alloc_query_key(result),
                     "pfnCheckResourceAllocationInfo: querying a texture with "
                     "layout mask 0x%x failed: format %u (%s), %llux%ux%u, "
                     "mips %u, samples %u: %s, ResourceDataSize is written as "
                     "UINT64_MAX (0xffffffffffffffff)",
                     masks[i], (unsigned)desc->Format,
                     util_format_name(params.format),
                     (unsigned long long)params.width, params.height,
                     params.depth_or_layers, params.mip_levels,
                     params.sample_count, reason);
      goto unsupported;
   }

   d3d12_layout_rules_alloc_info(desc, max_size, alignment, cpu_linear_ok,
                                 info);
   if (!d3d12_texture_rules_size_in_bounds(info->ResourceDataSize, &err)) {
      D3D12_LOG_ONCE(err.field,
                     "pfnCheckResourceAllocationInfo: texture size rejected: "
                     "%s=%llu (%s), format %u, %llux%u, alignment=%u, "
                     "ResourceDataSize is written as UINT64_MAX "
                     "(0xffffffffffffffff)",
                     err.field, err.value, err.reason, (unsigned)desc->Format,
                     (unsigned long long)desc->Width, (unsigned)desc->Height,
                     alignment);
      goto unsupported;
   }

   d3d12_log_verbose("pfnCheckResourceAllocationInfo: texture format %u, "
                     "%llux%ux%u, mips %u, samples %u, Flags=0x%08x, "
                     "AlignmentRestriction=%u -> size=%llu, alignment=%u, "
                     "layout=%u (%u layout mask(s) queried)",
                     (unsigned)desc->Format, (unsigned long long)desc->Width,
                     (unsigned)desc->Height, (unsigned)desc->DepthOrArraySize,
                     (unsigned)desc->MipLevels, (unsigned)desc->SampleDesc.Count,
                     (unsigned)desc->Flags, (unsigned)alignment_restriction,
                     (unsigned long long)info->ResourceDataSize, alignment,
                     (unsigned)info->Layout, mask_count);
   return;

unsupported:
   d3d12_resource_allocation_info_unsupported(info);
}

void
d3d12_texture_check_existing_allocation_info(
   struct d3d12_device *dev, const struct d3d12_resource *resource,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   const struct d3d12_displayable_plan *plan;

   (void)dev;

   if (info == NULL) {
      D3D12_LOG_ONCE("null allocation info",
                     "pfnCheckExistingResourceAllocationInfo: invalid argument: "
                     "pInfo is NULL, no allocation info is written");
      return;
   }
   d3d12_resource_allocation_info_unsupported(info);

   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("texture not created",
                     "pfnCheckExistingResourceAllocationInfo: resource %p is not "
                     "a created texture (image is NULL), ResourceDataSize is "
                     "written as UINT64_MAX (0xffffffffffffffff)",
                     (const void *)resource);
      return;
   }

   /* 按建立时记下的分配大小与对齐回答：分配大小是 PanVK 交回的大小按对齐向
    * 上取整的结果，对齐是放置校验用过的那个，两者都与建出的图像一致。Layout
    * 按资源实际的布局类别回答：线性时写 ROW_MAJOR，不论形状（与描述版查询
    * 同一口径，见 d3d12_layout_rules_alloc_layout）：每个子资源都是行主序，
    * 偏移、行距与片距由子资源信息交出；u-interleaved 与 AFBC 写描述的布局。
    * 这两种布局的描述都不是行主序描述（行主序描述总按线性建），因此写
    * UNDEFINED，默认堆上按它们建的纹理不会回答 ROW_MAJOR。其余字段取初值
    * （附加数据的两个对齐是 1）。
    *
    * 可显示资源的分配还要放得下计划的最小分配大小（建立入口按它定分配大小，
    * 内核按同一份表面描述核）：计划的更大时按建立时的对齐向上取整。不能显示
    * 资源的纹理不读这一段。视频平面格式的纹理按建立时的对齐与布局大小回答，
    * 布局是线性的，Layout 走同一分支写 ROW_MAJOR。
    *
    * 紧密对齐的纹理不在这里另算：记下的对齐是放置校验用的那一档（非多重采样
    * 4 KiB、多重采样 64 KiB），运行时给这类描述的 AlignmentRestriction 不大于
    * 这一档时本入口的回答与分配信息入口相同；限制更大时本回答仍是放置偏移所用
    * 的对齐，不比不带标志时差。 */
   d3d12_resource_allocation_info_init(info);
   info->ResourceDataSize = resource->size;
   info->ResourceDataAlignment = resource->texture.allocation_alignment;
   /* 反馈图不做 CPU 读写，分配信息的布局写原描述的 UNDEFINED，与描述版查询
    * 同一口径；其余纹理按图像实际的布局类别回答：线性写 ROW_MAJOR，AFBC 与
    * u-interleaved 写 UNDEFINED。不写描述的 Layout：运行时会把分配信息回答的
    * `ROW_MAJOR` 填进建立入口的描述（见 d3d12_layout_rules.h 的
    * d3d12_layout_rules_alloc_layout），描述里留着这个取值，按它回答会与图像
    * 实际的交错图案不符。 */
   if (d3d12_texture_is_feedback(resource))
      info->Layout = resource->desc.Layout;
   else
      info->Layout = resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR
                        ? D3D12DDI_TL_ROW_MAJOR
                        : D3D12DDI_TL_UNDEFINED;
   plan = d3d12_texture_displayable_plan(resource);
   if (plan != NULL && plan->size > info->ResourceDataSize)
      info->ResourceDataSize =
         (plan->size + info->ResourceDataAlignment - 1) /
         info->ResourceDataAlignment * info->ResourceDataAlignment;

   d3d12_log_verbose("pfnCheckExistingResourceAllocationInfo: texture %p: "
                     "format %u, %llux%ux%u, mips %u (layout category 0x%x) "
                     "-> size=%llu, alignment=%u, Layout=%u",
                     (const void *)resource, (unsigned)resource->texture.format,
                     (unsigned long long)resource->desc.Width,
                     (unsigned)resource->desc.Height,
                     (unsigned)resource->desc.DepthOrArraySize,
                     (unsigned)resource->desc.MipLevels,
                     resource->texture.layout,
                     (unsigned long long)info->ResourceDataSize,
                     info->ResourceDataAlignment, (unsigned)info->Layout);
}

/* 诊断的扫描上限：在写合并映射上逐字节读较慢，只读子资源的前 16 MiB。 */
#define D3D12_TEXTURE_CPU_VIEW_MAX_BYTES ((uint64_t)16 * 1024 * 1024)

/* 把一行开头的 8 个字节写成十六进制，不足 8 个时写已有的。 */
static void
d3d12_texture_hex8(const unsigned char *p, uint64_t avail, char out[25])
{
   static const char digits[] = "0123456789abcdef";
   unsigned n = avail < 8 ? (unsigned)avail : 8;
   unsigned i;

   for (i = 0; i < n; i++) {
      out[i * 3] = digits[p[i] >> 4];
      out[i * 3 + 1] = digits[p[i] & 0xf];
      out[i * 3 + 2] = i + 1 < n ? ' ' : '\0';
   }
   if (n == 0)
      out[0] = '\0';
}

/* 诊断（详细开关打开时才做，缺省不做）：运行时的 WriteToSubresource 与
 * ReadFromSubresource 各先查一次子资源信息，再按映射指针读写。这里按同一套
 * 参数从驱动一侧看这块内存：子资源号与它的平面、mip、层，映射指针、资源在
 * 堆里的偏移、子资源偏移与三者相加的地址，行距与片距，扫描字节里非零的个数，
 * 以及第 0 行、第 1 行与末行开头 8 个字节（三维的子资源含全部片，末行是最后
 * 一片的末行）。写之前那一次看到的是旧内容，读之前那一次看到的是运行时刚写进去的
 * 内容；与应用写入的图样对照即可判定写入有没有落到驱动交代的地址。只看
 * 线性布局（其余布局不交行距）；堆没有映射时写一行说明。 */
static void
d3d12_texture_log_cpu_view(const struct d3d12_resource *resource,
                           UINT subresource, unsigned plane, unsigned mip,
                           unsigned layer,
                           const struct d3d12_texture_subresource_info *sub)
{
   const unsigned char *base;
   uint64_t bytes, nonzero = 0, i, rows, last;
   char row0[25] = "", row1[25] = "", rowl[25] = "";
   void *map;

   if (!d3d12_log_verbose_enabled() ||
       resource->texture.layout != D3D12_IMAGE_LAYOUT_LINEAR)
      return;

   /* 扫描在堆的映射锁里完成：持锁期间运行时不能解除映射，指针一直有效。
    * 日志在放锁之后写。 */
   map = d3d12_heap_lock_mapping(resource->heap);
   if (map == NULL) {
      d3d12_heap_unlock_mapping(resource->heap);
      d3d12_log_verbose("pfnCheckSubresourceInfo: CPU view of texture %p "
                        "Subresource=%u (plane=%u, mip=%u, layer=%u): heap %p "
                        "is not mapped, nothing is read",
                        (const void *)resource, (unsigned)subresource, plane,
                        mip, layer, (void *)resource->heap);
      return;
   }
   if (sub->offset > resource->size) {
      d3d12_heap_unlock_mapping(resource->heap);
      return;
   }

   bytes = sub->size;
   if (bytes > resource->size - sub->offset)
      bytes = resource->size - sub->offset;
   if (bytes > D3D12_TEXTURE_CPU_VIEW_MAX_BYTES)
      bytes = D3D12_TEXTURE_CPU_VIEW_MAX_BYTES;
   base = (const unsigned char *)map + resource->offset + sub->offset;
   for (i = 0; i < bytes; i++)
      nonzero += base[i] != 0;

   rows = sub->row_pitch != 0 ? bytes / sub->row_pitch : 0;
   last = rows != 0 ? rows - 1 : 0;
   if (rows > 0)
      d3d12_texture_hex8(base, sub->row_pitch, row0);
   if (rows > 1)
      d3d12_texture_hex8(base + sub->row_pitch, sub->row_pitch, row1);
   if (rows > 2)
      d3d12_texture_hex8(base + last * sub->row_pitch, sub->row_pitch, rowl);
   d3d12_heap_unlock_mapping(resource->heap);

   d3d12_log_verbose("pfnCheckSubresourceInfo: CPU view of texture %p "
                     "Subresource=%u (plane=%u, mip=%u, layer=%u): heap CPU "
                     "pointer %p + texture offset %llu + subresource offset "
                     "%llu = %p, row stride %llu, depth stride %llu, %llu "
                     "bytes scanned, %llu nonzero; row 0: [%s], row 1: [%s], "
                     "row %llu: [%s]",
                     (const void *)resource, (unsigned)subresource, plane, mip,
                     layer, map, (unsigned long long)resource->offset,
                     (unsigned long long)sub->offset, (const void *)base,
                     (unsigned long long)sub->row_pitch,
                     (unsigned long long)sub->depth_pitch,
                     (unsigned long long)bytes,
                     (unsigned long long)nonzero, row0, row1,
                     (unsigned long long)last, rowl);
}

/* 子资源下标到后端子资源信息，子资源信息与 AFBC 头部区间两个查询共用：下标
 * 须在子资源个数之内，拆成平面、mip 与层（d3d12_layout_rules_subresource_split），
 * 再经后端查询这一子资源。资源已建出由调用方核对。
 *
 * 失败时写一行原因并回假：下标越界写下标与个数，后端缺席写下标，查询失败写
 * 平面、mip、层与 HRESULT。entry 是日志行开头的入口名，outcome 是这一失败的
 * 结局（各调用方的写法）；去重按调用方的函数名 func 区分，两个查询的同类原因
 * 各写一次。 */
static bool
d3d12_texture_subresource_lookup(struct d3d12_device *dev,
                                 const struct d3d12_resource *resource,
                                 UINT subresource, const char *func,
                                 const char *entry, const char *outcome,
                                 unsigned *plane, unsigned *mip,
                                 unsigned *layer,
                                 struct d3d12_texture_subresource_info *sub)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc = &resource->desc;
   HRESULT hr;

   if ((uint64_t)subresource >= resource->texture.subresource_count) {
      d3d12_log_once(func, "subresource out of range",
                     "%s: texture %p: Subresource=%u (the texture has %llu "
                     "subresources), %s",
                     entry, (const void *)resource, (unsigned)subresource,
                     (unsigned long long)resource->texture.subresource_count,
                     outcome);
      return false;
   }
   d3d12_layout_rules_subresource_split(
      subresource, d3d12_texture_rules_mip_levels(desc),
      d3d12_texture_rules_layer_count(desc), mip, layer, plane);

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->image_subresource == NULL) {
      d3d12_log_once(func, "no image subresource backend",
                     "%s: this build has no image subresource backend, texture "
                     "%p, Subresource=%u, %s",
                     entry, (const void *)resource, (unsigned)subresource,
                     outcome);
      return false;
   }
   hr = dev->backend->image_subresource(dev, resource->texture.image, *plane,
                                        *mip, *layer, sub);
   if (FAILED(hr)) {
      d3d12_log_once(func, "image subresource failed",
                     "%s: querying the layout of texture %p failed: "
                     "Subresource=%u (plane=%u, mip=%u, layer=%u), HRESULT "
                     "0x%08x, %s",
                     entry, (const void *)resource, (unsigned)subresource,
                     *plane, *mip, *layer, (unsigned)hr, outcome);
      return false;
   }
   return true;
}

void
d3d12_texture_check_subresource_info(struct d3d12_device *dev,
                                     const struct d3d12_resource *resource,
                                     UINT subresource,
                                     D3D12DDI_SUBRESOURCE_INFO *info)
{
   struct d3d12_texture_subresource_info sub;
   unsigned mip;
   unsigned layer;
   unsigned plane;

   if (info == NULL) {
      D3D12_LOG_ONCE("null subresource info",
                     "pfnCheckSubresourceInfo: invalid argument: pInfo is "
                     "NULL, no subresource info is written");
      return;
   }
   memset(info, 0, sizeof(*info));

   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("texture not created",
                     "pfnCheckSubresourceInfo: resource %p is not a created "
                     "texture (image is NULL), Subresource=%u, subresource "
                     "info is written as 0",
                     (const void *)resource, (unsigned)subresource);
      return;
   }
   if (!d3d12_texture_subresource_lookup(dev, resource, subresource, __func__,
                                         "pfnCheckSubresourceInfo",
                                         "subresource info is written as 0",
                                         &plane, &mip, &layer, &sub))
      return;

   /* 线性布局的子资源信息就是 CPU 读写的全部参数；u-interleaved 与 AFBC 的交错
    * 图案无法用行距与片距表达，只交出偏移，两个步长写 0。 */
   info->Offset = sub.offset;
   if (resource->texture.layout == D3D12_IMAGE_LAYOUT_LINEAR) {
      info->RowStride = sub.row_pitch;
      info->DepthStride = sub.depth_pitch;
   }

   d3d12_log_verbose("pfnCheckSubresourceInfo: texture %p: Subresource=%u "
                     "(plane=%u, mip=%u, layer=%u), layout=%s -> offset=%llu, "
                     "row stride=%llu, depth stride=%llu",
                     (const void *)resource, (unsigned)subresource, plane, mip,
                     layer,
                     d3d12_texture_layout_name(resource->texture.layout),
                     (unsigned long long)info->Offset,
                     (unsigned long long)info->RowStride,
                     (unsigned long long)info->DepthStride);
   d3d12_texture_log_cpu_view(resource, subresource, plane, mip, layer, &sub);
}

/* ---- AFBC 头部区间的只读查询 ---------------------------------------------- */

/* 两个 AFBC 头部查询共用的布局、子资源与首段区间核对。func 区分调用方的日志键，
 * entry 与 outcome 保留各自的行首和结局；首段不合口径时不写任何输出。 */
static bool
d3d12_texture_afbc_header_lookup(
   struct d3d12_device *dev, const struct d3d12_resource *resource,
   UINT subresource, const char *func, const char *entry, const char *outcome,
   struct d3d12_texture_subresource_info *sub, unsigned *plane, unsigned *mip,
   unsigned *layer)
{
   /* 只有 AFBC 布局的子资源有头部；其余布局的旧内存不被当作头部解释，直接回答
    * 没有，不调后端。 */
   if (resource->texture.layout != D3D12_IMAGE_LAYOUT_AFBC)
      return false;

   if (!d3d12_texture_subresource_lookup(dev, resource, subresource, func, entry,
                                         outcome, plane, mip, layer, sub))
      return false;
   if (sub->afbc_header_size == 0) {
      /* PanVK 只在 AFBC 时交回非零的头部区间；零表示这个子资源没有头部。 */
      return false;
   }

   /* 区间落在子资源之内才交出：头部从子资源起点开始，字节数小于整个子资源，
    * 子资源不越过图像的分配大小。后续按这段区间清零时，写不出资源以外。 */
   if (sub->afbc_header_offset != sub->offset ||
       sub->afbc_header_size >= sub->size || sub->offset > resource->size ||
       sub->size > resource->size - sub->offset) {
      d3d12_log_once(func, "afbc header range",
                     "%s: texture %p, Subresource=%u: the backend returned "
                     "header offset=%llu and size=%llu for subresource "
                     "offset=%llu and size=%llu (image allocation size=%llu), "
                     "%s",
                     entry, (const void *)resource, (unsigned)subresource,
                     (unsigned long long)sub->afbc_header_offset,
                     (unsigned long long)sub->afbc_header_size,
                     (unsigned long long)sub->offset,
                     (unsigned long long)sub->size,
                     (unsigned long long)resource->size, outcome);
      return false;
   }
   return true;
}

bool
d3d12_texture_afbc_header_range(struct d3d12_device *dev,
                                const struct d3d12_resource *resource,
                                UINT subresource, uint64_t *out_offset,
                                uint64_t *out_size)
{
   struct d3d12_texture_subresource_info sub;
   unsigned mip;
   unsigned layer;
   unsigned plane;

   if (out_offset == NULL || out_size == NULL) {
      D3D12_LOG_ONCE("null afbc header output",
                     "d3d12_texture_afbc_header_range: invalid argument: "
                     "out_offset=%p, out_size=%p, no header range is written",
                     (void *)out_offset, (void *)out_size);
      return false;
   }
   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("texture not created",
                     "d3d12_texture_afbc_header_range: resource %p is not a "
                     "created texture (image is NULL), Subresource=%u, no "
                     "header range is written",
                     (const void *)resource, (unsigned)subresource);
      return false;
   }

   if (!d3d12_texture_afbc_header_lookup(
          dev, resource, subresource, __func__,
          "d3d12_texture_afbc_header_range", "no header range is written",
          &sub, &plane, &mip, &layer))
      return false;

   *out_offset = sub.afbc_header_offset;
   *out_size = sub.afbc_header_size;
   d3d12_log_verbose("d3d12_texture_afbc_header_range: texture %p: "
                     "Subresource=%u (plane=%u, mip=%u, layer=%u) -> "
                     "offset=%llu, size=%llu",
                     (const void *)resource, (unsigned)subresource, plane, mip,
                     layer, (unsigned long long)*out_offset,
                     (unsigned long long)*out_size);
   return true;
}

/* 三维纹理的一个子资源按 Z 片有多段头部。首段由上面的区间查询交出，这里交出
 * 段数与片距；二维与数组只有一段。最后一段仍须落在子资源之内。 */
bool
d3d12_texture_afbc_header_slices(struct d3d12_device *dev,
                                 const struct d3d12_resource *resource,
                                 UINT subresource, unsigned *out_count,
                                 uint64_t *out_stride)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   struct d3d12_texture_subresource_info sub;
   unsigned mip;
   unsigned layer;
   unsigned plane;
   unsigned count;
   uint64_t stride;

   if (out_count == NULL || out_stride == NULL) {
      D3D12_LOG_ONCE("null afbc slices output",
                     "d3d12_texture_afbc_header_slices: invalid argument: "
                     "out_count=%p, out_stride=%p, no slice count is written",
                     (void *)out_count, (void *)out_stride);
      return false;
   }
   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("texture not created",
                     "d3d12_texture_afbc_header_slices: resource %p is not a "
                     "created texture (image is NULL), Subresource=%u, no slice "
                     "count is written",
                     (const void *)resource, (unsigned)subresource);
      return false;
   }
   if (!d3d12_texture_afbc_header_lookup(
          dev, resource, subresource, __func__,
          "d3d12_texture_afbc_header_slices", "no slice count is written",
          &sub, &plane, &mip, &layer))
      return false;

   desc = &resource->desc;
   if (desc->ResourceType != D3D12DDI_RT_TEXTURE3D) {
      count = 1;
      stride = 0;
   } else {
      uint64_t depth = mip < 64 ? (uint64_t)desc->DepthOrArraySize >> mip : 0;
      uint64_t available = sub.offset + sub.size - sub.afbc_header_offset -
                           sub.afbc_header_size;

      count = (unsigned)(depth != 0 ? depth : 1);
      stride = sub.depth_pitch;
      /* 先限制乘法不回绕，再比较最后一段之后的剩余空间。首段合法性已由共用
       * 助手核对，因此 available 的两次减法都不会下溢。 */
      if (count > 1 &&
          (stride > UINT64_MAX / (count - 1) ||
           stride * (count - 1) > available)) {
         D3D12_LOG_ONCE("afbc slices past subresource",
                        "d3d12_texture_afbc_header_slices: texture %p, "
                        "Subresource=%u: %u slices of %llu bytes at offset=%llu "
                        "with stride=%llu end past the subresource (offset=%llu, "
                        "size=%llu), no slice count is written",
                        (const void *)resource, (unsigned)subresource, count,
                        (unsigned long long)sub.afbc_header_size,
                        (unsigned long long)sub.afbc_header_offset,
                        (unsigned long long)stride,
                        (unsigned long long)sub.offset,
                        (unsigned long long)sub.size);
         return false;
      }
   }

   *out_count = count;
   *out_stride = stride;
   d3d12_log_verbose("d3d12_texture_afbc_header_slices: texture %p: "
                     "Subresource=%u (plane=%u, mip=%u, layer=%u) -> count=%u, "
                     "stride=%llu",
                     (const void *)resource, (unsigned)subresource, plane, mip,
                     layer, count, (unsigned long long)stride);
   return true;
}
