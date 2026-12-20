/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D11 互操作的 COM 辅助与参数判定。
 *
 * cl_khr_d3d11_sharing 的入口收的是 ID3D11Device、IDXGIAdapter 这类 COM 指针。从它们
 * 取适配器 LUID 要调 COM，Rust 侧不写 COM，只在这里接：本头放判定与原因文字（只依赖
 * 标准头，主机单测 rusticl_d3d11_test.c 直接包含），COM 调用在 rusticl_d3d11.c。
 *
 * 判定的返回值是原因文字：NULL 表示通过，其余是要写进日志的英文原因。Rust 侧自己补上
 * 对象名、字段名与取值。
 */
// 文档：CMP-FEAT-D3D11

#ifndef RUSTICL_D3D11_H
#define RUSTICL_D3D11_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 两个设备源与两个设备集（include/CL/cl_d3d11.h 的 cl_d3d11_device_source_khr 与
 * cl_d3d11_device_set_khr 两组） */
#define RUSTICL_D3D11_SOURCE_DEVICE 0x4019u
#define RUSTICL_D3D11_SOURCE_DXGI_ADAPTER 0x401Au
#define RUSTICL_D3D11_SET_PREFERRED 0x401Bu
#define RUSTICL_D3D11_SET_ALL 0x401Cu

/* CL_CONTEXT_D3D11_DEVICE_KHR 与 CL_CONTEXT_D3D11_PREFER_SHARED_RESOURCES_KHR
 * （include/CL/cl_d3d11.h 的 cl_context_info 一组）。前者只是 clCreateContext 的属性名，
 * 后者只是
 * clGetContextInfo 的查询项
 * [参考: OpenCL 规范 cl_khr_d3d11_sharing.asciidoc]；
 * cl_d3d11.h 把两者都列在 cl_context_info 下，那是头文件的分组，不是查询项表。 */
#define RUSTICL_D3D11_CONTEXT_DEVICE 0x401Du
#define RUSTICL_D3D11_CONTEXT_PREFER_SHARED 0x402Du

/* LUID 是 8 字节：低 32 位在前，高 32 位在后（wingdi.h 的 LUID 结构、panfrost
 * 的 panfrost_luid_fill 都是这个顺序）。 */
#define RUSTICL_D3D11_LUID_SIZE 8u

/* 设备源：只认 ID3D11Device 与 IDXGIAdapter 两种。按 D3D10、DXGI 适配器枚举这些别的
 * 源都不收，报 CL_INVALID_VALUE */
static inline const char *
rusticl_d3d11_check_source(uint32_t source)
{
   switch (source) {
   case RUSTICL_D3D11_SOURCE_DEVICE:
   case RUSTICL_D3D11_SOURCE_DXGI_ADAPTER:
      return NULL;
   default:
      return "device source is neither CL_D3D11_DEVICE_KHR nor "
             "CL_D3D11_DXGI_ADAPTER_KHR";
   }
}

/* 设备集：两种都回同一台设备。本实现的设备按适配器 LUID 匹配，一个适配器只有一台
 * OpenCL 设备，所以"首选"与"全部"的结果相同 */
static inline const char *
rusticl_d3d11_check_device_set(uint32_t set)
{
   switch (set) {
   case RUSTICL_D3D11_SET_PREFERRED:
   case RUSTICL_D3D11_SET_ALL:
      return NULL;
   default:
      return "device set is neither CL_PREFERRED_DEVICES_FOR_D3D11_KHR nor "
             "CL_ALL_DEVICES_FOR_D3D11_KHR";
   }
}

/* 设备对象：空的 D3D11 对象取不到 LUID */
static inline const char *
rusticl_d3d11_check_object(uint64_t object)
{
   return object != 0 ? NULL : "D3D11 device object is NULL";
}

/* LUID：全 0 的 LUID 表示"没有适配器"（例如 D3D 驱动还没初始化），不能用来匹配 */
static inline const char *
rusticl_d3d11_check_luid(uint32_t low, uint32_t high)
{
   return (low == 0 && high == 0) ? "adapter LUID is all zero" : NULL;
}

/* 把 LUID 的两半按小端写进 8 字节，与 panfrost 的 panfrost_luid_fill 逐字节相同：低
 * 32 位在第 0~3 字节，高 32 位在第 4~7 字节（src/gallium/drivers/panfrost/
 * pan_device_id.h 的 panfrost_luid_fill）。两侧都拿同一个适配器的 LUID
 * 比，字节序错了就永远匹配不上 */
static inline void
rusticl_d3d11_luid_store(uint32_t low, uint32_t high, uint8_t *out)
{
   for (unsigned i = 0; i < 4; i++)
      out[i] = (uint8_t)((low >> (8 * i)) & 0xff);
   for (unsigned i = 0; i < 4; i++)
      out[4 + i] = (uint8_t)((high >> (8 * i)) & 0xff);
}

/* clCreateContext 收 CL_CONTEXT_D3D11_DEVICE_KHR 时，这台 D3D11 设备要能与上下文的每台
 * OpenCL 设备互操作，否则返回 CL_INVALID_D3D11_DEVICE_KHR
 * [参考: OpenCL 规范 opencl_platform_layer.asciidoc]。
 * 本实现的共享靠 NT 句柄在 OpenCL 设备的适配器上打开 D3D 的分配，只有同一个适配器上的
 * 设备能互操作，所以按适配器 LUID 判，与 clGetDeviceIDsFromD3D11KHR 同一判据。
 * d3d_luid 是 D3D11 设备的适配器 LUID；cl_has_luid 为假表示这台 OpenCL 设备不报 LUID
 * （例如 x64 档的 llvmpipe），它不在任何适配器上，与哪台 D3D11 设备都不能互操作 */
static inline const char *
rusticl_d3d11_check_context_luid(const uint8_t *d3d_luid, bool cl_has_luid,
                                 const uint8_t *cl_luid)
{
   if (!cl_has_luid)
      return "the OpenCL device reports no adapter LUID, so it cannot share "
             "resources with any D3D11 device";

   for (unsigned i = 0; i < RUSTICL_D3D11_LUID_SIZE; i++) {
      if (d3d_luid[i] != cl_luid[i])
         return "the D3D11 device is on another adapter than the OpenCL device "
                "(adapter LUIDs differ)";
   }

   return NULL;
}

/* D3D11_RESOURCE_DIMENSION 的原值（um/d3d11.h）。注意缓冲是 1，不是 0 */
#define RUSTICL_D3D11_DIMENSION_UNKNOWN 0u
#define RUSTICL_D3D11_DIMENSION_BUFFER 1u
#define RUSTICL_D3D11_DIMENSION_TEXTURE1D 2u
#define RUSTICL_D3D11_DIMENSION_TEXTURE2D 3u
#define RUSTICL_D3D11_DIMENSION_TEXTURE3D 4u

/* D3D11_RESOURCE_MISC_FLAG 里与共享有关的三位（um/d3d11.h 的
 * D3D11_RESOURCE_MISC_SHARED、D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX、
 * D3D11_RESOURCE_MISC_SHARED_NTHANDLE）。键控互斥
 * 一位是 0x100，不是 0x10 */
