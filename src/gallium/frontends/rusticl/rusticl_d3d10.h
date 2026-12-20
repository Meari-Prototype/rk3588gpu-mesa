/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D10 互操作的参数判定。
 *
 * cl_khr_d3d10_sharing 的入口收的是 ID3D10Device、IDXGIAdapter 这类 COM 指针。判定的返回值
 * 是原因文字：NULL 表示通过，其余是要写进日志的英文原因。Rust 侧自己补上对象名、字段名与
 * 取值。本头只依赖标准头，主机单测 rusticl_d3d10_test.c 直接包含；取 LUID 的 COM 调用在
 * rusticl_d3d10.c，只在 Windows 上编。
 *
 * 两个设备源、两个设备集与两个上下文键的取值与 include/CL/cl_d3d10.h 相同，单测逐个对照
 * 那个头。
 */
// 文档：CMP-FEAT-DX9

#ifndef RUSTICL_D3D10_H
#define RUSTICL_D3D10_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* DXGI 格式表与 D3D11 共用：两个 API 交来的资源都是 DXGI 格式，能导入的格式是同一批，
 * 换成 OpenCL 图像格式也按同一张表（rusticl_d3d11.h 的 rusticl_d3d11_formats）。子资源的
 * 几何（mip 层减半、紧排大小、Map 行距的核对与按行搬运）也一并复用 D3D11 那组纯函数：
 * D3D10 的子资源号算式与 D3D11 相同（um/d3d10.h 的 D3D10CalcSubresource）。 */
#include "rusticl_d3d11.h"
/* 入口在应用线程上等什么、拷回这一步要不要做（三种 D3D 互操作共用的纯判定，只依赖标准头） */
#include "rusticl_d3d_wait.h"

/* 两个设备源与两个设备集（include/CL/cl_d3d10.h 的 cl_d3d10_device_source_khr 与
 * cl_d3d10_device_set_khr 两组） */
#define RUSTICL_D3D10_SOURCE_DEVICE 0x4010u
#define RUSTICL_D3D10_SOURCE_DXGI_ADAPTER 0x4011u
#define RUSTICL_D3D10_SET_PREFERRED 0x4012u
#define RUSTICL_D3D10_SET_ALL 0x4013u

/* CL_CONTEXT_D3D10_DEVICE_KHR 与 CL_CONTEXT_D3D10_PREFER_SHARED_RESOURCES_KHR
 * （include/CL/cl_d3d10.h 的 cl_context_info 一组）。前者只是 clCreateContext 的属性名，
 * 后者只是
 * clGetContextInfo 的查询项
 * [参考: OpenCL 规范 cl_khr_d3d10_sharing.asciidoc]；
 * cl_d3d10.h 把两者都列在 cl_context_info 下，那是头文件的分组，不是查询项表。 */
#define RUSTICL_D3D10_CONTEXT_DEVICE 0x4014u
#define RUSTICL_D3D10_CONTEXT_PREFER_SHARED 0x402Cu

/* LUID 是 8 字节：低 32 位在前，高 32 位在后，与 D3D11 一侧同一写法 */
#define RUSTICL_D3D10_LUID_SIZE 8u

/* 设备源：只认 ID3D10Device 与 IDXGIAdapter 两种。D3D11 的两个源、DXGI 适配器枚举这些别的
 * 源都不收，报 CL_INVALID_VALUE */
static inline const char *
rusticl_d3d10_check_source(uint32_t source)
{
   switch (source) {
   case RUSTICL_D3D10_SOURCE_DEVICE:
   case RUSTICL_D3D10_SOURCE_DXGI_ADAPTER:
      return NULL;
   default:
      return "device source is neither CL_D3D10_DEVICE_KHR nor "
             "CL_D3D10_DXGI_ADAPTER_KHR";
   }
}

/* 设备集：两种都回同一台设备。本实现的设备按适配器 LUID 匹配，一个适配器只有一台
 * OpenCL 设备，所以"首选"与"全部"的结果相同 */
static inline const char *
rusticl_d3d10_check_device_set(uint32_t set)
{
   switch (set) {
   case RUSTICL_D3D10_SET_PREFERRED:
   case RUSTICL_D3D10_SET_ALL:
      return NULL;
   default:
      return "device set is neither CL_PREFERRED_DEVICES_FOR_D3D10_KHR nor "
             "CL_ALL_DEVICES_FOR_D3D10_KHR";
   }
}

/* 设备对象：空的 D3D10 设备取不到 LUID */
static inline const char *
rusticl_d3d10_check_object(uint64_t object)
{
   return object != 0 ? NULL : "D3D10 device object is NULL";
}

/* LUID：全 0 的 LUID 表示"没有适配器"（例如 D3D 驱动还没初始化），不能用来匹配。与 D3D11
 * 一侧同一句话，LUID 的取法也相同 */
