/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-W32X

/*
 * rk3588gpu-win：VK_KHR_external_memory_win32 的判定与属性（纯函数，不建 Vulkan 设备）。
 *
 * 判定与 Vulkan 对象分开写，主机单测直接把 SDK 的 VkExternalMemoryHandleTypeFlagBits、
 * VkFormat 与 DXGI_FORMAT 常量逐个输入进来，不建 Vulkan 设备。
 *
 * 句柄与属性表：六种 Win32 句柄各有可导出、可导入、只能专用分配三项特性，缓冲与图像
 * 两张表分开（图像多出 D3D11_TEXTURE 的两种句柄）。D3D11_TEXTURE 与 D3D11_TEXTURE_KMT
 * 的缓冲一侧不可导入：共享纹理只能当图像用。
 *
 * 判定入口：物理设备查询、vkCreateImage、vkAllocateMemory 的导出打包与绑定导入的
 * 内存都调 panvk_ext_mem_win32_plan（见"判定入口"一节），按"句柄类型 × 图像或缓冲
 * 参数"给出导出成资源、只写堆、可导入或不支持。导入的句柄类型同样按属性表收
 * （vkAllocateMemory 与 vkGetMemoryWin32HandlePropertiesKHR 用
 * panvk_ext_mem_win32_check_import_handle_type）。来源按
 * 句柄类型与私有数据判：有描述块 → D3D12 建的堆或资源、本驱动导出的分配、按
 * D3D11 句柄打开的描述块纹理；只有有效头部 → D3D 用户态驱动建的共享纹理（见后面的
 * "导入的来源判定"一节）。导入内存能绑的内存类型按分配的 CPU 可见性与 BO 标志
 * 剔除（"导入内存的内存类型"一节）。线性可用格式表只给导出写 RKG_SURF_PRIV 头部
 * 用：8 种格式（VK_FORMAT ↔ DXGI_FORMAT 一一对应，每像素字节数照 DXGI 的定义）。
 *
 * 格式族：D3D11 与 D3D12 建的共享纹理按建侧的 DXGI 格式与图像实际使用的 pipe 格式
 * 比较。DXGI 是带类型格式时两者的 pipe 格式必须逐个相同；DXGI 是无类型母格式时图像
 * 可以用族内任一 pipe 格式。族表按 dxgiformat.h 的取值写成数据，除了视频与深度格式。
 *
 * 行距：导入的纹理行距必须取自 D3D 侧的私有数据（RKG_SURF_PRIV.Pitch），不按宽度重算。
 * 要求是 64 字节的整数倍且不小于按宽度算出的最小行距。
 */

#ifndef PANVK_EXT_MEM_WIN32_H
#define PANVK_EXT_MEM_WIN32_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* pipe 格式的枚举值：格式族表按 DXGI 格式比较 pipe 格式，取值与 D3D 用户态驱动的
 * FormatTranslate 同一张表（gallium/frontends/d3d10umd/Format.cpp） */
#include "util/format/u_formats.h"

/* 共享资源的头部与描述块（kmod 的只读头）：导入来源按描述块与句柄类型判定，
 * 描述块的字段与核对规则在两个 Windows 前端之间只有这一份（pan_wddm_shared_desc.h）。 */
#include "kmod/pan_wddm_shared_desc.h"

/* 取值照 SDK 头文件原值：VkExternalMemoryHandleTypeFlagBits（include/vulkan/vulkan_core.h）。
 * 单测把这 6 个常量与 SDK 的枚举逐个比对。 */
#define PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT       0x00000002u
#define PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT   0x00000004u
#define PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT      0x00000008u
#define PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT  0x00000010u
#define PANVK_EXT_MEM_WIN32_D3D12_HEAP_BIT         0x00000020u
#define PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT     0x00000040u

/* 行距的对齐要求是导入下限：带描述块的 D3D12/PanVK 导出按 64 字节对齐行距
 * （= pan_wddm_shared_desc.h 的 PAN_WDDM_SHARED_PITCH_ALIGN = 契约头的
 * RKG_SURF_IMPORT_PITCH_ALIGN）；D3D10/11/9 建的共享表面按创建口径 256，是 64 的
 * 倍数，同样过这一条。 */
#define PANVK_EXT_MEM_WIN32_PITCH_ALIGN_B 64u
/* pan_wddm_shared_desc.h 在文件末尾 #undef 了它的 PAN_WDDM_SHARED_STATIC_ASSERT，这里直接写。 */
#if defined(__cplusplus)
static_assert(PANVK_EXT_MEM_WIN32_PITCH_ALIGN_B == PAN_WDDM_SHARED_PITCH_ALIGN,
              "the PanVK import pitch is the shared description pitch");
#else
_Static_assert(PANVK_EXT_MEM_WIN32_PITCH_ALIGN_B == PAN_WDDM_SHARED_PITCH_ALIGN,
               "the PanVK import pitch is the shared description pitch");
#endif

/* 共享分配的页粒度：私有数据里的 RKG_ALLOC_PRIV2.Size 是请求字节数，KMD 按
 * 4 KiB 向上取整建分配（driver/rk3588gpu_wddm.h） */
#define PANVK_EXT_MEM_WIN32_PAGE_B 4096u

enum panvk_ext_mem_win32_status {
   PANVK_EXT_MEM_WIN32_OK = 0,
   /* 句柄类型不在本判定收的集合里（含多位、0、表外位） */
   PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
   /* 行距不是 64 字节的整数倍（含 0） */
   PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
   /* 行距装不下一行像素 */
   PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL,
   /* 应用要的字节数（不透明句柄与 D3D12_HEAP 的 allocationSize，或绑定时图像的
    * 布局总长）大于共享资源的分配大小 */
   PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL,
   /* 建侧的 DXGI 格式是 DXGI_FORMAT_UNKNOWN 或不在格式族表里 */
   PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN,
   /* DXGI 格式是带类型格式，与图像的 pipe 格式不同；或是无类型格式，图像的 pipe
    * 格式不在同族 */
   PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
   /* 句柄类型是无类型（opaque）句柄：查句柄属性不接受，取句柄时不报 */
   PANVK_EXT_MEM_WIN32_HANDLE_TYPE_OPAQUE,
   /* 图像查询要报的采样数里含 1 个以外的值：D3D 建的纹理只有单采样布局 */
   PANVK_EXT_MEM_WIN32_SAMPLES_NOT_SINGLE,
   /* 句柄是 D3D11 的两种纹理，但资源级私有数据里没有有效的 RKG_SURF_PRIV 头部 */
   PANVK_EXT_MEM_WIN32_SOURCE_HEAD_INVALID,
   /* 资源级私有数据里没有合格的描述块，头部也不能说明来源 */
   PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID,
   /* 句柄类型与描述块或头部说明的来源不符 */
   PANVK_EXT_MEM_WIN32_SOURCE_MISMATCH,
   /* D3D12_RESOURCE 句柄的描述块没有资源字段（HAS_RESOURCE 未置位） */
   PANVK_EXT_MEM_WIN32_SOURCE_NO_RESOURCE,
   /* 私有数据里的 DXGI 格式没有对应的 pipe 格式（未知值、视频或深度格式） */
   PANVK_EXT_MEM_WIN32_FORMAT_NO_DXGI,
   /* 导入参数里句柄与名字同时给出 */
   PANVK_EXT_MEM_WIN32_IMPORT_BOTH_HANDLE_AND_NAME,
   /* 导入参数里句柄与名字都没给 */
   PANVK_EXT_MEM_WIN32_IMPORT_NO_HANDLE_OR_NAME,
   /* 全局共享句柄（两种 KMT 句柄类型）不收名字 */
   PANVK_EXT_MEM_WIN32_IMPORT_KMT_WITH_NAME,
   /* 带纹理句柄的图像不是二维 */
   PANVK_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED,
   /* D3D 纹理与 D3D12 资源只收 OPTIMAL 与 LINEAR 平铺 */
   PANVK_EXT_MEM_WIN32_IMAGE_TILING_UNSUPPORTED,
   /* 导入的资源描述里没有纹理（缓冲或只有堆） */
   PANVK_EXT_MEM_WIN32_IMAGE_NO_SURFACE,
   /* 图像的宽高与导入的表面不同 */
   PANVK_EXT_MEM_WIN32_IMAGE_EXTENT_MISMATCH,
   /* 图像的 mip 级数、层数或采样数与导入的表面不同 */
   PANVK_EXT_MEM_WIN32_IMAGE_LEVELS_MISMATCH,
   /* 线性平铺的图像遇到非线性的导入布局 */
   PANVK_EXT_MEM_WIN32_IMAGE_TILING_MODIFIER,
   /* 两个前端共用的布局函数（pan_wddm_shared_layout）不能按导入描述算出布局
    * （修饰符与格式不配、行距不够宽或没对齐、级数越界等） */
   PANVK_EXT_MEM_WIN32_LAYOUT_NOT_REBUILDABLE,
   /* 重建后的修饰符与导入的描述不同 */
   PANVK_EXT_MEM_WIN32_LAYOUT_MODIFIER_MISMATCH,
   /* 重建后 mip 0 的行距与导入的描述不同 */
   PANVK_EXT_MEM_WIN32_LAYOUT_PITCH_MISMATCH,
   /* 重建后的布局总长与导入描述记下的布局总长按 4 KiB 取整后不同，或大于共享
    * 分配 */
   PANVK_EXT_MEM_WIN32_LAYOUT_SIZE_MISMATCH,
   /* 不透明句柄的描述块没有本驱动导出的标记位（带合格描述块但不是本驱动写的） */
   PANVK_EXT_MEM_WIN32_SOURCE_NOT_PANVK,
   /* 导出类型同时含 OPAQUE_WIN32 与 OPAQUE_WIN32_KMT：一块分配只能按一种建 */
   PANVK_EXT_MEM_WIN32_EXPORT_BOTH_HANDLES,
   /* 导出类型里有表里不可导出的位（fd、D3D11 纹理、D3D12 的两种、0、多位） */
   PANVK_EXT_MEM_WIN32_EXPORT_TYPE_UNSUPPORTED,
   /* 以下三项与 EXPORT_DESC_INVALID 只作导出的降级原因：专用导出的图像 D3D
    * 表达不了时，描述块退回"堆加覆盖缓冲"，分配仍然成功。
    * 要导出的图像格式没有对应的 DXGI 格式（未知值、视频或深度格式） */
   PANVK_EXT_MEM_WIN32_EXPORT_FORMAT_NO_DXGI,
   /* 要导出的图像不是单平面、单采样、非稀疏的二维图像（描述块的资源字段按单采样
    * 二维纹理写） */
   PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED,
   /* 要导出的图像修饰符不在可共享布局表内（pan_wddm_shared_mod_find 回 NULL），
    * 或按它算不出 WSI 行距 */
   PANVK_EXT_MEM_WIN32_EXPORT_MODIFIER_UNSUPPORTED,
   /* 按资源打包出来的描述块过不了 pan_wddm_shared_desc_check（例如宽高超过
    * 16384、行距超过 262144）；只写堆的描述块也过不了时（分配大小为 0）是拒绝 */
   PANVK_EXT_MEM_WIN32_EXPORT_DESC_INVALID,
   /* 取 Win32 句柄失败：DuplicateHandle 失败，或全局共享句柄为 0 */
   PANVK_EXT_MEM_WIN32_EXPORT_HANDLE_FAILED,
   /* 按导入描述布局的图像绑定在专用分配的非 0 偏移上 */
   PANVK_EXT_MEM_WIN32_LAYOUT_OFFSET_NOT_ZERO,
   /* 描述块不带 CROSS_API：建侧的布局与共用布局函数不同，导入方无法重现 */
   PANVK_EXT_MEM_WIN32_LAYOUT_NOT_SHARED,
   /* 导入描述的修饰符与建图时选的不同，而这张图像按建图时的条件不能用它（存储或
    * 主机拷贝用途、强制线性、v7 及以下的可变格式等，见 panvk_image_mod_rules.h） */
   PANVK_EXT_MEM_WIN32_LAYOUT_MODIFIER_NOT_USABLE,
   /* 带纹理句柄的图像不是单平面：D3D 建的共享纹理只有一个平面 */
   PANVK_EXT_MEM_WIN32_IMAGE_PLANES_UNSUPPORTED,
   /* 带纹理句柄的图像带 MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED 或稀疏建图标志：
    * 前者另建的多采样图像要放进同一块内存，后者不绑专用分配，D3D 的共享纹理两种
    * 都表达不了 */
   PANVK_EXT_MEM_WIN32_IMAGE_FLAGS_UNSUPPORTED,
   /* 导入时选的内存类型这块共享分配给不了：分配 CPU 不可见而类型带
    * HOST_VISIBLE，或类型要的主机缓存属性与导入的 BO 不符 */
   PANVK_EXT_MEM_WIN32_MEMORY_TYPE_UNSUPPORTED,
   /* 导出的资源标志去掉了格式做不到的用途（只作降级原因，分配仍然成功） */
   PANVK_EXT_MEM_WIN32_EXPORT_USAGE_DROPPED,
   /* 绑定时图像布局的平面数、层距或平面 1 起点与导入的描述块不同（修饰符、行距与
    * 总长三项各有自己的状态） */
   PANVK_EXT_MEM_WIN32_LAYOUT_DESC_MISMATCH,
   /* 状态的个数（按原因计数的数组长度），不是状态 */
   PANVK_EXT_MEM_WIN32_STATUS_COUNT,
};

/* 采样数的取值照 SDK 头文件：VK_SAMPLE_COUNT_1_BIT（VkSampleCountFlagBits）。
 * D3D 建的共享纹理按导入的布局建，只有 1 个采样点 */
#define PANVK_EXT_MEM_SAMPLE_COUNT_1_BIT 0x00000001u

/* 线性可用格式表的一行 */
struct panvk_ext_mem_win32_format {
   uint32_t vk_format;   /* VkFormat 原值 */
   uint32_t dxgi_format; /* DXGI_FORMAT 原值 */
   uint32_t bpp;         /* 每像素字节数 */
};

/* 导入表里记下的表面描述，取自 D3D 侧的私有数据（RKG_SURF_PRIV / RKG_ALLOC_PRIV2 /
 * 描述块）。头部全 0、只有描述块的堆与导出的非专用内存只填 size 一项，其余为 0 */
struct panvk_ext_mem_win32_import_desc {
   uint32_t width;
   uint32_t height;
   uint32_t pitch;   /* 字节 */
   uint32_t dxgi_format;
   uint64_t size;    /* 分配的请求字节数（RKG_ALLOC_PRIV2.Size） */
   /* 以下四项来自描述块或头部；D3D11 建的纹理只有头部，mip 与层数记 1 */
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t sample_count;
   uint64_t modifier;   /* DRM_FORMAT_MOD_*：线性 0、u-interleaved、AFBC 0x51 */
   /* 建侧记下的布局总长（字节），绑定时重算的总长不得超过它。只有描述块记这一
    * 项；D3D 用户态驱动的头部不记总长（行距 × 高对块压缩格式与 AFBC 都不是
    * 总长），记 0，表示只核共享分配的大小 */
   uint64_t image_size;
   /* 建侧的布局与两个前端共用的布局函数（pan_wddm_shared_layout）逐项相同：
    * D3D 用户态驱动建的纹理恒为真——线性纹理由 gallium 的
    * panfrost_wddm_shared_linear_layout 按共用函数的同一组属性算（单级单层按
    * 显式行距，其余隐式），AFBC 0x51 的可显示资源由 panfrost_afbc_primary_layout
    * 按共用函数的隐式布局算，按头部行距显式重算时各级偏移与行距相同、总长只差
    * 4 KiB 取整（pan_wddm_shared_layout_test 核对）；描述块取 CROSS_API 位
    * （D3D12 前端只在布局相同时置它） */
   bool shared_layout;
   /* 描述块的 heap_cpu_page_property 是 NOT_AVAILABLE：建侧的堆 CPU 不可访问，
    * 导入的内存不报 HOST_VISIBLE 的类型。头部来源没有这一项，记假（CPU 可见性
    * 另按分配级私有数据的 NO_CPU_VISIBLE 判） */
   bool heap_cpu_not_available;
   /* 描述块带资源时为真，block 是它的原样（已过 pan_wddm_shared_desc_check）：
    * 绑定时交给三个打开方共用的 pan_wddm_shared_layout_check，与本进程的布局逐项
    * 核对。头部来源、只建堆的描述块为假，block 全 0 */
   bool has_block;
   struct pan_wddm_shared_desc block;
};

static inline const struct panvk_ext_mem_win32_format *
panvk_ext_mem_win32_formats(uint32_t *count)
{
   static const struct panvk_ext_mem_win32_format formats[] = {
      /* VkFormat 取值照 include/vulkan/vulkan_core.h；DXGI 取值照 dxgiformat.h */
      { 44, 87, 4 },  /* VK_FORMAT_B8G8R8A8_UNORM        ↔ DXGI_FORMAT_B8G8R8A8_UNORM */
      { 50, 91, 4 },  /* VK_FORMAT_B8G8R8A8_SRGB         ↔ DXGI_FORMAT_B8G8R8A8_UNORM_SRGB */
      { 37, 28, 4 },  /* VK_FORMAT_R8G8B8A8_UNORM        ↔ DXGI_FORMAT_R8G8B8A8_UNORM */
      { 43, 29, 4 },  /* VK_FORMAT_R8G8B8A8_SRGB         ↔ DXGI_FORMAT_R8G8B8A8_UNORM_SRGB */
      { 64, 24, 4 },  /* VK_FORMAT_A2B10G10R10_UNORM_PACK32 ↔ DXGI_FORMAT_R10G10B10A2_UNORM */
      { 97, 10, 8 },  /* VK_FORMAT_R16G16B16A16_SFLOAT   ↔ DXGI_FORMAT_R16G16B16A16_FLOAT */
      { 5, 85, 2 },   /* VK_FORMAT_B5G6R5_UNORM_PACK16   ↔ DXGI_FORMAT_B5G6R5_UNORM */
      { 7, 86, 2 },   /* VK_FORMAT_B5G5R5A1_UNORM_PACK16 ↔ DXGI_FORMAT_B5G5R5A1_UNORM */
   };

   *count = (uint32_t)(sizeof(formats) / sizeof(formats[0]));
   return formats;
}