#define RUSTICL_D3D11_MISC_SHARED 0x2u
#define RUSTICL_D3D11_MISC_SHARED_KEYEDMUTEX 0x100u
#define RUSTICL_D3D11_MISC_SHARED_NTHANDLE 0x800u

/* D3D11_USAGE 的四个取值（um/d3d11.h 的 D3D11_USAGE） */
#define RUSTICL_D3D11_USAGE_DEFAULT 0u
#define RUSTICL_D3D11_USAGE_IMMUTABLE 1u
#define RUSTICL_D3D11_USAGE_DYNAMIC 2u
#define RUSTICL_D3D11_USAGE_STAGING 3u

/* OpenCL 的通道顺序与通道类型原值（include/CL/cl.h 的 cl_channel_order 与
 * cl_channel_type 两组）。只收
 * 对照表用到的那几个，取值抄自 cl.h；单测逐个对照 cl.h 的原值 */
#define RUSTICL_D3D11_CL_R 0x10B0u
#define RUSTICL_D3D11_CL_RG 0x10B2u
#define RUSTICL_D3D11_CL_RGB 0x10B4u
#define RUSTICL_D3D11_CL_RGBA 0x10B5u
#define RUSTICL_D3D11_CL_BGRA 0x10B6u
#define RUSTICL_D3D11_CL_sRGBA 0x10C1u
#define RUSTICL_D3D11_CL_sBGRA 0x10C2u
#define RUSTICL_D3D11_CL_ABGR 0x10C3u
#define RUSTICL_D3D11_CL_SNORM_INT8 0x10D0u
#define RUSTICL_D3D11_CL_SNORM_INT16 0x10D1u
#define RUSTICL_D3D11_CL_UNORM_INT8 0x10D2u
#define RUSTICL_D3D11_CL_UNORM_INT16 0x10D3u
#define RUSTICL_D3D11_CL_UNORM_SHORT_565 0x10D4u
#define RUSTICL_D3D11_CL_SIGNED_INT8 0x10D7u
#define RUSTICL_D3D11_CL_SIGNED_INT16 0x10D8u
#define RUSTICL_D3D11_CL_SIGNED_INT32 0x10D9u
#define RUSTICL_D3D11_CL_UNSIGNED_INT8 0x10DAu
#define RUSTICL_D3D11_CL_UNSIGNED_INT16 0x10DBu
#define RUSTICL_D3D11_CL_UNSIGNED_INT32 0x10DCu
#define RUSTICL_D3D11_CL_HALF_FLOAT 0x10DDu
#define RUSTICL_D3D11_CL_FLOAT 0x10DEu
/* cl_ext_image_unorm_int_2_101010 的通道类型，在 cl_ext.h 里 */
#define RUSTICL_D3D11_CL_UNORM_INT_2_101010_EXT 0x10E5u

/* 格式表的一行：DXGI_FORMAT 的原值换成 OpenCL 的通道顺序与通道类型 */
struct rusticl_d3d11_format {
   uint32_t dxgi_format;
   uint32_t cl_order;
   uint32_t cl_type;
};

/* 格式表：前 37 行是规范的"DXGI 格式与 OpenCL 图像格式对照表"，逐行照抄、顺序相同
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]；
 * 后 4 行是规范表外、本实现原有的线性导入格式（src/panfrost/vulkan/panvk_ext_mem_win32.h 的
 * panvk_ext_mem_win32_formats），保留下来，按共享标志建的这几种资源照旧可用。取值照
 * dxgiformat.h 与 cl.h，单测拿 SDK 与 cl.h 的宏逐个比对 [SDK: shared/dxgiformat.h 的
 * DXGI_FORMAT]。
 *
 * 每一行换出的 OpenCL 格式在 rusticl 里对应的 pipe 格式，要与 D3D 用户态驱动给这个
 * DXGI 格式建资源用的 pipe 格式相同，零拷贝与 GPU 影子导入后按位解释才一致：
 *   - R10G10B10A2_UNORM（24）建侧是 PIPE_FORMAT_R10G10B10A2_UNORM（R 在最低 10 位）。
 *     rusticl 里对应它的是 CL_ABGR + CL_UNORM_INT_2_101010_EXT（core/format.rs）；
 *     CL_RGBA + CL_UNORM_INT_101010_2 对应的是 A2B10G10R10（A 在最低 2 位），位序相反，
 *     不能用。
 *   - CL_UNORM_SHORT_565、CL_UNORM_SHORT_555、CL_UNORM_INT_101010 只能配 CL_RGB 或
 *     CL_RGBx，配别的通道顺序时 rusticl 的 validate_image_format 回
 *     CL_INVALID_IMAGE_FORMAT_DESCRIPTOR（api/memory.rs）。B5G5R5A1_UNORM 没有合法的
 *     OpenCL 格式，不在表里。
 *   - B5G6R5_UNORM（85）配 CL_RGB + CL_UNORM_SHORT_565 合法，但 rusticl 的格式表没有
 *     启用这一对，设备报不出来，这一行的资源在"设备支持格式"一步被拒。 */
static inline const struct rusticl_d3d11_format *
rusticl_d3d11_formats(uint32_t *count)
{
   static const struct rusticl_d3d11_format formats[] = {
      /* 规范的对照表 */
      { 2, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_FLOAT },
      { 3, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_UNSIGNED_INT32 },
      { 4, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_SIGNED_INT32 },
      { 10, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_HALF_FLOAT },
      { 11, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_UNORM_INT16 },
      { 12, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_UNSIGNED_INT16 },
      { 13, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_SNORM_INT16 },
      { 14, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_SIGNED_INT16 },
      { 87, RUSTICL_D3D11_CL_BGRA, RUSTICL_D3D11_CL_UNORM_INT8 },
      { 28, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_UNORM_INT8 },
      { 30, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_UNSIGNED_INT8 },
      { 31, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_SNORM_INT8 },
      { 32, RUSTICL_D3D11_CL_RGBA, RUSTICL_D3D11_CL_SIGNED_INT8 },
      { 16, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_FLOAT },
      { 17, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_UNSIGNED_INT32 },
      { 18, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_SIGNED_INT32 },
      { 34, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_HALF_FLOAT },
      { 35, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_UNORM_INT16 },
      { 36, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_UNSIGNED_INT16 },
      { 37, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_SNORM_INT16 },
      { 38, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_SIGNED_INT16 },
      { 49, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_UNORM_INT8 },
      { 50, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_UNSIGNED_INT8 },
      { 51, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_SNORM_INT8 },
      { 52, RUSTICL_D3D11_CL_RG, RUSTICL_D3D11_CL_SIGNED_INT8 },
      { 41, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_FLOAT },
      { 42, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_UNSIGNED_INT32 },
      { 43, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_SIGNED_INT32 },
      { 54, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_HALF_FLOAT },
      { 56, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_UNORM_INT16 },
      { 57, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_UNSIGNED_INT16 },
      { 58, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_SNORM_INT16 },
      { 59, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_SIGNED_INT16 },
      { 61, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_UNORM_INT8 },
      { 62, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_UNSIGNED_INT8 },
      { 63, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_SNORM_INT8 },
      { 64, RUSTICL_D3D11_CL_R, RUSTICL_D3D11_CL_SIGNED_INT8 },
      /* 规范表外、原有的线性导入格式 */
      { 91, RUSTICL_D3D11_CL_sBGRA, RUSTICL_D3D11_CL_UNORM_INT8 },
      { 29, RUSTICL_D3D11_CL_sRGBA, RUSTICL_D3D11_CL_UNORM_INT8 },
      { 24, RUSTICL_D3D11_CL_ABGR, RUSTICL_D3D11_CL_UNORM_INT_2_101010_EXT },
      { 85, RUSTICL_D3D11_CL_RGB, RUSTICL_D3D11_CL_UNORM_SHORT_565 },
   };

   *count = (uint32_t)(sizeof(formats) / sizeof(formats[0]));
   return formats;
}

