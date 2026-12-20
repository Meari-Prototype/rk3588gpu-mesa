/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9 媒体表面互操作的参数判定。
 *
 * cl_khr_dx9_media_sharing 的入口收的是 IDirect3DDevice9、IDirect3DDevice9Ex 这类 COM 指针
 * 与一个适配器类型表。判定的返回值是原因文字：NULL 表示通过，其余是要写进日志的英文原因。
 * Rust 侧自己补上对象名、字段名与取值。本头只依赖标准头，主机单测 rusticl_dx9_test.c 直接
 * 包含；取 LUID 的 COM 调用在 rusticl_dx9.c，只在 Windows 上编。
 *
 * 适配器类型、设备集与三个上下文键的取值与 include/CL/cl_dx9_media_sharing.h 相同，单测逐个
 * 对照那个头。cl_intel_dx9_media_sharing 的同类取值（0x4022 等）不在本实现的表里，按表外
 * 取值拒绝。
 */
// 文档：CMP-FEAT-DX9

#ifndef RUSTICL_DX9_H
#define RUSTICL_DX9_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 入口在应用线程上等什么、拷回这一步要不要做（三种 D3D 互操作共用的纯判定，只依赖标准头） */
#include "rusticl_d3d_wait.h"

/* 三种适配器类型（include/CL/cl_dx9_media_sharing.h 的 cl_dx9_media_adapter_type_khr） */
#define RUSTICL_DX9_ADAPTER_D3D9 0x2020u
#define RUSTICL_DX9_ADAPTER_D3D9EX 0x2021u
#define RUSTICL_DX9_ADAPTER_DXVA 0x2022u

/* 两个设备集（同一个头的 cl_dx9_media_adapter_set_khr） */
#define RUSTICL_DX9_SET_PREFERRED 0x2023u
#define RUSTICL_DX9_SET_ALL 0x2024u

/* 三个上下文适配器键（同一个头的 cl_context_info 一组）。三者都是 clCreateContext 的属性名，
 * clGetContextInfo 的查询项表里没有它们
 * [参考: OpenCL 规范 opencl_platform_layer.asciidoc] */
#define RUSTICL_DX9_CONTEXT_D3D9 0x2025u
#define RUSTICL_DX9_CONTEXT_D3D9EX 0x2026u
#define RUSTICL_DX9_CONTEXT_DXVA 0x2027u

/* LUID 是 8 字节：低 32 位在前，高 32 位在后，与 D3D11、D3D10 一侧同一写法 */
#define RUSTICL_DX9_LUID_SIZE 8u

/* 适配器类型：规范的三项之内才认，表外的取值（含 cl_intel_dx9_media_sharing 的 0x4022）
 * 报 CL_INVALID_VALUE
 * [参考: OpenCL 规范 opencl_platform_layer.asciidoc] */
static inline const char *
rusticl_dx9_check_adapter_type(uint32_t adapter_type)
{
   switch (adapter_type) {
   case RUSTICL_DX9_ADAPTER_D3D9:
   case RUSTICL_DX9_ADAPTER_D3D9EX:
   case RUSTICL_DX9_ADAPTER_DXVA:
      return NULL;
   default:
      return "media adapter type is neither CL_ADAPTER_D3D9_KHR, "
             "CL_ADAPTER_D3D9EX_KHR nor CL_ADAPTER_DXVA_KHR";
   }
}

/* 本实现支持的适配器类型：D3D9 与 D3D9Ex 两种。
 *
 * DXVA 不支持。IDXVAHD_Device 只继承 IUnknown，没有取得 D3D 设备或适配器的方法，判不出它在哪个
 * 适配器上，也就取不到可比的 LUID [参考: IDXVAHD_Device 文档]。
 * 规范允许实现不必支持全部适配器类型
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]，所以
 * 设备查询里 DXVA 项不对应任何设备，上下文属性 CL_CONTEXT_ADAPTER_DXVA_KHR 与按 DXVA 建表面
 * 各自拒绝。 */
static inline const char *
rusticl_dx9_check_adapter_type_supported(uint32_t adapter_type)
{
   const char *reason = rusticl_dx9_check_adapter_type(adapter_type);

   if (reason != NULL)
      return reason;

   if (adapter_type == RUSTICL_DX9_ADAPTER_DXVA)
      return "CL_ADAPTER_DXVA_KHR is not supported: IDXVAHD_Device has no method "
             "to tell which D3D9 adapter it is on, so its adapter LUID cannot be "
             "matched";

   return NULL;
}

/* 设备集：两种都回同一台设备。本实现的设备按适配器 LUID 匹配，一个适配器只有一台 OpenCL
 * 设备，所以"首选"与"全部"的结果相同 */
static inline const char *
rusticl_dx9_check_adapter_set(uint32_t set)
{
   switch (set) {
   case RUSTICL_DX9_SET_PREFERRED:
   case RUSTICL_DX9_SET_ALL:
      return NULL;
   default:
      return "media adapter set is neither "
             "CL_PREFERRED_DEVICES_FOR_DX9_MEDIA_ADAPTER_KHR nor "
             "CL_ALL_DEVICES_FOR_DX9_MEDIA_ADAPTER_KHR";
   }
}

/* 适配器对象：空的 D3D9 设备取不到 LUID */
static inline const char *
rusticl_dx9_check_adapter_object(uint64_t object)
{
   return object != 0 ? NULL : "D3D9 device object is NULL";
}

/* LUID：全 0 的 LUID 表示"没有适配器"（例如 D3D 驱动还没初始化），不能用来匹配。与 D3D11、
 * D3D10 一侧同一句话 */