static inline const struct panvk_ext_mem_win32_format *
panvk_ext_mem_win32_format_from_dxgi(uint32_t dxgi_format)
{
   uint32_t count;
   const struct panvk_ext_mem_win32_format *formats =
      panvk_ext_mem_win32_formats(&count);

   for (uint32_t i = 0; i < count; i++) {
      if (formats[i].dxgi_format == dxgi_format)
         return &formats[i];
   }

   return NULL;
}

/* ---- 格式族 --------------------------------------------------------------
 *
 * 共享纹理的 DXGI 格式由建侧决定，图像的 VkFormat 由应用决定，两者按 pipe 格式比：
 * 带类型的 DXGI 格式只有一个 pipe 格式（D3D 用户态驱动 FormatTranslate 对同一 DXGI
 * 格式给出的建资源格式）；无类型母格式（名字含 TYPELESS 的 20 个）可以由族内任一
 * 带类型格式的 pipe 格式用。族按 dxgiformat.h 里"母格式 + 紧接的各带类型格式"划分。
 *
 * 表里不收视频格式（NV12、P010 等换不出单一 pipe 格式）与深度格式（D16、D32、
 * D24S8、D32S8X24 与它们的无类型母格式）：D3D 用户态驱动不建共享深度纹理，共享
 * 深度纹理在开发板上被 D3D 用户态驱动拒绝（CreateResource11 对带 DEPTH_STENCIL
 * 的共享资源回 E_INVALIDARG）。
 */

enum panvk_ext_mem_win32_format_family {
   /* 单独一族：pipe 格式必须逐个相同，family 列写 0 */
   PANVK_EXT_MEM_WIN32_FAMILY_SINGLE = 0,
};

struct panvk_ext_mem_win32_fmt_row {
   uint32_t dxgi_format; /* DXGI_FORMAT 原值 */
   uint32_t pipe_format; /* enum pipe_format 原值 */
   uint32_t family;      /* 同族编号，0 表示单独一族 */
   bool typeless;        /* 无类型母格式：族内任一 pipe 格式都相容 */
};

static inline const struct panvk_ext_mem_win32_fmt_row *
panvk_ext_mem_win32_fmt_rows(uint32_t *count)
{
   static const struct panvk_ext_mem_win32_fmt_row rows[] = {
      /* DXGI 取值照 SDK 头文件 shared/dxgiformat.h；pipe 取值照
       * gallium/frontends/d3d10umd/Format.cpp 的 FormatTranslate。带类型格式的
       * DXGI 名字写在注释里，便于与探针读到的头部对照。 */
      /* R32G32B32A32：族 1 */
      { 1, PIPE_FORMAT_R32G32B32A32_UINT, 1, true },   /* TYPELESS，FormatTranslate 取 UINT */
      { 2, PIPE_FORMAT_R32G32B32A32_FLOAT, 1, false }, /* FLOAT */
      { 3, PIPE_FORMAT_R32G32B32A32_UINT, 1, false },  /* UINT */
      { 4, PIPE_FORMAT_R32G32B32A32_SINT, 1, false },  /* SINT */
      /* R32G32B32：族 2 */
      { 5, PIPE_FORMAT_R32G32B32_UINT, 2, true },      /* TYPELESS，取 UINT */
      { 6, PIPE_FORMAT_R32G32B32_FLOAT, 2, false },    /* FLOAT */
      { 7, PIPE_FORMAT_R32G32B32_UINT, 2, false },     /* UINT */
      { 8, PIPE_FORMAT_R32G32B32_SINT, 2, false },     /* SINT */
      /* R16G16B16A16：族 3 */
      { 9, PIPE_FORMAT_R16G16B16A16_UNORM, 3, true },  /* TYPELESS，取 UNORM */
      { 10, PIPE_FORMAT_R16G16B16A16_FLOAT, 3, false },/* FLOAT */
      { 11, PIPE_FORMAT_R16G16B16A16_UNORM, 3, false },/* UNORM */
      { 12, PIPE_FORMAT_R16G16B16A16_UINT, 3, false }, /* UINT */
      { 13, PIPE_FORMAT_R16G16B16A16_SNORM, 3, false },/* SNORM */
      { 14, PIPE_FORMAT_R16G16B16A16_SINT, 3, false }, /* SINT */
      /* R32G32：族 4 */
      { 15, PIPE_FORMAT_R32G32_UINT, 4, true },        /* TYPELESS，取 UINT */
      { 16, PIPE_FORMAT_R32G32_FLOAT, 4, false },      /* FLOAT */
      { 17, PIPE_FORMAT_R32G32_UINT, 4, false },       /* UINT */
      { 18, PIPE_FORMAT_R32G32_SINT, 4, false },       /* SINT */
      /* R10G10B10A2：族 5。89 是 XR_BIAS，D3D 用户态驱动同样取 UNORM */
      { 23, PIPE_FORMAT_R10G10B10A2_UNORM, 5, true },  /* TYPELESS，取 UNORM */
      { 24, PIPE_FORMAT_R10G10B10A2_UNORM, 5, false }, /* UNORM */
      { 25, PIPE_FORMAT_R10G10B10A2_UINT, 5, false },  /* UINT */
      { 89, PIPE_FORMAT_R10G10B10A2_UNORM, 5, false }, /* R10G10B10_XR_BIAS_A2_UNORM */
      /* R11G11B10：单独一族 */
      { 26, PIPE_FORMAT_R11G11B10_FLOAT, 0, false },   /* FLOAT */
      /* R8G8B8A8：族 6 */
      { 27, PIPE_FORMAT_R8G8B8A8_UNORM, 6, true },     /* TYPELESS，取 UNORM */
      { 28, PIPE_FORMAT_R8G8B8A8_UNORM, 6, false },    /* UNORM */
      { 29, PIPE_FORMAT_R8G8B8A8_SRGB, 6, false },     /* UNORM_SRGB */
      { 30, PIPE_FORMAT_R8G8B8A8_UINT, 6, false },     /* UINT */
      { 31, PIPE_FORMAT_R8G8B8A8_SNORM, 6, false },    /* SNORM */
      { 32, PIPE_FORMAT_R8G8B8A8_SINT, 6, false },     /* SINT */
      /* R16G16：族 7 */
      { 33, PIPE_FORMAT_R16G16_UNORM, 7, true },       /* TYPELESS，取 UNORM */
      { 34, PIPE_FORMAT_R16G16_FLOAT, 7, false },      /* FLOAT */
      { 35, PIPE_FORMAT_R16G16_UNORM, 7, false },      /* UNORM */
      { 36, PIPE_FORMAT_R16G16_UINT, 7, false },       /* UINT */
      { 37, PIPE_FORMAT_R16G16_SNORM, 7, false },      /* SNORM */
      { 38, PIPE_FORMAT_R16G16_SINT, 7, false },       /* SINT */
      /* R32：族 10。R32_TYPELESS 作深度用时不在这张表里 */
      { 39, PIPE_FORMAT_R32_FLOAT, 10, true },         /* TYPELESS，取 FLOAT */
      { 41, PIPE_FORMAT_R32_FLOAT, 10, false },        /* FLOAT */
      { 42, PIPE_FORMAT_R32_UINT, 10, false },         /* UINT */
      { 43, PIPE_FORMAT_R32_SINT, 10, false },         /* SINT */
      /* R8G8：族 8 */
      { 48, PIPE_FORMAT_R8G8_UNORM, 8, true },         /* TYPELESS，取 UNORM */
      { 49, PIPE_FORMAT_R8G8_UNORM, 8, false },        /* UNORM */
      { 50, PIPE_FORMAT_R8G8_UINT, 8, false },         /* UINT */
      { 51, PIPE_FORMAT_R8G8_SNORM, 8, false },        /* SNORM */
      { 52, PIPE_FORMAT_R8G8_SINT, 8, false },         /* SINT */
      /* R16：族 11。R16_TYPELESS 作深度用时不在这张表里 */
      { 53, PIPE_FORMAT_R16_UNORM, 11, true },         /* TYPELESS，取 UNORM */
      { 54, PIPE_FORMAT_R16_FLOAT, 11, false },        /* FLOAT */
      { 56, PIPE_FORMAT_R16_UNORM, 11, false },        /* UNORM */
      { 57, PIPE_FORMAT_R16_UINT, 11, false },         /* UINT */
      { 58, PIPE_FORMAT_R16_SNORM, 11, false },        /* SNORM */
      { 59, PIPE_FORMAT_R16_SINT, 11, false },         /* SINT */
      /* R8：族 9 */
      { 60, PIPE_FORMAT_R8_UNORM, 9, true },           /* TYPELESS，取 UNORM */
      { 61, PIPE_FORMAT_R8_UNORM, 9, false },          /* UNORM */
      { 62, PIPE_FORMAT_R8_UINT, 9, false },           /* UINT */
      { 63, PIPE_FORMAT_R8_SNORM, 9, false },          /* SNORM */
      { 64, PIPE_FORMAT_R8_SINT, 9, false },           /* SINT */
      /* 单独一族的打包格式 */
      { 65, PIPE_FORMAT_A8_UNORM, 0, false },          /* A8_UNORM */
      { 66, PIPE_FORMAT_R1_UNORM, 0, false },          /* R1_UNORM */
      { 67, PIPE_FORMAT_R9G9B9E5_FLOAT, 0, false },    /* R9G9B9E5_SHAREDEXP */
      { 68, PIPE_FORMAT_R8G8_B8G8_UNORM, 0, false },   /* R8G8_B8G8_UNORM */
      { 69, PIPE_FORMAT_G8R8_G8B8_UNORM, 0, false },   /* G8R8_G8B8_UNORM */
      { 85, PIPE_FORMAT_B5G6R5_UNORM, 0, false },      /* B5G6R5_UNORM */
      { 86, PIPE_FORMAT_B5G5R5A1_UNORM, 0, false },    /* B5G5R5A1_UNORM */
      { 115, PIPE_FORMAT_B4G4R4A4_UNORM, 0, false },   /* B4G4R4A4_UNORM */
      { 191, PIPE_FORMAT_A4B4G4R4_UNORM, 0, false },   /* A4B4G4R4_UNORM */
      /* 块压缩格式：每个族含无类型母格式与 UNORM、UNORM_SRGB 两个带类型格式 */
      { 70, PIPE_FORMAT_DXT1_RGBA, 14, true },         /* BC1_TYPELESS */
      { 71, PIPE_FORMAT_DXT1_RGBA, 14, false },        /* BC1_UNORM */
      { 72, PIPE_FORMAT_DXT1_SRGBA, 14, false },       /* BC1_UNORM_SRGB */
      { 73, PIPE_FORMAT_DXT3_RGBA, 15, true },         /* BC2_TYPELESS */
      { 74, PIPE_FORMAT_DXT3_RGBA, 15, false },        /* BC2_UNORM */
      { 75, PIPE_FORMAT_DXT3_SRGBA, 15, false },       /* BC2_UNORM_SRGB */
      { 76, PIPE_FORMAT_DXT5_RGBA, 16, true },         /* BC3_TYPELESS */
      { 77, PIPE_FORMAT_DXT5_RGBA, 16, false },        /* BC3_UNORM */
      { 78, PIPE_FORMAT_DXT5_SRGBA, 16, false },       /* BC3_UNORM_SRGB */
      { 79, PIPE_FORMAT_RGTC1_UNORM, 17, true },       /* BC4_TYPELESS */
      { 80, PIPE_FORMAT_RGTC1_UNORM, 17, false },      /* BC4_UNORM */
      { 81, PIPE_FORMAT_RGTC1_SNORM, 17, false },      /* BC4_SNORM */
      { 82, PIPE_FORMAT_RGTC2_UNORM, 18, true },       /* BC5_TYPELESS */
      { 83, PIPE_FORMAT_RGTC2_UNORM, 18, false },      /* BC5_UNORM */
      { 84, PIPE_FORMAT_RGTC2_SNORM, 18, false },      /* BC5_SNORM */
      { 94, PIPE_FORMAT_BPTC_RGB_UFLOAT, 19, true },   /* BC6H_TYPELESS */
      { 95, PIPE_FORMAT_BPTC_RGB_UFLOAT, 19, false },  /* BC6H_UF16 */
      { 96, PIPE_FORMAT_BPTC_RGB_FLOAT, 19, false },   /* BC6H_SF16 */
      { 97, PIPE_FORMAT_BPTC_RGBA_UNORM, 20, true },   /* BC7_TYPELESS */
      { 98, PIPE_FORMAT_BPTC_RGBA_UNORM, 20, false },  /* BC7_UNORM */
      { 99, PIPE_FORMAT_BPTC_SRGBA, 20, false },       /* BC7_UNORM_SRGB */
      /* B8G8R8 两族：87/91 与 90，88/93 与 92 */
      { 87, PIPE_FORMAT_B8G8R8A8_UNORM, 12, false },   /* B8G8R8A8_UNORM */
      { 90, PIPE_FORMAT_B8G8R8A8_UNORM, 12, true },    /* B8G8R8A8_TYPELESS */
      { 91, PIPE_FORMAT_B8G8R8A8_SRGB, 12, false },    /* B8G8R8A8_UNORM_SRGB */
      { 88, PIPE_FORMAT_B8G8R8X8_UNORM, 13, false },   /* B8G8R8X8_UNORM */
      { 92, PIPE_FORMAT_B8G8R8X8_UNORM, 13, true },    /* B8G8R8X8_TYPELESS */
      { 93, PIPE_FORMAT_B8G8R8X8_SRGB, 13, false },    /* B8G8R8X8_UNORM_SRGB */
   };

   *count = (uint32_t)(sizeof(rows) / sizeof(rows[0]));
   return rows;
}

/* 按 DXGI 格式取一行；DXGI_FORMAT_UNKNOWN（0）、表外值与视频/深度格式都取不到 */
static inline const struct panvk_ext_mem_win32_fmt_row *
panvk_ext_mem_win32_fmt_row_from_dxgi(uint32_t dxgi_format)
{
   uint32_t count;
   const struct panvk_ext_mem_win32_fmt_row *rows =
      panvk_ext_mem_win32_fmt_rows(&count);

   if (dxgi_format == 0)
      return NULL;

   for (uint32_t i = 0; i < count; i++) {
      if (rows[i].dxgi_format == dxgi_format)
         return &rows[i];
   }

   return NULL;
}

/* 族表按 DXGI 格式取 pipe 格式，DXGI 只有一种 BC1（带一位透明度，
 * DXT1_RGBA），Vulkan 另有不带透明度的 BC1_RGB（DXT1_RGB 与 DXT1_SRGB）。两者是
 * 同一种 S3TC BC1 块、字节布局相同，规范只以"有无透明度"区分
 * [参考: ext-src/vulkan-docs/appendices/compressedtex.adoc:44-47]，按 BC1_RGB 读
 * D3D 的 BC1 纹理只是不读透明度。查族表之前先把这两个 pipe 格式
 * 换成带透明度的同一块格式；其余格式原样返回 */
static inline uint32_t
panvk_ext_mem_win32_pipe_alias(uint32_t pipe_format)
{
   switch (pipe_format) {
   case PIPE_FORMAT_DXT1_RGB:
      return PIPE_FORMAT_DXT1_RGBA;
   case PIPE_FORMAT_DXT1_SRGB:
      return PIPE_FORMAT_DXT1_SRGBA;
   default:
      return pipe_format;
   }
}

/* 建侧的 DXGI 格式与图像的 pipe 格式是否相容。DXGI 无类型母格式接受族内任一
 * pipe 格式，带类型格式要求逐个相同（图像的 pipe 格式先按
 * panvk_ext_mem_win32_pipe_alias 换算） */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_format_family(uint32_t dxgi_format, uint32_t pipe_format)
{
   const struct panvk_ext_mem_win32_fmt_row *row =
      panvk_ext_mem_win32_fmt_row_from_dxgi(dxgi_format);

   pipe_format = panvk_ext_mem_win32_pipe_alias(pipe_format);

   if (!row)
      return PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN;

   if (!row->typeless)
      return row->pipe_format == pipe_format
                ? PANVK_EXT_MEM_WIN32_OK
                : PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH;

   uint32_t count;
   const struct panvk_ext_mem_win32_fmt_row *rows =
      panvk_ext_mem_win32_fmt_rows(&count);

   for (uint32_t i = 0; i < count; i++) {
      if (rows[i].family == row->family && rows[i].pipe_format == pipe_format)
         return PANVK_EXT_MEM_WIN32_OK;
   }

   return PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH;
}

/* 图像查询用：这个 pipe 格式有没有对应的 DXGI 格式（能按 D3D11 或 D3D12 的句柄导入）。
 * 族表里出现过的 pipe 格式都算有，包括只作族内成员的 SRGB 与带类型格式 */
static inline bool
panvk_ext_mem_win32_pipe_has_dxgi(uint32_t pipe_format)
{
   uint32_t count;
   const struct panvk_ext_mem_win32_fmt_row *rows =
      panvk_ext_mem_win32_fmt_rows(&count);

   if (pipe_format == PIPE_FORMAT_NONE)
      return false;

   pipe_format = panvk_ext_mem_win32_pipe_alias(pipe_format);
   for (uint32_t i = 0; i < count; i++) {
      if (rows[i].pipe_format == pipe_format)
         return true;
   }

   return false;
}

/* 按 pipe 格式取一行带类型（非无类型母格式）的族表行，只供 SRGB 与 UNORM 的配对
 * 判据用。同一 pipe 格式既出现在无类型母格式行、又出现在带类型行（例如
 * PIPE_FORMAT_R8G8B8A8_UNORM 在 27 与 28 两行），取带类型的那一行；没有时回 NULL */
static inline const struct panvk_ext_mem_win32_fmt_row *
panvk_ext_mem_win32_fmt_row_from_pipe(uint32_t pipe_format)
{
   uint32_t count;
   const struct panvk_ext_mem_win32_fmt_row *rows =
      panvk_ext_mem_win32_fmt_rows(&count);

   if (pipe_format == PIPE_FORMAT_NONE)
      return NULL;

   pipe_format = panvk_ext_mem_win32_pipe_alias(pipe_format);
   for (uint32_t i = 0; i < count; i++) {
      if (rows[i].pipe_format == pipe_format && !rows[i].typeless)
         return &rows[i];
   }

   return NULL;
}

