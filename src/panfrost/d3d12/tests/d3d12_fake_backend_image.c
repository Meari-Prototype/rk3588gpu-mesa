/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假后端的图像族：纹理四项与视频图像、"能否用显式修饰符"一项、格式能力、
 * 图形能力、着色器能力、适配器硬件事实与视图两项（主表的 11 项装本文件导出的
 * 函数），本族的状态、访问器与 reset。
 *
 * 从 d3d12_fake_backend.c 按原次序搬出；判据与用具见 d3d12_fake_backend.h，各族 .c
 * 之间的接口见 d3d12_fake_backend_priv.h。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_backend.h"
#include "d3d12_fake_backend_priv.h"

#include "d3d12_caps_rules.h"
#include "d3d12_device.h"
#include "d3d12_layout_rules.h"

#include "../lib/kmod/pan_wddm_shared_desc.h"

#include "util/format/u_format.h"

#include <stdint.h>
#include <string.h>
#include <windows.h>

/* 纹理一节的记录与交回的取值。查询的两项可由用例换掉，其余取头文件的常量。 */
static struct d3d12_fake_backend_image_call
   image_calls[D3D12_FAKE_BACKEND_IMAGE_CALLS];
static int image_call_count;
static uint64_t image_query_size = D3D12_FAKE_BACKEND_IMAGE_SIZE;
static uint64_t image_query_alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT;
static uint32_t image_query_layout = D3D12_FAKE_BACKEND_IMAGE_LAYOUT;
static uint32_t image_query_plane_count = D3D12_FAKE_BACKEND_IMAGE_PLANES;
static uint64_t image_query_modifier = D3D12_FAKE_BACKEND_IMAGE_MODIFIER;
/* 为真时修饰符按格式选（压缩、深度模板与缺省各一档）；显式换上后置假，
 * 交回的原样是用例给的那一个。 */
static bool image_query_modifier_auto = true;
static bool image_query_layout_match = D3D12_FAKE_BACKEND_IMAGE_LAYOUT_MATCH;
static HRESULT fail_image_create_hr = S_OK;
/* 只让布局掩码等于它的那次查询失败；0 表示不注入。 */
static uint32_t fail_image_query_mask;
static HRESULT fail_image_query_hr = S_OK;

/* "能否用显式修饰符"一项的记录与回答。forced 为 -1 时按条件回答，0 或 1 时强制
 * 回答（forced_reason 为不能用时的原因串，只存指针）。 */
static struct d3d12_fake_backend_explicit_call
   explicit_calls[D3D12_FAKE_BACKEND_EXPLICIT_CALLS];
static int explicit_call_count;
static int explicit_usable_forced = -1;
static const char *explicit_usable_forced_reason;

/* 修饰符的三个取值（与 pan_wddm_shared_desc.h 的常量相同）与 AFBC 的 vendor/type
 * 位（与 pan_format.h 的 drm_is_afbc 相同：高 4 位是 ARM 的 0x08，AFBC 的类型位为
 * 0，因此 (modifier >> 52) == 0x08 << 4）。 */
#define D3D12_FAKE_MOD_LINEAR 0ull
#define D3D12_FAKE_MOD_U_INTERLEAVED 0x0810000000000001ull
#define D3D12_FAKE_IS_AFBC(modifier) (((modifier) >> 52) == (0x08ull << 4))

/* 格式能力一项的记录与交回的四组量。四组量可由用例换掉，其余取头文件的常量。 */
static struct d3d12_fake_backend_format_call
   format_calls[D3D12_FAKE_BACKEND_FORMAT_CALLS];
static int format_call_count;
static uint64_t format_optimal = D3D12_FAKE_BACKEND_FORMAT_OPTIMAL;
static uint64_t format_linear = D3D12_FAKE_BACKEND_FORMAT_LINEAR;
static uint64_t format_buffer = D3D12_FAKE_BACKEND_FORMAT_BUFFER;
static uint32_t format_samples = D3D12_FAKE_BACKEND_FORMAT_SAMPLES;
/* 用例给的按 pipe 格式改写特性的函数（为空时不改写），与还要失败的查询次数。 */
static d3d12_fake_backend_format_fn format_fn;
static int format_fail_skip;
static int format_fail_left;

/* 图形能力一项交回的取值，可由用例换掉；缺省见 fake_gfx_caps_default。 */
static struct d3d12_gfx_caps gfx_caps_value;
static bool gfx_caps_value_set;
/* 为真时把几何段与多视口五项换成"不支持"，见
 * d3d12_fake_backend_set_gfx_caps_no_geometry。 */
static bool gfx_caps_no_geometry;

/* 着色器能力一项交回的取值与失败注入，可由用例换掉；缺省见
 * fake_shader_caps_default。 */
static struct d3d12_shader_caps shader_caps_value;
static bool shader_caps_value_set;
static bool fail_shader_caps;