/* 格式表里规范对照表那一段的行数：前这么多行逐行对应规范的表 */
#define RUSTICL_D3D11_SPEC_FORMAT_COUNT 37u

/* 把 DXGI_FORMAT 换成 OpenCL 的通道顺序与通道类型。表外的格式返回原因文字并且不写出参，
 * 通过时返回 NULL。原因里带 DXGI_FORMAT 的取值，Rust 侧再补对象名与字段名 */
static inline const char *
rusticl_d3d11_cl_format(uint32_t dxgi_format, uint32_t *cl_order,
                        uint32_t *cl_type)
{
   uint32_t count;
   const struct rusticl_d3d11_format *formats = rusticl_d3d11_formats(&count);

   for (uint32_t i = 0; i < count; i++) {
      if (formats[i].dxgi_format == dxgi_format) {
         *cl_order = formats[i].cl_order;
         *cl_type = formats[i].cl_type;
         return NULL;
      }
   }

   return "DXGI format is not in the DXGI to OpenCL image format table";
}

/* 三个建对象入口（clCreateFromD3D11BufferKHR、Texture2DKHR、Texture3DKHR）的编号，判维度
 * 时用 */
#define RUSTICL_D3D11_ENTRY_BUFFER 1u
#define RUSTICL_D3D11_ENTRY_TEXTURE2D 2u
#define RUSTICL_D3D11_ENTRY_TEXTURE3D 3u

/* 资源维度要与入口相符：缓冲入口只收缓冲，二维入口只收二维纹理，三维入口只收三维纹理；
 * 一维纹理没有入口。不符时按 CL_INVALID_D3D11_RESOURCE_KHR 拒绝
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
 * 共享标志、mip 层数与 array 层数一律不看：规范的错误表里没有这几条 */
static inline const char *
rusticl_d3d11_check_dimension(uint32_t entry, uint32_t dimension)
{
   uint32_t want;

   switch (entry) {
   case RUSTICL_D3D11_ENTRY_BUFFER:
      want = RUSTICL_D3D11_DIMENSION_BUFFER;
      break;
   case RUSTICL_D3D11_ENTRY_TEXTURE2D:
      want = RUSTICL_D3D11_DIMENSION_TEXTURE2D;
      break;
   case RUSTICL_D3D11_ENTRY_TEXTURE3D:
      want = RUSTICL_D3D11_DIMENSION_TEXTURE3D;
      break;
   default:
      return "the create entry is not a D3D11 create entry";
   }

   if (dimension == want)
      return NULL;

   switch (dimension) {
   case RUSTICL_D3D11_DIMENSION_BUFFER:
      return "resource is a D3D11 buffer, which only clCreateFromD3D11BufferKHR takes";
   case RUSTICL_D3D11_DIMENSION_TEXTURE1D:
      return "resource is a D3D11 1D texture, which no D3D11 create entry takes";
   case RUSTICL_D3D11_DIMENSION_TEXTURE2D:
      return "resource is a D3D11 2D texture, which only clCreateFromD3D11Texture2DKHR takes";
   case RUSTICL_D3D11_DIMENSION_TEXTURE3D:
      return "resource is a D3D11 3D texture, which only clCreateFromD3D11Texture3DKHR takes";
   default:
      return "resource dimension is D3D11_RESOURCE_DIMENSION_UNKNOWN or not a "
             "D3D11 dimension";
   }
}

/* 用法：规范只拒 D3D11_USAGE_IMMUTABLE（实现要能以软件方式访问资源，IMMUTABLE 写不回）；
 * DEFAULT、DYNAMIC、STAGING 都收。表外的取值同样拒绝 */
static inline const char *
rusticl_d3d11_check_usage(uint32_t usage)
{
   switch (usage) {
   case RUSTICL_D3D11_USAGE_DEFAULT:
   case RUSTICL_D3D11_USAGE_DYNAMIC:
   case RUSTICL_D3D11_USAGE_STAGING:
      return NULL;
   case RUSTICL_D3D11_USAGE_IMMUTABLE:
      return "resource was created with D3D11_USAGE_IMMUTABLE";
   default:
      return "resource usage is not a D3D11_USAGE value";
   }
}

/* 多重采样：规范拒绝带多重采样的二维纹理。缓冲与三维纹理没有采样数，调用方给 1 */
static inline const char *
rusticl_d3d11_check_samples(uint32_t sample_count)
{
   return sample_count == 1 ? NULL : "texture is multisampled";
}

/* 子资源号是不是这份资源的有效下标。D3D11 的子资源号 = mip + array 层 x mip 层数
 * [SDK: um/d3d11.h 的 D3D11CalcSubresource]：二维纹理共 mip_levels x array_size 个，
 * 三维纹理没有 array 层，调用方给 array_size = 1，共 mip_levels 个。mip_levels 为 0 时
 * 上限不明，不在这里拒（取资源描述时已把 0 解成完整链的层数）。乘积按 64 位算，不会回绕。
 * 下标无效时返回 CL_INVALID_VALUE */
static inline const char *
rusticl_d3d11_check_subresource(uint32_t subresource, uint32_t mip_levels,
                                uint32_t array_size)
{
   if (mip_levels == 0)
      return NULL;
   return (uint64_t)subresource < (uint64_t)mip_levels * (uint64_t)array_size
             ? NULL
             : "subresource is not a valid subresource index of the resource "
               "(mip levels x array layers)";
}

/* MipLevels 为 0 时的完整链层数：最大的一边按 mip 减半到 1 为止的层数，
 * 即 floor(log2(max(w, h, d))) + 1 [SDK: um/d3d11.h 的 D3D11_TEXTURE2D_DESC MipLevels]。
 * 三边都为 0（不是有效纹理）时返回 1 */
static inline uint32_t
rusticl_d3d11_full_mip_levels(uint32_t width, uint32_t height, uint32_t depth)
{
   uint32_t extent = width;
   uint32_t levels = 1;

   if (height > extent)
      extent = height;
   if (depth > extent)
      extent = depth;

   while (extent > 1) {
      extent >>= 1;
      levels++;
   }
   return levels;
}

/* 第 mip 层的一边：原边长右移 mip 位，最小为 1 */
static inline uint32_t
rusticl_d3d11_mip_extent(uint32_t extent, uint32_t mip)
{
   uint32_t v = mip >= 32 ? 0 : extent >> mip;
   return v == 0 ? 1 : v;
}