static inline const char *
rusticl_d3d10_check_luid(uint32_t low, uint32_t high)
{
   return (low == 0 && high == 0) ? "adapter LUID is all zero" : NULL;
}

/* 把 LUID 的两半按小端写进 8 字节，与 rusticl_d3d11_luid_store 逐字节相同：低 32 位在第
 * 0~3 字节，高 32 位在第 4~7 字节（src/gallium/drivers/panfrost/pan_device_id.h 的
 * panfrost_luid_fill）。两侧都拿同一个适配器的 LUID 比，字节序错了就永远匹配不上 */
static inline void
rusticl_d3d10_luid_store(uint32_t low, uint32_t high, uint8_t *out)
{
   for (unsigned i = 0; i < 4; i++)
      out[i] = (uint8_t)((low >> (8 * i)) & 0xff);
   for (unsigned i = 0; i < 4; i++)
      out[4 + i] = (uint8_t)((high >> (8 * i)) & 0xff);
}

/* clCreateContext 收 CL_CONTEXT_D3D10_DEVICE_KHR 时，这台 D3D10 设备要能与上下文的每台
 * OpenCL 设备互操作，否则返回 CL_INVALID_D3D10_DEVICE_KHR
 * [参考: OpenCL 规范 opencl_platform_layer.asciidoc]。
 * 本实现的共享靠 NT 句柄在 OpenCL 设备的适配器上打开 D3D 的分配，只有同一个适配器上的
 * 设备能互操作，所以按适配器 LUID 判，与 clGetDeviceIDsFromD3D10KHR 同一判据。比较方式与
 * rusticl_d3d11_check_context_luid 相同，原因文字按 D3D10 写：两边的日志要能分辨是哪一种
 * 互操作的上下文被拒。d3d_luid 是 D3D10 设备的适配器 LUID；cl_has_luid 为假表示这台 OpenCL
 * 设备不报 LUID（例如 x64 档的 llvmpipe），它不在任何适配器上，与哪台 D3D10 设备都不能
 * 互操作 */
static inline const char *
rusticl_d3d10_check_context_luid(const uint8_t *d3d_luid, bool cl_has_luid,
                                 const uint8_t *cl_luid)
{
   if (!cl_has_luid)
      return "the OpenCL device reports no adapter LUID, so it cannot share "
             "resources with any D3D10 device";

   for (unsigned i = 0; i < RUSTICL_D3D10_LUID_SIZE; i++) {
      if (d3d_luid[i] != cl_luid[i])
         return "the D3D10 device is on another adapter than the OpenCL device "
                "(adapter LUIDs differ)";
   }

   return NULL;
}

/* clCreateContext 的属性表里 CL_CONTEXT_D3D10_DEVICE_KHR 与别的图形 API 的互操作同时出现时
 * 返回 CL_INVALID_OPERATION
 * [参考: OpenCL 规范 opencl_platform_layer.asciidoc]，
 * 与 D3D11 那一支同一写法。三个参数都是属性的原值，0 表示没有指定（属性的缺省值是 NULL，
 * 值为 NULL 等于没指定）。d3d10 为 0 时不判：没有 D3D10 设备就没有 D3D10 互操作。
 *
 * 与 D3D9 的三个适配器属性的互斥在实现 D3D9 的那一单补齐 */
static inline const char *
rusticl_d3d10_check_context_interop(uint64_t d3d10, uint64_t d3d11,
                                    uint64_t gl_context)
{
   if (d3d10 == 0)
      return NULL;

   if (d3d11 != 0)
      return "D3D10 interoperability (CL_CONTEXT_D3D10_DEVICE_KHR) and D3D11 "
             "interoperability (CL_CONTEXT_D3D11_DEVICE_KHR) are both specified";

   if (gl_context != 0)
      return "D3D10 interoperability (CL_CONTEXT_D3D10_DEVICE_KHR) and OpenGL "
             "interoperability are both specified";

   return NULL;
}

/* D3D10_RESOURCE_DIMENSION 的原值（um/d3d10.h）。缓冲是 1，不是 0。
 * 只导入二维纹理：建侧只为单 mip、单 array、无多重采样的二维纹理建共享分配，缓冲、一维与
 * 三维纹理取不到共享句柄（src/gallium/frontends/d3d10umd/Resource.cpp 的共享分配整理）。 */
#define RUSTICL_D3D10_DIMENSION_UNKNOWN 0u
#define RUSTICL_D3D10_DIMENSION_BUFFER 1u
#define RUSTICL_D3D10_DIMENSION_TEXTURE1D 2u
#define RUSTICL_D3D10_DIMENSION_TEXTURE2D 3u
#define RUSTICL_D3D10_DIMENSION_TEXTURE3D 4u