/* 族表里带 sRGB 编码的 pipe 格式。族表只收带类型与无类型母格式，sRGB 成员只有
 * 这七个；本头不包含 u_format.h 的函数（主机单测不链接 util），所以按名字列出，
 * 单测逐个核对族表里的 sRGB 行都在这一组里 */
static inline bool
panvk_ext_mem_win32_pipe_is_srgb(uint32_t pipe_format)
{
   switch (pipe_format) {
   case PIPE_FORMAT_R8G8B8A8_SRGB:
   case PIPE_FORMAT_B8G8R8A8_SRGB:
   case PIPE_FORMAT_B8G8R8X8_SRGB:
   case PIPE_FORMAT_DXT1_SRGBA:
   case PIPE_FORMAT_DXT3_SRGBA:
   case PIPE_FORMAT_DXT5_SRGBA:
   case PIPE_FORMAT_BPTC_SRGBA:
      return true;
   default:
      return false;
   }
}

/* sRGB 的 pipe 格式对应的 UNORM 基础格式：D3D 的 SRGB 与 UNORM 是同一份字节布局的
 * 两种视图，配对判据只收这一对。没有对应 UNORM 的（表外值）回 PIPE_FORMAT_NONE */
static inline uint32_t
panvk_ext_mem_win32_srgb_unorm_partner(uint32_t pipe_format)
{
   switch (pipe_format) {
   case PIPE_FORMAT_R8G8B8A8_SRGB:
      return PIPE_FORMAT_R8G8B8A8_UNORM;
   case PIPE_FORMAT_B8G8R8A8_SRGB:
      return PIPE_FORMAT_B8G8R8A8_UNORM;
   case PIPE_FORMAT_B8G8R8X8_SRGB:
      return PIPE_FORMAT_B8G8R8X8_UNORM;
   case PIPE_FORMAT_DXT1_SRGBA:
      return PIPE_FORMAT_DXT1_RGBA;
   case PIPE_FORMAT_DXT3_SRGBA:
      return PIPE_FORMAT_DXT3_RGBA;
   case PIPE_FORMAT_DXT5_SRGBA:
      return PIPE_FORMAT_DXT5_RGBA;
   case PIPE_FORMAT_BPTC_SRGBA:
      return PIPE_FORMAT_BPTC_RGBA_UNORM;
   default:
      return PIPE_FORMAT_NONE;
   }
}

/* 图像的 pipe 格式与导入的 DXGI 格式是否相容：先按格式族表判，再收 D3D 的 SRGB
 * 与 UNORM 配对。D3D 把 SRGB 当视图属性、字节布局与 UNORM 相同：交换链的 WSI 按
 * UNORM 纹理建 SRGB 图像（wsi_common_win32_color.h 里 B8G8R8A8_SRGB 的 DXGI 格式是
 * 87），交换链的导入因此要按这一条放行。配对只收同一族里「同一基础格式的 UNORM 与
 * SRGB 两行」：非 sRGB 的那一侧必须正好是 sRGB 一侧的 UNORM 伙伴，族内 UINT、SINT、
 * SNORM、FLOAT 一类的其它变体仍按族表逐个相同拒绝（D3D 的共享纹理只按建侧那一个
 * 带类型格式用，TYPELESS 的母格式另按族判） */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_format_compatible(uint32_t dxgi_format, uint32_t pipe_format)
{
   const enum panvk_ext_mem_win32_status status =
      panvk_ext_mem_win32_format_family(dxgi_format, pipe_format);
   const struct panvk_ext_mem_win32_fmt_row *dxgi_row =
      panvk_ext_mem_win32_fmt_row_from_dxgi(dxgi_format);
   const struct panvk_ext_mem_win32_fmt_row *image_row =
      panvk_ext_mem_win32_fmt_row_from_pipe(pipe_format);
   const bool dxgi_srgb =
      dxgi_row != NULL && panvk_ext_mem_win32_pipe_is_srgb(dxgi_row->pipe_format);

   if (status == PANVK_EXT_MEM_WIN32_OK)
      return status;

   if (dxgi_row == NULL || image_row == NULL || dxgi_row->typeless ||
       image_row->typeless || dxgi_row->family == 0 ||
       dxgi_row->family != image_row->family)
      return status;

   pipe_format = panvk_ext_mem_win32_pipe_alias(pipe_format);
   if (dxgi_srgb == panvk_ext_mem_win32_pipe_is_srgb(pipe_format))
      return status;

   /* 一个 sRGB、一个非 sRGB：非 sRGB 的一侧必须是 sRGB 一侧的 UNORM 伙伴 */
   const uint32_t srgb_pipe = dxgi_srgb ? dxgi_row->pipe_format : pipe_format;
   const uint32_t other_pipe = dxgi_srgb ? pipe_format : dxgi_row->pipe_format;

   if (panvk_ext_mem_win32_srgb_unorm_partner(srgb_pipe) != other_pipe)
      return status;

   return PANVK_EXT_MEM_WIN32_OK;
}

/* ---- 设备查询侧报哪些句柄类型 ---------------------------------------------
 *
 * 查询侧（vkGetPhysicalDeviceImageFormatProperties2 与
 * vkGetPhysicalDeviceExternalBufferProperties）报的句柄类型必须是创建侧接受的：
 * 应用查到可导出位之后就按这个句柄类型建图像或分配内存。Windows 上六种 Win32
 * 句柄交判定入口 panvk_ext_mem_win32_plan（属性表在下一节）；没有 fd 与 dma_buf，
 * 所以 Windows 上查询侧不报 fd 类型。
 * is_win32 由调用方按编译目标给出，主机单测两种取值都输入。
 */

/* 取值照 SDK 头文件原值（include/vulkan/vulkan_core.h）：
 * VkExternalMemoryHandleTypeFlagBits 的两个 fd 类型与
 * VkExternalMemoryFeatureFlagBits 的可导出、可导入位。单测与 SDK 的枚举比对 */
#define PANVK_EXT_MEM_OPAQUE_FD_BIT          0x00000001u
#define PANVK_EXT_MEM_DMA_BUF_BIT            0x00000200u
#define PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT 0x00000001u
#define PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT 0x00000002u
#define PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT 0x00000004u

/* 查询侧可支持的 fd 句柄类型：Windows 上没有，其它平台是 OPAQUE_FD 与 DMA_BUF */
static inline uint32_t
panvk_ext_mem_query_fd_handle_types(bool is_win32)
{
   return is_win32 ? 0
                   : (PANVK_EXT_MEM_OPAQUE_FD_BIT | PANVK_EXT_MEM_DMA_BUF_BIT);
}

/* VkExternalMemoryProperties 的三个字段 */
struct panvk_ext_mem_query_props {
   uint32_t features;             /* externalMemoryFeatures */
   uint32_t export_from_imported; /* exportFromImportedHandleTypes */
   uint32_t compatible;           /* compatibleHandleTypes */
};

/* 缓冲的外部内存查询里属性表以外的类型（fd、多位、0 与表外位；六种 Win32 句柄
 * 由调用方先交判定入口）。compatibleHandleTypes 按 Vulkan 的规定至少含请求的
 * 类型。Windows 上三个字段是 0、0、请求的类型，即不可导入也不可导出；其它平台
 * 的结果与上游相同 */
static inline struct panvk_ext_mem_query_props
panvk_ext_mem_query_buffer(uint32_t handle_type, bool is_win32)
{
   const uint32_t fd_types = panvk_ext_mem_query_fd_handle_types(is_win32);
   struct panvk_ext_mem_query_props props = {
      .features = 0,
      .export_from_imported = is_win32 ? 0 : handle_type,
      .compatible = handle_type,
   };

   if (handle_type & fd_types) {
      props.compatible |= fd_types;
      props.export_from_imported |= fd_types;
      props.features |= PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT |
                        PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT;
   }

   return props;
}

/* ---- 六种 Win32 句柄的属性表 ---------------------------------------------
 *
 * 查询侧与创建侧共用这张表：应用查到可导入位之后按这个句柄类型建图像或分配内存，
 * 创建侧只收表里的类型。缓冲与图像分开：D3D11 的两种句柄只用于图像（共享纹理不能
 * 当缓冲绑定），D3D12 与不透明句柄两种对象都能用。
 *
 * NT 句柄与 KMT 句柄互不兼容：一块分配建时要么带 NtSecuritySharing（只能出 NT 句柄），
 * 要么不带（只能出全局句柄），所以 compatibleHandleTypes 只含自身。导入的内存不再导出
 * （exportFromImportedHandleTypes 为 0）：本进程打开得到的资源句柄能否再共享，系统
 * 文档没有写，也没有开发板实测。
 *
 * D3D11_TEXTURE* 与 D3D12_RESOURCE 只能用于专用分配：共用一块分配时两边的布局、行距
 * 与修饰符无法同时满足。
 */

enum panvk_ext_mem_win32_kind {
   PANVK_EXT_MEM_WIN32_BUFFER = 0,
   PANVK_EXT_MEM_WIN32_IMAGE = 1,
};

/* 句柄类型在表里时填好 out 并返回 true；0、多位、fd 类型与表外类型返回 false，
 * 由调用方按平台规则回答 */
static inline bool
panvk_ext_mem_win32_props(enum panvk_ext_mem_win32_kind kind,
                          uint32_t handle_type,
                          struct panvk_ext_mem_query_props *out)
{
   const uint32_t importable = PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT;
   const uint32_t exportable_importable = PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT |
                                          PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT;
   const uint32_t dedicated_importable =
      PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT |
      PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT;
   struct panvk_ext_mem_query_props props = {
      .features = 0,
      .export_from_imported = 0,
      .compatible = handle_type,
   };

   switch (handle_type) {
   case PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT:
   case PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT:
      props.features = exportable_importable;
      break;
   case PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT:
   case PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT:
      /* 共享纹理只能当图像；缓冲一侧不可导入，三个字段按请求的类型回答 */
      if (kind == PANVK_EXT_MEM_WIN32_IMAGE)
         props.features = dedicated_importable;
      break;
   case PANVK_EXT_MEM_WIN32_D3D12_HEAP_BIT:
      props.features = importable;
      break;
   case PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT:
      props.features = dedicated_importable;
      break;
   default:
      return false;
   }

   *out = props;
   return true;
}

/* 缓冲或图像的句柄类型里有没有只能专用分配的一种：属性表这一列带
 * DEDICATED_ONLY 的类型（图像是 D3D11 的两种与 D3D12_RESOURCE，缓冲是
 * D3D12_RESOURCE）。VkMemoryDedicatedRequirements 的 requiresDedicatedAllocation
 * 取它，与查询报的 DEDICATED_ONLY 出自同一张表。规范原文："DEDICATED_ONLY_BIT
 * specifies that images or buffers created with the specified parameters and
 * handle type must use the mechanisms defined by VkMemoryDedicatedRequirements
 * and VkMemoryDedicatedAllocateInfo to create (or import) a dedicated allocation"
 * [参考: ext-src/vulkan-docs/chapters/capabilities.adoc:817-823]；缓冲的
 * requiresDedicatedAllocation 只在句柄类型报 DEDICATED_ONLY 时为真，否则为假，
 * 带 SPARSE_BINDING 时两项都为假 [参考: ext-src/vulkan-docs/chapters/
 * resources.adoc:11209-11230]（稀疏由调用方判） */
static inline bool
panvk_ext_mem_win32_requires_dedicated(enum panvk_ext_mem_win32_kind kind,
                                       uint32_t handle_types)
{
   for (uint32_t bit = 1; bit != 0; bit <<= 1) {
      struct panvk_ext_mem_query_props props;

      if ((handle_types & bit) != 0 &&
          panvk_ext_mem_win32_props(kind, bit, &props) &&
          (props.features & PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT) != 0)
         return true;
   }

   return false;
}

/* vkGetMemoryWin32HandlePropertiesKHR 收的句柄类型：规范要求不是无类型句柄
 * （VUID-vkGetMemoryWin32HandlePropertiesKHR-handleType-00666）。D3D11 的两种与
 * D3D12 的两种可以查；不透明句柄按使用错误拒绝；0、多位与表外类型拒绝 */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_handle_props(uint32_t handle_type)
{
   switch (handle_type) {
   case PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT:
   case PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT:
   case PANVK_EXT_MEM_WIN32_D3D12_HEAP_BIT:
   case PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT:
      return PANVK_EXT_MEM_WIN32_OK;
   case PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT:
   case PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT:
      return PANVK_EXT_MEM_WIN32_HANDLE_TYPE_OPAQUE;
   default:
      return PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED;
   }
}

/* 行距：64 字节的整数倍，且装得下一行像素。width 与 bpp 是导入侧私有数据里的值 */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_pitch(uint32_t pitch, uint32_t width, uint32_t bpp)
{
   const uint64_t min_pitch = (uint64_t)width * bpp;

   if (pitch == 0 || (pitch % PANVK_EXT_MEM_WIN32_PITCH_ALIGN_B) != 0)
      return PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED;

   if (pitch < min_pitch)
      return PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL;

   return PANVK_EXT_MEM_WIN32_OK;
}

/* 共享分配实际有多少字节：请求字节数按页向上取整 */
static inline uint64_t
panvk_ext_mem_win32_shared_capacity(uint64_t shared_size)
{
   return (shared_size + PANVK_EXT_MEM_WIN32_PAGE_B - 1) &
          ~(uint64_t)(PANVK_EXT_MEM_WIN32_PAGE_B - 1);
}

/* allocationSize 能不能放进共享分配。比的是按页取整后的大小：PanVK 的线性图像
 * 内存需求按 4 KiB 取整（pan_layout.c 的 data_size_B），1920x1061 的图像要
 * 8151040 字节，而私有数据里的请求字节数是 7680 × 1061 = 8148480，两者在同一页里 */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_size(uint64_t allocation_size, uint64_t shared_size)
{
   return allocation_size <= panvk_ext_mem_win32_shared_capacity(shared_size)
             ? PANVK_EXT_MEM_WIN32_OK
             : PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL;
}

/* 导入时大小向系统查询、不看 allocationSize 的三种句柄类型。规范原文
 * （chapters/memory.adoc 的 VkMemoryAllocateInfo）："If the parameters define an
 * import operation and the external handle type is D3D11_TEXTURE_BIT,
 * D3D11_TEXTURE_KMT_BIT, or D3D12_RESOURCE_BIT, allocationSize is ignored. The
 * implementation must query the size of these allocations from the OS."
 * 这三种句柄的图像，vkGetImageMemoryRequirements 报的 size "has no meaning and
 * should be ignored"（chapters/resources.adoc），应用照它填的 allocationSize 可以
 * 大于共享分配，不能据此拒绝 */
static inline bool
panvk_ext_mem_win32_size_from_os(uint32_t handle_type)
{
   return handle_type == PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT ||
          handle_type == PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT ||
          handle_type == PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT;
}

/* 导入的内存对象大小。上面三种句柄取共享分配按页取整后的大小（与 kmod 打开得到的
 * BO 同一口径），不看 allocationSize；其余三种（OPAQUE_WIN32、OPAQUE_WIN32_KMT、
 * D3D12_HEAP）按规范由应用给出与建侧相同的大小（VUID-VkMemoryAllocateInfo-
 * allocationSize-01743 与 -00647），仍核 allocationSize 放得进共享分配，内存对象
 * 大小取 allocationSize。拒绝时 *out_size 不写 */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_import_size(uint32_t handle_type, uint64_t allocation_size,
                                uint64_t shared_size, uint64_t *out_size)
{
   if (panvk_ext_mem_win32_size_from_os(handle_type)) {
      *out_size = panvk_ext_mem_win32_shared_capacity(shared_size);
      return PANVK_EXT_MEM_WIN32_OK;
   }

   if (panvk_ext_mem_win32_check_size(allocation_size, shared_size) !=
       PANVK_EXT_MEM_WIN32_OK)
      return PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL;

   *out_size = allocation_size;
   return PANVK_EXT_MEM_WIN32_OK;
}

/* ---- 导入的来源判定 ------------------------------------------------------
 *
 * vkAllocateMemory 与 vkGetMemoryWin32HandlePropertiesKHR 收到的资源级私有数据
 * 由建侧写，按不可信输入核。判定的次序：句柄类型在六种里 → 有没有合格的描述块
 * （长度不小于 56 + sizeof(struct pan_wddm_shared_desc)，且
 * pan_wddm_shared_desc_check 通过）→ 头部（前 56 字节是有效的 RKG_SURF_PRIV）。
 * 来源按句柄类型与这两段私有数据共同决定：
 *
 *   有描述块，句柄是 D3D12_HEAP → D3D12 建的堆；
 *   有描述块、带资源字段，句柄是 D3D12_RESOURCE → D3D12 建并提交的资源；
 *   有描述块，句柄是 OPAQUE_WIN32 或 OPAQUE_WIN32_KMT → 本驱动导出的分配
 *     （不透明句柄要求导入方与创建方是同一驱动，别家的描述块不可能按它导进来）；
 *   有描述块，句柄是 D3D11_TEXTURE 或 D3D11_TEXTURE_KMT → 按描述块打开的纹理，
 *     条件与 D3D 用户态驱动按描述块打开同一份资源相同（gallium/frontends/
 *     d3d10umd/common/SharedDesc.h 的 PlanOf 第 2～4 步：带资源、二维纹理、单采样、单
 *     平面、CROSS_API、不带深度模板、跨适配器与受保护内容三种资源标志），不满足
 *     时写第一处不满足的字段与取值拒绝。D3D11 能打开 D3D12 建的共享资源，应用
 *     把这样的句柄按 D3D11 纹理句柄交来是合法的。PlanOf 第 5 步（AFBC 带 UAV）
 *     不照搬：那是 D3D 用户态驱动把 UAV 写进影子副本的自身限制，PanVK 直接
 *     读写原 BO；
 *   没有合格描述块、头部有效，句柄是 D3D11_TEXTURE 或 D3D11_TEXTURE_KMT → D3D
 *     用户态驱动建的共享纹理（该建侧只写 56 字节头部）；头部的 MipLevels 或
 *     ArraySize 为 0 时写原因拒绝；
 *   其余一律拒绝：句柄类型与来源对不上，或两段私有数据都不能说明来源。
 *
 * 堆与资源都允许带资源字段：D3D12 提交资源时共享的是资源，共享堆时同一份描述块
 * 也带资源字段（D3D12 先建 placed 资源再共享堆），开发板上共享堆的描述块 flags
 * 为 0x1。只有 D3D12_RESOURCE 句柄要求描述块带资源字段（没有字段时无法还原
 * 资源）；只建堆不建资源的描述块（flags 为 0）按堆导入。
 *
 * 头部字段不在这里重复核：kmod 打开共享资源时按 VK 导入档核过（无描述块时只核
 * 线性、行距 64 字节对齐与单采样；多级 mip 与多层放行，mip 级数与层数由调用方
 * 从头部记进导入描述）。这里只按头部判来源、取格式、行距与三项计数。
 *
 * 不透明句柄要求描述块的 flags 带 PAN_WDDM_SHARED_DESC_F_VK_EXPORT：不透明句柄
 * 只在本驱动内部有效，带合格描述块又不带这一位的资源不是本驱动写的（例如按
 * OPAQUE_WIN32 给来一份 D3D12 建的描述块），拒绝。
 */