static inline const char *
rusticl_dx9_check_luid(uint32_t low, uint32_t high)
{
   return (low == 0 && high == 0) ? "adapter LUID is all zero" : NULL;
}

/* 把 LUID 的两半按小端写进 8 字节，与 rusticl_d3d11_luid_store、rusticl_d3d10_luid_store
 * 逐字节相同：低 32 位在第 0~3 字节，高 32 位在第 4~7 字节
 * （src/gallium/drivers/panfrost/pan_device_id.h 的 panfrost_luid_fill）。两侧都拿同一个适配器
 * 的 LUID 比，字节序错了就永远匹配不上 */
static inline void
rusticl_dx9_luid_store(uint32_t low, uint32_t high, uint8_t *out)
{
   for (unsigned i = 0; i < 4; i++)
      out[i] = (uint8_t)((low >> (8 * i)) & 0xff);
   for (unsigned i = 0; i < 4; i++)
      out[4 + i] = (uint8_t)((high >> (8 * i)) & 0xff);
}

/* 从 num_items 个适配器项里选出第一台与本平台设备同 LUID 的设备序号，没有时返回 -1。
 *
 * types 是每项的类型，item_luids 是每项的 8 字节 LUID（num_items × 8 字节，DXVA 项不看，
 * 填 0 即可）；dev_luids 是每台 OpenCL 设备的 8 字节 LUID（num_devs × 8 字节）。
 *
 * 判定次序：DXVA 项跳过（本实现不支持，见 rusticl_dx9_check_adapter_type_supported）；其余各项
 * 与每台设备逐字节比，第一个相同的项与第一台相同的设备就是结果。全部项都不匹配（含全部是
 * DXVA）时返回 -1，调用方据此返回 CL_DEVICE_NOT_FOUND
 * [参考: OpenCL 规范 opencl_platform_layer.asciidoc]。
 *
 * 一个适配器只有一台 OpenCL 设备，所以设备集不改变结果；多项给出同一台设备时取第一项。 */
static inline int
rusticl_dx9_select_device(const uint32_t *types, const uint8_t *item_luids,
                          uint32_t num_items, const uint8_t *dev_luids,
                          uint32_t num_devs)
{
   for (uint32_t i = 0; i < num_items; i++) {
      if (types[i] == RUSTICL_DX9_ADAPTER_DXVA)
         continue;

      for (uint32_t d = 0; d < num_devs; d++) {
         bool same = true;

         for (unsigned b = 0; b < RUSTICL_DX9_LUID_SIZE; b++) {
            if (item_luids[i * RUSTICL_DX9_LUID_SIZE + b] !=
                dev_luids[d * RUSTICL_DX9_LUID_SIZE + b]) {
               same = false;
               break;
            }
         }

         if (same)
            return (int)d;
      }
   }

   return -1;
}

/* clCreateContext 收 CL_CONTEXT_ADAPTER_D3D9_KHR 或 CL_CONTEXT_ADAPTER_D3D9EX_KHR 时，这台
 * D3D9 设备要能与上下文的每台 OpenCL 设备互操作，否则返回 CL_INVALID_DX9_MEDIA_ADAPTER_KHR
 * [参考: OpenCL 规范 opencl_platform_layer.asciidoc]。
 * 本实现的共享靠全局共享句柄在 OpenCL 设备的适配器上打开 D3D 的分配，只有同一个适配器上的
 * 设备能互操作，所以按适配器 LUID 判，与 clGetDeviceIDsFromDX9MediaAdapterKHR 同一判据。
 * 比较方式与 rusticl_d3d11_check_context_luid、rusticl_d3d10_check_context_luid 相同，原因
 * 文字按 D3D9 写：日志要能分辨是哪一种互操作的上下文被拒。cl_has_luid 为假表示这台 OpenCL
 * 设备不报 LUID（例如 x64 档的 llvmpipe），它不在任何适配器上，与哪台 D3D9 设备都不能互操作 */
static inline const char *
rusticl_dx9_check_context_luid(const uint8_t *d3d_luid, bool cl_has_luid,
                               const uint8_t *cl_luid)
{
   if (!cl_has_luid)
      return "the OpenCL device reports no adapter LUID, so it cannot share "
             "resources with any D3D9 device";

   for (unsigned i = 0; i < RUSTICL_DX9_LUID_SIZE; i++) {
      if (d3d_luid[i] != cl_luid[i])
         return "the D3D9 device is on another adapter than the OpenCL device "
                "(adapter LUIDs differ)";
   }

   return NULL;
}

/* clCreateContext 的三个 D3D9 适配器属性互斥，与 D3D10、D3D11、OpenGL 的互操作也互斥，同时
 * 指定时返回 CL_INVALID_OPERATION。
 *
 * 三个属性之间互斥：一个上下文只能建在一个媒体适配器上，规范要求"从该适配器建上下文"才能建
 * 该适配器的表面 [参考: OpenCL 规范 cl_khr_dx9_media_sharing.asciidoc]，
 * 一次指定两个适配器无法满足。
 * 与别的图形 API 互斥：D3D10 与 D3D11 两节各自规定"与另一个图形 API 的互操作同时指定"回
 * CL_INVALID_OPERATION [参考: OpenCL 规范 opencl_platform_layer.asciidoc]，
 * D3D9 是其中之一；D3D9 一节没有单列这一条，按同一规则处理，原因里写明依据。
 *
 * 六个参数是属性的原值，0 表示没有指定（属性的缺省值是 NULL，值为 NULL 等于没指定）。冲突时
 * conflict_field 指向冲突那一项的属性名（静态英文串），conflict_value 是该属性的原值；不冲突
 * 时两者都不动。判定次序：先三个 D3D9 属性之间，按 D3D9、D3D9Ex、DXVA 的次序找第二个非空的
 * 项；再依次与 D3D10、D3D11、OpenGL 比。 */