/* D3D10_USAGE 里与共享有关的一项（um/d3d10.h）。带 IMMUTABLE 的资源内容只读且由运行时
 * 初始化，规范把这种缓冲按 CL_INVALID_D3D10_RESOURCE_KHR 拒绝
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc] */
#define RUSTICL_D3D10_USAGE_IMMUTABLE 1u

/* D3D10_RESOURCE_MISC_FLAG 的取值（um/d3d10.h）：共享 0x2、立方体 0x4、键控互斥 0x10、
 * GDI 兼容 0x20。键控互斥这一位是 0x10，不是 0x100（那是 D3D11 的键控互斥）。0x8 在
 * D3D10 里没有名字，带它的资源同样不算共享。 */
#define RUSTICL_D3D10_MISC_SHARED 0x2u
#define RUSTICL_D3D10_MISC_TEXTURECUBE 0x4u
#define RUSTICL_D3D10_MISC_SHARED_KEYEDMUTEX 0x10u
#define RUSTICL_D3D10_MISC_GDI_COMPATIBLE 0x20u

/* 共享句柄的位宽：D3D10 的 IDXGIResource::GetSharedHandle 交出的是 D3DKMT 的 32 位全局
 * 共享句柄，不是 NT 句柄，也不能 CloseHandle
 * [参考: IDXGIResource::GetSharedHandle 文档]。
 * 高 32 位不为 0 的值不是这种句柄，导入入口只收截好的 32 位值。 */
#define RUSTICL_D3D10_GLOBAL_HANDLE_MAX 0xffffffffull

/* 从 ID3D10Resource 取的资源描述。C 侧填，Rust 侧按它判用途、格式与形状。缓冲没有格式与
 * 高度，宽度一栏写字节数；三维纹理的深度在 depth */
struct rusticl_d3d10_resource_info {
   uint32_t dimension;   /* D3D10_RESOURCE_DIMENSION_* 的原值 */
   uint32_t misc_flags;  /* D3D10_RESOURCE_MISC_FLAG 的原值 */
   uint32_t usage;       /* D3D10_USAGE 的原值 */
   uint32_t dxgi_format; /* DXGI_FORMAT 的原值，缓冲为 0 */
   uint32_t width;       /* 缓冲为 ByteWidth */
   uint32_t height;
   uint32_t depth;
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t sample_count;
};

/* 用途：带 D3D10_USAGE_IMMUTABLE 的资源按 CL_INVALID_D3D10_RESOURCE_KHR 拒绝。规范在三张
 * 错误表里各写了一句同一条：缓冲、二维纹理与三维纹理都按 _resource_ 的 D3D10_USAGE 拒
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。原因是内容由运行时初始化、之后只读：
 * 拷贝式路径 release 时写不回，零拷贝路径也没有可写的分配。原因按维度写，日志里能看出是
 * 哪一种资源 */
static inline const char *
rusticl_d3d10_check_usage(uint32_t dimension, uint32_t usage)
{
   if (usage != RUSTICL_D3D10_USAGE_IMMUTABLE)
      return NULL;

   switch (dimension) {
   case RUSTICL_D3D10_DIMENSION_BUFFER:
      return "the D3D10 buffer was created with D3D10_USAGE_IMMUTABLE, its "
             "contents cannot be written back";
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D:
      return "the D3D10 2D texture was created with "
             "D3D10_USAGE_IMMUTABLE, its contents cannot be written back";
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D:
      return "the D3D10 3D texture was created with "
             "D3D10_USAGE_IMMUTABLE, its contents cannot be written back";
   default:
      return "the D3D10 resource was created with D3D10_USAGE_IMMUTABLE, its "
             "contents cannot be written back";
   }
}

/* 三个建对象入口的编号。与 D3D11 一侧同一组数（RUSTICL_D3D11_ENTRY_*），C 侧单测逐个对照 */
#define RUSTICL_D3D10_ENTRY_BUFFER 1u
#define RUSTICL_D3D10_ENTRY_TEXTURE2D 2u
#define RUSTICL_D3D10_ENTRY_TEXTURE3D 3u

/* 资源维度要与入口相符：clCreateFromD3D10BufferKHR 只收缓冲，二维与三维两条各收自己那种。
 * 维度先判，后面按维度算子资源上限 */