/* ---- 资源走哪条路（第一期：拷贝式影子） -------------------------------------
 *
 * 不带共享标志的资源，底层分配 CL 打不开（运行时按应用的 MiscFlags 定 KMT 层能否共享），
 * 规范又要求照样收下，所以另建一份 CL 能用的存储，在 acquire 与 release 两个边界上拷：
 *   - 零拷贝：二维纹理带 D3D11_RESOURCE_MISC_SHARED_NTHANDLE，且单 mip、单层。按 NT 句柄
 *     打开应用的资源本身（原有做法，不变）。
 *   - GPU 影子（缺省，设环境变量 RUSTICL_D3D11_GPU_SHADOW=0 时关）：零拷贝打不开的二维纹理
 *     （不带标志、旧式 MISC_SHARED、多 mip 或多层里的一个子资源）建一张单 mip、单层、带
 *     SHARED | SHARED_NTHANDLE 的二维影子纹理，按 NT 句柄导入；acquire 与 release 时在 D3D11
 *     的立即上下文上 CopySubresourceRegion。无法创建或导入失败时退到 CPU 暂存。T449 修掉
 *     拷回判据（见 rusticl_d3d11_cl_content_ready）与 acquire 栅栏等待后，clinterop-shadow
 *     三架构（30.26.1216.415）与 cts-d3d11（30.26.1219.1202，268/268）均在开发板通过，
 *     缺省恢复为开。
 *   - CPU 暂存：缓冲与三维纹理（D3D11 只共享二维纹理，没有可共享的同类拷贝目标），以及
 *     RUSTICL_D3D11_GPU_SHADOW=0 或 GPU 影子建不成/导入失败时的二维纹理。CL 对象是普通的
 *     rusticl 缓冲或图像，经一份 STAGING 资源与一块主机缓冲来回拷。 */
#define RUSTICL_D3D11_ROUTE_ZERO_COPY 1u
#define RUSTICL_D3D11_ROUTE_GPU_SHADOW 2u
#define RUSTICL_D3D11_ROUTE_CPU_STAGING 3u

/* 选路：只看维度、MiscFlags、形状与 GPU 影子开关（gpu_shadow 非 0 表示开）。GPU 影子无法创建
 * 时由调用方退到 CPU 暂存，不在这里判 */
static inline uint32_t
rusticl_d3d11_route(uint32_t dimension, uint32_t misc_flags, uint32_t mip_levels,
                    uint32_t array_size, uint32_t gpu_shadow)
{
   if (dimension != RUSTICL_D3D11_DIMENSION_TEXTURE2D)
      return RUSTICL_D3D11_ROUTE_CPU_STAGING;

   if ((misc_flags & RUSTICL_D3D11_MISC_SHARED_NTHANDLE) != 0 && mip_levels == 1 &&
       array_size == 1)
      return RUSTICL_D3D11_ROUTE_ZERO_COPY;

   return gpu_shadow != 0 ? RUSTICL_D3D11_ROUTE_GPU_SHADOW : RUSTICL_D3D11_ROUTE_CPU_STAGING;
}

/* 选路的理由，写进选路日志。与 rusticl_d3d11_route 同一组输入、同一个判定顺序 */
static inline const char *
rusticl_d3d11_route_reason(uint32_t dimension, uint32_t misc_flags, uint32_t mip_levels,
                           uint32_t array_size, uint32_t gpu_shadow)
{
   if (dimension != RUSTICL_D3D11_DIMENSION_TEXTURE2D)
      return "D3D11 shares only 2D textures, buffers and 3D textures are copied through "
             "a STAGING resource on the CPU";

   if ((misc_flags & RUSTICL_D3D11_MISC_SHARED_NTHANDLE) == 0) {
      if (gpu_shadow != 0)
         return "resource has no D3D11_RESOURCE_MISC_SHARED_NTHANDLE, the subresource is "
                "copied into a shared shadow texture (RUSTICL_D3D11_GPU_SHADOW=0 uses CPU "
                "staging instead)";
      return "resource has no D3D11_RESOURCE_MISC_SHARED_NTHANDLE, the subresource is "
             "copied through a STAGING resource on the CPU (RUSTICL_D3D11_GPU_SHADOW=0)";
   }

   if (mip_levels != 1 || array_size != 1) {
      if (gpu_shadow != 0)
         return "texture has more than one mip level or array layer, the subresource is "
                "copied into a shared shadow texture (RUSTICL_D3D11_GPU_SHADOW=0 uses CPU "
                "staging instead)";
      return "texture has more than one mip level or array layer, the subresource is "
             "copied through a STAGING resource on the CPU (RUSTICL_D3D11_GPU_SHADOW=0)";
   }

   return "single subresource 2D texture with D3D11_RESOURCE_MISC_SHARED_NTHANDLE is "
          "opened by its NT handle";
}

/* 拷回这一步的第一个输入：CL 的内容什么时候已经可以交给 D3D 一侧。两条拷贝式路不一样：
 *   - CPU 暂存：要等读回那条内部命令把 CL 对象读进主机缓冲（read_back_ran，主机缓冲里才是
 *     CL 写的内容）；
 *   - GPU 影子：没有主机读回，CL 的写直接落在影子里，入口等过本队列此前提交的工作
 *     （prior_work_done）就够了。按 read_back_ran 判会把影子路线的拷回永远关掉——影子的
 *     fresh 标志只有 CPU 暂存的读回会置，release 之后 D3D11 一侧读回的是 acquire 之前的内容。
 * 结果交给 rusticl_d3d_wait.h 的 rusticl_d3d_copy_back 当第二个参数 */
static inline bool
rusticl_d3d11_cl_content_ready(uint32_t route, bool read_back_ran, bool prior_work_done)
{
   if (route == RUSTICL_D3D11_ROUTE_GPU_SHADOW)
      return prior_work_done;
   return read_back_ran;
}

/* GPU 影子开关的环境变量：缺省打开，值恰为 "0" 时关闭（改走 CPU 暂存）。每次建对象时读 */
#define RUSTICL_D3D11_GPU_SHADOW_ENV "RUSTICL_D3D11_GPU_SHADOW"

static inline uint32_t
rusticl_d3d11_gpu_shadow_wanted(const char *value)
{
   return value == NULL || !(value[0] == '0' && value[1] == '\0');
}

/* 子资源的位置与大小：mip 层、array 层与该子资源的宽高深。缓冲只有一份，宽是字节数 */
struct rusticl_d3d11_subresource_geom {
   uint32_t mip;
   uint32_t slice;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
};

/* 解子资源号：二维纹理 mip = 号 % mip 层数、array 层 = 号 / mip 层数；三维纹理的号就是
 * mip 层；缓冲只收 0。宽高深按 mip 层减半。调用方先过 rusticl_d3d11_check_subresource */
static inline const char *
rusticl_d3d11_decode_subresource(uint32_t dimension, uint32_t width, uint32_t height,
                                 uint32_t depth, uint32_t mip_levels, uint32_t array_size,
                                 uint32_t subresource,
                                 struct rusticl_d3d11_subresource_geom *out)
{
   if (out == NULL)
      return "subresource geometry output pointer is NULL";

   memset(out, 0, sizeof(*out));