static inline const char *
rusticl_dx9_check_context_interop(uint64_t d3d9, uint64_t d3d9ex, uint64_t dxva,
                                  uint64_t d3d10, uint64_t d3d11, uint64_t gl,
                                  const char **conflict_field,
                                  uint64_t *conflict_value)
{
   const uint64_t dx9[3] = {d3d9, d3d9ex, dxva};
   const char *const names[3] = {"CL_CONTEXT_ADAPTER_D3D9_KHR",
                                 "CL_CONTEXT_ADAPTER_D3D9EX_KHR",
                                 "CL_CONTEXT_ADAPTER_DXVA_KHR"};
   unsigned first = 3, second = 3;

   for (unsigned i = 0; i < 3; i++) {
      if (dx9[i] == 0)
         continue;
      if (first == 3)
         first = i;
      else if (second == 3)
         second = i;
   }

   if (second != 3) {
      *conflict_field = names[second];
      *conflict_value = dx9[second];
      return "two D3D9 media adapter properties are both specified; a context "
             "can be created on only one media adapter";
   }

   if (first == 3)
      return NULL;

   if (d3d10 != 0) {
      *conflict_field = "CL_CONTEXT_D3D10_DEVICE_KHR";
      *conflict_value = d3d10;
      return "D3D9 media adapter interoperability and D3D10 interoperability "
             "(CL_CONTEXT_D3D10_DEVICE_KHR) are both specified";
   }

   if (d3d11 != 0) {
      *conflict_field = "CL_CONTEXT_D3D11_DEVICE_KHR";
      *conflict_value = d3d11;
      return "D3D9 media adapter interoperability and D3D11 interoperability "
             "(CL_CONTEXT_D3D11_DEVICE_KHR) are both specified";
   }

   if (gl != 0) {
      *conflict_field = "CL_GL_CONTEXT_KHR";
      *conflict_value = gl;
      return "D3D9 media adapter interoperability and OpenGL interoperability "
             "are both specified";
   }

   return NULL;
}

/* ---- 媒体表面：格式、池、平面、共享句柄与记账 --------------------------- */

/* D3DFORMAT 的原值（Windows SDK 的 shared/d3d9types.h）。本头只依赖标准头（非 Windows 上
 * 也要编），所以按数值写一份；主机单测 rusticl_dx9_test.c 逐个对照 SDK 的同名常量。
 * 列出的格式是本项目 D3D9 共享格式互映表（rk3588gpu-win/docs/d3d9/resources/shared-offer/README.md）
 * 与扩展的 D3D9 / FourCC 格式表里出现过的那些。 */
#define RUSTICL_DX9_FMT_UNKNOWN 0u
#define RUSTICL_DX9_FMT_A8R8G8B8 21u
#define RUSTICL_DX9_FMT_X8R8G8B8 22u
#define RUSTICL_DX9_FMT_R5G6B5 23u
#define RUSTICL_DX9_FMT_A1R5G5B5 25u
#define RUSTICL_DX9_FMT_A4R4G4B4 26u
#define RUSTICL_DX9_FMT_A8 28u
#define RUSTICL_DX9_FMT_A2B10G10R10 31u
#define RUSTICL_DX9_FMT_A8B8G8R8 32u
#define RUSTICL_DX9_FMT_X8B8G8R8 33u
#define RUSTICL_DX9_FMT_G16R16 34u
#define RUSTICL_DX9_FMT_A16B16G16R16 36u
#define RUSTICL_DX9_FMT_L8 50u
#define RUSTICL_DX9_FMT_A8L8 51u
#define RUSTICL_DX9_FMT_D24S8 75u
#define RUSTICL_DX9_FMT_D16 80u
#define RUSTICL_DX9_FMT_L16 81u
#define RUSTICL_DX9_FMT_D32F_LOCKABLE 82u
#define RUSTICL_DX9_FMT_R16F 111u
#define RUSTICL_DX9_FMT_G16R16F 112u
#define RUSTICL_DX9_FMT_A16B16G16R16F 113u
#define RUSTICL_DX9_FMT_R32F 114u
#define RUSTICL_DX9_FMT_G32R32F 115u
#define RUSTICL_DX9_FMT_A32B32G32R32F 116u
/* MAKEFOURCC('N','V','1','2') 与 MAKEFOURCC('Y','V','1','2') */
#define RUSTICL_DX9_FMT_NV12 0x3231564Eu
#define RUSTICL_DX9_FMT_YV12 0x32315659u

/* D3DPOOL 的原值（shared/d3d9types.h）。只有 D3DPOOL_DEFAULT 能共享 */
#define RUSTICL_DX9_POOL_DEFAULT 0u
#define RUSTICL_DX9_POOL_MANAGED 1u
#define RUSTICL_DX9_POOL_SYSTEMMEM 2u
#define RUSTICL_DX9_POOL_SCRATCH 3u

/* OpenCL 的通道顺序与通道类型（include/CL/cl.h）：本头不带 CL 头，单测逐个对照 */
#define RUSTICL_DX9_CL_R 0x10B0u
#define RUSTICL_DX9_CL_RG 0x10B2u
#define RUSTICL_DX9_CL_RGBA 0x10B5u
#define RUSTICL_DX9_CL_BGRA 0x10B6u
#define RUSTICL_DX9_CL_UNORM_INT8 0x10D2u