static inline const char *
rusticl_d3d10_check_dimension_entry(uint32_t entry, uint32_t dimension)
{
   uint32_t want;

   switch (entry) {
   case RUSTICL_D3D10_ENTRY_BUFFER:
      want = RUSTICL_D3D10_DIMENSION_BUFFER;
      break;
   case RUSTICL_D3D10_ENTRY_TEXTURE2D:
      want = RUSTICL_D3D10_DIMENSION_TEXTURE2D;
      break;
   case RUSTICL_D3D10_ENTRY_TEXTURE3D:
      want = RUSTICL_D3D10_DIMENSION_TEXTURE3D;
      break;
   default:
      return "the create entry is not a D3D10 create entry";
   }

   if (dimension == want)
      return NULL;

   switch (dimension) {
   case RUSTICL_D3D10_DIMENSION_BUFFER:
      return "resource is a D3D10 buffer, which only clCreateFromD3D10BufferKHR takes";
   case RUSTICL_D3D10_DIMENSION_TEXTURE1D:
      return "resource is a D3D10 1D texture, which no D3D10 create entry takes";
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D:
      return "resource is a D3D10 2D texture, which only clCreateFromD3D10Texture2DKHR takes";
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D:
      return "resource is a D3D10 3D texture, which only clCreateFromD3D10Texture3DKHR takes";
   default:
      return "resource dimension is D3D10_RESOURCE_DIMENSION_UNKNOWN or not a "
             "D3D10 dimension";
   }
}

/* 共享标志：立方体纹理是 6 层的二维数组，本实现仍不收：规范把它与二维纹理分开，按层取
 * 一个子资源不是规范给的形状，原因里写清楚这一条。旧式共享 0x2 与键控互斥 0x10 两位都不在
 * 时不再拒绝：这类资源走拷贝式路径（见下面的"资源走哪条路"一节），由 rusticl_d3d10_route
 * 判。0x20（GDI 兼容）是别的位，与 0x2 一起出现不影响判定。 */
static inline const char *
rusticl_d3d10_check_misc_flags(uint32_t misc_flags)
{
   if ((misc_flags & RUSTICL_D3D10_MISC_TEXTURECUBE) != 0)
      return "a cube texture is a 2D texture array with six layers, the "
             "extension has no shape for it";

   return NULL;
}

/* 资源维度：二维纹理、三维纹理与缓冲都收。二维纹理带共享标志、单 mip、单层时走零拷贝，
 * 其余走拷贝式路径，见 rusticl_d3d10_route。一维纹理没有建对象入口，仍在
 * rusticl_d3d10_check_dimension 里拒绝 */
static inline const char *
rusticl_d3d10_check_dimension(uint32_t dimension)
{
   switch (dimension) {
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D:
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D:
   case RUSTICL_D3D10_DIMENSION_BUFFER:
      return NULL;
   case RUSTICL_D3D10_DIMENSION_TEXTURE1D:
      return "D3D10 1D textures have no clCreateFromD3D10* entry";
   default:
      return "resource dimension is D3D10_RESOURCE_DIMENSION_UNKNOWN or not a "
             "D3D10 dimension";
   }
}

/* 纹理的形状：只拒多重采样。多 mip、多层都收：子资源号选中其中一层，走拷贝式路径拷进
 * 一份单 mip、单层的 STAGING 资源。mip 层数为 0（取完整链）的写法在取资源描述之后由
 * rusticl_d3d10_resolve_mips 解成实际层数，不在这里拒 */
static inline const char *
rusticl_d3d10_check_texture(uint32_t mip_levels, uint32_t array_size,
                            uint32_t sample_count)
{
   (void)mip_levels;
   (void)array_size;
   if (sample_count != 1)
      return "texture is multisampled";
   return NULL;
}

/* MipLevels 为 0 时解成完整链的层数：最大的一边按 mip 减半到 1 为止的层数，与 D3D11 一侧
 * 同一算式（rusticl_d3d11_full_mip_levels）。缓冲只有一份、层数不动。三边都为 0（不是有效
 * 资源）时拒绝。子资源号的上限按解出来的层数算，所以调用方要在 check_subresource 之前调 */
static inline const char *
rusticl_d3d10_resolve_mips(struct rusticl_d3d10_resource_info *info)
{
   if (info == NULL)
      return "resource description pointer is NULL";

   switch (info->dimension) {
   case RUSTICL_D3D10_DIMENSION_BUFFER:
      info->mip_levels = 1u;
      info->array_size = 1u;
      return NULL;
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D:
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D:
      break;
   default:
      return NULL;
   }

   if (info->width == 0 || info->height == 0)
      return "texture has an empty extent";

   if (info->mip_levels == 0)
      info->mip_levels = rusticl_d3d11_full_mip_levels(
         info->width, info->height, info->depth);

   if (info->array_size == 0)
      info->array_size = 1u;

   return NULL;
}