/* 导入的五种来源（句柄类型在六种里判定，拒绝时为 NONE） */
enum panvk_ext_mem_win32_source {
   PANVK_EXT_MEM_WIN32_SOURCE_NONE = 0,
   /* D3D 用户态驱动建的共享纹理：只有有效头部。键控互斥只给这一种来源 */
   PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD,
   /* D3D12 建的共享堆 */
   PANVK_EXT_MEM_WIN32_SOURCE_D3D12_HEAP,
   /* D3D12 建并提交的资源 */
   PANVK_EXT_MEM_WIN32_SOURCE_D3D12_RESOURCE,
   /* 本驱动导出的分配 */
   PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
   /* 按 D3D11 纹理句柄交来、带合格描述块的纹理：布局按描述块重算 */
   PANVK_EXT_MEM_WIN32_SOURCE_D3D11_DESC,
};

/* 资源级头部的解析结果（kmod 的 pan_wddm_shared_import 的 surf 与 head_valid），
 * 由调用方从打开结果填进来。valid 为假时其余字段没有意义 */
struct panvk_ext_mem_win32_head {
   bool valid;
   uint32_t width;
   uint32_t height;
   uint32_t pitch;
   uint32_t dxgi_format;
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t sample_count;
   uint64_t modifier;
   uint64_t size;   /* RKG_ALLOC_PRIV2.Size：分配的请求字节数 */
};

/* 来源判定的结果 */
struct panvk_ext_mem_win32_classified {
   enum panvk_ext_mem_win32_status status;   /* 与函数返回值相同 */
   enum panvk_ext_mem_win32_source source;   /* status 为 OK 时的来源 */
   struct panvk_ext_mem_win32_import_desc desc;
   /* 拒绝时：第一处不合格的字段名、原值与英文原因短语；成功时为 NULL / 0 */
   const char *field;
   uint64_t value;
   const char *reason;
};

/* 描述块的不合格处交回给调用方写日志：长度不够时写长度本身，够长时交给
 * pan_wddm_shared_desc_check（它按不可信输入逐字段核，第一处不合格即返回）。
 * alloc_size 是 RKG_ALLOC_PRIV2.Size，堆与图像都要放得进它。 */
static inline const struct pan_wddm_shared_desc *
panvk_ext_mem_win32_shared_desc(const uint8_t *res_priv, uint32_t res_priv_size,
                                uint64_t alloc_size, const char **field,
                                uint64_t *value, const char **reason)
{
   if (res_priv == NULL || res_priv_size < PAN_WDDM_SHARED_PRIV_BYTES) {
      if (field != NULL)
         *field = "ResourcePrivateDriverDataSize";
      if (value != NULL)
         *value = res_priv_size;
      if (reason != NULL)
         *reason = "is shorter than the RKG_SURF_PRIV header and a "
                   "description block";
      return NULL;
   }

   if (!pan_wddm_shared_desc_check(res_priv + PAN_WDDM_SHARED_HEAD_BYTES,
                                   res_priv_size - PAN_WDDM_SHARED_HEAD_BYTES,
                                   alloc_size, field, value, reason))
      return NULL;

   return (const struct pan_wddm_shared_desc *)(res_priv +
                                                PAN_WDDM_SHARED_HEAD_BYTES);
}

/* D3D 用户态驱动头部里的表面描述。头部不记布局总长：行距 × 高对块压缩格式
 * （行距按块行，行数是块行数）与 AFBC（行距是超级块一行的载荷字节除以超级块
 * 高）都不是总长，image_size 记 0，绑定时只核重算的总长放得进共享分配 */
static inline void
panvk_ext_mem_win32_desc_from_head(struct panvk_ext_mem_win32_import_desc *out,
                                    const struct panvk_ext_mem_win32_head *head)
{
   *out = (struct panvk_ext_mem_win32_import_desc){
      .width = head->width,
      .height = head->height,
      .pitch = head->pitch,
      .dxgi_format = head->dxgi_format,
      .size = head->size,
      .mip_levels = head->mip_levels,
      .array_size = head->array_size,
      .sample_count = head->sample_count,
      .modifier = head->modifier,
      .image_size = 0,
      .shared_layout = true,
   };
}

/* 头部 56 字节里的 mip 级数、层数与采样数：RKG_SURF_PRIV 的 MipLevels 在偏移
 * 32、ArraySize 在 36、SampleCount 在 40，与 pan_wddm_shared_head 同一布局
 * （该头对这些偏移有编译期断言）。头部无效或私有数据短于 56 字节时三项按 1
 * 作为最后的处理：这种输入在 classify 里会被拒绝、原因行由它写出，作为最后的处理只为不读无效的
 * 字节。没有描述块的有效头部可以带多级 mip 与多层（kmod 的 VK 导入档只核
 * 单采样与线性），因此不能按 1 记。 */
static inline void
panvk_ext_mem_win32_head_counts(const uint8_t *res_priv, uint32_t res_priv_size,
                                bool head_valid, uint32_t *out_mip_levels,
                                uint32_t *out_array_size,
                                uint32_t *out_sample_count)
{
   const struct pan_wddm_shared_head *head =
      head_valid && res_priv != NULL &&
            res_priv_size >= PAN_WDDM_SHARED_HEAD_BYTES
         ? (const struct pan_wddm_shared_head *)res_priv
         : NULL;

   *out_mip_levels = head != NULL ? head->mip_levels : 1;
   *out_array_size = head != NULL ? head->array_size : 1;
   *out_sample_count = head != NULL ? head->sample_count : 1;
}

/* 描述块里的资源与布局字段。缓冲的 row_pitch 为 0，按图像绑定时由调用方拒绝 */
static inline void
panvk_ext_mem_win32_desc_from_block(
   struct panvk_ext_mem_win32_import_desc *out,
   const struct pan_wddm_shared_desc *block, uint64_t alloc_size)
{
   *out = (struct panvk_ext_mem_win32_import_desc){
      .width = block->width,
      .height = block->height,
      .pitch = (uint32_t)block->row_pitch,
      .dxgi_format = block->format,
      .size = alloc_size,
      .mip_levels = block->mip_levels,
      .array_size = block->depth_or_array_size,
      .sample_count = block->sample_count,
      .modifier = block->modifier,
      .image_size = block->image_size,
      .shared_layout = (block->flags & PAN_WDDM_SHARED_DESC_F_CROSS_API) != 0,
      .heap_cpu_not_available = block->heap_cpu_page_property ==
                                PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
      .has_block = true,
      .block = *block,
   };
}

/* 有描述块但没有资源字段（只建堆、导出的非专用内存）：只记分配的字节数与堆的
 * CPU 页属性 */
static inline void
panvk_ext_mem_win32_desc_size_only(
   struct panvk_ext_mem_win32_import_desc *out,
   const struct pan_wddm_shared_desc *block, uint64_t alloc_size)
{
   *out = (struct panvk_ext_mem_win32_import_desc){
      .size = alloc_size,
      .heap_cpu_not_available = block->heap_cpu_page_property ==
                                PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
   };
}

/* 这两种句柄类型取的是全局共享句柄（KMT）：名字不收，句柄的值按 32 位共享
 * 句柄用 */
static inline bool
panvk_ext_mem_win32_handle_type_is_kmt(uint32_t handle_type)
{
   return handle_type == PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT ||
          handle_type == PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT;
}

/* 描述块是不是本驱动导出的：flags 带 PAN_WDDM_SHARED_DESC_F_VK_EXPORT */
static inline bool
panvk_ext_mem_win32_desc_is_export(const struct pan_wddm_shared_desc *block)
{
   return block != NULL &&
          (block->flags & PAN_WDDM_SHARED_DESC_F_VK_EXPORT) != 0;
}

/* vkAllocateMemory 与 vkGetMemoryWin32HandlePropertiesKHR 收的句柄类型：属性表
 * 图像一列报可导入的类型（六种都是），0、多位与表外类型不收。分配内存时还不知道
 * 绑什么对象，按图像一列判；缓冲能不能用由缓冲的查询与绑定决定 */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_import_handle_type(uint32_t handle_type)
{
   struct panvk_ext_mem_query_props props;

   if (panvk_ext_mem_win32_props(PANVK_EXT_MEM_WIN32_IMAGE, handle_type,
                                 &props) &&
       (props.features & PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT) != 0)
      return PANVK_EXT_MEM_WIN32_OK;

   return PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED;
}

/* 导入参数里的句柄与名字（memory.adoc 的 VkImportMemoryWin32HandleInfoKHR
 * 使用规则，VUID 见各分支）：
 *   - 句柄与名字互斥（VUID-VkImportMemoryWin32HandleInfoKHR-handle-01441）；
 *   - 两者都不给就说明不了来源（-handleType-01440 与 -handleType-00661）；
 *   - 两种 KMT 类型收的是全局共享句柄，不带名字（-handleType-01439）。
 * out_by_name 交回这次是否按名字打开（只有 NT 类型能给名字）。 */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_import_info(uint32_t handle_type, bool has_handle,
                                      bool has_name, bool *out_by_name)
{
   if (out_by_name != NULL)
      *out_by_name = false;

   if (panvk_ext_mem_win32_check_import_handle_type(handle_type) !=
       PANVK_EXT_MEM_WIN32_OK)
      return PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED;

   if (has_handle && has_name)
      return PANVK_EXT_MEM_WIN32_IMPORT_BOTH_HANDLE_AND_NAME;

   if (!has_handle && !has_name)
      return PANVK_EXT_MEM_WIN32_IMPORT_NO_HANDLE_OR_NAME;

   if (has_name && panvk_ext_mem_win32_handle_type_is_kmt(handle_type))
      return PANVK_EXT_MEM_WIN32_IMPORT_KMT_WITH_NAME;

   if (out_by_name != NULL)
      *out_by_name = has_name;

   return PANVK_EXT_MEM_WIN32_OK;
}

/* D3D11 纹理句柄带合格描述块时能不能按描述块打开：与 D3D 用户态驱动按描述块打开
 * 同一个判定（kmod/pan_wddm_shared_desc.h 的 pan_wddm_shared_desc_d3d11_check，
 * 判定次序见那里）。不满足时写出第一处字段、原值与原因短语并返回非 OK；CROSS_API
 * 一项回 LAYOUT_NOT_SHARED，其余回 SOURCE_MISMATCH */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_d3d11_desc_check(const struct pan_wddm_shared_desc *block,
                                     struct panvk_ext_mem_win32_classified *c)
{
   switch (pan_wddm_shared_desc_d3d11_check(block, &c->field, &c->value,
                                            &c->reason)) {
   case PAN_WDDM_SHARED_D3D11_OK:
      return PANVK_EXT_MEM_WIN32_OK;
   case PAN_WDDM_SHARED_D3D11_NOT_CROSS_API:
      return PANVK_EXT_MEM_WIN32_LAYOUT_NOT_SHARED;
   default:
      return PANVK_EXT_MEM_WIN32_SOURCE_MISMATCH;
   }
}

/* 来源判定。成功返回 OK 并填 out 的来源与导入描述；拒绝时 status 是原因，
 * out 的 field / value / reason 交回第一处不合格的字段、原值与英文原因短语。
 * out 必须给出（判定结果只有这一处出口）。 */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_classify(uint32_t handle_type,
                             const struct panvk_ext_mem_win32_head *head,
                             const uint8_t *res_priv, uint32_t res_priv_size,
                             struct panvk_ext_mem_win32_classified *out)
{
   const struct pan_wddm_shared_desc *block;
   const uint64_t alloc_size = head != NULL ? head->size : 0;
   const bool head_valid = head != NULL && head->valid;
   struct panvk_ext_mem_win32_classified c = { PANVK_EXT_MEM_WIN32_OK };

   block = panvk_ext_mem_win32_shared_desc(res_priv, res_priv_size, alloc_size,
                                           &c.field, &c.value, &c.reason);