/* DXGI 格式的原值（shared/dxgiformat.h），用于核对本驱动的 D3D9 格式互映表与
 * gallium 的线性导入表。NV12 是 103，在导入处按平面单独走，不在 8 种线性格式表里 */
#define RUSTICL_DX9_DXGI_B8G8R8A8_UNORM 87u
#define RUSTICL_DX9_DXGI_R8G8B8A8_UNORM 28u
#define RUSTICL_DX9_DXGI_NV12 103u

/* 共享句柄的位宽：D3D9Ex 的 pSharedHandle 交回的是 D3DKMT 的 32 位全局共享句柄，
 * 与 D3D10 的 IDXGIResource::GetSharedHandle 同一种。高 32 位不为 0 的值不是这种句柄 */
#define RUSTICL_DX9_GLOBAL_HANDLE_MAX 0xffffffffull

/* 从 IDirect3DSurface9 取的描述。C 侧填，Rust 侧按它判池、格式与宽高 */
struct rusticl_dx9_surface_info {
   uint32_t format;            /* D3DFORMAT 原值 */
   uint32_t pool;              /* D3DPOOL 原值 */
   uint32_t width;
   uint32_t height;
   uint32_t multisample_type;  /* D3DMULTISAMPLE_TYPE 原值 */
   uint32_t usage;             /* DWORD Usage */
};

/* 本项目的 D3D9 驱动能共享的 D3D9 格式到 DXGI 格式的互映（D3D9Alloc.h 的 format_to_dxgi，
 * 表见 [参考: rk3588gpu-win/docs/d3d9/resources/shared-offer/README.md]）。
 * 表外的格式本驱动按 no-dxgi-format 不共享 */
static inline bool
rusticl_dx9_dxgi_from_format(uint32_t format, uint32_t *dxgi)
{
   switch (format) {
   case RUSTICL_DX9_FMT_A8R8G8B8:
      *dxgi = 87u; /* B8G8R8A8_UNORM */
      return true;
   case RUSTICL_DX9_FMT_X8R8G8B8:
      *dxgi = 88u; /* B8G8R8X8_UNORM */
      return true;
   case RUSTICL_DX9_FMT_A8B8G8R8:
      *dxgi = 28u; /* R8G8B8A8_UNORM */
      return true;
   case RUSTICL_DX9_FMT_A16B16G16R16:
      *dxgi = 11u; /* R16G16B16A16_UNORM */
      return true;
   case RUSTICL_DX9_FMT_R5G6B5:
      *dxgi = 85u; /* B5G6R5_UNORM */
      return true;
   case RUSTICL_DX9_FMT_A1R5G5B5:
      *dxgi = 86u; /* B5G5R5A1_UNORM */
      return true;
   case RUSTICL_DX9_FMT_A4R4G4B4:
      *dxgi = 115u; /* B4G4R4A4_UNORM */
      return true;
   case RUSTICL_DX9_FMT_A8:
      *dxgi = 65u; /* A8_UNORM */
      return true;
   case RUSTICL_DX9_FMT_A2B10G10R10:
      *dxgi = 24u; /* R10G10B10A2_UNORM */
      return true;
   default:
      return false;
   }
}

/* gallium panfrost 的线性导入表：8 种线性格式，不含 NV12（NV12 按平面单独走）
 * [参考: src/gallium/drivers/panfrost/pan_resource_ext_mem_win32.h] */
static inline bool
rusticl_dx9_linear_dxgi_format(uint32_t dxgi)
{
   switch (dxgi) {
   case 87:  /* B8G8R8A8_UNORM */
   case 91:  /* B8G8R8A8_UNORM_SRGB */
   case 28:  /* R8G8B8A8_UNORM */
   case 29:  /* R8G8B8A8_UNORM_SRGB */
   case 24:  /* R10G10B10A2_UNORM */
   case 10:  /* R16G16B16A16_FLOAT */
   case 85:  /* B5G6R5_UNORM */
   case 86:  /* B5G5R5A1_UNORM */
      return true;
   default:
      return false;
   }
}

/* 扩展的 Direct3D 9 格式表里的格式。用来把"不在本驱动的共享表"与"不在扩展的格式表"
 * 分开写原因 [参考: OpenCL 规范 opencl_runtime_layer.asciidoc] */
static inline bool
rusticl_dx9_in_cl_format_table(uint32_t format)
{
   switch (format) {
   case RUSTICL_DX9_FMT_R32F:
   case RUSTICL_DX9_FMT_R16F:
   case RUSTICL_DX9_FMT_L16:
   case RUSTICL_DX9_FMT_A8:
   case RUSTICL_DX9_FMT_L8:
   case RUSTICL_DX9_FMT_G32R32F:
   case RUSTICL_DX9_FMT_G16R16F:
   case RUSTICL_DX9_FMT_G16R16:
   case RUSTICL_DX9_FMT_A8L8:
   case RUSTICL_DX9_FMT_A32B32G32R32F:
   case RUSTICL_DX9_FMT_A16B16G16R16F:
   case RUSTICL_DX9_FMT_A16B16G16R16:
   case RUSTICL_DX9_FMT_A8B8G8R8:
   case RUSTICL_DX9_FMT_X8B8G8R8:
   case RUSTICL_DX9_FMT_A8R8G8B8:
   case RUSTICL_DX9_FMT_X8R8G8B8:
      return true;
   default:
      return false;
   }
}

/* 媒体表面的适配器类型要与上下文一致，DXVA 一律不支持。规范把这两种都归 CL_INVALID_OPERATION
 * （"no devices in context that support adapter_type"）
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc]。
 * has_context 为假表示上下文没带 D3D9 适配器；context_type 只在为真时读 */