/* ---- 资源走哪条路（第二期：D3D10 的 CPU 暂存） --------------------------------
 *
 * 与 D3D11 一侧同一取舍，只是没有 GPU 影子这一条：D3D10 的 D3D10_RESOURCE_MISC_SHARED
 * 只保证跨进程可打开，本实现按 32 位全局共享句柄打开的是整份分配，只有单 mip、单层的
 * 二维纹理能对上 OpenCL 图像；其余形状另建一份同大小、同格式的 STAGING 资源，在 acquire
 * 与 release 两个边界上经 CPU 拷：
 *   - 零拷贝：二维纹理带 D3D10_RESOURCE_MISC_SHARED 或 _SHARED_KEYEDMUTEX，且单 mip、
 *     单层。按 IDXGIResource::GetSharedHandle 交出的 32 位全局共享句柄打开应用的资源本身
 *     （原有做法，不变）。
 *   - CPU 暂存：其余的全部。缓冲、三维纹理与多 mip、多层的二维纹理都走这条：CL 对象是普通
 *     的 rusticl 缓冲或图像，D3D10 一侧一份 STAGING 资源（D3D10_USAGE_STAGING，CPU 可读
 *     可写），acquire 时 CopySubresourceRegion 进 STAGING 再 Map(READ) 读进主机缓冲，
 *     release 时 Map(WRITE) 写进 STAGING 再 CopySubresourceRegion 回应用的子资源。
 *
 * 为什么不学 D3D11 也建一份共享影子纹理：D3D10 的拷贝目标要能被本实现打开，仍然只能取
 * 全局共享句柄，而 D3D10 用户态驱动只为单 mip、单层的二维纹理建共享分配，影子这条在
 * D3D10 上不比 STAGING 便宜；STAGING 少一次导入，也少一份 GPU 显存。 */
#define RUSTICL_D3D10_ROUTE_NONE 0u
#define RUSTICL_D3D10_ROUTE_ZERO_COPY 1u
#define RUSTICL_D3D10_ROUTE_CPU_STAGING 3u

/* 选路：只看维度、MiscFlags 与形状。返回 RUSTICL_D3D10_ROUTE_NONE 表示这种资源仍不收
 * （立方体纹理与一维纹理，调用方在此之前已按各自的原因拒绝） */
static inline uint32_t
rusticl_d3d10_route(uint32_t dimension, uint32_t misc_flags, uint32_t mip_levels,
                    uint32_t array_size)
{
   if ((misc_flags & RUSTICL_D3D10_MISC_TEXTURECUBE) != 0)
      return RUSTICL_D3D10_ROUTE_NONE;

   switch (dimension) {
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D:
      if ((misc_flags & (RUSTICL_D3D10_MISC_SHARED |
                         RUSTICL_D3D10_MISC_SHARED_KEYEDMUTEX)) != 0 &&
          mip_levels == 1 && array_size == 1)
         return RUSTICL_D3D10_ROUTE_ZERO_COPY;
      return RUSTICL_D3D10_ROUTE_CPU_STAGING;
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D:
   case RUSTICL_D3D10_DIMENSION_BUFFER:
      return RUSTICL_D3D10_ROUTE_CPU_STAGING;
   default:
      return RUSTICL_D3D10_ROUTE_NONE;
   }
}

/* 选路的理由，写进选路日志。与 rusticl_d3d10_route 同一组输入、同一个判定顺序：日志里
 * 看得出这一次为什么走了这条，上板按它核对 */
static inline const char *
rusticl_d3d10_route_reason(uint32_t dimension, uint32_t misc_flags,
                           uint32_t mip_levels, uint32_t array_size)
{
   if ((misc_flags & RUSTICL_D3D10_MISC_TEXTURECUBE) != 0)
      return "a cube texture is a 2D texture array with six layers, the "
             "extension has no shape for it";

   switch (dimension) {
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D:
      if ((misc_flags & (RUSTICL_D3D10_MISC_SHARED |
                         RUSTICL_D3D10_MISC_SHARED_KEYEDMUTEX)) == 0)
         return "resource has neither D3D10_RESOURCE_MISC_SHARED nor "
                "D3D10_RESOURCE_MISC_SHARED_KEYEDMUTEX, the subresource is "
                "copied through a STAGING resource on the CPU";
      if (mip_levels != 1 || array_size != 1)
         return "texture has more than one mip level or array layer, the "
                "subresource is copied through a STAGING resource on the CPU";
      return "single subresource 2D texture with D3D10_RESOURCE_MISC_SHARED is "
             "opened by its global shared handle";
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D:
      return "D3D10 shares only single-layer 2D textures, subresources of 3D "
             "textures are copied through a STAGING resource on the CPU";
   case RUSTICL_D3D10_DIMENSION_BUFFER:
      return "D3D10 shares only 2D textures, buffers are copied through a "
             "STAGING resource on the CPU";
   default:
      return "resource dimension has no route";
   }
}

/* ---- 拷贝式的方向 -------------------------------------------------------------
 *
 * acquire 一律把 D3D 一侧的子资源读进 CL 对象；release 只在对象不是 CL_MEM_READ_ONLY
 * 时写回。CL_MEM_WRITE_ONLY 也写回：内核可能只写一部分，没写到的地方要保持原值。
 * 取值与 include/CL/cl.h 的 CL_MEM_READ_ONLY（1u << 2）相同，单测逐个对照。纯函数是为了
 * 主机单测能核对方向（test_copy_direction），不建 D3D 设备 */