   if (panvk_ext_mem_win32_check_import_handle_type(handle_type) !=
       PANVK_EXT_MEM_WIN32_OK) {
      c.status = PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED;
      c.field = "handleType";
      c.value = handle_type;
      c.reason = "is not one of the six Win32 handle types";
   } else if (block == NULL) {
      /* 没有合格描述块：只有 D3D11 的两种句柄能按有效头部说明来源 */
      if (handle_type == PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT ||
          handle_type == PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT) {
         if (!head_valid) {
            c.status = PANVK_EXT_MEM_WIN32_SOURCE_HEAD_INVALID;
            if (c.field == NULL) {
               c.field = "RKG_SURF_PRIV";
               c.value = res_priv_size;
               c.reason = "is all zero or invalid, so the resource has no "
                          "surface description";
            }
         } else if (panvk_ext_mem_win32_fmt_row_from_dxgi(head->dxgi_format) ==
                    NULL) {
            c.status = PANVK_EXT_MEM_WIN32_FORMAT_NO_DXGI;
            c.field = "DXGI_FORMAT";
            c.value = head->dxgi_format;
            c.reason = "is DXGI_FORMAT_UNKNOWN or has no entry in the format "
                       "family table (video and depth formats are not imported)";
         } else if (head->pitch == 0 ||
                    (head->pitch % PANVK_EXT_MEM_WIN32_PITCH_ALIGN_B) != 0) {
            c.status = PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED;
            c.field = "Pitch";
            c.value = head->pitch;
            c.reason = "is not a non-zero multiple of 64 bytes";
         } else if (head->mip_levels == 0 || head->array_size == 0) {
            /* 0 级或 0 层的表面不存在；不在这里拒绝时绑定期会落到"级数
             * 不同"，看不出是建侧写了 0 */
            c.status = PANVK_EXT_MEM_WIN32_SOURCE_HEAD_INVALID;
            c.field = head->mip_levels == 0 ? "MipLevels" : "ArraySize";
            c.value = 0;
            c.reason = "is 0 in the RKG_SURF_PRIV header";
         } else {
            c.status = PANVK_EXT_MEM_WIN32_OK;
            c.source = PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD;
            panvk_ext_mem_win32_desc_from_head(&c.desc, head);
         }
      } else {
         /* 堆、资源与不透明句柄都要描述块：头部不能说明它们的来源与布局 */
         c.status = PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID;
         if (c.field == NULL) {
            c.field = "ResourcePrivateDriverData";
            c.reason = "has no valid D3D12 shared description block";
         }
      }
   } else {
      switch (handle_type) {
      case PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT:
      case PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT:
         /* 不透明句柄只在本驱动内部有效：描述块的 flags 要带 VK_EXPORT，
          * 带合格描述块又不带这一位的不是本驱动写的 */
         if (!panvk_ext_mem_win32_desc_is_export(block)) {
            c.status = PANVK_EXT_MEM_WIN32_SOURCE_NOT_PANVK;
            c.field = "flags";
            c.value = block->flags;
            c.reason = "has no VK_EXPORT bit (0x8), so the resource was not "
                       "exported by this Vulkan driver";
         } else {
            c.status = PANVK_EXT_MEM_WIN32_OK;
            c.source = PANVK_EXT_MEM_WIN32_SOURCE_PANVK;
         }
         break;
      case PANVK_EXT_MEM_WIN32_D3D12_HEAP_BIT:
         c.status = PANVK_EXT_MEM_WIN32_OK;
         c.source = PANVK_EXT_MEM_WIN32_SOURCE_D3D12_HEAP;
         break;
      case PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT:
         if ((block->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0) {
            c.status = PANVK_EXT_MEM_WIN32_SOURCE_NO_RESOURCE;
            c.field = "flags";
            c.value = block->flags;
            c.reason = "has no resource description (HAS_RESOURCE is clear)";
         } else {
            c.status = PANVK_EXT_MEM_WIN32_OK;
            c.source = PANVK_EXT_MEM_WIN32_SOURCE_D3D12_RESOURCE;
         }
         break;
      default:
         /* D3D11 的两种句柄带合格描述块：按 D3D 用户态驱动打开描述块来源的
          * 同一组条件判，满足时布局按描述块重算 */
         c.status = panvk_ext_mem_win32_d3d11_desc_check(block, &c);
         if (c.status == PANVK_EXT_MEM_WIN32_OK)
            c.source = PANVK_EXT_MEM_WIN32_SOURCE_D3D11_DESC;
         break;
      }

      if (c.status == PANVK_EXT_MEM_WIN32_OK) {
         if ((block->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0)
            panvk_ext_mem_win32_desc_from_block(&c.desc, block, alloc_size);
         else
            panvk_ext_mem_win32_desc_size_only(&c.desc, block, alloc_size);
      }
   }

   *out = c;
   return c.status;
}

/* ---- 导入内存的内存类型 --------------------------------------------------
 *
 * vkGetMemoryWin32HandlePropertiesKHR 报的 memoryTypeBits 与 vkAllocateMemory
 * 导入时对 memoryTypeIndex 的核对用同一个判定：一个内存类型能绑导入的分配，当且
 * 仅当它要的主机属性这块分配给得了。
 *
 *   - HOST_VISIBLE：分配 CPU 可三处任一处说不可见即不报：描述块的
 *     heap_cpu_page_property 为 NOT_AVAILABLE（D3D12 默认堆、本驱动从设备本地
 *     类型导出的内存）；分配级私有数据 RKG_ALLOC_PRIV2 的 Flags 带
 *     NO_CPU_VISIBLE（内核不给这种分配建 CPU 映射）；导入的 BO 带 NO_MMAP；
 *   - HOST_COHERENT 与 HOST_CACHED：照 fd 导入（panvk_GetMemoryFdPropertiesKHR）
 *     按 BO 标志剔除：带 WB_MMAP 而不是 IO_COHERENT 的 BO 不报 COHERENT，不带
 *     WB_MMAP 的 BO 不报 CACHED。
 *
 * 剔除后没有类型剩下时（只可能在没有纯设备本地类型的设备上）memoryTypeBits 为
 * 0，导入照规范没有可选的类型。
 */

/* VkMemoryPropertyFlagBits 的三位（include/vulkan/vulkan_core.h），驱动一侧以
 * static_assert 与 SDK 比对 */
#define PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_VISIBLE 0x00000002u
#define PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_COHERENT 0x00000004u
#define PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_CACHED 0x00000008u

/* 分配级私有数据 RKG_ALLOC_PRIV2 里 Base.Flags 的偏移与 NO_CPU_VISIBLE 位
 * （主仓库 driver/rk3588gpu_wddm.h 的 RKG_ALLOC_PRIV：Magic 4 字节、Version
 * 2 字节之后是 2 字节的 Flags；RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE 为 0x0001）。
 * 本头不包含内核的契约头（主机单测没有那个包含目录），按偏移读 */
#define PANVK_EXT_MEM_WIN32_ALLOC_PRIV_FLAGS_OFFSET 6u
#define PANVK_EXT_MEM_WIN32_ALLOC_PRIV_F_NO_CPU_VISIBLE 0x0001u

/* 从打开结果里的分配级私有数据取 Flags；长度不够时回 0（kmod 打开时已核过
 * RKG_ALLOC_PRIV2 的长度与魔数，这里只为不越界） */
static inline uint32_t
panvk_ext_mem_win32_alloc_priv_flags(const uint8_t *alloc_priv,
                                     uint32_t alloc_priv_size)
{
   uint16_t flags;

   if (alloc_priv == NULL ||
       alloc_priv_size < PANVK_EXT_MEM_WIN32_ALLOC_PRIV_FLAGS_OFFSET + 2u)
      return 0;

   memcpy(&flags, alloc_priv + PANVK_EXT_MEM_WIN32_ALLOC_PRIV_FLAGS_OFFSET,
          sizeof(flags));
   return flags;
}

/* 导入分配的主机访问事实，由调用方从打开结果与来源判定填进来 */
struct panvk_ext_mem_win32_import_host {
   uint32_t alloc_priv_flags;   /* RKG_ALLOC_PRIV2 的 Base.Flags */
   bool heap_cpu_not_available; /* 导入描述的 heap_cpu_not_available */
   bool bo_no_mmap;             /* BO 带 PAN_KMOD_BO_FLAG_NO_MMAP */
   bool bo_wb_mmap;             /* BO 带 PAN_KMOD_BO_FLAG_WB_MMAP */
   bool bo_io_coherent;         /* BO 带 PAN_KMOD_BO_FLAG_IO_COHERENT */
   bool dev_io_coherent;        /* 本设备的 kmod 属性 is_io_coherent */
   uint32_t bo_flags;           /* BO 标志原值，只写进原因行 */
};

/* 一个内存类型（VkMemoryPropertyFlags 原值）能不能绑这块导入的分配。不能时写出
 * 第一处说明原因的字段、原值与原因短语。
 *
 * 主机缓存一位按"本设备自己给这个类型的 BO 是什么样"判，与上游 PanVK 的类型表
 * （panvk_physical_device.c）对应：
 *   - IO 一致的设备（is_io_coherent）有一个同时 HOST_CACHED 与 HOST_COHERENT 的
 *     类型。本设备给这个类型建的可导出 BO 不带 WB_MMAP（panvk_AllocateMemory 对
 *     可导出的分配不做缓存映射），缓存位对它只是性能提示，不缓存的映射照样一致。
 *     这种类型不因导入 BO 缺 WB_MMAP 剔除：不透明句柄的导入必须用导出时的
 *     memoryTypeIndex（VUID-VkMemoryAllocateInfo-allocationSize-01743），导出方在
 *     这个类型上分配时导入方必须收。
 *   - 只有缓存而不一致的类型才要求导入 BO 真的按 WB_MMAP 映射。
 * 本平台的类型表有两项带 HOST_CACHED：一项不一致（DEVICE_LOCAL | HOST_VISIBLE |
 * HOST_CACHED），一项是内核报出 RKGPU_CAP_BO_WB_MMAP 之后的 DEVICE_LOCAL |
 * HOST_VISIBLE | HOST_CACHED | HOST_COHERENT。导入的 BO 不带 WB_MMAP（导入的分配
 * 没有按可缓存映射建），按上面第二条两种都不给导入用：导入落在只有 DEVICE_LOCAL
 * 的一项或写合并的一致类型上 */
static inline bool
panvk_ext_mem_win32_import_type_ok(uint32_t type_flags,
                                   const struct panvk_ext_mem_win32_import_host *h,
                                   const char **field, uint64_t *value,
                                   const char **reason)
{
   if ((type_flags & PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_VISIBLE) != 0) {
      if (h->heap_cpu_not_available) {
         *field = "heap_cpu_page_property";
         *value = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
         *reason = "is NOT_AVAILABLE, the shared heap is not CPU visible";
         return false;
      }
      if ((h->alloc_priv_flags &
           PANVK_EXT_MEM_WIN32_ALLOC_PRIV_F_NO_CPU_VISIBLE) != 0) {
         *field = "RKG_ALLOC_PRIV2.Flags";
         *value = h->alloc_priv_flags;
         *reason = "has NO_CPU_VISIBLE, the shared allocation cannot be "
                   "mapped";
         return false;
      }
      if (h->bo_no_mmap) {
         *field = "BO flags";
         *value = h->bo_flags;
         *reason = "have NO_MMAP, the imported BO cannot be mapped";
         return false;
      }
   }
   if ((type_flags & PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_COHERENT) != 0 &&
       h->bo_wb_mmap && !h->bo_io_coherent) {
      *field = "BO flags";
      *value = h->bo_flags;
      *reason = "have WB_MMAP without IO_COHERENT, the mapping is not "
                "coherent";
      return false;
   }
   if ((type_flags & PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_CACHED) != 0 &&
       !h->bo_wb_mmap &&
       !(h->dev_io_coherent &&
         (type_flags & PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_COHERENT) != 0)) {
      *field = "BO flags";
      *value = h->bo_flags;
      *reason = "have no WB_MMAP, and this host-cached type is not the "
                "host-coherent type of an IO-coherent device, so it needs a "
                "cached mapping";
      return false;
   }

   return true;
}

/* vkGetMemoryWin32HandlePropertiesKHR 的 memoryTypeBits：逐个内存类型按
 * panvk_ext_mem_win32_import_type_ok 判 */
static inline uint32_t
panvk_ext_mem_win32_import_type_bits(const uint32_t *type_flags,
                                     uint32_t type_count,
                                     const struct panvk_ext_mem_win32_import_host *h)
{
   uint32_t bits = 0;

   for (uint32_t i = 0; i < type_count && i < 32; i++) {
      const char *field, *reason;
      uint64_t value;

      if (panvk_ext_mem_win32_import_type_ok(type_flags[i], h, &field, &value,
                                             &reason))
         bits |= 1u << i;
   }

   return bits;
}

/* vkAllocateMemory 导入时核 memoryTypeIndex：不在 memoryTypeBits 里时回
 * MEMORY_TYPE_UNSUPPORTED，out 写出字段、原值与原因（memoryTypeIndex 越界时
 * 字段是它本身）。成功时 out 的 status 为 OK */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_import_type(const uint32_t *type_flags,
                                      uint32_t type_count, uint32_t index,
                                      const struct panvk_ext_mem_win32_import_host *h,
                                      struct panvk_ext_mem_win32_classified *out)
{
   struct panvk_ext_mem_win32_classified c = { PANVK_EXT_MEM_WIN32_OK };

   if (index >= type_count) {
      c.status = PANVK_EXT_MEM_WIN32_MEMORY_TYPE_UNSUPPORTED;
      c.field = "memoryTypeIndex";
      c.value = index;
      c.reason = "is not a memory type of this device";
   } else if (!panvk_ext_mem_win32_import_type_ok(type_flags[index], h,
                                                  &c.field, &c.value,
                                                  &c.reason)) {
      c.status = PANVK_EXT_MEM_WIN32_MEMORY_TYPE_UNSUPPORTED;
   }

   *out = c;
   return c.status;
}

/* ---- 导出：描述块的打包 ---------------------------------------------------
 *
 * 本驱动导出的分配把资源级私有数据写成 56 字节头部 + 描述块。描述块的 flags
 * 带 PAN_WDDM_SHARED_DESC_F_VK_EXPORT，导入侧（上一节 classify 的不透明句柄分支）
 * 按它判来源：带合格描述块又不带这一位的资源不是本驱动写的。reserved 恒 0。
 *
 * 堆字段与 D3D12 运行时建同类堆时交给 D3D12 用户态驱动的原值相同（开发板实测）：
 * ByteSize 是分配大小，Alignment 65536，MemoryPool 取 L0；CPU 不可见的内存
 * CPUPageProperty 取 NOT_AVAILABLE、Flags 取 0x26（缓冲、非渲染目标纹理与渲染
 * 目标纹理三类都允许，即应用建的默认堆）；CPU 可见的内存 CPUPageProperty 取
 * WRITE_COMBINE、Flags 另带 COHERENT_SYSTEMWIDE 为 0x2e（上传堆的取值）。DDI 的
 * 三个"类别"位是允许的意思，0 表示三类资源都不允许。
 *
 * 非专用分配（以及专用于缓冲的分配）另写一份覆盖整个堆的缓冲资源：D3D12 运行时
 * 建 ID3D12Heap 时同一次调用连带建一块覆盖整个堆的缓冲（开发板实测
 * ResourceType=1、Width=堆大小、Flags=0x90、Layout=ROW_MAJOR），描述块因此带
 * HAS_RESOURCE；打开这样的堆时运行时交给驱动资源私有内存，D3D12 用户态驱动按
 * 描述块在偏移 0 上建这块缓冲。不带资源的描述块会被打开方以"运行时给了资源私有
 * 内存而描述块不带资源"拒绝，因此不论分配多大都写这块缓冲：真实字节数记在 64 位
 * 的 buffer_byte_size，32 位的 width 记它截到 UINT32_MAX 的值。
 *
 * 专用于单平面图像时另写资源字段与布局字段：资源类型取二维纹理、布局取
 * UNDEFINED（PanVK 的图像不按行主序建），资源标志按图像的用途换算（见
 * panvk_ext_mem_win32_export_resource_flags），修饰符取可共享布局表里的一种。
 * 线性、单级 mip、单层、非 CPU 可见的图像另写有效的 RKG_SURF_PRIV 头部（内核按
 * 它核一遍），BindFlags 由同一组资源标志换算，其余头部 56 字节全 0，由描述块承担。
 * 布局与两个前端共用的布局函数（pan_wddm_shared_layout.h）逐项相同时置
 * CROSS_API，由调用方比较后传进来：本头是纯函数，不链 pan_wddm_shared_layout 与
 * pan_image_layout。
 */

/* VkImageUsageFlagBits 的四位（include/vulkan/vulkan_core.h）。单测与 SDK 的枚举
 * 逐个比对 */
#define PANVK_EXT_MEM_VK_IMAGE_USAGE_SAMPLED 0x00000004u
#define PANVK_EXT_MEM_VK_IMAGE_USAGE_STORAGE 0x00000008u
#define PANVK_EXT_MEM_VK_IMAGE_USAGE_COLOR_ATTACHMENT 0x00000010u
#define PANVK_EXT_MEM_VK_IMAGE_USAGE_INPUT_ATTACHMENT 0x00000080u

/* 覆盖整个堆的缓冲的资源标志：运行时建 ID3D12Heap 时连带的缓冲取
 * SHADER_RESOURCE | UNORDERED_ACCESS（开发板实测 0x90） */
#define PANVK_EXT_MEM_WIN32_EXPORT_BUFFER_FLAGS                                \
   (PAN_WDDM_SHARED_RF_SHADER_RESOURCE | PAN_WDDM_SHARED_RF_UNORDERED_ACCESS)

/* 一个带类型 DXGI 格式在 D3D12 上能带的资源用途位：SHADER_RESOURCE 恒可；
 * RENDER_TARGET 与 UNORDERED_ACCESS 按 Feature Level 12.0 的格式支持表
 * [参考: ext-src/ms-win32-dxgi-formats/hardware-support-for-direct3d-12-0-formats.md]
 * 的 "RenderTarget" 与 "Typed UAV" 两行：标"Disallowed or not available"的格式
 * 不带该位，标"required"或"optional"的带（optional 的格式本驱动的 D3D12 前端按
 * 实际能力回答，Vulkan 一侧能建出这一用途的图像说明硬件支持）。表里没有的
 * R1_UNORM（66）与 A4B4G4R4_UNORM（191）两位都不带。下表只列不带的格式，与 D3D12
 * 前端的 d3d12_layout_rules_format_usage_mask 在存储一项上同口径（块压缩与 sRGB
 * 没有存储图像用途）。 */
static inline uint32_t
panvk_ext_mem_win32_dxgi_resource_flags(uint32_t dxgi_format)
{
   uint32_t flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                    PAN_WDDM_SHARED_RF_RENDER_TARGET |
                    PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;

   switch (dxgi_format) {
   /* 两项都不允许：R9G9B9E5_SHAREDEXP、R8G8_B8G8、G8R8_G8B8、
    * R10G10B10_XR_BIAS_A2、全部块压缩（BC1～BC7 的 UNORM、SRGB、SNORM、UF16、
    * SF16），以及支持表里没有的 R1_UNORM 与 A4B4G4R4_UNORM */
   case 66: case 67: case 68: case 69: case 89: case 191:
   case 71: case 72: case 74: case 75: case 77: case 78:
   case 80: case 81: case 83: case 84:
   case 95: case 96: case 98: case 99:
      flags &= ~(PAN_WDDM_SHARED_RF_RENDER_TARGET |
                 PAN_WDDM_SHARED_RF_UNORDERED_ACCESS);
      break;
   /* 只不允许 Typed UAV：R32G32B32 三种、三种非块压缩的 sRGB 与 B8G8R8X8_UNORM */
   case 6: case 7: case 8:
   case 29: case 91: case 93:
   case 88:
      flags &= ~PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;
      break;
   default:
      break;
   }

   return flags;
}

/* 图像用途换算成 D3D12 资源标志：可采样或作输入附件 → SHADER_RESOURCE；颜色附件
 * → RENDER_TARGET；存储图像 → UNORDERED_ACCESS。D3D12 打开方按这组标志给它建的
 * 图像选用途（d3d12_layout_rules.h 的 image_params），D3D 用户态驱动按它换算
 * BindFlags（SharedDesc.h 第 6 步）；写 0 时两侧都建出不能采样、不能渲染的资源。
 * 深度模板用途不换算：深度模板纹理不跨 API 共享。
 * vk_usage 取应用在 VkImageCreateInfo 里给的用途（panvk_image 的 app_usage 与
 * app_stencil_usage），不取 panvk_image_init 为元操作补过位的 vk.usage：传输
 * 目的会被补上颜色附件与存储、颜色附件会被补上采样，按补过的位换算时只带
 * TRANSFER_DST | SAMPLED 的块压缩或 sRGB 图像也会写上 RENDER_TARGET 与
 * UNORDERED_ACCESS，D3D12 打开方随之要求这两种格式做不了的颜色附件与存储用途。
 *
 * 应用给的用途仍可能超出 D3D 格式的能力（带 MUTABLE_FORMAT 与 EXTENDED_USAGE 的
 * 块压缩图像可以带存储用途，sRGB 图像经可变格式视图可以带存储用途）：换算后再按
 * panvk_ext_mem_win32_dxgi_resource_flags 去掉这个 DXGI 格式做不到的位，去掉的
 * 位交回 *out_dropped（调用方写一行原因）。dxgi_format 为 0 时不去位 */
static inline uint32_t
panvk_ext_mem_win32_export_resource_flags(uint32_t vk_usage,
                                          uint32_t dxgi_format,
                                          uint32_t *out_dropped)
{
   uint32_t flags = 0;
   uint32_t allowed;

   if ((vk_usage & (PANVK_EXT_MEM_VK_IMAGE_USAGE_SAMPLED |
                    PANVK_EXT_MEM_VK_IMAGE_USAGE_INPUT_ATTACHMENT)) != 0)
      flags |= PAN_WDDM_SHARED_RF_SHADER_RESOURCE;
   if ((vk_usage & PANVK_EXT_MEM_VK_IMAGE_USAGE_COLOR_ATTACHMENT) != 0)
      flags |= PAN_WDDM_SHARED_RF_RENDER_TARGET;
   if ((vk_usage & PANVK_EXT_MEM_VK_IMAGE_USAGE_STORAGE) != 0)
      flags |= PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;

   allowed = dxgi_format != 0 ? panvk_ext_mem_win32_dxgi_resource_flags(
                                   dxgi_format)
                              : flags;
   if (out_dropped != NULL)
      *out_dropped = flags & ~allowed;
   return flags & allowed;
}

/* 资源标志换算成头部的 D3D10 BindFlags（与 D3D 用户态驱动按描述块换算的口径
 * 相同，SharedDesc.h 第 6 步） */
static inline uint32_t
panvk_ext_mem_win32_export_bind_flags(uint32_t resource_flags)
{
   uint32_t bind = 0;

   if ((resource_flags & PAN_WDDM_SHARED_RF_SHADER_RESOURCE) != 0)
      bind |= PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   if ((resource_flags & PAN_WDDM_SHARED_RF_RENDER_TARGET) != 0)
      bind |= PAN_WDDM_SHARED_BIND_RENDER_TARGET;
   if ((resource_flags & PAN_WDDM_SHARED_RF_UNORDERED_ACCESS) != 0)
      bind |= PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS;
   return bind;
}

/* 导出分配的堆标志：三类都允许，CPU 可见时另带 COHERENT_SYSTEMWIDE（取值的依据
 * 见本节开头） */
static inline uint32_t
panvk_ext_mem_win32_export_heap_flags(bool cpu_visible)
{
   uint32_t flags = PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL;

   if (cpu_visible)
      flags |= PAN_WDDM_SHARED_HEAP_FLAG_COHERENT_SYSTEMWIDE;
   return flags;
}

/* 导出分配的堆对齐：D3D12 的默认资源放置对齐（D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT） */
#define PANVK_EXT_MEM_WIN32_EXPORT_HEAP_ALIGN 65536u

/* 导出分配的实际字节数（建共享分配用的大小，也是描述块的 heap_byte_size）。
 *
 * 不带图像资源的导出（非专用分配、专用于缓冲、专用图像退回"堆加覆盖缓冲"）在
 * D3D12 一侧打开成 ID3D12Heap，应用再往堆里放置资源。放置的规则是"偏移加资源
 * 的大小不超过堆的大小"，不带紧密对齐标志的缓冲的大小按 64 KiB 取整
 * （CreatePlacedResource 的 HeapOffset 一项），本驱动又不报紧密对齐。堆小于
 * 64 KiB 时连一个缓冲都放不进去，覆盖整个堆的那块缓冲按 64 KiB 取整后也大于堆，
 * D3D12 用户态驱动打开时就会拒绝。因此这类导出按 64 KiB 向上取整，多出的部分
 * 不属于 Vulkan 内存对象（vkMapMemory 与绑定都只用 allocationSize 以内）。
 *
 * 带图像资源的导出打开成纹理资源，纹理按描述块的布局放在偏移 0，大小只需装得
 * 下图像，保持应用给的 allocationSize。取整会回绕时（接近 UINT64_MAX）保持原值，
 * 由建分配一侧按大小拒绝。 */
static inline uint64_t
panvk_ext_mem_win32_export_alloc_size(uint64_t allocation_size, bool has_image)
{
   const uint64_t mask = (uint64_t)PANVK_EXT_MEM_WIN32_EXPORT_HEAP_ALIGN - 1u;

   if (has_image || allocation_size > UINT64_MAX - mask)
      return allocation_size;
   return (allocation_size + mask) & ~mask;
}

/* 导出的分配要不要写资源字段时的图像描述。布局各项是 PanVK 为这张图像算出的值，
 * row_pitch 由调用方取唯一的 pan_wddm_shared_wsi_row_pitch（口径见
 * pan_wddm_shared_desc.h 的可共享布局表：线性为行距、u-interleaved 为内部行距
 * 除以块高、AFBC 为超级块列数 × 超级块载荷字节 ÷ 超级块高）。cross_api 由调用方
 * 把图像布局与 pan_wddm_shared_layout 的结果逐项比较后给出。 */
struct panvk_ext_mem_win32_export_layout {
   uint32_t width;
   uint32_t height;
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t sample_count;
   uint32_t dxgi_format;
   uint64_t modifier;
   uint64_t row_pitch;
   uint64_t image_size;
   uint64_t slice_pitch; /* 层距；单层为 0 */
   uint32_t resource_flags; /* panvk_ext_mem_win32_export_resource_flags 的结果 */
   bool cross_api;
};

/* 一次导出的打包输入。image 为空表示不带资源（非专用分配，或专用于缓冲） */
struct panvk_ext_mem_win32_export_info {
   bool cpu_visible; /* 内存类型有 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT */
   uint64_t size;    /* 分配大小，描述块的 heap_byte_size */
   const struct panvk_ext_mem_win32_export_layout *image;
};

/* 图像能不能另写有效的 RKG_SURF_PRIV 头部：线性、单级 mip、单层、单采样、内存
 * 不可 CPU 访问、格式与行距按内核的 RkgSurfValidate 核得过。
 *
 * 格式只收线性可用表的 8 种：表里有每像素字节数，能核"行距装得下一行"；族表里
 * 其它格式（例如 R16_UINT）没有这个数，按保守做法不写头部，只由描述块承担。
 * CPU 可访问的内存放不进 D3D12 的默认堆（那头要求 CPU 页不可用），也不写头部。 */
static inline bool
panvk_ext_mem_win32_export_head_valid(
   const struct panvk_ext_mem_win32_export_layout *image, bool cpu_visible,
   uint64_t alloc_size)
{
   const struct panvk_ext_mem_win32_format *fmt;

   if (image == NULL || cpu_visible)
      return false;

   if (image->width == 0 || image->height == 0)
      return false;

   if (image->modifier != PAN_WDDM_SHARED_MOD_LINEAR)
      return false;

   if (image->mip_levels != 1 || image->array_size != 1 ||
       image->sample_count != PANVK_EXT_MEM_SAMPLE_COUNT_1_BIT)
      return false;

   fmt = panvk_ext_mem_win32_format_from_dxgi(image->dxgi_format);
   if (fmt == NULL)
      return false;

   if (image->row_pitch < (uint64_t)image->width * fmt->bpp)
      return false;

   return image->row_pitch * image->height <= alloc_size;
}

/* 打包一次导出的资源级私有数据：头部 56 字节 + 描述块。成功返回 1（out 写满
 * PAN_WDDM_SHARED_PRIV_BYTES 字节）；参数不合法、out 太短或 size 为 0 时返回 0
 * 且不写。结果是 D3D 两侧都认得的 PAN_WDDM_SHARED_PRIV_BYTES 字节，调用方再交
 * pan_wddm_shared_desc_check 核一遍。 */
static inline int
panvk_ext_mem_win32_pack_export(const struct panvk_ext_mem_win32_export_info *info,
                                void *out, size_t out_size)
{
   struct pan_wddm_shared_head head;
   struct pan_wddm_shared_desc desc;
   const struct panvk_ext_mem_win32_export_layout *image;
   bool head_valid;

   if (info == NULL || out == NULL || info->size == 0 ||
       out_size < PAN_WDDM_SHARED_PRIV_BYTES)
      return 0;

   image = info->image;
   head_valid = panvk_ext_mem_win32_export_head_valid(image, info->cpu_visible,
                                                      info->size);

   /* 描述块原样交给别的进程：先整块清零再逐项赋值，偏移 92～95 的对齐填充
    * 与没写的字段都是 0（复合字面量赋值不保证填充字节的取值） */
   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = (uint16_t)sizeof(desc);
   desc.compat_flags = 0;
   desc.heap_byte_size = info->size;
   desc.heap_alignment = PANVK_EXT_MEM_WIN32_EXPORT_HEAP_ALIGN;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_cpu_page_property = info->cpu_visible
                                    ? PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE
                                    : PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = panvk_ext_mem_win32_export_heap_flags(info->cpu_visible);
   desc.flags = PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   /* 版本 3 的绑定位由下面两段按资源标志与形状写；留 0 会让 D3D 一侧建不出视图
    * （只有版本 2 的块才按资源标志现换这几位）。 */
   desc.bind_flags = 0;

   if (image == NULL) {
      /* 覆盖整个堆的缓冲：与运行时建 ID3D12Heap 时连带的那块缓冲同一组字段；
       * 4 GiB 以上同样写，真实大小记在 buffer_byte_size */
      desc.flags |= PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
      desc.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
      desc.format = 0;
      desc.width = pan_wddm_shared_buffer_width(info->size);
      desc.buffer_byte_size = info->size;
      desc.height = 1;
      desc.depth_or_array_size = 1;
      desc.mip_levels = 1;
      desc.sample_count = 1;
      desc.sample_quality = 0;
      desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
      desc.resource_flags = PANVK_EXT_MEM_WIN32_EXPORT_BUFFER_FLAGS;
      /* 缓冲的绑定位由形状定（D3D11 一侧的四个槽位都写），D3D12 的缓冲
       * 资源标志里没有这四位。 */
      desc.bind_flags |=
         PAN_WDDM_SHARED_BIND_VERTEX_BUFFER |
         PAN_WDDM_SHARED_BIND_INDEX_BUFFER |
         PAN_WDDM_SHARED_BIND_CONSTANT_BUFFER |
         PAN_WDDM_SHARED_BIND_STREAM_OUTPUT;
   }

   if (image != NULL) {
      desc.flags |= PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
      desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
      desc.format = image->dxgi_format;
      desc.width = image->width;
      desc.height = image->height;
      desc.depth_or_array_size = image->array_size;
      desc.mip_levels = image->mip_levels;
      desc.sample_count = image->sample_count;
      desc.sample_quality = 0;
      desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
      desc.resource_flags = image->resource_flags;
      desc.bind_flags =
         panvk_ext_mem_win32_export_bind_flags(image->resource_flags);
      desc.plane_count = 1;
      /* 修饰符已由调用方按可共享布局表核过（表外的不写资源字段） */
      desc.layout_class = pan_wddm_shared_layout_class_of(image->modifier);
      desc.modifier = image->modifier;
      desc.image_size = image->image_size;
      desc.row_pitch = image->row_pitch;
      desc.slice_pitch = image->slice_pitch;
      desc.plane1_offset = 0;

      if (image->cross_api)
         desc.flags |= PAN_WDDM_SHARED_DESC_F_CROSS_API;

      memset(&head, 0, sizeof(head));
      if (head_valid) {
         desc.flags |= PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
         head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
         head.version = PAN_WDDM_SHARED_HEAD_VERSION;
         head.width = image->width;
         head.height = image->height;
         head.pitch = (uint32_t)image->row_pitch;
         head.format = image->dxgi_format;
         /* 用途位与描述块的资源标志是同一组，按图像的用途换算 */
         head.bind_flags =
            panvk_ext_mem_win32_export_bind_flags(image->resource_flags);
         head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
         head.mip_levels = 1;
         head.array_size = 1;
         head.sample_count = 1;
         head.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
      }
   }

   return pan_wddm_shared_priv_pack(head_valid ? &head : NULL, &desc, out,
                                    out_size);
}

/* 导出类型：只收恰好一位、属性表报可导出的类型（OPAQUE_WIN32 与
 * OPAQUE_WIN32_KMT）。两位同时给、fd 类型、D3D11 与 D3D12 的句柄、0 与表外位
 * 一律拒绝；out_handle_type 交回这一位，成功时才写。 */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_export(uint32_t handle_types,
                                  uint32_t *out_handle_type)
{
   struct panvk_ext_mem_query_props props;

   if ((handle_types & (PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT |
                        PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT)) ==
       (PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT |
        PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT))
      return PANVK_EXT_MEM_WIN32_EXPORT_BOTH_HANDLES;

   if (panvk_ext_mem_win32_props(PANVK_EXT_MEM_WIN32_IMAGE, handle_types,
                                 &props) &&
       (props.features & PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT) != 0) {
      if (out_handle_type != NULL)
         *out_handle_type = handle_types;
      return PANVK_EXT_MEM_WIN32_OK;
   }

   return PANVK_EXT_MEM_WIN32_EXPORT_TYPE_UNSUPPORTED;
}

/* ---- 判定入口 ------------------------------------------------------------
 *
 * 物理设备查询、vkCreateImage 的外部内存核对、vkAllocateMemory 的专用导出与绑定
 * 导入的 D3D 纹理都调 panvk_ext_mem_win32_plan，输入"句柄类型 × 图像或缓冲的
 * 参数"，输出四种结果之一：
 *
 *   EXPORT_RESOURCE   不透明句柄，图像能写成 D3D 资源（二维、单平面、单采样、
 *                     非稀疏、族表内的带类型格式、修饰符在可共享布局表内或尚未
 *                     选定）；
 *   EXPORT_HEAP_ONLY  不透明句柄，其余图像与缓冲：描述块写"堆加覆盖缓冲"，与
 *                     非专用导出同一组字段，Vulkan 之间仍然互通，D3D 只能按堆
 *                     打开；原因写在 status / field / value / reason；
 *   IMPORT_OK         D3D 纹理句柄（D3D11 的两种与 D3D12_RESOURCE）的图像满足
 *                     二维、OPTIMAL 或 LINEAR、族表内格式、单平面、单采样、不带
 *                     MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED 与稀疏标志；D3D12 堆
 *                     （整块内存）；D3D12_RESOURCE 的缓冲；
 *   UNSUPPORTED       句柄类型不在属性表里、属性表这一列不报任何特性，或 D3D
 *                     纹理句柄的图像不满足上一条。
 *
 * 不透明句柄从不回 UNSUPPORTED：规范要求查询报 EXPORTABLE 的组合按同一组参数
 * 建图与专用分配导出必须成功（[参考: ext-src/vulkan-docs/chapters/capabilities.adoc:
 * 826-827] "EXPORTABLE_BIT specifies that handles of this type can be exported
 * from Vulkan memory objects"），而 D3D 能否打开不影响 Vulkan 之间与 GL 的互通，
 * 所以表达不了时只降级、不拒绝。多采样渲染到单采样的图像建图时另建多采样图像并
 * 绑在同一块内存上（panvk_image.c 的 create_ms_images），D3D 纹理句柄的那块内存
 * 只有 D3D 的纹理，表达不了，按不支持回答。
 */

/* VkImageCreateFlagBits 与 VkImageTiling 的取值（include/vulkan/vulkan_core.h），
 * 单测与 SDK 的枚举逐个比对 */
#define PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE_BINDING 0x00000001u
#define PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE_RESIDENCY 0x00000002u
#define PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE_ALIASED 0x00000004u
#define PANVK_EXT_MEM_VK_IMAGE_CREATE_MSRTSS 0x00040000u
#define PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE                                   \
   (PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE_BINDING |                             \
    PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE_RESIDENCY |                           \
    PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE_ALIASED)
#define PANVK_EXT_MEM_VK_IMAGE_TYPE_2D 1u
#define PANVK_EXT_MEM_VK_IMAGE_TILING_OPTIMAL 0u
#define PANVK_EXT_MEM_VK_IMAGE_TILING_LINEAR 1u

/* 判定入口的输入。缓冲只看 kind；图像各项取应用给的值（查询取
 * VkPhysicalDeviceImageFormatInfo2，建图与之后取 panvk_image）。查询与建图时
 * 修饰符还没选定，modifier_known 为假 */
struct panvk_ext_mem_win32_facts {
   enum panvk_ext_mem_win32_kind kind;
   uint32_t image_type;   /* VkImageType 原值 */
   uint32_t vk_format;    /* VkFormat 原值，只写进原因行 */
   uint32_t pipe_format;  /* vk_format 对应的 pipe 格式 */
   uint32_t tiling;       /* VkImageTiling 原值 */
   uint32_t usage;        /* 应用给的 VkImageUsageFlags */
   uint32_t create_flags; /* VkImageCreateFlags */
   uint32_t samples;      /* 单个 VkSampleCountFlagBits */
   uint32_t plane_count;
   bool modifier_known;
   uint64_t modifier;
};

enum panvk_ext_mem_win32_plan_kind {
   PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED = 0,
   PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE,
   PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY,
   PANVK_EXT_MEM_WIN32_PLAN_IMPORT_OK,
};

/* 判定结果。props 是属性表这一行（句柄类型不在表里时三项为 0、0、句柄类型）；
 * UNSUPPORTED 与降级为只写堆时 status 是原因，field / value / reason 写第一处
 * 不合格的字段、原值与英文原因短语；其余情况 status 为 OK、field 为 NULL */
struct panvk_ext_mem_win32_plan {
   enum panvk_ext_mem_win32_plan_kind kind;
   struct panvk_ext_mem_query_props props;
   enum panvk_ext_mem_win32_status status;
   const char *field;
   uint64_t value;
   const char *reason;
};

static inline enum panvk_ext_mem_win32_plan_kind
panvk_ext_mem_win32_plan_set(struct panvk_ext_mem_win32_plan *p,
                             enum panvk_ext_mem_win32_plan_kind kind,
                             enum panvk_ext_mem_win32_status status,
                             const char *field, uint64_t value,
                             const char *reason)
{
   p->kind = kind;
   p->status = status;
   p->field = field;
   p->value = value;
   p->reason = reason;
   return kind;
}

/* 不透明句柄的图像能不能写成 D3D 资源：不能时按第一处不合格降级为只写堆 */
static inline enum panvk_ext_mem_win32_plan_kind
panvk_ext_mem_win32_plan_opaque(const struct panvk_ext_mem_win32_facts *f,
                                struct panvk_ext_mem_win32_plan *p)
{
   const enum panvk_ext_mem_win32_plan_kind heap =
      PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY;

   if (f->kind != PANVK_EXT_MEM_WIN32_IMAGE)
      return panvk_ext_mem_win32_plan_set(p, heap, PANVK_EXT_MEM_WIN32_OK,
                                          NULL, 0, NULL);
   if (f->image_type != PANVK_EXT_MEM_VK_IMAGE_TYPE_2D)
      return panvk_ext_mem_win32_plan_set(
         p, heap, PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED, "image_type",
         f->image_type, "is not VK_IMAGE_TYPE_2D");
   if (f->plane_count != 1)
      return panvk_ext_mem_win32_plan_set(
         p, heap, PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED, "plane_count",
         f->plane_count, "is not 1");
   if (f->samples != PANVK_EXT_MEM_SAMPLE_COUNT_1_BIT)
      return panvk_ext_mem_win32_plan_set(
         p, heap, PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED, "samples",
         f->samples, "is not VK_SAMPLE_COUNT_1_BIT");
   if ((f->create_flags & PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE) != 0)
      return panvk_ext_mem_win32_plan_set(
         p, heap, PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED, "flags",
         f->create_flags, "has a sparse bit");
   if (panvk_ext_mem_win32_fmt_row_from_pipe(f->pipe_format) == NULL)
      return panvk_ext_mem_win32_plan_set(
         p, heap, PANVK_EXT_MEM_WIN32_EXPORT_FORMAT_NO_DXGI, "format",
         f->vk_format, "has no typed DXGI format in the format family table");
   if (f->modifier_known && pan_wddm_shared_mod_find(f->modifier) == NULL)
      return panvk_ext_mem_win32_plan_set(
         p, heap, PANVK_EXT_MEM_WIN32_EXPORT_MODIFIER_UNSUPPORTED, "modifier",
         f->modifier, "is not in the shareable layout table");

   return panvk_ext_mem_win32_plan_set(p,
                                       PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE,
                                       PANVK_EXT_MEM_WIN32_OK, NULL, 0, NULL);
}

/* D3D 纹理句柄的图像：按 D3D 建的纹理用，满足条件才可导入 */
static inline enum panvk_ext_mem_win32_plan_kind
panvk_ext_mem_win32_plan_texture(const struct panvk_ext_mem_win32_facts *f,
                                 struct panvk_ext_mem_win32_plan *p)
{
   const enum panvk_ext_mem_win32_plan_kind no =
      PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED;

   if (f->image_type != PANVK_EXT_MEM_VK_IMAGE_TYPE_2D)
      return panvk_ext_mem_win32_plan_set(
         p, no, PANVK_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED, "imageType",
         f->image_type, "is not VK_IMAGE_TYPE_2D, the D3D texture is a 2D "
                        "surface");
   if (f->tiling != PANVK_EXT_MEM_VK_IMAGE_TILING_OPTIMAL &&
       f->tiling != PANVK_EXT_MEM_VK_IMAGE_TILING_LINEAR)
      return panvk_ext_mem_win32_plan_set(
         p, no, PANVK_EXT_MEM_WIN32_IMAGE_TILING_UNSUPPORTED, "tiling",
         f->tiling, "is neither VK_IMAGE_TILING_OPTIMAL nor "
                    "VK_IMAGE_TILING_LINEAR");
   if (!panvk_ext_mem_win32_pipe_has_dxgi(f->pipe_format))
      return panvk_ext_mem_win32_plan_set(
         p, no, PANVK_EXT_MEM_WIN32_FORMAT_NO_DXGI, "format", f->vk_format,
         "has no pipe format with a DXGI format in the family table");
   if (f->plane_count != 1)
      return panvk_ext_mem_win32_plan_set(
         p, no, PANVK_EXT_MEM_WIN32_IMAGE_PLANES_UNSUPPORTED, "plane_count",
         f->plane_count, "is not 1, the D3D texture has one plane");
   if (f->samples != PANVK_EXT_MEM_SAMPLE_COUNT_1_BIT)
      return panvk_ext_mem_win32_plan_set(
         p, no, PANVK_EXT_MEM_WIN32_SAMPLES_NOT_SINGLE, "samples", f->samples,
         "is not VK_SAMPLE_COUNT_1_BIT, the D3D texture is single sampled");
   if ((f->create_flags & (PANVK_EXT_MEM_VK_IMAGE_CREATE_MSRTSS |
                           PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE)) != 0)
      return panvk_ext_mem_win32_plan_set(
         p, no, PANVK_EXT_MEM_WIN32_IMAGE_FLAGS_UNSUPPORTED, "flags",
         f->create_flags, "has MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED or a "
                          "sparse bit");

   return panvk_ext_mem_win32_plan_set(p, PANVK_EXT_MEM_WIN32_PLAN_IMPORT_OK,
                                       PANVK_EXT_MEM_WIN32_OK, NULL, 0, NULL);
}

/* 判定入口。判定次序：句柄类型在属性表里 → 这一列报了特性 → 可导出（不透明
 * 句柄）按能否写成资源分两种 → 只能专用分配的图像（D3D 纹理句柄）按 D3D 纹理的
 * 条件 → 其余（D3D12 堆、D3D12_RESOURCE 的缓冲）是整块内存，可导入。out 必须
 * 给出，返回值与 out->kind 相同 */
static inline enum panvk_ext_mem_win32_plan_kind
panvk_ext_mem_win32_plan(uint32_t handle_type,
                         const struct panvk_ext_mem_win32_facts *facts,
                         struct panvk_ext_mem_win32_plan *out)
{
   struct panvk_ext_mem_win32_plan p;

   memset(&p, 0, sizeof(p));
   p.props.compatible = handle_type;

   if (!panvk_ext_mem_win32_props(facts->kind, handle_type, &p.props))
      panvk_ext_mem_win32_plan_set(
         &p, PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED,
         PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED, "handleType", handle_type,
         "is not exactly one of the six Win32 handle types");
   else if (p.props.features == 0)
      panvk_ext_mem_win32_plan_set(
         &p, PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED,
         PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED, "handleType", handle_type,
         "a D3D11 texture handle cannot back a buffer");
   else if ((p.props.features & PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT) != 0)
      panvk_ext_mem_win32_plan_opaque(facts, &p);
   else if ((p.props.features & PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT) != 0 &&
            facts->kind == PANVK_EXT_MEM_WIN32_IMAGE)
      panvk_ext_mem_win32_plan_texture(facts, &p);
   else
      panvk_ext_mem_win32_plan_set(&p, PANVK_EXT_MEM_WIN32_PLAN_IMPORT_OK,
                                   PANVK_EXT_MEM_WIN32_OK, NULL, 0, NULL);

   *out = p;
   return p.kind;
}

/* 图像查询（vkGetPhysicalDeviceImageFormatProperties2 的 Win32 句柄部分）。
 * facts 的 samples 不用：查询没有采样数一项，答复的 sampleCounts 表示能用的
 * 采样数，这里把基础查询报的集合 base_sample_counts 逐位交判定入口，只留不是
 * UNSUPPORTED 的位。单采样也不受支持时回假，out 写原因（调用方报
 * VK_ERROR_FORMAT_NOT_SUPPORTED）；受支持时 out 是单采样的判定结果，
 * *out_sample_counts 是收下的采样数集合 */
static inline bool
panvk_ext_mem_win32_query_image(uint32_t handle_type,
                                const struct panvk_ext_mem_win32_facts *facts,
                                uint32_t base_sample_counts,
                                uint32_t *out_sample_counts,
                                struct panvk_ext_mem_win32_plan *out)
{
   struct panvk_ext_mem_win32_facts f = *facts;
   struct panvk_ext_mem_win32_plan p;
   uint32_t counts = 0;

   f.kind = PANVK_EXT_MEM_WIN32_IMAGE;
   f.samples = PANVK_EXT_MEM_SAMPLE_COUNT_1_BIT;
   if (panvk_ext_mem_win32_plan(handle_type, &f, out) ==
       PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED) {
      *out_sample_counts = 0;
      return false;
   }

   for (uint32_t bit = 1; bit != 0 && bit <= base_sample_counts; bit <<= 1) {
      if ((base_sample_counts & bit) == 0)
         continue;
      f.samples = bit;
      if (panvk_ext_mem_win32_plan(handle_type, &f, &p) !=
          PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED)
         counts |= bit;
   }

   *out_sample_counts = counts;
   return true;
}

/* 打包一次导出并核对。info->image 给出时先按资源打包，过不了
 * pan_wddm_shared_desc_check 就退回只写堆（与非专用导出同一组字段），*why 写
 * 退回的原因（EXPORT_DESC_INVALID 与核对给出的字段、原值、原因短语）；没有退回
 * 时 why->status 为 OK。只写堆时堆大小按 panvk_ext_mem_win32_export_alloc_size
 * 取整，调用方用 panvk_ext_mem_win32_export_heap_byte_size 取回建分配的大小。
 * 成功返回 1；只写堆的描述块也过不了（分配大小为 0、out 太短）时返回 0，why 写
 * 核对的原因 */
static inline int
panvk_ext_mem_win32_pack_export_checked(
   const struct panvk_ext_mem_win32_export_info *info, void *out,
   size_t out_size, struct panvk_ext_mem_win32_plan *why)
{
   struct panvk_ext_mem_win32_export_info heap = *info;
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;

   why->status = PANVK_EXT_MEM_WIN32_OK;
   why->field = NULL;
   why->value = 0;
   why->reason = NULL;

   if (info->image != NULL) {
      if (panvk_ext_mem_win32_pack_export(info, out, out_size) &&
          pan_wddm_shared_desc_check(
             (const uint8_t *)out + PAN_WDDM_SHARED_HEAD_BYTES,
             PAN_WDDM_SHARED_PRIV_BYTES - PAN_WDDM_SHARED_HEAD_BYTES,
             info->size, &field, &value, &reason))
         return 1;

      why->kind = PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY;
      why->status = PANVK_EXT_MEM_WIN32_EXPORT_DESC_INVALID;
      why->field = field != NULL ? field : "allocationSize";
      why->value = field != NULL ? value : info->size;
      why->reason = field != NULL ? reason
                                  : "does not leave room for the private data";
   }

   /* 只写堆：大小按 64 KiB 取整，描述块的 heap_byte_size 与覆盖缓冲都取取整后
    * 的值，调用方按这个值建共享分配 */
   heap.image = NULL;
   heap.size = panvk_ext_mem_win32_export_alloc_size(info->size, false);
   field = NULL;
   if (panvk_ext_mem_win32_pack_export(&heap, out, out_size) &&
       pan_wddm_shared_desc_check(
          (const uint8_t *)out + PAN_WDDM_SHARED_HEAD_BYTES,
          PAN_WDDM_SHARED_PRIV_BYTES - PAN_WDDM_SHARED_HEAD_BYTES, heap.size,
          &field, &value, &reason))
      return 1;

   why->kind = PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED;
   why->status = PANVK_EXT_MEM_WIN32_EXPORT_DESC_INVALID;
   why->field = field != NULL ? field : "allocationSize";
   why->value = field != NULL ? value : info->size;
   why->reason = field != NULL
                    ? reason
                    : "is 0 or does not leave room for the private data";
   return 0;
}

/* 已打包的资源级私有数据里描述块记下的堆大小（heap_byte_size），即建共享分配
 * 要用的字节数。调用前 priv 已由 panvk_ext_mem_win32_pack_export_checked 写满；
 * 私有数据不保证按结构对齐，拷到局部结构再读 */
static inline uint64_t
panvk_ext_mem_win32_export_heap_byte_size(const void *priv)
{
   struct pan_wddm_shared_desc desc;

   memcpy(&desc, (const uint8_t *)priv + PAN_WDDM_SHARED_HEAD_BYTES,
          sizeof(desc));
   return desc.heap_byte_size;
}

/* ---- 导入图像：建图、绑定与布局重建 ---------------------------------------
 *
 * 带纹理句柄（D3D11 的两种与 D3D12_RESOURCE）的图像按建侧决定的布局用，其余四种
 * 句柄是整块内存，布局由本驱动自己选。判定分三段，都不建 Vulkan 对象：
 *
 *   建图（判定入口 panvk_ext_mem_win32_plan）：带纹理句柄的按 D3D 纹理的条件，
 *   回 UNSUPPORTED 即拒绝；堆与不透明句柄不拒绝。与物理设备查询是同一个函数。
 *
 *   绑定（panvk_ext_mem_win32_check_image_layout）：导入描述里的宽高、mip 级数、
 *   层数、采样数、格式族与行距要对得上图像；线性平铺的图像不能配非线性的导入。
 *
 *   重建（panvk_image.c 的 panvk_image_apply_shared_layout）：按导入描述用共用布局
 *   函数重算布局，单级单层按描述里的行距显式落位，多级或多层走隐式布局。重算之后
 *   把图像布局的六项事实交三个打开方共用的纯函数（src/panfrost/lib/
 *   pan_wddm_shared_layout.h）：描述块来源用 pan_wddm_shared_layout_check（修饰符、
 *   平面数、行距、层距、平面 1 起点、按 4 KiB 取整的总长），头部来源用
 *   pan_wddm_shared_layout_check_head（修饰符、行距、总长不超过分配）。本驱动导出
 *   的分配不重算，按图像自己的布局交 pan_wddm_shared_layout_check。
 *
 * D3D 两侧写的行距都是可共享布局表的 WSI 行距（pan_wddm_shared_desc.h；线性为
 * 行距，AFBC 为超级块列数 × 超级块载荷字节 ÷ 超级块高），与 pan_mod.c 的
 * get_wsi_row_pitch 同一口径：绑定侧的核对用唯一的 pan_wddm_shared_wsi_row_pitch，
 * 重建时把描述里的行距当 pan_image_layout_constraints 的 wsi_row_pitch_B 交给
 * pan_image_layout_init。
 *
 * D3D12 建的堆与 OPAQUE_* 导入不重建：堆是整块内存、没有纹理描述；不透明句柄要求
 * 导入方的建图参数与导出方相同，同一驱动算出的布局必然一致。
 */

/* 图像侧的参数：绑定判定的输入。min_pitch 是一行像素的字节数，按图像的 pipe 格式
 * 的块大小与块宽度算（压缩格式按块） */
struct panvk_ext_mem_win32_image_info {
   uint32_t width;
   uint32_t height;
   uint32_t mip_levels;
   uint32_t array_size; /* 层数（三维图像记深度） */
   uint32_t samples;
   uint32_t pipe_format;
   uint32_t min_pitch;
   uint32_t tiling; /* VkImageTiling 原值 */
};

/* 图像一列的 panvk_ext_mem_win32_requires_dedicated（D3D11 的两种与
 * D3D12_RESOURCE，建侧的纹理，共用一块分配时两边的布局、行距与修饰符无法同时
 * 满足） */
static inline bool
panvk_ext_mem_win32_image_requires_dedicated(uint32_t handle_types)
{
   return panvk_ext_mem_win32_requires_dedicated(PANVK_EXT_MEM_WIN32_IMAGE,
                                                 handle_types);
}

/* 导入描述里的行距：按可共享布局表里这个修饰符那一行的对齐（线性 64、16x16 交错
 * 4、AFBC 0x51 16，见 pan_wddm_shared_desc.h），且不小于 min_pitch。WSI 行距对
 * 16x16 交错与 AFBC 不是 64 的倍数（宽 100 的 R8 交错为 112），按 64 核会把合法的
 * 描述拒掉。表外的修饰符按线性的 64 核（头部来源只有线性与 AFBC 0x51，描述块
 * 来源已由描述块核对拒掉表外修饰符） */
static inline uint32_t
panvk_ext_mem_win32_desc_pitch_align(uint64_t modifier)
{
   const struct pan_wddm_shared_mod_row *row =
      pan_wddm_shared_mod_find(modifier);

   return row != NULL ? row->pitch_align : PANVK_EXT_MEM_WIN32_PITCH_ALIGN_B;
}

static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_desc_pitch(uint32_t pitch, uint64_t min_pitch,
                                     uint64_t modifier)
{
   const uint32_t align = panvk_ext_mem_win32_desc_pitch_align(modifier);

   if (pitch == 0 || (pitch % align) != 0)
      return PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED;

   if ((uint64_t)pitch < min_pitch)
      return PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL;

   return PANVK_EXT_MEM_WIN32_OK;
}

/* panvk_ext_mem_win32_check_desc_pitch 拒绝时的原因短语，写出这个修饰符实际要求
 * 的对齐（可共享布局表的三行是 64、4、16；表外修饰符按 64） */
static inline const char *
panvk_ext_mem_win32_desc_pitch_reason(enum panvk_ext_mem_win32_status status,
                                      uint64_t modifier)
{
   if (status == PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL)
      return "is smaller than one row of the image";

   switch (panvk_ext_mem_win32_desc_pitch_align(modifier)) {
   case 4:
      return "is 0 or not a multiple of 4 bytes, the row pitch alignment of "
             "its modifier";
   case 16:
      return "is 0 or not a multiple of 16 bytes, the row pitch alignment of "
             "its modifier";
   case 64:
      return "is 0 or not a multiple of 64 bytes, the row pitch alignment of "
             "its modifier";
   default:
      return "is 0 or not a multiple of the row pitch alignment of its "
             "modifier in the shareable layout table";
   }
}

/* 导入描述里有没有纹理：只有堆描述与导出的非专用内存没有（宽高与行距都为 0）。
 * 缓冲资源有资源描述但宽高是 1、行距为 0，也按没有纹理判 */
static inline bool
panvk_ext_mem_win32_import_has_surface(
   const struct panvk_ext_mem_win32_import_desc *desc)
{
   return desc->width != 0 && desc->height != 0 && desc->pitch != 0;
}

/* 导入描述能不能给这张图像用。判定次序：有没有纹理 → DXGI 格式与图像的 pipe 格式
 * → 宽高 → mip、层数与采样数 → 平铺与修饰符 → 行距。拒绝时 out 写出第一处不合格
 * 的字段、原值与原因短语；成功时 out 的 status 为 OK */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_image_layout(
   const struct panvk_ext_mem_win32_import_desc *desc,
   const struct panvk_ext_mem_win32_image_info *image,
   struct panvk_ext_mem_win32_classified *out)
{
   struct panvk_ext_mem_win32_classified c = { PANVK_EXT_MEM_WIN32_OK };
   enum panvk_ext_mem_win32_status status;

   if (!panvk_ext_mem_win32_import_has_surface(desc)) {
      c.status = PANVK_EXT_MEM_WIN32_IMAGE_NO_SURFACE;
      c.field = "ResourcePrivateDriverData";
      c.reason = "carries no texture description (a buffer or heap only)";
   } else if ((status = panvk_ext_mem_win32_format_compatible(
                  desc->dxgi_format, image->pipe_format)) !=
              PANVK_EXT_MEM_WIN32_OK) {
      c.status = status;
      c.field = "DXGI_FORMAT";
      c.value = desc->dxgi_format;
      c.reason = "does not accept the image pipe format";
   } else if (desc->width != image->width) {
      c.status = PANVK_EXT_MEM_WIN32_IMAGE_EXTENT_MISMATCH;
      c.field = "width";
      c.value = desc->width;
      c.reason = "differs from the image width";
   } else if (desc->height != image->height) {
      c.status = PANVK_EXT_MEM_WIN32_IMAGE_EXTENT_MISMATCH;
      c.field = "height";
      c.value = desc->height;
      c.reason = "differs from the image height";
   } else if (desc->mip_levels != image->mip_levels) {
      c.status = PANVK_EXT_MEM_WIN32_IMAGE_LEVELS_MISMATCH;
      c.field = "mip_levels";
      c.value = desc->mip_levels;
      c.reason = "differs from the image mip level count";
   } else if (desc->array_size != image->array_size) {
      c.status = PANVK_EXT_MEM_WIN32_IMAGE_LEVELS_MISMATCH;
      c.field = "depth_or_array_size";
      c.value = desc->array_size;
      c.reason = "differs from the image array layer count";
   } else if (desc->sample_count != image->samples ||
              desc->sample_count != PANVK_EXT_MEM_SAMPLE_COUNT_1_BIT) {
      c.status = PANVK_EXT_MEM_WIN32_SAMPLES_NOT_SINGLE;
      c.field = "sample_count";
      c.value = desc->sample_count;
      c.reason = "is not VK_SAMPLE_COUNT_1_BIT or differs from the image";
   } else if (image->tiling == PANVK_EXT_MEM_VK_IMAGE_TILING_LINEAR &&
              desc->modifier != PAN_WDDM_SHARED_MOD_LINEAR) {
      c.status = PANVK_EXT_MEM_WIN32_IMAGE_TILING_MODIFIER;
      c.field = "Modifier";
      c.value = desc->modifier;
      c.reason = "is not linear for a linearly tiled image";
   } else if ((status = panvk_ext_mem_win32_check_desc_pitch(
                  desc->pitch, image->min_pitch, desc->modifier)) !=
              PANVK_EXT_MEM_WIN32_OK) {
      c.status = status;
      c.field = "Pitch";
      c.value = desc->pitch;
      c.reason = panvk_ext_mem_win32_desc_pitch_reason(status, desc->modifier);
   }

   *out = c;
   return c.status;
}

/* 绑定时布局是否按导入描述重算。D3D 用户态驱动建的纹理、D3D12 建的资源与按
 * D3D11 句柄交来的描述块纹理带纹理描述，图像的布局一律按描述用两个前端共用的 pan_wddm_shared_layout 重算（单级
 * 单层与多级多层同一条路）：建侧按同一组属性调同一个函数，两侧的布局逐字节相同。
 * 这与 DXVK、vkd3d-proton 打开共享纹理时"按共享资源带的描述建对象"同构，也与
 * dozen 按打开的 ID3D12Resource 绑定同构。本驱动导出的分配不重算（导入方的建图
 * 参数按规范与导出方相同，同一驱动算出的布局相同）；D3D12 的堆是整块内存，没有
 * 纹理描述 */
static inline bool
panvk_ext_mem_win32_layout_from_desc(enum panvk_ext_mem_win32_source source)
{
   return source == PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD ||
          source == PANVK_EXT_MEM_WIN32_SOURCE_D3D12_RESOURCE ||
          source == PANVK_EXT_MEM_WIN32_SOURCE_D3D11_DESC;
}

/* 绑定内存时图像做哪一种导入核对 */
enum panvk_ext_mem_win32_bind_check {
   /* 不核：内存不是导入的，或图像是驱动内部的多采样子图像 */
   PANVK_EXT_MEM_WIN32_BIND_CHECK_NONE = 0,
   /* 本驱动导出的分配：按图像自己的布局核描述块 */
   PANVK_EXT_MEM_WIN32_BIND_CHECK_PANVK_DESC,
   /* D3D12 的堆：只核图像落在内存对象之内 */
   PANVK_EXT_MEM_WIN32_BIND_CHECK_HEAP_RANGE,
   /* D3D 建的纹理：按描述重算布局并核 */
   PANVK_EXT_MEM_WIN32_BIND_CHECK_REBUILD,
};

/* 绑定时的导入核对按图像与来源选。多采样渲染到单采样的图像在绑定时把各采样数的
 * 多采样子图像排在主图像布局之后的同一块内存里（主图像的内存要求已把它们算进
 * 去）。子图像是驱动内部的对象，与导入的描述块无关：描述块记的是主图像（单采样）
 * 的布局，子图像的采样数、布局与偏移都与它不同，按描述块核必然不合；主图像已按
 * 自己的来源核过，子图像只占主图像内存要求里的尾部，所以子图像不核 */
static inline enum panvk_ext_mem_win32_bind_check
panvk_ext_mem_win32_bind_check_of(bool imported,
                                  enum panvk_ext_mem_win32_source source,
                                  bool ms_sub_image)
{
   if (!imported || ms_sub_image)
      return PANVK_EXT_MEM_WIN32_BIND_CHECK_NONE;
   if (source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK)
      return PANVK_EXT_MEM_WIN32_BIND_CHECK_PANVK_DESC;
   if (!panvk_ext_mem_win32_layout_from_desc(source))
      return PANVK_EXT_MEM_WIN32_BIND_CHECK_HEAP_RANGE;
   return PANVK_EXT_MEM_WIN32_BIND_CHECK_REBUILD;
}

/* 交给 pan_wddm_shared_layout 的显式行距：单级单层时取描述里的 mip 0 行距（建侧
 * 按显式行距落位，例如可扫描的 256 字节对齐行距），多级或多层时取 0（建侧走隐式
 * 布局，共用函数同样走隐式布局，描述里的行距只用来核对） */
static inline uint32_t
panvk_ext_mem_win32_layout_explicit_pitch(
   const struct panvk_ext_mem_win32_import_desc *desc)
{
   return desc->mip_levels == 1 && desc->array_size == 1 ? desc->pitch : 0;
}

/* 按描述重算的前提：建侧的布局就是共用布局函数的布局。D3D12 前端在布局与共用
 * 函数不同时照样共享资源，只在描述块里不置 CROSS_API（src/panfrost/d3d12 的
 * d3d12_shared_plan_finish）；这种资源按共用函数重算会与建侧的数据错位，写原因
 * 拒绝。D3D12 前端置 CROSS_API 之前另用 pan_wddm_shared_desc_check 核一遍自己的
 * 描述块，核不过时同样不置；两种情况在这里同一条原因拒绝。布局一致、描述块合格的
 * D3D12 提交纹理三位都置（flags 0x7） */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_shared_layout(
   const struct panvk_ext_mem_win32_import_desc *desc)
{
   return desc->shared_layout ? PANVK_EXT_MEM_WIN32_OK
                              : PANVK_EXT_MEM_WIN32_LAYOUT_NOT_SHARED;
}

/* 绑定的偏移：按描述重算的布局从共享分配的起点开始，专用分配的偏移只能是 0
 * （VkMemoryDedicatedAllocateInfo 的专用分配要求 memoryOffset 为 0） */
static inline enum panvk_ext_mem_win32_status
panvk_ext_mem_win32_check_bind_offset(enum panvk_ext_mem_win32_source source,
                                      uint64_t offset)
{
   return panvk_ext_mem_win32_layout_from_desc(source) && offset != 0
             ? PANVK_EXT_MEM_WIN32_LAYOUT_OFFSET_NOT_ZERO
             : PANVK_EXT_MEM_WIN32_OK;
}

static inline const char *
panvk_ext_mem_win32_status_name(enum panvk_ext_mem_win32_status status)
{
   switch (status) {
   case PANVK_EXT_MEM_WIN32_OK:
      return "ok";
   case PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED:
      return "handle type is not exactly one of the six Win32 memory handle "
             "types";
   case PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED:
      return "row pitch is 0 or not aligned as its layout requires (the field "
             "reason names the alignment)";
   case PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL:
      return "row pitch is smaller than one row of pixels";
   case PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL:
      return "allocationSize is larger than the shared allocation";
   case PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN:
      return "DXGI_FORMAT_UNKNOWN or not in the format family table";
   case PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH:
      return "image format is not in the DXGI format family";
   case PANVK_EXT_MEM_WIN32_HANDLE_TYPE_OPAQUE:
      return "handle type is opaque";
   case PANVK_EXT_MEM_WIN32_SAMPLES_NOT_SINGLE:
      return "imported D3D texture must be single-sampled";
   case PANVK_EXT_MEM_WIN32_SOURCE_HEAD_INVALID:
      return "the resource has no valid RKG_SURF_PRIV header";
   case PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID:
      return "the resource has no valid D3D12 shared description block";
   case PANVK_EXT_MEM_WIN32_SOURCE_MISMATCH:
      return "the handle type does not match the resource that was shared";
   case PANVK_EXT_MEM_WIN32_SOURCE_NO_RESOURCE:
      return "the description block has no resource description";
   case PANVK_EXT_MEM_WIN32_FORMAT_NO_DXGI:
      return "the DXGI format has no pipe format in the format family table";
   case PANVK_EXT_MEM_WIN32_IMPORT_BOTH_HANDLE_AND_NAME:
      return "both handle and name are given";
   case PANVK_EXT_MEM_WIN32_IMPORT_NO_HANDLE_OR_NAME:
      return "neither handle nor name is given";
   case PANVK_EXT_MEM_WIN32_IMPORT_KMT_WITH_NAME:
      return "a global share handle (KMT) does not take a name";
   case PANVK_EXT_MEM_WIN32_IMAGE_TYPE_UNSUPPORTED:
      return "an imported D3D texture needs a 2D image";
   case PANVK_EXT_MEM_WIN32_IMAGE_TILING_UNSUPPORTED:
      return "an imported D3D texture or resource needs OPTIMAL or LINEAR "
             "tiling";
   case PANVK_EXT_MEM_WIN32_IMAGE_NO_SURFACE:
      return "the imported allocation has no texture (buffer or heap only)";
   case PANVK_EXT_MEM_WIN32_IMAGE_EXTENT_MISMATCH:
      return "the image extent differs from the imported surface";
   case PANVK_EXT_MEM_WIN32_IMAGE_LEVELS_MISMATCH:
      return "the image mip levels, layers or samples differ from the imported "
             "surface";
   case PANVK_EXT_MEM_WIN32_IMAGE_TILING_MODIFIER:
      return "a linearly tiled image cannot use a non-linear imported layout";
   case PANVK_EXT_MEM_WIN32_LAYOUT_NOT_REBUILDABLE:
      return "the shared layout function cannot lay out the imported "
             "description";
   case PANVK_EXT_MEM_WIN32_LAYOUT_MODIFIER_MISMATCH:
      return "the image layout modifier differs from the imported modifier";
   case PANVK_EXT_MEM_WIN32_LAYOUT_PITCH_MISMATCH:
      return "the image row pitch differs from the imported row pitch";
   case PANVK_EXT_MEM_WIN32_LAYOUT_SIZE_MISMATCH:
      return "the image size differs from the imported layout size or is "
             "larger than the shared allocation";
   case PANVK_EXT_MEM_WIN32_LAYOUT_DESC_MISMATCH:
      return "the image plane count, layer pitch or plane 1 start differs from "
             "the imported description block";
   case PANVK_EXT_MEM_WIN32_SOURCE_NOT_PANVK:
      return "the description block has no this-driver export marker";
   case PANVK_EXT_MEM_WIN32_EXPORT_BOTH_HANDLES:
      return "both OPAQUE_WIN32 and OPAQUE_WIN32_KMT are requested";
   case PANVK_EXT_MEM_WIN32_EXPORT_TYPE_UNSUPPORTED:
      return "the handle type is not OPAQUE_WIN32 or OPAQUE_WIN32_KMT";
   case PANVK_EXT_MEM_WIN32_EXPORT_FORMAT_NO_DXGI:
      return "the image format has no DXGI format in the format family table";
   case PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED:
      return "the image is not a single-plane, single-sampled, non-sparse 2D "
             "texture";
   case PANVK_EXT_MEM_WIN32_EXPORT_MODIFIER_UNSUPPORTED:
      return "the image modifier is not linear, u-interleaved or AFBC 0x51";
   case PANVK_EXT_MEM_WIN32_IMAGE_PLANES_UNSUPPORTED:
      return "a D3D texture has one plane";
   case PANVK_EXT_MEM_WIN32_IMAGE_FLAGS_UNSUPPORTED:
      return "a D3D texture cannot carry multisampled-render-to-single-sampled "
             "or sparse images";
   case PANVK_EXT_MEM_WIN32_EXPORT_DESC_INVALID:
      return "the export description block fails the shared description check";
   case PANVK_EXT_MEM_WIN32_EXPORT_HANDLE_FAILED:
      return "the Win32 handle could not be created";
   case PANVK_EXT_MEM_WIN32_LAYOUT_OFFSET_NOT_ZERO:
      return "an image laid out from the imported description must be bound "
             "at offset 0 of the dedicated allocation";
   case PANVK_EXT_MEM_WIN32_LAYOUT_MODIFIER_NOT_USABLE:
      return "the imported modifier cannot be used for this image";
   case PANVK_EXT_MEM_WIN32_LAYOUT_NOT_SHARED:
      return "the creator's layout is not the shared layout (CROSS_API is "
             "clear)";
   case PANVK_EXT_MEM_WIN32_MEMORY_TYPE_UNSUPPORTED:
      return "the memory type needs host access the shared allocation does "
             "not give";
   case PANVK_EXT_MEM_WIN32_EXPORT_USAGE_DROPPED:
      return "the resource flags drop usages the DXGI format does not support";
   default:
      return "unknown";
   }
}

/* 句柄类型转文字：日志里写名字，不写裸数 */
static inline const char *
panvk_ext_mem_win32_handle_type_name(uint32_t handle_type)
{
   switch (handle_type) {
   case PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT:
      return "OPAQUE_WIN32_BIT";
   case PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT:
      return "OPAQUE_WIN32_KMT_BIT";
   case PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT:
      return "D3D11_TEXTURE_BIT";
   case PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT:
      return "D3D11_TEXTURE_KMT_BIT";
   case PANVK_EXT_MEM_WIN32_D3D12_HEAP_BIT:
      return "D3D12_HEAP_BIT";
   case PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT:
      return "D3D12_RESOURCE_BIT";
   default:
      return "unknown handle type";
   }
}

/* ---- 拒绝时的原因行 ------------------------------------------------------
 *
 * 实现在 panvk_device_memory.c（每组原因一个计数）。对象、句柄类型与第一处不合格
 * 的字段各写一处；同一个原因第一次写全，之后只计数。
 */

/* 大小不够时的原因行：要的字节数、共享分配的表面描述、请求字节数与按页取整后
 * 的大小。单独计数，同样第一次写全、之后只计数。
 * 句柄类型缺省按 D3D11_TEXTURE_BIT 写（导入图像的绑定期用它）；导入的分配在
 * 分配时自己带句柄类型，用下面那个入口 */
void panvk_ext_mem_win32_log_size(const char *object, uint64_t wanted,
                                  const struct panvk_ext_mem_win32_import_desc *desc);

void panvk_ext_mem_win32_log_size_handle(
   const char *object, uint32_t handle_type, uint64_t wanted,
   const struct panvk_ext_mem_win32_import_desc *desc);

/* 来源判定的拒绝行：对象（句柄类型、句柄值或名字）、第一处不合格的字段名、
 * 原值与原因短语。handle 是这次打开用的句柄值（NT 句柄与全局共享句柄都写，
 * 全局共享句柄按 32 位值）；按名字打开时 handle 为 0 并写名字原文 */
void panvk_ext_mem_win32_log_source(const char *object, uint32_t handle_type,
                                    uint64_t handle, const uint16_t *name,
                                    const struct panvk_ext_mem_win32_classified *c);

/* 导入参数的拒绝行：对象、句柄类型、句柄与名字各自有没有给出、原因 */
void panvk_ext_mem_win32_log_import_info(const char *object, uint32_t handle_type,
                                         bool has_handle, bool has_name,
                                         enum panvk_ext_mem_win32_status status);

/* ---- 导入记录：内存对象上的导入侧表面描述 --------------------------------
 *
 * 每个 panvk_device_memory 带一份记录（成员 win32_import）。vkAllocateMemory
 * 按 Win32 句柄导入成功后写入来源、表面描述与两个键控互斥句柄，vkBindImageMemory
 * 从绑定的内存对象读出行距与修饰符，vkFreeMemory 随内存对象一起释放。记录跟着
 * 内存对象走，导入的个数没有上限，也不需要按 BO 查表与加锁。
 * 为什么不在 vkBindImageMemory 里重新打开句柄取行距：那样要多打开一次资源、
 * 多关闭一次句柄，日志也会重复一份。 */
struct panvk_ext_mem_win32_import {
   /* false：这块内存不是按 Win32 句柄导入的，其余字段无效 */
   bool valid;
   /* 来源：D3D 用户态驱动、D3D12 建的堆或资源、本驱动导出 */
   enum panvk_ext_mem_win32_source source;
   struct panvk_ext_mem_win32_import_desc desc;
   /* D3D11 建的纹理带来的键控互斥与同步对象句柄；0 = 资源不带。两个句柄归导入
    * 的 BO，最后一次放 BO 时由 kmod 关掉，不由这里关 */
   uint32_t h_keyed_mutex;
   uint32_t h_sync_object;
};

/* 只记表面描述的写入（来源留 NONE、两个句柄留 0） */
static inline void
panvk_ext_mem_win32_import_set(struct panvk_ext_mem_win32_import *rec,
                               const struct panvk_ext_mem_win32_import_desc *desc)
{
   rec->valid = true;
   rec->desc = *desc;
}

/* 一次导入的全部记录：来源与导入描述取自来源判定，两个句柄取自打开结果 */
static inline void
panvk_ext_mem_win32_import_set_classified(
   struct panvk_ext_mem_win32_import *rec,
   const struct panvk_ext_mem_win32_classified *c, uint32_t h_keyed_mutex,
   uint32_t h_sync_object)
{
   rec->valid = true;
   rec->source = c->source;
   rec->desc = c->desc;
   rec->h_keyed_mutex = h_keyed_mutex;
   rec->h_sync_object = h_sync_object;
}

/* 这块内存是导入的时返回 true，并把表面描述写进 out */
static inline bool
panvk_ext_mem_win32_import_get(const struct panvk_ext_mem_win32_import *rec,
                               struct panvk_ext_mem_win32_import_desc *out)
{
   if (!rec->valid)
      return false;

   *out = rec->desc;
   return true;
}

/* 键控互斥的两个句柄（没有键控互斥的导入、非导入的内存都是 0）。同步对象句柄
 * 写进 out_sync_object（可为 NULL） */
static inline uint32_t
panvk_ext_mem_win32_import_keyed_mutex(
   const struct panvk_ext_mem_win32_import *rec, uint32_t *out_sync_object)
{
   if (out_sync_object != NULL)
      *out_sync_object = rec->h_sync_object;

   return rec->h_keyed_mutex;
}

#endif /* PANVK_EXT_MEM_WIN32_H */