   switch (dimension) {
   case RUSTICL_D3D11_DIMENSION_BUFFER:
      if (subresource != 0)
         return "a D3D11 buffer has only subresource 0";
      out->width = width;
      out->height = 1;
      out->depth = 1;
      return NULL;
   case RUSTICL_D3D11_DIMENSION_TEXTURE2D:
      if (mip_levels == 0 || array_size == 0 ||
          (uint64_t)subresource >= (uint64_t)mip_levels * (uint64_t)array_size)
         return "subresource is not a valid subresource index of the resource "
                "(mip levels x array layers)";
      out->mip = subresource % mip_levels;
      out->slice = subresource / mip_levels;
      out->width = rusticl_d3d11_mip_extent(width, out->mip);
      out->height = rusticl_d3d11_mip_extent(height, out->mip);
      out->depth = 1;
      return NULL;
   case RUSTICL_D3D11_DIMENSION_TEXTURE3D:
      if (subresource >= mip_levels)
         return "subresource is not a valid subresource index of the resource "
                "(mip levels x array layers)";
      out->mip = subresource;
      out->width = rusticl_d3d11_mip_extent(width, out->mip);
      out->height = rusticl_d3d11_mip_extent(height, out->mip);
      out->depth = rusticl_d3d11_mip_extent(depth, out->mip);
      return NULL;
   default:
      return "resource dimension has no subresource geometry";
   }
}

/* 紧排布局的大小：行字节 x 行数 x 层数，按 64 位算，溢出或为 0 时拒绝。CPU 暂存的主机缓冲
 * 与 CL 一侧读写都按紧排布局：行距 = 行字节，层距 = 行字节 x 行数 */
static inline const char *
rusticl_d3d11_packed_size(uint64_t row_bytes, uint32_t rows, uint32_t slices,
                          uint64_t *out)
{
   if (out == NULL)
      return "packed size output pointer is NULL";
   *out = 0;
   if (row_bytes == 0 || rows == 0 || slices == 0)
      return "subresource has an empty extent";
   if (row_bytes > UINT64_MAX / rows)
      return "subresource size overflows 64 bits";
   uint64_t slice = row_bytes * rows;
   if (slice > UINT64_MAX / slices)
      return "subresource size overflows 64 bits";
   *out = slice * slices;
   return NULL;
}

/* Map 回来的行距与层距够不够装下这个子资源：行距不小于行字节；多层时层距不小于
 * 行距 x (行数 - 1) + 行字节。不够时拷贝会越界，拒绝 */
static inline const char *
rusticl_d3d11_check_mapped_pitch(uint64_t row_bytes, uint32_t rows, uint32_t slices,
                                 uint64_t row_pitch, uint64_t depth_pitch)
{
   if (rows > 1 && row_pitch < row_bytes)
      return "mapped row pitch is smaller than one row of the subresource";
   if (slices > 1 && rows > 0 &&
       depth_pitch < row_pitch * (uint64_t)(rows - 1) + row_bytes)
      return "mapped depth pitch is smaller than one slice of the subresource";
   return NULL;
}

/* 按行搬：slices 层、每层 rows 行、每行 row_bytes 字节，两侧各按自己的行距与层距走。
 * 用于 Map 出来的 STAGING 资源与紧排的主机缓冲之间 */
static inline void
rusticl_d3d11_repack(uint8_t *dst, uint64_t dst_row_pitch, uint64_t dst_slice_pitch,
                     const uint8_t *src, uint64_t src_row_pitch, uint64_t src_slice_pitch,
                     uint64_t row_bytes, uint32_t rows, uint32_t slices)
{
   for (uint32_t z = 0; z < slices; z++) {
      for (uint32_t y = 0; y < rows; y++) {
         memcpy(dst + z * dst_slice_pitch + y * dst_row_pitch,
                src + z * src_slice_pitch + y * src_row_pitch, (size_t)row_bytes);
      }
   }
}

/* 同步走哪条路。三个取值进日志与单测，Rust 侧比对着同一组数让人看 */
#define RUSTICL_D3D11_PATH_USER_SYNC 0x1u
#define RUSTICL_D3D11_PATH_SHARED_FENCE 0x2u
#define RUSTICL_D3D11_PATH_EVENT_QUERY 0x3u

/* 选路：CL_CONTEXT_INTEROP_USER_SYNC 为真时实现不做同步，连栅栏都不建；为假时能用共享
 * 栅栏就用，不能就退回事件查询。user_sync = 上下文属性 CL_CONTEXT_INTEROP_USER_SYNC，
 * shared_fence = D3D11 一侧的栅栏建好并导出了 NT 句柄 */
static inline uint32_t
rusticl_d3d11_sync_path(bool user_sync, bool shared_fence)
{
   if (user_sync)
      return RUSTICL_D3D11_PATH_USER_SYNC;

   return shared_fence ? RUSTICL_D3D11_PATH_SHARED_FENCE
                       : RUSTICL_D3D11_PATH_EVENT_QUERY;
}

/* acquire 一侧 CL 的提交等什么。共享栅栏这条路上，等的是 D3D11 一侧在 Signal 时推的那个点；
 * 那个点覆盖排进立即上下文的拷入（GPU 影子）才谈得上"拷贝点先于内核"。
 *
 * 拷入由实现插在 D3D11 上时（GPU 影子），拷贝点先于内核这一条不靠 CL 设备导入的那份栅栏：
 * 队列工作线程改用 D3D11 一侧的栅栏在 CPU 上等这一点，与导入失败时同一条路。没有实现插入的
 * GPU 拷贝时（零拷贝的对象只有应用自己的命令）照旧在 GPU 侧等导入的那份。事件查询与用户同步
 * 两条路没有 acquire 栅栏可等。
 *
 * 两种等的区别只在代价：CPU 等在队列工作线程上阻塞到 D3D11 的拷贝做完（先冲刷本队列，理由
 * 见 AcquireWait::wait），GPU 等不阻塞 CPU，但要求 CL 设备等导入的栅栏确实挡得住后续提交。 */
#define RUSTICL_D3D11_ACQUIRE_WAIT_NONE 0x0u
#define RUSTICL_D3D11_ACQUIRE_WAIT_GPU_FENCE 0x1u
#define RUSTICL_D3D11_ACQUIRE_WAIT_CPU 0x2u

/* shared_fence = 同步状态在共享栅栏这条路上，copies_on_gpu = 这次 acquire 有实现插入的 GPU
 * 拷贝（GPU 影子）。取值是上面三个，Rust 侧按它选等待方式 */
static inline uint32_t
rusticl_d3d11_acquire_wait(bool shared_fence, bool copies_on_gpu)
{
   if (!shared_fence)
      return RUSTICL_D3D11_ACQUIRE_WAIT_NONE;

   return copies_on_gpu ? RUSTICL_D3D11_ACQUIRE_WAIT_CPU
                        : RUSTICL_D3D11_ACQUIRE_WAIT_GPU_FENCE;
}

/* 一次 acquire 或 release 在栅栏时间线上占一个点：64 位计数器的下一格。0 是合法读数但
 * 从不用——D3D11 的 Wait(0) 与 CL 的等 0 都立刻满足，等 0 等于没等，所以第一个点从 1
 * 开始。一路加到顶时没有可用的点：TDR 饱和值也是 UINT64_MAX，到了它栅栏就再也等不到
 * 下一个点，因此到前一格就拒绝
 * [SDK: um/d3d11_3.h 的 ID3D11DeviceContext4::Signal、Wait] */