#define RUSTICL_D3D10_MEM_READ_ONLY (1u << 2)

static inline bool
rusticl_d3d10_copy_back(uint32_t flags)
{
   return (flags & RUSTICL_D3D10_MEM_READ_ONLY) == 0;
}

/* ---- CPU 暂存的拷贝计划 -------------------------------------------------------
 *
 * 计划只是算术：主机缓冲按紧排布局，行字节 = 宽 x 每像素字节（缓冲是整个字节数），行数、
 * 层数与总字节由子资源的大小算出；搬运按行分块，一块最多 RUSTICL_D3D10_COPY_CHUNK_ROWS
 * 行，进程内一份主机缓冲也不用为一次拷贝开得比一块还多。计划写成纯函数是为了主机单测：
 * 不建 D3D 设备也能核对行数、行距、字节数与分块数。 */
#define RUSTICL_D3D10_COPY_CHUNK_ROWS 64u

struct rusticl_d3d10_copy_plan {
   uint64_t row_bytes;   /* 紧排的一行字节数 */
   uint64_t slice_bytes; /* 紧排的一层字节数，即 row_bytes x rows */
   uint64_t total_bytes; /* 整个子资源的紧排字节数 */
   uint32_t rows;        /* 一份子资源的行数，缓冲为 1 */
   uint32_t slices;      /* 层数，二维纹理与缓冲为 1，三维纹理为深 */
   uint32_t chunk_rows;  /* 一次搬运最多几行 */
   uint32_t chunks;      /* 搬运次数 = ceil(rows / chunk_rows) x slices */
};

static inline const char *
rusticl_d3d10_copy_plan(uint32_t dimension, uint32_t width, uint32_t height,
                        uint32_t depth, uint32_t bytes_per_element,
                        struct rusticl_d3d10_copy_plan *out)
{
   uint32_t rows, slices;

   if (out == NULL)
      return "copy plan output pointer is NULL";

   memset(out, 0, sizeof(*out));

   if (bytes_per_element == 0)
      return "bytes per element is 0";

   switch (dimension) {
   case RUSTICL_D3D10_DIMENSION_BUFFER:
      /* 缓冲的一行就是整个字节数：Map 出来的只有一段连续内存 */
      out->row_bytes = width;
      rows = 1;
      slices = 1;
      break;
   case RUSTICL_D3D10_DIMENSION_TEXTURE2D:
   case RUSTICL_D3D10_DIMENSION_TEXTURE3D:
      out->row_bytes = (uint64_t)width * bytes_per_element;
      rows = height;
      slices = dimension == RUSTICL_D3D10_DIMENSION_TEXTURE3D ? depth : 1u;
      break;
   default:
      return "resource dimension has no STAGING copy";
   }

   if (out->row_bytes == 0 || rows == 0 || slices == 0)
      return "subresource has an empty extent";

   out->rows = rows;
   out->slices = slices;
   if (rusticl_d3d11_packed_size(out->row_bytes, rows, slices,
                                 &out->total_bytes) != NULL)
      return "subresource size overflows 64 bits";
   out->slice_bytes = out->row_bytes * rows;

   out->chunk_rows = rows < RUSTICL_D3D10_COPY_CHUNK_ROWS
                        ? rows
                        : RUSTICL_D3D10_COPY_CHUNK_ROWS;
   out->chunks = ((rows + out->chunk_rows - 1) / out->chunk_rows) * slices;

   return NULL;
}

/* 子资源号是不是这份资源的有效下标。D3D10 的子资源号与 D3D11 同一算式：mip + array 层 x
 * mip 层数（um/d3d10.h 的 D3D10CalcSubresource）。mip_levels 为 0（完整链、层数未解出）时
 * 上限不明，不在这里拒，交给形状检查。乘积按 64 位算，不会回绕 */
static inline const char *
rusticl_d3d10_check_subresource(uint32_t subresource, uint32_t mip_levels,
                                uint32_t array_size)
{
   if (mip_levels == 0)
      return NULL;
   return (uint64_t)subresource < (uint64_t)mip_levels * (uint64_t)array_size
             ? NULL
             : "subresource is not a valid subresource index of the resource "
               "(mip levels x array layers)";
}

/* 共享句柄是不是能交给导入侧的 32 位全局共享句柄：0 打不开任何分配，高 32 位不为 0 的
 * 值不是 D3DKMT_HANDLE（调用方没截好）。通过时返回 NULL，原因里写清楚是哪一种 */