static inline const char *
rusticl_dx9_check_surface_adapter(uint32_t adapter_type, bool has_context,
                                  uint32_t context_type)
{
   if (!has_context)
      return "the context was not created with a D3D9 media adapter, so no "
             "device in it supports this adapter type";

   if (adapter_type == RUSTICL_DX9_ADAPTER_DXVA)
      return "no devices in context that support adapter_type: "
             "CL_ADAPTER_DXVA_KHR is not supported";

   if (adapter_type != context_type)
      return "no devices in context that support adapter_type: the context "
             "was created with another D3D9 media adapter type";

   return NULL;
}

/* 表面对象不能为空 */
static inline const char *
rusticl_dx9_check_surface_object(uint64_t object)
{
   return object != 0 ? NULL : "D3D9 media surface pointer is NULL";
}

/* 池：D3DPOOL_DEFAULT 与 D3DPOOL_SYSTEMMEM 两种都收。DEFAULT 池的表面能共享（零拷贝那条
 * 路要它），也能按渲染目标读回（拷贝式那条路）；SYSTEMMEM 的表面本来就能锁，只走拷贝式。
 * MANAGED 与 SCRATCH 不收：MANAGED 由运行时搬，SCRATCH 只给着色器临时用，两者都不在
 * D3D9Ex 的共享与读回这两条路上
 * [参考: D3D9Ex 共享文档 dx9lh.md] */
static inline const char *
rusticl_dx9_check_surface_pool(uint32_t pool)
{
   switch (pool) {
   case RUSTICL_DX9_POOL_DEFAULT:
   case RUSTICL_DX9_POOL_SYSTEMMEM:
      return NULL;
   case RUSTICL_DX9_POOL_MANAGED:
      return "the D3D9 surface is in D3DPOOL_MANAGED; managed surfaces are "
             "neither shared nor read back by D3D9Ex";
   default:
      return "the D3D9 surface is in D3DPOOL_SCRATCH; scratch surfaces are "
             "neither shared nor read back";
   }
}

/* 格式：三个表取交集（扩展的格式表、本驱动的 D3D9 共享表、gallium 的线性导入表）。
 * 拒绝分三种原因写：本驱动不共享、gallium 不导入、扩展的格式表里没有。NV12 收，
 * YV12 是三平面格式不收 */
static inline const char *
rusticl_dx9_check_format(uint32_t format)
{
   uint32_t dxgi;

   if (format == RUSTICL_DX9_FMT_NV12)
      return NULL;

   if (format == RUSTICL_DX9_FMT_YV12)
      return "D3DFMT_YV12 is a three-plane format and the D3D9 driver does not "
             "share it; only NV12 is imported, YV12 is not";

   if (!rusticl_dx9_dxgi_from_format(format, &dxgi))
      return "the D3D9 format is not in the D3D9 share table of this driver "
             "(only A8R8G8B8, A8B8G8R8 and NV12 are imported)";

   if (!rusticl_dx9_linear_dxgi_format(dxgi))
      return "the DXGI format of this D3D9 format is not in the linear import "
             "table of the gallium driver";

   if (!rusticl_dx9_in_cl_format_table(format))
      return "the D3D9 format is not in the D3D9 image format table of the "
             "cl_khr_dx9_media_sharing extension";

   return NULL;
}

/* 平面：NV12 只有亮度（0）与色度（1）两个平面，其余格式只有平面 0
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc] */
static inline const char *
rusticl_dx9_check_plane(uint32_t format, uint32_t plane)
{
   if (format == RUSTICL_DX9_FMT_NV12)
      return plane <= 1 ? NULL
                        : "NV12 has only plane 0 (luma) and plane 1 (chroma)";

   return plane == 0 ? NULL
                     : "the D3D9 format is not planar, only plane 0 can be "
                       "imported";
}

/* 平面换成 OpenCL 的图像格式。调用前 format 与 plane 已判过；NV12 平面 0 是 R8_UNORM，
 * 平面 1 是 R8G8_UNORM，A8R8G8B8 对 CL_BGRA、A8B8G8R8 对 CL_RGBA，都是 UNORM_INT8
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc] */
static inline const char *
rusticl_dx9_cl_format(uint32_t format, uint32_t plane, uint32_t *cl_order,
                      uint32_t *cl_type)
{
   switch (format) {
   case RUSTICL_DX9_FMT_A8R8G8B8:
      *cl_order = RUSTICL_DX9_CL_BGRA;
      *cl_type = RUSTICL_DX9_CL_UNORM_INT8;
      return NULL;
   case RUSTICL_DX9_FMT_A8B8G8R8:
      *cl_order = RUSTICL_DX9_CL_RGBA;
      *cl_type = RUSTICL_DX9_CL_UNORM_INT8;
      return NULL;
   case RUSTICL_DX9_FMT_NV12:
      *cl_order = plane == 1 ? RUSTICL_DX9_CL_RG : RUSTICL_DX9_CL_R;
      *cl_type = RUSTICL_DX9_CL_UNORM_INT8;
      return NULL;
   default:
      return "the D3D9 format has no OpenCL image format";
   }
}

/* 平面在表面里的宽高：NV12 平面 0 是宽 × 高，平面 1 是半宽 × 半高；其余格式为宽 × 高。
 * 色度平面的偏移、行距与对齐高度由 gallium 从建侧的私有数据算，这里只给 OpenCL 图像的
 * 宽高 [参考: OpenCL 规范 opencl_runtime_layer.asciidoc] */