/* 适配器硬件事实一项交回的取值，可由用例换掉；缺省见 fake_adapter_hw_default。 */
static struct d3d12_caps_adapter_hw adapter_hw_value;
static bool adapter_hw_value_set;

/* 视图两项的记录与交回的取值。建视图交回哨兵视图与两份按位置递增的描述。 */
static struct d3d12_fake_backend_view_call
   view_calls[D3D12_FAKE_BACKEND_VIEW_CALLS];
static int view_call_count;
static HRESULT fail_image_view_create_hr = S_OK;

/* 建立交回的哨兵图像与哨兵视图。用例据此判断前端存下、传回的是不是后端交回的
 * 那一个。 */
static char fake_image_object;
static char fake_view_object;

/* ---- 纹理四项 -------------------------------------------------------------- */

static struct d3d12_fake_backend_image_call *
fake_image_record(const char *name)
{
   struct d3d12_fake_backend_image_call *rec = NULL;

   if (image_call_count < D3D12_FAKE_BACKEND_IMAGE_CALLS) {
      rec = &image_calls[image_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   image_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 把建图像参数逐项记进记录。参数为空时什么也不记。可转换格式表只存指针：
 * 表由调用方交给入口，记录不解引用它。 */
static void
fake_image_record_params(struct d3d12_fake_backend_image_call *rec,
                         const struct d3d12_image_params *params)
{
   if (rec == NULL || params == NULL)
      return;

   rec->type = (uint32_t)params->type;
   rec->format = (uint32_t)params->format;
   rec->width = params->width;
   rec->height = params->height;
   rec->depth_or_layers = params->depth_or_layers;
   rec->mip_levels = params->mip_levels;
   rec->sample_count = params->sample_count;
   rec->usage = params->usage;
   rec->create_flags = params->create_flags;
   rec->layout_mask = params->layout_mask;
   rec->modifier = params->modifier;
   rec->castable_formats = params->castable_formats;
   rec->castable_format_count = params->castable_format_count;
}

/* 查询交回的修饰符：用例显式换上时原样交回；缺省按格式取 PanVK 实际会选的
 * 那一个——PanVK 在 PAN_SUPPORTED_MODIFIERS 的次序里取第一个
 * panvk_image_can_use_mod 与各布局的 test_props 都接受的修饰符。压缩格式在
 * AFBC 里没有内部格式，落到 16x16 交错；深度模板按多平面 AFBC 建，而深度模
 * 板的绑定要求修饰符不带 split、宽块与 YTR，表中第一个合用的是
 * 16x16 SPARSE；其余格式交缺省的 0x92（AFBC 32x8 YTR CBR）。显式修饰符掩码
 * 按调用方给的修饰符建（PanVK 的 VkImageDrmFormatModifierExplicitCreateInfoEXT
 * 路线），交回的就是它。 */
static uint64_t
fake_image_modifier_for(const struct d3d12_image_params *params)
{
   const enum pipe_format format = params->format;

   if (!image_query_modifier_auto)
      return image_query_modifier;
   if (params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER)
      return params->modifier;
   if (util_format_is_compressed(format))
      return D3D12_FAKE_BACKEND_IMAGE_MODIFIER_COMPRESSED;
   /* 深度模板按去 AFBC 掩码（修饰符列表只有 16x16 交错与线性）建时，PanVK 按
    * 修饰符名单的次序先选 16x16 交错（panvk_image_get_mod_from_list）。 */
   if (util_format_is_depth_or_stencil(format))
      return params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_NO_AFBC
                ? D3D12_FAKE_MOD_U_INTERLEAVED
                : D3D12_FAKE_BACKEND_IMAGE_MODIFIER_DS;
   return image_query_modifier;
}

HRESULT
d3d12_fake_image_query(struct d3d12_device *dev,
                       const struct d3d12_image_params *params,
                       struct d3d12_texture_info *out_info)
{
   struct d3d12_fake_backend_image_call *rec =
      fake_image_record("image:query");

   (void)dev;
   fake_image_record_params(rec, params);
   if (params == NULL || out_info == NULL)
      return E_FAIL;
   /* 用例注入的失败只落在指定的布局掩码上：显式修饰符掩码一处，计划那一次
    * （普通掩码）仍然交回。 */
   if (fail_image_query_mask != 0 &&
       params->layout_mask == fail_image_query_mask)
      return fail_image_query_hr;
   /* 与 PanVK 一致：线性 tiling 只回答 1 采样（panvk_physical_device.c 的图像
    * 格式能力），仅线性掩码的多重采样图像无法创建，查询返回 E_FAIL。 */
   if (params->layout_mask == D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY &&
       params->sample_count > 1)
      return E_FAIL;

   *out_info = (struct d3d12_texture_info){
      .size = image_query_size,
      .alignment = image_query_alignment,
      .layout = image_query_layout,
      .plane_count = image_query_plane_count,
      .modifier = fake_image_modifier_for(params),
      .shared_layout_match = image_query_layout_match,
      .shared_layout_diff = image_query_layout_match ? NULL : "data size",
   };
   if (rec != NULL) {
      rec->out_modifier = out_info->modifier;
      rec->shared_layout_match = out_info->shared_layout_match;
      rec->shared_layout_diff = out_info->shared_layout_diff;
   }
   return S_OK;
}

/* "能否用显式修饰符"一项的条件回答。条件照 PanVK 一侧
 * panvk_d3d12_image.c 的 panvk_d3d12_image_explicit_unusable 与它调用的
 * panvk_d3d12_image_afbc_unusable 里前端看得见的字段（出处：同文件的显式修饰符
 * 形状核对与 AFBC 资格核对）：
 *   - 图像二维、单采样、不是深度模板；
 *   - 修饰符是线性、AFBC 或 16x16 交错；
 *   - AFBC 不能带存储用途；
 *   - 16x16 交错不收多平面格式，也不收带块文本视图兼容位的图像。
 * 假后端不建模的部分：AFBC 的格式集合与架构条件、GPU 是否报告 AFBC 都要读物理
 * 设备的事实，假后端没有物理设备；多层显式布局的层距只在显式线性带行距时适用，
 * 本项按行距 0（只含一项的修饰符列表）调用，与建图像时同一装法。原因串与 PanVK
 * 的相同，调用方只写一次。 */
static const char *
fake_image_explicit_unusable(const struct d3d12_image_params *params)
{
   if (params->type != D3D12DDI_RT_TEXTURE2D)
      return "an explicitly modified image is 2D";
   if (params->sample_count != 1u)
      return "an explicitly modified image is single-sampled";
   if (util_format_is_depth_or_stencil(params->format))
      return "an explicitly modified image has a color format";

   /* 与 PanVK 的同名判定一样查可共享布局表（AFBC 只收 0x51）。 */
   if (pan_wddm_shared_mod_find(params->modifier) == NULL)
      return "the modifier is not in the shareable layout table";

   if (D3D12_FAKE_IS_AFBC(params->modifier) &&
       (params->usage & D3D12_IMAGE_USAGE_STORAGE) != 0)
      return "a storage image cannot use AFBC";

   if (params->modifier == D3D12_FAKE_MOD_U_INTERLEAVED) {
      if (util_format_get_num_planes(params->format) > 1)
         return "a multiplanar format cannot use the 16x16 block u-interleaved "
                "modifier";
      if ((params->create_flags &
           D3D12_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE) != 0)
         return "a block-texel-view-compatible image cannot use the 16x16 "
                "block u-interleaved modifier";
   }

   return NULL;
}

bool
d3d12_fake_image_explicit_usable(struct d3d12_device *dev,
                                 const struct d3d12_image_params *params,
                                 const char **out_reason)
{
   struct d3d12_fake_backend_explicit_call *rec = NULL;
   const char *reason = NULL;

   (void)dev;
   if (explicit_call_count < D3D12_FAKE_BACKEND_EXPLICIT_CALLS)
      rec = &explicit_calls[explicit_call_count];
   explicit_call_count++;
   if (rec != NULL) {
      memset(rec, 0, sizeof(*rec));
      rec->name = "image:explicit";
      if (params != NULL) {
         rec->type = (uint32_t)params->type;
         rec->format = (uint32_t)params->format;
         rec->width = params->width;
         rec->height = params->height;
         rec->depth_or_layers = params->depth_or_layers;
         rec->mip_levels = params->mip_levels;
         rec->sample_count = params->sample_count;
         rec->layout_mask = params->layout_mask;
         rec->modifier = params->modifier;
      }
   }

   if (out_reason != NULL)
      *out_reason = NULL;
   if (params == NULL || out_reason == NULL)
      return false;

   if (explicit_usable_forced >= 0) {
      if (explicit_usable_forced == 0)
         reason = explicit_usable_forced_reason != NULL
                     ? explicit_usable_forced_reason
                     : "the fake backend rejects the explicit modifier";
   } else {
      reason = fake_image_explicit_unusable(params);
   }

   if (rec != NULL) {
      rec->usable = reason == NULL;
      rec->reason = reason;
   }
   if (reason != NULL) {
      *out_reason = reason;
      return false;
   }
   return true;
}

HRESULT
d3d12_fake_image_create(struct d3d12_device *dev,
                        const struct d3d12_image_params *params, void *memory,
                        uint64_t offset, void **out_image,
                        uint64_t *out_address)
{
   struct d3d12_fake_backend_image_call *rec =
      fake_image_record("image:create");

   (void)dev;
   fake_image_record_params(rec, params);
   if (rec != NULL) {
      rec->memory = memory;
      rec->offset = offset;
   }
   if (params == NULL || memory == NULL || out_image == NULL ||
       out_address == NULL)
      return E_FAIL;
   if (fail_image_create_hr != S_OK) {
      if (rec != NULL)
         rec->handle = NULL;
      return fail_image_create_hr;
   }

   *out_image = &fake_image_object;
   *out_address = D3D12_FAKE_BACKEND_IMAGE_ADDRESS_BASE + offset;
   if (rec != NULL) {
      rec->handle = *out_image;
      rec->address = *out_address;
   }
   return S_OK;
}

void
d3d12_fake_image_destroy(struct d3d12_device *dev, void *image)
{
   struct d3d12_fake_backend_image_call *rec =
      fake_image_record("image:destroy");

   (void)dev;
   if (rec != NULL)
      rec->handle = image;
}

HRESULT
d3d12_fake_image_subresource(struct d3d12_device *dev, void *image,
                             unsigned plane, unsigned mip_level,
                             unsigned array_layer,
                             struct d3d12_texture_subresource_info *out_info)
{
   struct d3d12_fake_backend_image_call *rec =
      fake_image_record("image:subresource");

   (void)dev;
   if (rec != NULL) {
      rec->handle = image;
      rec->plane = plane;
      rec->mip_level = mip_level;
      rec->array_layer = array_layer;
   }
   if (image == NULL || out_info == NULL)
      return E_FAIL;

   *out_info = (struct d3d12_texture_subresource_info){
      .offset = D3D12_FAKE_BACKEND_IMAGE_SUB_OFFSET,
      .size = D3D12_FAKE_BACKEND_IMAGE_SUB_SIZE,
      .row_pitch = D3D12_FAKE_BACKEND_IMAGE_SUB_ROW_PITCH,
      .depth_pitch = D3D12_FAKE_BACKEND_IMAGE_SUB_DEPTH_PITCH,
      .array_pitch = D3D12_FAKE_BACKEND_IMAGE_SUB_ARRAY_PITCH,
      .afbc_header_offset = 0,
      .afbc_header_size = 0,
   };
   return S_OK;
}

/* 最近一次按视频路线建立的图像的建图像参数，子资源一项按它回答。 */
static struct d3d12_image_params video_image_params;

/* 一个平面在一层里的字节数：行距 × 平面高度，色度平面是半高。 */
static uint64_t
video_image_plane_bytes(const struct d3d12_image_params *params, unsigned plane)
{
   const uint64_t rows = plane == 0 ? params->height : params->height / 2u;

   return params->row_pitch * rows;
}

static HRESULT
fake_video_image_query(struct d3d12_device *dev,
                       const struct d3d12_image_params *params,
                       struct d3d12_texture_info *out_info)
{
   HRESULT hr = d3d12_fake_image_query(dev, params, out_info);
   uint64_t size = 0;

   if (FAILED(hr))
      return hr;
   for (unsigned plane = 0; plane < params->plane_count; plane++) {
      const uint64_t end =
         params->plane_offset[plane] +
         (uint64_t)(params->depth_or_layers - 1u) * params->array_pitch +
         video_image_plane_bytes(params, plane);

      if (end > size)
         size = end;
   }
   *out_info = (struct d3d12_texture_info){
      .size = size,
      .alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT,
      .layout = D3D12_IMAGE_LAYOUT_LINEAR,
      .plane_count = params->plane_count,
   };
   return S_OK;
}

static HRESULT
fake_video_image_create(struct d3d12_device *dev,
                        const struct d3d12_image_params *params, void *memory,
                        uint64_t offset, void **out_image,
                        uint64_t *out_address)
{
   HRESULT hr = d3d12_fake_image_create(dev, params, memory, offset, out_image,
                                        out_address);

   if (SUCCEEDED(hr))
      video_image_params = *params;
   return hr;
}

static HRESULT
fake_video_image_subresource(struct d3d12_device *dev, void *image,
                             unsigned plane, unsigned mip_level,
                             unsigned array_layer,
                             struct d3d12_texture_subresource_info *out_info)
{
   const struct d3d12_image_params *params = &video_image_params;
   HRESULT hr = d3d12_fake_image_subresource(dev, image, plane, mip_level,
                                             array_layer, out_info);

   if (FAILED(hr))
      return hr;
   if (plane >= params->plane_count)
      return E_FAIL;
   *out_info = (struct d3d12_texture_subresource_info){
      .offset = params->plane_offset[plane] +
                (uint64_t)array_layer * params->array_pitch,
      .size = video_image_plane_bytes(params, plane),
      .row_pitch = params->row_pitch,
      .depth_pitch = video_image_plane_bytes(params, plane),
      .array_pitch = params->array_pitch,
   };
   return S_OK;
}

void
d3d12_fake_backend_video_images(struct d3d12_device_backend *table)
{
   memset(&video_image_params, 0, sizeof(video_image_params));
   table->image_query = fake_video_image_query;
   table->image_create = fake_video_image_create;
   table->image_subresource = fake_video_image_subresource;
}

/* 格式能力一项：记下被问的 pipe 格式，交回固定的四组量。 */
HRESULT
d3d12_fake_format_features(struct d3d12_device *dev, uint32_t pipe_format,
                           struct d3d12_format_features *out_info)
{
   struct d3d12_fake_backend_format_call *rec = NULL;

   if (format_call_count < D3D12_FAKE_BACKEND_FORMAT_CALLS) {
      rec = &format_calls[format_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = "format:features";
      rec->pipe_format = pipe_format;
   }
   format_call_count++;
   d3d12_fake_record("format:features");

   (void)dev;
   if (out_info == NULL)
      return E_FAIL;
   if (format_fail_skip > 0) {
      format_fail_skip--;
   } else if (format_fail_left > 0) {
      format_fail_left--;
      return E_FAIL;
   }

   *out_info = (struct d3d12_format_features){
      .optimal_tiling = format_optimal,
      .linear_tiling = format_linear,
      .buffer = format_buffer,
      .sample_counts = format_samples,
   };
   if (format_fn != NULL)
      format_fn(pipe_format, out_info);

   if (rec != NULL) {
      rec->optimal_tiling = out_info->optimal_tiling;
      rec->linear_tiling = out_info->linear_tiling;
      rec->buffer = out_info->buffer;
      rec->sample_counts = out_info->sample_counts;
   }
   return S_OK;
}

/* 图形能力的缺省值：取 PanVK 在 v10、几何着色器开关打开时启用的一组
 * （panvk_vX_physical_device.c 报告、panvk_d3d12_device.c 按名单启用）：线框、
 * 深度钳制与裁剪、逻辑运算、独立混合、双源、矩形与 Bresenham 线、宽线与
 * maintenance8 都有，平滑线没有；几何段与多视口都有，视口个数上限 16
 * （D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE），几何段要的两项
 * 输出能力（ShaderViewportIndex、ShaderLayer）也有；细分启用，每补丁控制点数
 * 上限 32、细分代数上限 64（PanVK 在 v10 报的两个上限）；顶点输入 32 个绑定与 32 个
 * 属性（v10 起），步长上限 65535（MESA_VK_MAX_VERTEX_BINDING_STRIDE），divisor
 * 上限 UINT32_MAX，divisor 0 可用。变换反馈取 PanVK 在 v10 的报告
 * （VK-GTS-XFB 的能力与限制）：两项特性启用、三项能力位为真、四个流与四个缓冲、
 * 缓冲大小上限 UINT32_MAX、每流数据 2048 字节、每缓冲数据 512 字节、步长 2048。 */
static struct d3d12_gfx_caps
fake_gfx_caps_default(void)
{
   return (struct d3d12_gfx_caps){
      .fill_mode_non_solid = true,
      .depth_clamp = true,
      .depth_clip_enable = true,
      .logic_op = true,
      .independent_blend = true,
      .dual_src_blend = true,
      .rectangular_lines = true,
      .bresenham_lines = true,
      .smooth_lines = false,
      .wide_lines = true,
      .maintenance8 = true,
      .fragment_shader_barycentric = true,
      .geometry_shader = true,
      .multi_viewport = true,
      .max_viewports = 16u,
      .shader_output_viewport_index = true,
      .shader_output_layer = true,
      /* 多视图：与内部设备在 v10 上的回答一致（multiview 启用、上限 8、两项带
       * 视图实例化的几何与细分特性不报）。 */
      .multiview = true,
      .max_multiview_view_count = 8u,
      .multiview_geometry_shader = false,
      .multiview_tessellation_shader = false,
      .tessellation_shader = true,
      .max_tess_patch_size = 32u,
      .max_tess_generation_level = 64u,
      .transform_feedback = true,
      .geometry_streams = true,
      .xfb_queries = true,
      .xfb_rasterization_stream_select = true,
      .xfb_streams_lines_triangles = true,
      .max_xfb_streams = 4u,
      .max_xfb_buffers = 4u,
      .max_xfb_buffer_size = 0xffffffffu,
      .max_xfb_stream_data_size = 2048u,
      .max_xfb_buffer_data_size = 512u,
      .max_xfb_buffer_data_stride = 2048u,
      .vertex_input = {
         .max_bindings = 32u,
         .max_attributes = 32u,
         .max_binding_stride = 0xffffu,
         .max_divisor = 0xffffffffu,
         .zero_divisor = true,
      },
   };
}

/* 图形能力一项：交回缺省值或用例换上的取值；要求"没有几何段与多视口"时把六项
 * 换成不支持（重心坐标靠几何链模拟，几何段关掉时一并关掉）。 */
bool
d3d12_fake_gfx_caps(struct d3d12_device *dev, struct d3d12_gfx_caps *out)
{
   (void)dev;
   if (out == NULL)
      return false;
   *out = gfx_caps_value_set ? gfx_caps_value : fake_gfx_caps_default();
   if (gfx_caps_no_geometry) {
      out->geometry_shader = false;
      out->multi_viewport = false;
      out->max_viewports = 1u;
      out->shader_output_viewport_index = false;
      out->shader_output_layer = false;
      out->fragment_shader_barycentric = false;
   }
   return true;
}

void
d3d12_fake_backend_set_gfx_caps(const struct d3d12_gfx_caps *caps)
{
   gfx_caps_value_set = caps != NULL;
   if (caps != NULL)
      gfx_caps_value = *caps;
}

void
d3d12_fake_backend_set_gfx_caps_no_geometry(bool no_geometry)
{
   gfx_caps_no_geometry = no_geometry;
}

struct d3d12_gfx_caps
d3d12_fake_backend_default_gfx_caps(void)
{
   return fake_gfx_caps_default();
}

/* 着色器能力的缺省值：判定用到的字段取按架构 10 的表值（d3d12_sm_rules.h 的
 * d3d12_sm_inputs_for_arch，即 PanVK 在 v10 上的报告），判定答到 6.8，第一个不满足
 * 的条件名是 longVector（Vulkan 驱动没有长向量，上限 4 个分量）。
 * 表里为真的两项（maximalReconvergence 与 quadControl）在内部设备上启用，与设备
 * 的实际报告一致。
 *
 * 判定与 1004 不用的几项取启用表的值：shaderInt64、两项 16 位存储（统一与存储
 * 缓冲）、两项 8 位存储、shaderSubgroupExtendedTypes、subgroupSizeControl、
 * computeFullSubgroups 与 shaderDemoteToHelperInvocation 在 v10 上都启用；
 * maintenance8 在 v10 上报告并启用。两项采样数掩码取 panvk_get_sample_counts 的
 * 起点（1 与 4 倍采样，VkSampleCountFlags 的数值原值 5），存储图像与彩色图像
 * 相同。
 * denormBehaviorIndependence 取 2（NONE，Mali 第 9 代以后 PanVK 报的值）。 */
static struct d3d12_shader_caps
fake_shader_caps_default(void)
{
   struct d3d12_sm_inputs arch;

   if (!d3d12_sm_inputs_for_arch(D3D12_ARCH_V10, &arch))
      return (struct d3d12_shader_caps){0};

   return (struct d3d12_shader_caps){
      .shader_int64 = true,
      .shader_int16 = arch.shader_int16,
      .shader_float16 = arch.shader_float16,
      .shader_int8 = arch.shader_int8,
      .storage_buffer_16bit_access = arch.storage_buffer_16bit,
      .uniform_and_storage_buffer_16bit_access = true,
      .storage_buffer_8bit_access = true,
      .uniform_and_storage_buffer_8bit_access = true,
      .shader_buffer_int64_atomics = arch.buffer_int64_atomics,
      .shader_shared_int64_atomics = arch.shared_int64_atomics,
      .scalar_block_layout = arch.scalar_block_layout,
      .uniform_buffer_standard_layout = arch.uniform_buffer_standard_layout,
      .shader_subgroup_extended_types = true,
      .subgroup_size_control = true,
      .compute_full_subgroups = true,
      .shader_integer_dot_product = arch.integer_dot_product,
      .shader_demote_to_helper_invocation = true,
      .compute_derivative_group_linear = arch.compute_derivative_linear,
      .compute_derivative_group_quads = arch.compute_derivative_quads,
      .shader_image_int64_atomics = arch.image_int64_atomics,
      .shader_maximal_reconvergence = arch.maximal_reconvergence,
      .shader_quad_control = arch.quad_control,
      .shader_storage_image_multisample = arch.storage_image_multisample,
      .shader_draw_parameters = arch.shader_draw_parameters,
      .maintenance8 = true,
      .maintenance9 = arch.maintenance9,
      .fragment_shader_barycentric = true,
      .long_vector = arch.long_vector,
      .max_vector_components = arch.max_vector_components,
      .storage_image_sample_counts = 0x5u,
      .sampled_image_color_sample_counts = 0x5u,
      .min_subgroup_size = arch.min_subgroup_size,
      .max_subgroup_size = arch.max_subgroup_size,
      .required_subgroup_size_in_compute = arch.required_subgroup_size_compute,
      .subgroup_supported_stages = arch.subgroup_stages,
      .subgroup_supported_operations = arch.subgroup_ops,
      .denorm_behavior_independence = 2,
      .shader_denorm_preserve_float32 = arch.denorm_preserve_f32,
      .shader_denorm_flush_to_zero_float32 = arch.denorm_ftz_f32,
   };
}

/* 着色器能力一项：交回缺省值或用例换上的取值；注入失败时回假且不写输出，与真的
 * 后端在逻辑设备不在时一样。 */
bool
d3d12_fake_shader_caps(struct d3d12_device *dev, struct d3d12_shader_caps *out)
{
   (void)dev;
   if (out == NULL || fail_shader_caps)
      return false;
   *out = shader_caps_value_set ? shader_caps_value : fake_shader_caps_default();
   return true;
}

void
d3d12_fake_backend_set_shader_caps(const struct d3d12_shader_caps *caps)
{
   shader_caps_value_set = caps != NULL;
   if (caps != NULL)
      shader_caps_value = *caps;
}

struct d3d12_shader_caps
d3d12_fake_backend_default_shader_caps(void)
{
   return fake_shader_caps_default();
}

void
d3d12_fake_backend_fail_shader_caps(bool fail)
{
   fail_shader_caps = fail;
}

/* 适配器硬件事实的缺省值取开发板实测：适配器私有信息带硬件事实（valid 为 1），
 * gpu_id 为 0xa8670005（架构 10），shader_present 为 0x50005，与 fake_gpu_info
 * 交回的 GPU 号相同，适配器回答与缺省能力的判定都是 6.8。 */
static struct d3d12_caps_adapter_hw
fake_adapter_hw_default(void)
{
   return (struct d3d12_caps_adapter_hw){
      .valid = 1,
      .gpu_id = 0xa8670005u,
      .shader_present = 0x50005u,
   };
}

/* 适配器硬件事实一项：交回缺省值或用例换上的取值，返回 valid 是否为真。 */
bool
d3d12_fake_adapter_hw(struct d3d12_device *dev,
                      struct d3d12_caps_adapter_hw *out)
{
   (void)dev;
   if (out == NULL)
      return false;
   *out = adapter_hw_value_set ? adapter_hw_value : fake_adapter_hw_default();
   return out->valid != 0;
}

void
d3d12_fake_backend_set_adapter_hw(const struct d3d12_caps_adapter_hw *hw)
{
   adapter_hw_value_set = hw != NULL;
   if (hw != NULL)
      adapter_hw_value = *hw;
}

/* ---- 视图两项 -------------------------------------------------------------- */

static struct d3d12_fake_backend_view_call *
fake_view_record(const char *name)
{
   struct d3d12_fake_backend_view_call *rec = NULL;

   if (view_call_count < D3D12_FAKE_BACKEND_VIEW_CALLS) {
      rec = &view_calls[view_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   view_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 视图参数逐项记进记录。参数为空时记录里只留名字。 */
static void
fake_view_record_params(struct d3d12_fake_backend_view_call *rec,
                        const struct d3d12_image_view_params *params)
{
   if (rec == NULL || params == NULL)
      return;

   rec->image = params->image;
   rec->format = params->format;
   rec->type = params->type;
   rec->aspects = params->aspects;
   rec->base_mip_level = params->base_mip_level;
   rec->level_count = params->level_count;
   rec->base_array_layer = params->base_array_layer;
   rec->layer_count = params->layer_count;
   memcpy(rec->components, params->components, sizeof(rec->components));
}

/* 建视图：交回哨兵视图与两份按位置递增的 32 字节描述。失败时两个输出都不写，
 * 记录里 handle 为空。 */
HRESULT
d3d12_fake_image_view_create(struct d3d12_device *dev,
                             const struct d3d12_image_view_params *params,
                             void **out_view,
                             struct d3d12_image_view_descs *out_descs)
{
   struct d3d12_fake_backend_view_call *rec =
      fake_view_record("view:create");

   (void)dev;
   fake_view_record_params(rec, params);
   if (params == NULL || params->image == NULL || out_view == NULL ||
       out_descs == NULL)
      return E_FAIL;
   if (fail_image_view_create_hr != S_OK)
      return fail_image_view_create_hr;

   for (unsigned i = 0; i < D3D12_FAKE_BACKEND_VIEW_DESC_BYTES; i++) {
      out_descs->texture[i] = (uint8_t)(D3D12_FAKE_BACKEND_VIEW_TEXTURE_BASE + i);
      out_descs->storage[i] = (uint8_t)(D3D12_FAKE_BACKEND_VIEW_STORAGE_BASE + i);
   }
   *out_view = &fake_view_object;
   if (rec != NULL)
      rec->handle = *out_view;
   return S_OK;
}

void
d3d12_fake_image_view_destroy(struct d3d12_device *dev, void *view)
{
   struct d3d12_fake_backend_view_call *rec =
      fake_view_record("view:destroy");

   (void)dev;
   if (rec != NULL)
      rec->handle = view;
}

void
d3d12_fake_backend_set_image_query_result(uint64_t size, uint64_t alignment,
                                          uint32_t layout, uint32_t plane_count)
{
   image_query_size = size;
   image_query_alignment = alignment;
   image_query_layout = layout;
   image_query_plane_count = plane_count;
}

void
d3d12_fake_backend_set_image_query_layout(uint64_t modifier,
                                          bool shared_layout_match)
{
   image_query_modifier = modifier;
   image_query_modifier_auto = false;
   image_query_layout_match = shared_layout_match;
}

void
d3d12_fake_backend_fail_image_create(long hr)
{
   fail_image_create_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_image_call_count(void)
{
   return image_call_count;
}

const struct d3d12_fake_backend_image_call *
d3d12_fake_backend_image_call(int i)
{
   if (i < 0 || i >= image_call_count || i >= D3D12_FAKE_BACKEND_IMAGE_CALLS)
      return NULL;
   return &image_calls[i];
}

void
d3d12_fake_backend_fail_image_query_mask(uint32_t mask, long hr)
{
   fail_image_query_mask = mask;
   fail_image_query_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_image_explicit_usable(int usable, const char *reason)
{
   explicit_usable_forced = usable < 0 ? -1 : (usable != 0 ? 1 : 0);
   explicit_usable_forced_reason = reason;
}

int
d3d12_fake_backend_explicit_call_count(void)
{
   return explicit_call_count;
}

const struct d3d12_fake_backend_explicit_call *
d3d12_fake_backend_explicit_call(int i)
{
   if (i < 0 || i >= explicit_call_count ||
       i >= D3D12_FAKE_BACKEND_EXPLICIT_CALLS)
      return NULL;
   return &explicit_calls[i];
}

void
d3d12_fake_backend_set_format_features(uint64_t optimal_tiling,
                                       uint64_t linear_tiling, uint64_t buffer,
                                       uint32_t sample_counts)
{
   format_optimal = optimal_tiling;
   format_linear = linear_tiling;
   format_buffer = buffer;
   format_samples = sample_counts;
}

void
d3d12_fake_backend_set_format_fn(d3d12_fake_backend_format_fn fn)
{
   format_fn = fn;
}

void
d3d12_fake_backend_fail_format_features(int after, int count)
{
   format_fail_skip = after;
   format_fail_left = count;
}

int
d3d12_fake_backend_format_call_count(void)
{
   return format_call_count;
}

const struct d3d12_fake_backend_format_call *
d3d12_fake_backend_format_call(int i)
{
   if (i < 0 || i >= format_call_count ||
       i >= D3D12_FAKE_BACKEND_FORMAT_CALLS)
      return NULL;
   return &format_calls[i];
}

void
d3d12_fake_backend_fail_image_view_create(long hr)
{
   fail_image_view_create_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_view_call_count(void)
{
   return view_call_count;
}

const struct d3d12_fake_backend_view_call *
d3d12_fake_backend_view_call(int i)
{
   if (i < 0 || i >= view_call_count || i >= D3D12_FAKE_BACKEND_VIEW_CALLS)
      return NULL;
   return &view_calls[i];
}

/* d3d12_fake_backend_reset 里清本族状态的一段，原样搬来；核心的 reset 在末尾调它。 */
void
d3d12_fake_image_reset(void)
{
   image_call_count = 0;
   image_query_size = D3D12_FAKE_BACKEND_IMAGE_SIZE;
   image_query_alignment = D3D12_FAKE_BACKEND_IMAGE_ALIGNMENT;
   image_query_layout = D3D12_FAKE_BACKEND_IMAGE_LAYOUT;
   image_query_plane_count = D3D12_FAKE_BACKEND_IMAGE_PLANES;
   image_query_modifier = D3D12_FAKE_BACKEND_IMAGE_MODIFIER;
   image_query_modifier_auto = true;
   image_query_layout_match = D3D12_FAKE_BACKEND_IMAGE_LAYOUT_MATCH;
   fail_image_create_hr = S_OK;
   fail_image_query_mask = 0;
   fail_image_query_hr = S_OK;
   explicit_call_count = 0;
   explicit_usable_forced = -1;
   explicit_usable_forced_reason = NULL;
   format_call_count = 0;
   format_optimal = D3D12_FAKE_BACKEND_FORMAT_OPTIMAL;
   format_linear = D3D12_FAKE_BACKEND_FORMAT_LINEAR;
   format_buffer = D3D12_FAKE_BACKEND_FORMAT_BUFFER;
   format_samples = D3D12_FAKE_BACKEND_FORMAT_SAMPLES;
   format_fn = NULL;
   format_fail_skip = 0;
   format_fail_left = 0;
   gfx_caps_value_set = false;
   gfx_caps_no_geometry = false;
   shader_caps_value_set = false;
   fail_shader_caps = false;
   adapter_hw_value_set = false;
   view_call_count = 0;
   fail_image_view_create_hr = S_OK;
}