static inline const char *
rusticl_d3d10_check_global_handle(uint64_t handle)
{
   if (handle == 0)
      return "the shared handle of the D3D10 resource is 0";

   return handle <= RUSTICL_D3D10_GLOBAL_HANDLE_MAX
             ? NULL
             : "the shared handle of the D3D10 resource is wider than 32 bits "
               "(a D3DKMT_HANDLE is 32 bits)";
}

/* 格式表与 D3D11 共用：DXGI 的格式取值两边相同，能导入的那 7 种也一样。表外的格式返回原因
 * 文字并且不写出参 */
static inline const char *
rusticl_d3d10_cl_format(uint32_t dxgi_format, uint32_t *cl_order,
                        uint32_t *cl_type)
{
   return rusticl_d3d11_cl_format(dxgi_format, cl_order, cl_type);
}

/* 同步走哪条路。D3D10 没有可共享的监视栅栏，只有"应用自己同步"与"事件查询"两种；两个
 * 取值进日志与单测，Rust 侧比对着同一组数让人看 */
#define RUSTICL_D3D10_PATH_USER_SYNC 0x1u
#define RUSTICL_D3D10_PATH_EVENT_QUERY 0x3u

/* 选路：CL_CONTEXT_INTEROP_USER_SYNC 为真时实现不做同步；为假时用事件查询 */
static inline uint32_t
rusticl_d3d10_sync_path(bool user_sync)
{
   return user_sync ? RUSTICL_D3D10_PATH_USER_SYNC
                    : RUSTICL_D3D10_PATH_EVENT_QUERY;
}

/* acquire 与 release 的记账判定。d3d10 = 对象是不是按 D3D10 的共享纹理建的，
 * acquired = 现在是不是已由 CL 持有，duplicate = 同一个对象在表里出现了两次，
 * acquire = 这一次是 acquire 还是 release。通过时返回 NULL */
static inline const char *
rusticl_d3d10_check_state(bool d3d10, bool acquired, bool duplicate, bool acquire)
{
   if (!d3d10)
      return "memory object was not created from a D3D10 shared texture";

   if (acquire) {
      if (acquired)
         return "memory object is already acquired";
      if (duplicate)
         return "memory object is listed more than once in "
                "clEnqueueAcquireD3D10ObjectsKHR";
   } else {
      if (!acquired)
         return "memory object is not acquired";
      if (duplicate)
         return "memory object is listed more than once in "
                "clEnqueueReleaseD3D10ObjectsKHR";
   }

   return NULL;
}

#ifdef _WIN32
/* 取适配器 LUID。source 是 RUSTICL_D3D10_SOURCE_*，object 是 ID3D10Device 或
 * IDXGIAdapter。通过时把 luid 写满 8 字节并返回 NULL；失败时返回原因，luid 不动。
 * COM 调用与 D3D11 的 rusticl_d3d11_adapter_luid 相同，那一支按这里换算出的源类型做 */
const char *rusticl_d3d10_adapter_luid(uint32_t source, void *object, uint8_t *luid);

/* 取一次、放一次 COM 引用。上下文属性 CL_CONTEXT_D3D10_DEVICE_KHR 交进来的设备由本实现
 * 持有，应用可以建完上下文就把自己的引用放掉。D3D10 的设备是 IUnknown，与 D3D11 的调用
 * 相同，这里的两个入口只是让 Rust 侧按 API 分开写 */
void rusticl_d3d10_retain_object(void *object);
void rusticl_d3d10_release_object(void *object);

/* 取资源描述：ID3D10Resource::GetType 定维度，再按维度调对应接口的 GetDesc。通过时写满
 * info 并返回 NULL */
const char *rusticl_d3d10_resource_desc(void *resource,
                                        struct rusticl_d3d10_resource_info *info);

/* 取全局共享句柄（IDXGIResource::GetSharedHandle）。资源不是按共享标志建的时候这一步失败，
 * 失败时往 hresult 写 HRESULT，日志里与 MiscFlags 一起写出去。取到的句柄不是进程句柄，
 * 不需要也不能 CloseHandle */
const char *rusticl_d3d10_shared_handle(void *resource, uint64_t *handle,
                                        uint32_t *hresult);

/* 资源是不是 device（上下文属性 CL_CONTEXT_D3D10_DEVICE_KHR 的值）建的。是时返回 NULL，
 * 否则返回原因文字。另一台 D3D10 设备建的资源不能交给这个上下文：acquire 与 release 的
 * 同步排在上下文那台设备上，对资源所在设备的命令不起作用 */
const char *rusticl_d3d10_check_resource_device(void *resource, void *device);