static inline void
rusticl_dx9_plane_extent(uint32_t format, uint32_t plane, uint32_t width,
                         uint32_t height, uint32_t *out_width,
                         uint32_t *out_height)
{
   if (format == RUSTICL_DX9_FMT_NV12 && plane == 1) {
      *out_width = width / 2;
      *out_height = height / 2;
      return;
   }

   *out_width = width;
   *out_height = height;
}

/* 共享句柄的位宽：0 表示表面没有共享句柄，这条不再是拒绝的理由——没有共享句柄的表面走
 * 拷贝式路径（见下面的"资源走哪条路"一节）。高 32 位不为 0 的值不是 D3DKMT_HANDLE（调用方
 * 没截好），仍按 CL_INVALID_DX9_MEDIA_SURFACE_KHR 拒绝
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc] */
static inline const char *
rusticl_dx9_check_surface_handle(uint64_t handle)
{
   return handle <= RUSTICL_DX9_GLOBAL_HANDLE_MAX
             ? NULL
             : "the shared handle of the D3D9 media surface is wider than 32 "
               "bits (a D3DKMT_HANDLE is 32 bits)";
}

/* ---- 资源走哪条路（第二期：D3D9 的 CPU 暂存） ----------------------------------
 *
 * 与 D3D10 一侧同一取舍：带共享句柄的 DEFAULT 池表面按全局共享句柄打开应用的表面本身
 * （零拷贝，原有做法）；其余表面另建一份同格式、同大小的 SYSTEMMEM 表面，在 acquire 与
 * release 两个边界上经 CPU 拷：
 *   - 零拷贝：shared_handle 非空，且表面在 D3DPOOL_DEFAULT。
 *   - CPU 暂存：其余可读回的表面。DEFAULT 池的表面要有 D3DUSAGE_RENDERTARGET 才读得回来
 *     （IDirect3DDevice9::GetRenderTargetData 只认渲染目标 [参考: IDirect3DDevice9::
 *     GetRenderTargetData 文档]）；SYSTEMMEM 的表面本来就能锁，没有这一条限制。读回走
 *     SYSTEMMEM 的暂存表面：acquire 时 GetRenderTargetData 再 LockRect(READONLY)，release
 *     时 LockRect 写入再 UpdateSurface 交回应用的表面。
 *
 * 为什么 release 不用 UpdateSurface 以外的方法：UpdateSurface 是从 SYSTEMMEM 表面写回
 * DEFAULT 池表面的唯一入口；它要求源与目标同格式、同大小，两者都不是多重采样，本实现建的
 * 暂存表面按同一个格式与平面大小建，这三条恒成立。 */
#define RUSTICL_DX9_ROUTE_NONE 0u
#define RUSTICL_DX9_ROUTE_ZERO_COPY 1u
#define RUSTICL_DX9_ROUTE_CPU_STAGING 3u

/* D3DUSAGE 里与读回有关的一位（shared/d3d9types.h）：带它的 DEFAULT 池表面能当渲染目标，
 * 也就能经 GetRenderTargetData 读回 */
#define RUSTICL_DX9_USAGE_RENDERTARGET 0x00000001u

/* 选路：看池、D3DUSAGE 与有没有共享句柄。返回 RUSTICL_DX9_ROUTE_NONE 表示这种表面仍不收
 * （原因见 rusticl_dx9_route_reason） */
static inline uint32_t
rusticl_dx9_route(uint32_t pool, uint32_t usage, uint32_t has_shared_handle)
{
   if (has_shared_handle != 0 && pool == RUSTICL_DX9_POOL_DEFAULT)
      return RUSTICL_DX9_ROUTE_ZERO_COPY;

   if (pool == RUSTICL_DX9_POOL_SYSTEMMEM ||
       (pool == RUSTICL_DX9_POOL_DEFAULT &&
        (usage & RUSTICL_DX9_USAGE_RENDERTARGET) != 0))
      return RUSTICL_DX9_ROUTE_CPU_STAGING;

   return RUSTICL_DX9_ROUTE_NONE;
}

/* 选路的理由，写进选路日志。与 rusticl_dx9_route 同一组输入、同一个判定顺序 */
static inline const char *
rusticl_dx9_route_reason(uint32_t pool, uint32_t usage,
                         uint32_t has_shared_handle)
{
   if (has_shared_handle != 0 && pool == RUSTICL_DX9_POOL_DEFAULT)
      return "default-pool surface with a shared handle is opened by its "
             "global shared handle";

   if (pool == RUSTICL_DX9_POOL_SYSTEMMEM)
      return "system-memory surface has no shared handle, its plane is copied "
             "through a system-memory staging surface on the CPU";

   if (pool == RUSTICL_DX9_POOL_DEFAULT &&
       (usage & RUSTICL_DX9_USAGE_RENDERTARGET) != 0)
      return "default-pool render target without a shared handle is read back "
             "with GetRenderTargetData and written back with UpdateSurface";

   return "the surface is neither a default-pool render target nor a "
          "system-memory surface, D3D9 has no way to read it back";
}

/* ---- 拷贝式的方向 -------------------------------------------------------------
 *
 * 与 D3D10 一侧同一取舍：acquire 一律把表面（或平面）读进 CL 对象；release 只在对象不是
 * CL_MEM_READ_ONLY 时写回，CL_MEM_WRITE_ONLY 也写回（内核可能只写一部分）。取值与
 * include/CL/cl.h 的 CL_MEM_READ_ONLY（1u << 2）相同，单测逐个对照 */
#define RUSTICL_DX9_MEM_READ_ONLY (1u << 2)

static inline bool
rusticl_dx9_copy_back(uint32_t flags)
{
   return (flags & RUSTICL_DX9_MEM_READ_ONLY) == 0;
}