static inline const char *
rusticl_d3d11_next_point(uint64_t current, uint64_t *next)
{
   if (next == NULL)
      return "fence point output pointer is NULL";

   if (current >= UINT64_MAX - 1)
      return "the D3D11 interop fence has no points left";

   *next = current + 1;
   return NULL;
}

/* acquire 与 release 的记账判定。d3d11 = 对象是不是按 D3D11 的资源建的，
 * acquired = 现在是不是已由 CL 持有，duplicate = 同一个对象在表里出现了两次，
 * acquire = 这一次是 acquire 还是 release。通过时返回 NULL */
static inline const char *
rusticl_d3d11_check_state(bool d3d11, bool acquired, bool duplicate, bool acquire)
{
   if (!d3d11)
      return "memory object was not created from a D3D11 resource";

   if (acquire) {
      if (acquired)
         return "memory object is already acquired";
      if (duplicate)
         return "memory object is listed more than once in clEnqueueAcquireD3D11ObjectsKHR";
   } else {
      if (!acquired)
         return "memory object is not acquired";
      if (duplicate)
         return "memory object is listed more than once in clEnqueueReleaseD3D11ObjectsKHR";
   }

   return NULL;
}

/* 内核命令入队时用：D3D11 的资源在 acquire 之前不能交给内核，acquire 与 release 之间才归
 * CL。设参数只绑定对象，不判取得状态 */
static inline const char *
rusticl_d3d11_check_use(bool d3d11, bool acquired)
{
   if (d3d11 && !acquired)
      return "memory object is used by a kernel while it is not acquired";

   return NULL;
}

/* 从 ID3D11Resource 取的资源描述。C 侧填，Rust 侧按它判格式、用法与形状。缓冲没有格式
 * 与高度，三维纹理的深度在 depth。mip_levels 为 0（建资源时取完整链）时 C 侧已解成实际
 * 层数 */
struct rusticl_d3d11_resource_info {
   uint32_t dimension;    /* D3D11_RESOURCE_DIMENSION_* 的原值 */
   uint32_t misc_flags;   /* D3D11_RESOURCE_MISC_FLAG 的原值 */
   uint32_t dxgi_format;  /* DXGI_FORMAT 的原值，缓冲为 0 */
   uint32_t width;        /* 缓冲为 ByteWidth */
   uint32_t height;
   uint32_t depth;
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t sample_count;
   uint32_t usage;        /* D3D11_USAGE 的原值 */
};

#ifdef _WIN32
/* 取适配器 LUID：source 是 RUSTICL_D3D11_SOURCE_*，object 是 ID3D11Device 或
 * IDXGIAdapter。通过时往 luid 写 8 字节并返回 NULL，否则返回原因文字且不写 luid */
const char *rusticl_d3d11_adapter_luid(uint32_t source, void *object, uint8_t *luid);

/* 加一次、放一次 COM 引用。上下文属性 CL_CONTEXT_D3D11_DEVICE_KHR 交进来的设备由本
 * 实现持有，上下文销毁时放掉 */
void rusticl_d3d11_retain_object(void *object);
void rusticl_d3d11_release_object(void *object);

/* 取资源描述：GetType 定维度，再按维度调对应的 GetDesc。通过时写满 info 并返回 NULL */
const char *rusticl_d3d11_resource_desc(void *resource,
                                        struct rusticl_d3d11_resource_info *info);

/* 取 NT 共享句柄（IDXGIResource1::CreateSharedHandle）。通过时往 handle 写句柄并回
 * NULL；失败时往 hresult 写 HRESULT，日志里与 MiscFlags 一起写出去。取到的句柄用完要
 * 调 rusticl_d3d11_close_handle */
const char *rusticl_d3d11_shared_handle(void *resource, uint64_t *handle,
                                        uint32_t *hresult);

/* 资源是不是 device（上下文属性 CL_CONTEXT_D3D11_DEVICE_KHR 的值）建的。是时返回 NULL，
 * 否则返回原因文字。另一台 D3D11 设备建的资源不能交给这个上下文：acquire 与 release 的
 * 同步排在上下文那台设备的立即上下文上，对资源所在设备的命令不起作用 */
const char *rusticl_d3d11_check_resource_device(void *resource, void *device);

/* 关掉 CreateSharedHandle 给的 NT 句柄。导入得到的 BO 自己持有打开的引用，关句柄不
 * 影响它（src/vulkan/wsi/wsi_common_win32.cpp 的 wsi_win32_create_d3d11_image_mem） */
void rusticl_d3d11_close_handle(uint64_t handle);

/* ---- acquire 与 release 的同步 ------------------------------------------------
 *
 * 一个 CL 上下文一份同步状态，第一次 acquire 时建一次，之后复用，上下文销毁时毁。
 * 结构不透明：里面是 ID3D11 的 COM 指针、acquire 栅栏、一个 D3D11 的查询对象与一把锁。
 *
 * 共享栅栏路径的每个监视栅栏只有一个信号方，信号方按点的大小依次发信号：
 *   - acquire 栅栏：每个上下文一个，只由 D3D11 的立即上下文 Signal，CL 的各队列在 GPU 上等。
 *     上下文里每台 CL 设备各导入一份（rusticl_d3d11_sync_acquire_handle），队列等自己设备
 *     上的那份。
 *   - release 栅栏：每个 CL 队列一个，只由该队列发信号，D3D11 的立即上下文 Wait。该队列第一
 *     次 release 时在应用线程上建（rusticl_d3d11_sync_create_release_fence），在该队列的设备
 *     上导入。
 * 原因：系统按"已排进去的最大信号值"核对监视栅栏的信号，比它小的信号被拒（电脑实测 WARP：
 * 一台设备排了 Signal(4) 之后，另一台设备 Signal(3) 返回 E_INVALIDARG，栅栏停在原值）。
 * 两类信号方共用一个栅栏，或几个 CL 队列共用一个 release 栅栏时，信号排进去的顺序不按点的
 * 大小，较小的点被拒，D3D11 永远等在那一点上。每个队列一个 release 栅栏后，一个栅栏上的
 * 点只由一个队列的工作线程按入队顺序发出，单调增加；队列之间也没有 GPU 上的互相等待。
 */

struct rusticl_d3d11_sync;

/* 一个监视栅栏：D3D11 一侧的 ID3D11Fence 与它上面最后分配的点。acquire 栅栏归同步状态，
 * 随状态一起毁；release 栅栏归调用方，用 rusticl_d3d11_fence_destroy 毁 */
struct rusticl_d3d11_fence;

/* 选路并建同步对象。device 是上下文属性 CL_CONTEXT_D3D11_DEVICE_KHR 交进来的
 * ID3D11Device。
 *
 * 能建共享栅栏时：acquire 栅栏以 ID3D11Device5::CreateFence 带 D3D11_FENCE_FLAG_SHARED 建、
 * ID3D11Fence::CreateSharedHandle 取 NT 句柄，句柄写进 out_nt_handle 交给调用方（非空即共享
 * 栅栏路径），调用方用完自己关。CL 各设备导入用的句柄另由 rusticl_d3d11_sync_acquire_handle
 * 取。
 * 拿不到 ID3D11Device5 或 ID3D11DeviceContext4、CreateFence 失败、CreateSharedHandle
 * 失败：退回事件查询，out_nt_handle 写成 NULL，已取的 COM 引用都放掉。退回时往 out_reason
 * 写失败的那一次调用（英文，静态串）与 out_hresult 写 HRESULT，由调用方写日志。
 *
 * 两条路都要立即上下文，所以拿不到立即上下文是真失败：返回 -1，同样填 out_reason。
 * 成功（含退回事件查询）返回 0。 */