/* ---- acquire 与 release 的同步 ------------------------------------------------
 *
 * 一个 CL 上下文一份同步状态，第一次 acquire 时建一次，之后复用，上下文销毁时毁。
 * D3D10 没有可共享的监视栅栏，同步只用事件查询：acquire 在应用线程上对上下文的
 * ID3D10Device 调 Flush，再 End 一个 D3D10_QUERY_EVENT，CPU 轮询 GetData 到它完成，
 * 此前的全部 D3D10 命令就都做完了；release 只把 CL 队列排空。
 *
 * 结构不透明：里面是 ID3D10Device 的 COM 指针、一个 D3D10 的查询对象与一把锁。
 * D3D10 的设备同一时刻只许一个线程调用，所以持锁才调 drain。
 */

struct rusticl_d3d10_sync;

/* 建同步状态。device 是上下文属性 CL_CONTEXT_D3D10_DEVICE_KHR 交进来的 ID3D10Device，
 * 取一份引用存进状态。通过返回 0 并写 out_sync；失败返回 -1，往 out_reason 写原因（英文，
 * 静态串）、out_hresult 写 HRESULT */
int rusticl_d3d10_sync_init(void *device, struct rusticl_d3d10_sync **out_sync,
                            const char **out_reason, uint32_t *out_hresult);

void rusticl_d3d10_sync_destroy(struct rusticl_d3d10_sync *sync);

/* 同步状态的锁（SRWLOCK，独占，不可重入，由加锁的线程放锁）。持锁时才许调 drain：
 * 它调用应用的设备，立即设备同一时刻只许一个线程调用。sync 为 NULL 时两函数什么也不做 */
void rusticl_d3d10_sync_lock(struct rusticl_d3d10_sync *sync);
void rusticl_d3d10_sync_unlock(struct rusticl_d3d10_sync *sync);

/* 事件查询：Flush 设备，End 一个 D3D10_QUERY_EVENT，再轮询 GetData 到 S_OK。查询对象
 * 惰性建一个，随状态一起毁。成功返回 0；设备丢失或查询坏了返回 -1 并往 hresult 写 HRESULT。
 * 持锁时调，只在应用调用 acquire 或 release 的线程上 */
int rusticl_d3d10_sync_drain(struct rusticl_d3d10_sync *sync, uint32_t *hresult);

/* ---- CPU 暂存的拷贝（第二期） --------------------------------------------------
 *
 * 一个拷贝式对象一份：应用资源的一份引用与子资源号，加上那份 STAGING 资源。结构不透明。
 * 建在应用调用 clCreateFromD3D10* 的线程上（只用 ID3D10Device，不碰查询对象）；拷入拷出
 * 持 rusticl_d3d10_sync_lock、在应用调用 acquire 或 release 的线程上调，用同步状态里的
 * 那台设备；毁只放 COM 引用，任意线程可调。 */
struct rusticl_d3d10_copy;

/* 建 CPU 暂存：在 device 上建一份与该子资源同大小、同格式的 STAGING 资源。缓冲宽是字节数、
 * 二维与三维纹理单 mip、单层，CPU 可读可写，无绑定标志。bytes_per_element 是每个像素的
 * 字节数，缓冲给 1。通过时写 out_copy 并返回 NULL，失败时往 out_hresult 写 HRESULT */
const char *rusticl_d3d10_copy_create_staging(
   void *device, void *resource, uint32_t subresource,
   const struct rusticl_d3d10_resource_info *info,
   const struct rusticl_d3d11_subresource_geom *geom, uint32_t bytes_per_element,
   struct rusticl_d3d10_copy **out_copy, uint32_t *out_hresult);

/* 放 STAGING 资源与应用资源的引用 */
void rusticl_d3d10_copy_destroy(struct rusticl_d3d10_copy *copy);

/* 紧排主机缓冲的字节数：与 rusticl_d3d10_copy_plan 的 total_bytes 相同。不是 CPU 暂存时
 * 返回 0 */
uint64_t rusticl_d3d10_copy_host_size(const struct rusticl_d3d10_copy *copy);

/* 持锁调，下载（acquire）：CopySubresourceRegion(STAGING ← 应用子资源)，Map(READ) 等它
 * 做完，按 Map 的行距与层距分块搬进紧排的 host。本函数阻塞到 D3D10 做完这次拷贝。失败时
 * 往 out_hresult 写 HRESULT 并返回原因 */
const char *rusticl_d3d10_copy_download(struct rusticl_d3d10_sync *sync,
                                        struct rusticl_d3d10_copy *copy, void *host,
                                        uint64_t host_size, uint32_t *out_hresult);

/* 持锁调，上传（release）：Map(WRITE) STAGING，从紧排的 host 分块搬进去，Unmap，再
 * CopySubresourceRegion(应用子资源 ← STAGING)。拷贝只排队不等待 */
const char *rusticl_d3d10_copy_upload(struct rusticl_d3d10_sync *sync,
                                      struct rusticl_d3d10_copy *copy,
                                      const void *host, uint64_t host_size,
                                      uint32_t *out_hresult);
#endif

#endif /* RUSTICL_D3D10_H */