/* ---- CPU 暂存的拷贝计划 -------------------------------------------------------
 *
 * 主机缓冲按平面紧排：行字节 = 平面宽 x 每像素字节（NV12 的色度平面是半宽、2 字节），行数
 * 是平面高。搬运按行分块，一块最多 RUSTICL_DX9_COPY_CHUNK_ROWS 行。与 D3D10 一侧同一目的：
 * 计划写成纯函数，主机单测不建 D3D 设备也能核对行数、行距、字节数与分块数。 */
#define RUSTICL_DX9_COPY_CHUNK_ROWS 64u

/* 平面在表面里的每像素字节：A8R8G8B8 与 A8B8G8R8 是 4 字节，NV12 平面 0 是 1 字节、平面 1
 * 是 2 字节（一个像素两个通道）
 * [参考: OpenCL 规范 opencl_runtime_layer.asciidoc 的 D3D9 格式表] */
static inline uint32_t
rusticl_dx9_plane_bytes_per_pixel(uint32_t format, uint32_t plane)
{
   switch (format) {
   case RUSTICL_DX9_FMT_A8R8G8B8:
   case RUSTICL_DX9_FMT_A8B8G8R8:
      return 4u;
   case RUSTICL_DX9_FMT_NV12:
      return plane == 1 ? 2u : 1u;
   default:
      return 0u;
   }
}

struct rusticl_dx9_copy_plan {
   uint64_t row_bytes;
   uint64_t total_bytes;
   uint32_t rows;
   uint32_t bytes_per_pixel;
   uint32_t chunk_rows;
   uint32_t chunks;
};

/* 算一份平面（或整张 RGB 表面）的拷贝计划：宽高按 rusticl_dx9_plane_extent 取，每像素字节
 * 按 rusticl_dx9_plane_bytes_per_pixel 取 */
static inline const char *
rusticl_dx9_copy_plan(uint32_t format, uint32_t plane, uint32_t width,
                      uint32_t height, struct rusticl_dx9_copy_plan *out)
{
   uint32_t plane_width, plane_height;

   if (out == NULL)
      return "copy plan output pointer is NULL";

   memset(out, 0, sizeof(*out));

   out->bytes_per_pixel = rusticl_dx9_plane_bytes_per_pixel(format, plane);
   if (out->bytes_per_pixel == 0)
      return "the D3D9 format has no known pixel size";

   rusticl_dx9_plane_extent(format, plane, width, height, &plane_width,
                            &plane_height);

   if (plane_width == 0 || plane_height == 0)
      return "the plane has an empty extent";

   out->row_bytes = (uint64_t)plane_width * out->bytes_per_pixel;
   out->rows = plane_height;
   out->total_bytes = out->row_bytes * plane_height;
   out->chunk_rows = plane_height < RUSTICL_DX9_COPY_CHUNK_ROWS
                        ? plane_height
                        : RUSTICL_DX9_COPY_CHUNK_ROWS;
   out->chunks = (plane_height + out->chunk_rows - 1) / out->chunk_rows;

   return NULL;
}

/* 同步走哪条路。D3D9 只有"应用自己同步"与"事件查询"两种，取值与 D3D10 一侧相同，
 * 进日志与单测 */
#define RUSTICL_DX9_PATH_USER_SYNC 0x1u
#define RUSTICL_DX9_PATH_EVENT_QUERY 0x3u

static inline uint32_t
rusticl_dx9_sync_path(bool user_sync)
{
   return user_sync ? RUSTICL_DX9_PATH_USER_SYNC : RUSTICL_DX9_PATH_EVENT_QUERY;
}

/* acquire 与 release 的记账判定：对象是不是按 D3D9 的共享表面建、现在是不是已由 CL
 * 持有、同一个对象在表里出现两次、这一次是 acquire 还是 release。通过时返回 NULL */
static inline const char *
rusticl_dx9_check_state(bool d3d9, bool acquired, bool duplicate, bool acquire)
{
   if (!d3d9)
      return "memory object was not created from a D3D9 media surface";

   if (acquire) {
      if (acquired)
         return "memory object is already acquired";
      if (duplicate)
         return "memory object is listed more than once in "
                "clEnqueueAcquireDX9MediaSurfacesKHR";
   } else {
      if (!acquired)
         return "memory object is not acquired";
      if (duplicate)
         return "memory object is listed more than once in "
                "clEnqueueReleaseDX9MediaSurfacesKHR";
   }

   return NULL;
}

#ifdef _WIN32
/* 取表面描述：IDirect3DSurface9::GetDesc。通过时写满 info 并返回 NULL */
const char *rusticl_dx9_surface_desc(void *surface,
                                     struct rusticl_dx9_surface_info *info);

/* 表面是不是 device（上下文属性 CL_CONTEXT_ADAPTER_D3D9_KHR / _D3D9EX_KHR 的值）建的。
 * IDirect3DResource9::GetDevice 回建它的设备并加一次引用，两边按 IID_IDirect3DDevice9
 * 再问一次比对象 */
const char *rusticl_dx9_check_surface_device(void *surface, void *device);

/* ---- acquire 与 release 的同步 ------------------------------------------------
 *
 * 一个 CL 上下文一份同步状态，第一次 acquire 时建一次，之后复用，上下文销毁时毁。
 * D3D9 只有事件查询一条路：acquire 在应用线程上对上下文的 IDirect3DDevice9 调
 * CreateQuery(D3DQUERYTYPE_EVENT)、Issue(D3DISSUE_END)，CPU 轮询 GetData
 * （带 D3DGETDATA_FLUSH）到 S_OK；release 只把 CL 队列排空。
 *
 * 结构不透明：里面是 IDirect3DDevice9 的 COM 指针、一个 D3D9 的查询对象与一把锁。
 * D3D9 的设备同一时刻只许一个线程调用，所以持锁才调 drain。
 */