int rusticl_d3d11_sync_init(void *device, struct rusticl_d3d11_sync **out_sync,
                            void **out_nt_handle, const char **out_reason,
                            uint32_t *out_hresult);

void rusticl_d3d11_sync_destroy(struct rusticl_d3d11_sync *sync);

/* 同步状态的锁（SRWLOCK，独占，不可重入，由加锁的线程放锁）。
 *
 * 持锁时才许调 rusticl_d3d11_fence_take_point、_return_point，
 * rusticl_d3d11_sync_acquire_handle、_create_release_fence、_signal、_wait 与 _drain：它们读写点计数与惰性
 * 建的查询对象，并调应用的设备与立即上下文，立即上下文同一时刻只许一个线程调用。
 *
 * acquire 从取点到 Signal 排进立即上下文整段持锁，点按大小依次排进同一个立即上下文。
 * release 从取点到 CL 一侧的信号入队、再到 D3D11 的 Wait 排好整段持锁：同一个队列的点按
 * 大小依次入队。中途失败时把刚取的点退回，栅栏上不留没有信号方的点。sync 为 NULL 时两函数
 * 什么也不做 */
void rusticl_d3d11_sync_lock(struct rusticl_d3d11_sync *sync);
void rusticl_d3d11_sync_unlock(struct rusticl_d3d11_sync *sync);

/* 同步状态里的 acquire 栅栏。事件查询路径上返回 NULL */
struct rusticl_d3d11_fence *rusticl_d3d11_sync_acquire_fence(struct rusticl_d3d11_sync *sync);

/* 持锁时调：为 acquire 栅栏另取一个 NT 句柄（ID3D11Fence::CreateSharedHandle），供上下文里
 * 的一台 CL 设备导入。CL 一侧导入的栅栏只能在导入它的设备上用，上下文里每台设备第一次
 * acquire 时各取一份。通过时写 out_nt_handle 并返回 NULL，句柄交调用方导入后自己关；失败时
 * out_nt_handle 为 NULL，往 out_hresult 写 HRESULT 并返回原因文字。事件查询路径上同样返回原因 */
const char *rusticl_d3d11_sync_acquire_handle(struct rusticl_d3d11_sync *sync,
                                              void **out_nt_handle, uint32_t *out_hresult);

/* 持锁时调：为一个 CL 队列建 release 栅栏（ID3D11Device5::CreateFence 带
 * D3D11_FENCE_FLAG_SHARED，再取 NT 句柄）。通过时写 out_fence 与 out_nt_handle 并返回 NULL，
 * 句柄交调用方导入后自己关；失败时两个出参为 NULL，往 out_hresult 写 HRESULT 并返回原因文字。
 * 事件查询路径上没有可建的栅栏，同样返回原因文字 */
const char *rusticl_d3d11_sync_create_release_fence(struct rusticl_d3d11_sync *sync,
                                                    struct rusticl_d3d11_fence **out_fence,
                                                    void **out_nt_handle,
                                                    uint32_t *out_hresult);

/* 毁一个 release 栅栏。栅栏上最后分配的点还没到时，先在 CPU 上等它到，最多 timeout_ms
 * 毫秒，再放 ID3D11Fence 的引用：D3D11 一侧排着的 Wait 都不大于这一点，到了这一点它们都已
 * 满足，放引用时 D3D11 不再有等这个栅栏的命令。等到或本来就到了返回 0，超时返回 -1（仍然放
 * 引用，由调用方写日志）。不调立即上下文，可在任意线程上调，不要求持锁 */
int rusticl_d3d11_fence_destroy(struct rusticl_d3d11_fence *fence, uint32_t timeout_ms);

/* 同步状态里 acquire 栅栏的 ID3D11Fence，加一份引用交给调用方，调用方用
 * rusticl_d3d11_release_object 放。供 rusticl_d3d11_fence_cpu_wait 在别的线程上等，引用让
 * 栅栏活到等完，与同步状态何时销毁无关。事件查询路径上返回 NULL */
void *rusticl_d3d11_sync_acquire_fence_object(struct rusticl_d3d11_sync *sync);

/* 在 CPU 上等 d3d11_fence（ID3D11Fence）的完成值到 point：已到时立即返回，否则用
 * ID3D11Fence::SetEventOnCompletion 与 WaitForSingleObject 不限时地等。设备丢失时完成值为
 * UINT64_MAX，立即满足。不调立即上下文，可在任意线程上调，不要求持锁。
 *
 * 用途：某台 CL 设备导入 acquire 栅栏失败时，这台设备上的 acquire 照样由 D3D11 Signal，
 * 队列工作线程在 CPU 上等这一点，应用线程不阻塞、不持锁（D3D11 可能正等着某个 CL 队列的
 * release 点，而那一点又等着应用随后置位的用户事件）。等到返回 NULL；失败时往 out_hresult 写
 * HRESULT（Win32 错误按 HRESULT_FROM_WIN32 换算）并返回原因文字 */
const char *rusticl_d3d11_fence_cpu_wait(void *d3d11_fence, uint64_t point,
                                         uint32_t *out_hresult);

/* 持锁时调：栅栏上最后分配的点到了没有（GetCompletedValue 不小于最后分配的点）。到了时
 * 这个栅栏上没有排着的信号与等待，可以交给另一个队列接着用 */
bool rusticl_d3d11_fence_idle(struct rusticl_d3d11_fence *fence);

/* 诊断（只读）：fence 在 D3D11 一侧此刻的完成值（ID3D11Fence::GetCompletedValue）。只用栅栏
 * 自己的方法，不经立即上下文，不读不改点计数，任意线程可调，不要求持锁。fence 为 NULL 时回
 * 0；设备丢失时完成值是 UINT64_MAX。release 的日志行用它写出排 Wait 时与 CL 一侧排信号前后
 * 栅栏到了哪一点 */
uint64_t rusticl_d3d11_fence_completed(struct rusticl_d3d11_fence *fence);

/* 诊断：此刻的 QueryPerformanceCounter 换成毫秒（计数 x 1000 / 频率）。与 clinterop 的
 * NowMs 同一个时钟、同一种换算，同一进程里驱动日志与测试程序写出的时刻可以直接比先后 */
double rusticl_d3d11_now_ms(void);

/* 持锁时调：在 fence 上分配下一个点（第一个是 1，规则见 rusticl_d3d11_next_point）。通过时
 * 写 point 并返回 NULL；点用尽时往 point 写最后分配的点并返回原因文字 */
const char *rusticl_d3d11_fence_take_point(struct rusticl_d3d11_fence *fence, uint64_t *point);

/* 持锁时调：退回刚取的点（随后入队失败或 D3D11 不收 Signal）。point 不是该栅栏上最后
 * 分配的那一点时不改，返回 -1；退回成功返回 0 */