struct rusticl_dx9_sync;

int rusticl_dx9_sync_init(void *device, struct rusticl_dx9_sync **out_sync,
                          const char **out_reason, uint32_t *out_hresult);

void rusticl_dx9_sync_destroy(struct rusticl_dx9_sync *sync);

/* 同步状态的锁（SRWLOCK，独占，不可重入，由加锁的线程放锁） */
void rusticl_dx9_sync_lock(struct rusticl_dx9_sync *sync);
void rusticl_dx9_sync_unlock(struct rusticl_dx9_sync *sync);

/* 事件查询：Issue(D3DISSUE_END) 后轮询 GetData 到 S_OK。S_FALSE 表示未完成，
 * D3DERR_DEVICELOST 等按失败。成功返回 0；失败返回 -1 并往 hresult 写 HRESULT */
int rusticl_dx9_sync_drain(struct rusticl_dx9_sync *sync, uint32_t *hresult);

/* 取适配器 LUID。adapter_type 是 RUSTICL_DX9_ADAPTER_*，object 是 IDirect3DDevice9 或
 * IDirect3DDevice9Ex。通过时把 luid 写满 8 字节并返回 NULL；失败时返回原因，luid 不动。
 *
 * 取法两个分支：
 *   1. IDirect3DDevice9::GetDirect3D 拿创建它的 IDirect3D9，QueryInterface(IID_IDirect3D9Ex)
 *      成功时用 GetCreationParameters 的 AdapterOrdinal 调 GetAdapterLUID。
 *   2. 取不到 IDirect3D9Ex 时（电脑上实测 Direct3DCreate9 的 IDirect3D9 对它返回 E_NOINTERFACE，
 *      见 rk3588gpu-win/docs/compute/opencl-features/external/design.md），用同一 ordinal 的
 *      GetAdapterIdentifier 的 DeviceName 调 gdi32 的 D3DKMTOpenAdapterFromGdiDisplayName，
 *      取 AdapterLuid 后立刻 D3DKMTCloseAdapter。
 *
 * 两个 KMT 入口按名字从 gdi32.dll 取，不加静态导入：gdi32 的导入库在这些构建里没有，而且
 * 取不到时可以直接写原因。 */
const char *rusticl_dx9_adapter_luid(uint32_t adapter_type, void *object,
                                     uint8_t *luid);

/* 取一次、放一次 COM 引用。上下文属性交进来的 D3D9 设备由本实现持有，应用可以建完上下文就
 * 把自己的引用放掉 */
void rusticl_dx9_retain_object(void *object);
void rusticl_dx9_release_object(void *object);

/* ---- CPU 暂存的拷贝（第二期） --------------------------------------------------
 *
 * 一个拷贝式对象一份：应用表面的一份引用与平面号，加上那份 SYSTEMMEM 的暂存表面。结构不透
 * 明。建在应用调用 clCreateFromDX9MediaSurfaceKHR 的线程上（只用设备的 CreateOffscreenPlain
 * Surface，不碰查询对象）；拷入拷出持 rusticl_dx9_sync_lock、在应用调用 acquire 或 release
 * 的线程上调，用同步状态里的那台设备；毁只放 COM 引用，任意线程可调。 */
struct rusticl_dx9_copy;

/* 建 CPU 暂存：在 device 上按同一个 D3DFORMAT 建一份与平面同大小的 SYSTEMMEM 表面
 * （CreateOffscreenPlainSurface）。width、height 是平面的宽高，按 rusticl_dx9_plane_extent
 * 取。通过时写 out_copy 并返回 NULL，失败时往 out_hresult 写 HRESULT */
const char *rusticl_dx9_copy_create_staging(void *device, void *surface,
                                            uint32_t format, uint32_t plane,
                                            uint32_t width, uint32_t height,
                                            struct rusticl_dx9_copy **out_copy,
                                            uint32_t *out_hresult);

/* 放暂存表面与应用表面的引用 */
void rusticl_dx9_copy_destroy(struct rusticl_dx9_copy *copy);

/* 紧排主机缓冲的字节数：与 rusticl_dx9_copy_plan 的 total_bytes 相同。不是 CPU 暂存时返回 0 */
uint64_t rusticl_dx9_copy_host_size(const struct rusticl_dx9_copy *copy);

/* 持锁调，下载（acquire）：GetRenderTargetData(应用表面 → 暂存表面)，LockRect(READONLY)
 * 暂存表面，按 LockedRect 的行距分块搬进紧排的 host。DEFAULT 池的表面走 GetRenderTargetData；
 * SYSTEMMEM 的表面直接锁。失败时往 out_hresult 写 HRESULT 并返回原因 */
const char *rusticl_dx9_copy_download(struct rusticl_dx9_sync *sync,
                                      struct rusticl_dx9_copy *copy, void *host,
                                      uint64_t host_size, uint32_t *out_hresult);

/* 持锁调，上传（release）：LockRect 暂存表面，从紧排的 host 分块搬进去，UnlockRect，再
 * UpdateSurface(暂存表面 → 应用表面)。只排队不等待 */
const char *rusticl_dx9_copy_upload(struct rusticl_dx9_sync *sync,
                                    struct rusticl_dx9_copy *copy,
                                    const void *host, uint64_t host_size,
                                    uint32_t *out_hresult);
#endif

#endif /* RUSTICL_DX9_H */