int rusticl_d3d11_fence_return_point(struct rusticl_d3d11_fence *fence, uint64_t point);

/* acquire：在 D3D11 的立即上下文上把 acquire 栅栏推到 point。该点排在此前提交的 D3D11
 * 命令之后；Signal 之后立即 Flush 立即上下文，信号不会留在命令缓冲里（理由见
 * rusticl_d3d11.c）。本函数不等待。返回 0 成功，失败时往 hresult 写 HRESULT。
 *
 * 本函数、rusticl_d3d11_sync_wait、_create_release_fence 与 _drain 都调用应用的设备或立即
 * 上下文，只许在应用调用 acquire 或 release 的线程上、持 rusticl_d3d11_sync_lock 时调 */
int rusticl_d3d11_sync_signal(struct rusticl_d3d11_sync *sync, uint64_t point,
                              uint32_t *hresult);

/* release：在 D3D11 的立即上下文上等 release 栅栏 fence 到 point。此后提交的 D3D11 命令都
 * 排在这次等待之后，本函数只排队、不等待 */
int rusticl_d3d11_sync_wait(struct rusticl_d3d11_sync *sync, struct rusticl_d3d11_fence *fence,
                            uint64_t point, uint32_t *hresult);

/* 事件查询路径：Flush 立即上下文，插一个 D3D11_QUERY_EVENT 并等到它完成。查询完成时
 * 此前的 D3D11 命令都已做完。本函数阻塞 CPU（这是这条路的代价）。调用方持锁等待，只在事件
 * 查询路径上调：这条路上 D3D11 不等任何 CL 栅栏，D3D11 的命令做完不依赖 CL 一侧与应用之后
 * 的调用。共享栅栏路径上 D3D11 可能排着 release 的 Wait，不用本函数 */
int rusticl_d3d11_sync_drain(struct rusticl_d3d11_sync *sync, uint32_t *hresult);

/* 只取立即上下文、不建栅栏的同步状态。CL_CONTEXT_INTEROP_USER_SYNC 为真的上下文用它：
 * 应用自己同步自己的 D3D11 工作，但 GPU 影子与 CPU 暂存的拷贝是实现插入的，仍要立即上下文
 * 来排拷贝、要事件查询来等拷贝做完。rusticl_d3d11_sync_acquire_fence 等栅栏函数在这份状态
 * 上一律按"不是共享栅栏路径"处理。拿不到立即上下文时返回 -1 并往 out_reason 写原因 */
int rusticl_d3d11_sync_init_context(void *device, struct rusticl_d3d11_sync **out_sync,
                                    const char **out_reason);

/* ---- GPU 影子与 CPU 暂存的拷贝 ------------------------------------------------
 *
 * 一个拷贝式对象一份：应用资源的一份引用与子资源号，加上影子纹理或 STAGING 资源。结构
 * 不透明。建在应用调用 clCreateFromD3D11* 的线程上（只用 ID3D11Device，不碰立即上下文）；
 * 拷入拷出持 rusticl_d3d11_sync_lock、在应用调用 acquire 或 release 的线程上调，用同步
 * 状态里的立即上下文；毁只放 COM 引用，任意线程可调。 */
struct rusticl_d3d11_copy;

/* 建 GPU 影子：在 device 上建一张 geom 大小、单 mip、单层、格式同 info 的二维纹理，带
 * D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE，并取 NT 句柄。绑定标志
 * 依次试 SHADER_RESOURCE | RENDER_TARGET、SHADER_RESOURCE、0，第一个建成的为准（D3D11.1
 * 只保证前一种组合可共享 [参考: D3D11.1 功能文档]）。
 * 通过时写 out_copy 与 out_nt_handle 并返回 NULL，句柄交调用方导入后关；失败时两个出参
 * 为空，往 out_hresult 写最后一次失败的 HRESULT 并返回原因，调用方据此退到 CPU 暂存 */
const char *rusticl_d3d11_copy_create_shadow(void *device, void *resource, uint32_t subresource,
                                             const struct rusticl_d3d11_resource_info *info,
                                             const struct rusticl_d3d11_subresource_geom *geom,
                                             struct rusticl_d3d11_copy **out_copy,
                                             uint64_t *out_nt_handle, uint32_t *out_hresult);

/* 建 CPU 暂存：在 device 上建一份与该子资源同大小、同格式的 STAGING 资源（CPU 读写，
 * 无绑定）。缓冲照应用缓冲的结构化标志与步长建，宽是字节数；二维与三维纹理单 mip、单层。
 * bytes_per_element 是每个像素的字节数，缓冲给 1。通过时写 out_copy 并返回 NULL */
const char *rusticl_d3d11_copy_create_staging(void *device, void *resource, uint32_t subresource,
                                              const struct rusticl_d3d11_resource_info *info,
                                              const struct rusticl_d3d11_subresource_geom *geom,
                                              uint32_t bytes_per_element,
                                              struct rusticl_d3d11_copy **out_copy,
                                              uint32_t *out_hresult);

/* 放影子或 STAGING 资源与应用资源的引用 */
void rusticl_d3d11_copy_destroy(struct rusticl_d3d11_copy *copy);

/* 紧排主机缓冲的字节数（CPU 暂存用）：行字节 = 宽 x 每像素字节，乘高与深 */
uint64_t rusticl_d3d11_copy_host_size(const struct rusticl_d3d11_copy *copy);

/* 持锁调，GPU 影子：acquire 时立即上下文 CopySubresourceRegion(影子 ← 应用子资源)，release
 * 时 CopySubresourceRegion(应用子资源 ← 影子)。只排队不等待；排在此前提交的 D3D11 命令之后
 * （acquire 随后的 Signal 或事件查询覆盖它，release 之前已排的 Wait 挡住它）。不是 GPU 影子
 * 或同步状态没有立即上下文时返回原因 */
const char *rusticl_d3d11_copy_shadow_in(struct rusticl_d3d11_sync *sync,
                                         struct rusticl_d3d11_copy *copy);
const char *rusticl_d3d11_copy_shadow_out(struct rusticl_d3d11_sync *sync,
                                          struct rusticl_d3d11_copy *copy);

/* 持锁调，CPU 暂存的下载（acquire）：CopySubresourceRegion(STAGING ← 应用子资源)，
 * Map(READ) 等它做完，按 Map 的行距与层距搬进紧排的 host（host_size 至少
 * rusticl_d3d11_copy_host_size）。本函数阻塞到 D3D11 做完这次拷贝。失败时往 out_hresult
 * 写 HRESULT 并返回原因 */
const char *rusticl_d3d11_copy_download(struct rusticl_d3d11_sync *sync,
                                        struct rusticl_d3d11_copy *copy, void *host,
                                        uint64_t host_size, uint32_t *out_hresult);

/* 持锁调，CPU 暂存的上传（release）：Map(WRITE) STAGING，从紧排的 host 搬进去，Unmap，
 * 再 CopySubresourceRegion(应用子资源 ← STAGING)。拷贝只排队不等待 */
const char *rusticl_d3d11_copy_upload(struct rusticl_d3d11_sync *sync,
                                      struct rusticl_d3d11_copy *copy, const void *host,
                                      uint64_t host_size, uint32_t *out_hresult);
#endif

#endif /* RUSTICL_D3D11_H */
