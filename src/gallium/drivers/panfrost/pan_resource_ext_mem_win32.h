/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 按共享句柄导入 D3D 共享分配的判定（纯函数，只依赖标准头）。
 *
 * panfrost_resource_from_handle 收到 WINSYS_HANDLE_TYPE_WIN32_HANDLE（NT 句柄）或
 * WINSYS_HANDLE_TYPE_SHARED（Windows 上的 D3DKMT 全局共享句柄）时，先调 kmod 的
 * 打开入口打开分配，再用这里的函数判这份分配能不能当缓冲、线性二维纹理或 NV12 的
 * 一个平面用。打开的结果分三路：来自 D3D 用户态驱动的分配带表面描述
 * （pan_wddm_shared_surf，资源级私有数据是有效的 RKG_SURF_PRIV）；GL 互操作经
 * PanVK 导出的分配没有表面描述、资源级私有数据里也没有本驱动导出的描述块，按
 * winsys_handle 给出的行距、偏移、修饰符与模板算布局；PanVK 导出的分配没有表面
 * 描述但带合格描述块（flags 带 VK_EXPORT），按描述块还原资源与布局（本头最后一
 * 节）。判定与 gallium 对象分开写：主机单测直接包含本头，把 D3D 侧与 GL 侧的
 * 取值、以及开发板收到的真实数字逐个输进来，不建屏、不碰 WDDM。
 *
 * 有表面描述一路的判定口径与 Vulkan 驱动同一套（panvk_ext_mem_win32.h）：
 *   - 句柄收两种：NT 句柄与全局共享句柄。两者走同一条判定，只有 kmod 的打开调用
 *     不同；d3d10umd 不传全局共享句柄（它传 WDDM 分配句柄，另有一处按 WIN32 句柄
 *     传内核资源句柄）。
 *   - 格式只收下表 8 种，表外一律拒绝。理由：与本项目 Vulkan 驱动的导入表保持一致，
 *     同一份共享纹理在两侧得到同一个结果。NV12（DXGI 103）不在表内，只由平面导入
 *     一支收：一张表面按平面 0、1 各导入一次。
 *   - 行距取自 D3D 侧的私有数据（RKG_SURF_PRIV.Pitch），不按宽度重算；要求 64 字节的
 *     整数倍且装得下一行像素。
 *   - 大小按页比：分配大小是请求字节数按 4 KiB 向上取整的结果，所以对象大小与
 *     请求字节数在同一页内算装得下（开发板 1920x1061 那一例就是这样）。NV12 的平面
 *     按字节精确比：视频格式资源的分配按 4 KiB 取整，请求字节数与分配相等。
 *
 * 没有表面描述一路另收二维数组、三维与立方体（各只收一级 mip、单采样），修饰符
 * 只收共用布局表里的三行，大小按字节精确比；这一路的判定依次在目标、采样数、
 * 级数与层数、修饰符、格式与大小几组函数里，布局本身由两个前端共用的
 * pan_wddm_shared_layout 算，不在这里。
 *
 * 缓冲与二维纹理分开判：缓冲只看大小，不看行距与格式。
 */
// 文档：CMP-FEAT-D3D11、CMP-FEAT-DX9、CMP-FEAT-EXTM

#ifndef PAN_RESOURCE_EXT_MEM_WIN32_H
#define PAN_RESOURCE_EXT_MEM_WIN32_H

#include <stdbool.h>
#include <stdint.h>

/* 描述块的布局与核对（纯函数，只依赖标准头）。本头按字节解析资源级私有数据，
 * 用它取字段偏移、可共享布局表与 pan_wddm_shared_desc_check，不另写一份。
 * 包含路径与 pan_resource.c 包含 kmod 头的方式相同（inc_panfrost）。 */
#include "lib/kmod/pan_wddm_shared_desc.h"

/* winsys_handle.type 的原值（frontend/winsys_handle.h）。Windows 上
 * WINSYS_HANDLE_TYPE_WIN32_HANDLE 是一个 NT 句柄，与 FD 共用编号；
 * WINSYS_HANDLE_TYPE_SHARED 是 D3DKMT 的 32 位全局共享句柄（D3D10 的
 * MISC_SHARED 与 D3D9Ex 的 pSharedHandle 给出这一种）；d3d10umd 那条路的分配
 * 句柄另占一个编号。单测把这些值与 winsys_handle.h 逐个比对。 */
#define PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_SHARED 0u
#define PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_WIN32 2u

/* 全局共享句柄的位宽：D3DKMT_HANDLE 是 32 位，D3D10 与 D3D9Ex 交出的 HANDLE
 * 高 32 位为 0。kmod 的入口只收截好的值，高位不为 0 的在这里拒绝。 */
#define PAN_RESOURCE_EXT_MEM_WIN32_GLOBAL_HANDLE_MAX 0xffffffffu

/* DXGI_FORMAT_NV12 的原值 [SDK: shared/dxgiformat.h]。不在 8 种线性格式表里，
 * 只由平面导入一支收。 */
#define PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12 103u

/* 解码位：D3D11_DDI_BIND_DECODER 的原值 [SDK: um/d3d10umddi.h]，与 d3d10umd
 * UmdPolicy.h 的 DDI_BIND_DECODER、D3D9VideoState.h 的 BIND_DECODER 同值。
 * RKG_SURF_PRIV.BindFlags 带这一位时 NV12 的色度起点按 align(Height, 64) 排
 * （VideoFormatLayout.h 的 vfmtComputeLayout），否则按 Height 排。 */
#define PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER 0x00000200u

/* 解码表面的对齐高度：VDPU381 的色度起点按 64 行对齐
 * （VideoFormatLayout.h 的 vfmtComputeLayout 与 driver/surfdesc.h 的
 * RkgSurfYuvLayout 同值） */
#define PAN_RESOURCE_EXT_MEM_WIN32_NV12_HEIGHT_ALIGN 64u

/* NV12 两个平面的 pipe 格式（pipe_format 的枚举值）。单测与 util/format 的枚举
 * 逐个比对：枚举由 u_format.yaml 生成，序号变动时单测先失败。 */
#define PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8_UNORM 81u
#define PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8G8_UNORM 82u

/* pipe_texture_target 的原值（pipe/p_defines.h）：只收缓冲与二维纹理 */
#define PAN_RESOURCE_EXT_MEM_WIN32_TARGET_BUFFER 0u
#define PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D 2u

/* 没有表面描述的分配（OpenGL 句柄）另收的四个目标。取值同样照 pipe/p_defines.h，
 * 单测与那里逐个比对。三维、立方体与二维数组是多层纹理，层距依赖 mip 级数：
 * mesa_glinterop_export_out 不给纹理的 mip 级数（只给视图的 view_numlevels），
 * 导入侧算不出多级 mip 的层距，所以这几种只收单级 mip（见下面的 check_gl_levels）。 */
#define PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_3D 3u
#define PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_CUBE 4u
#define PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_RECT 5u
#define PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D_ARRAY 7u

/* 行距的对齐要求：线性纹理的行距是 64 字节的整数倍。D3D 建侧按 256 字节对齐，
 * 这里按 64 判，与 Vulkan 驱动的导入判定同值。 */
#define PAN_RESOURCE_EXT_MEM_WIN32_PITCH_ALIGN_B 64u

/* 页粒度：私有数据里的 RKG_ALLOC_PRIV2.Size 是请求字节数，KMD 按 4 KiB 向上
 * 取整建分配 [SDK: shared/d3dkmthk.h] 与 KMD 的建侧一致 */
#define PAN_RESOURCE_EXT_MEM_WIN32_PAGE_B 4096u

/* 没有表面描述时能导入的修饰符，与 kmod 的可共享布局表
 * （pan_wddm_shared_desc.h 的 pan_wddm_shared_mod_table）三行逐个同值：
 * 线性、16x16 块交错、AFBC 16x16 YTR SPARSE。取值照 drm_fourcc.h：
 * DRM_FORMAT_MOD_LINEAR 为 0；DRM_FORMAT_MOD_INVALID 是四个cc 全 0xFF 的值，调用
 * 方按线性处理（与 winsys_handle 的既有口径相同）；ARM 的厂商号 0x08 在第 56～63
 * 位，类别在第 52～55 位（AFBC 为 0、MISC 为 1）。单测与 drm_fourcc.h 逐个比对。 */
#define PAN_RESOURCE_EXT_MEM_WIN32_MOD_LINEAR 0x0000000000000000ull
#define PAN_RESOURCE_EXT_MEM_WIN32_MOD_INVALID 0x00ffffffffffffffull
#define PAN_RESOURCE_EXT_MEM_WIN32_MOD_U_INTERLEAVED 0x0810000000000001ull
#define PAN_RESOURCE_EXT_MEM_WIN32_MOD_AFBC_0X51 0x0800000000000051ull

enum pan_resource_ext_mem_win32_status {
   PAN_RESOURCE_EXT_MEM_WIN32_OK = 0,
   /* winsys_handle.type 既不是 NT 句柄也不是全局共享句柄 */
   PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
   /* 资源目标不是缓冲也不是二维纹理（三维纹理、立方体、数组等） */
   PAN_RESOURCE_EXT_MEM_WIN32_TARGET_UNSUPPORTED,
   /* 多 mip、多 array 元素、多重采样或不是单层：建侧只共享单 mip 单 array */
   PAN_RESOURCE_EXT_MEM_WIN32_LAYERS_UNSUPPORTED,
   /* 格式不在线性可用表里 */
   PAN_RESOURCE_EXT_MEM_WIN32_FORMAT_UNSUPPORTED,
   /* 行距不是 64 字节的整数倍（含 0） */
   PAN_RESOURCE_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
   /* 行距装不下一行像素 */
   PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL,
   /* 应用给的宽高与导入侧表面描述的不一致 */
   PAN_RESOURCE_EXT_MEM_WIN32_EXTENT_MISMATCH,
   /* 对象大小超出共享分配的容量 */
   PAN_RESOURCE_EXT_MEM_WIN32_SIZE_TOO_SMALL,
   /* 类型是 NT 句柄，但 winsys_handle.handle 为空 */
   PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_NULL,
   /* 类型是全局共享句柄，但句柄的高 32 位不为 0 */
   PAN_RESOURCE_EXT_MEM_WIN32_GLOBAL_HANDLE_TOO_WIDE,
   /* NV12 只有平面 0、1，plane 取了别的值 */
   PAN_RESOURCE_EXT_MEM_WIN32_PLANE_UNSUPPORTED,
   /* 格式不是 NV12，而 winsys_handle.plane 不为 0 */
   PAN_RESOURCE_EXT_MEM_WIN32_PLANE_ON_NON_NV12,
   /* 模板格式不是该平面的格式（平面 0 要 R8_UNORM，平面 1 要 R8G8_UNORM） */
   PAN_RESOURCE_EXT_MEM_WIN32_PLANE_FORMAT_MISMATCH,
   /* NV12 表面只按平面导入二维纹理，模板是缓冲等其它目标 */
   PAN_RESOURCE_EXT_MEM_WIN32_NV12_TARGET_UNSUPPORTED,
   /* NV12 的宽或高是奇数：色度平面按半宽半高排，内核同样只收偶数宽高 */
   PAN_RESOURCE_EXT_MEM_WIN32_NV12_ODD_EXTENT,
   /* 平面要到的最后一个字节超出分配的请求字节数（按字节精确比） */
   PAN_RESOURCE_EXT_MEM_WIN32_PLANE_SIZE_TOO_SMALL,
   /* 目标不是没有表面描述时能按布局导入的那几种（缓冲、二维、矩形、二维数组、
    * 三维、立方体） */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_TARGET_UNSUPPORTED,
   /* 二维数组、三维、立方体是多层纹理，层距依赖 mip 级数，只能收单级 mip */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_LEVELS_UNSUPPORTED,
   /* 模板的采样数大于 1：GL 一路只收单采样图像 */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_SAMPLES_UNSUPPORTED,
   /* 修饰符不在可共享布局表里 */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_MODIFIER_UNSUPPORTED,
   /* 模板格式带多个平面：没有表面描述的一路只按单平面图像导入（GL 的缓冲与
    * 纹理都是单平面） */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_PLANES,
   /* 屏无法创建这个模板格式（pscreen->is_format_supported 为假） */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_NOT_SUPPORTED,
   /* 布局函数按这组目标、格式、修饰符与尺寸算不出布局，或本进程建出的布局与它
    * 算出的不是逐项相同 */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_LAYOUT_UNSUPPORTED,
   /* 布局总长加偏移超出已打开的分配（按字节精确比，不按页取整） */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL,
   /* 起点偏移只支持显式行距的单级二维图像；其余形状按隐式布局从分配起点排，
    * 偏移会让数据落到别处 */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_OFFSET_UNSUPPORTED,
   /* 有表面描述时句柄给的行距与描述的行距不同 */
   PAN_RESOURCE_EXT_MEM_WIN32_DESC_STRIDE_MISMATCH,
   /* 有表面描述时句柄给的偏移不为 0 */
   PAN_RESOURCE_EXT_MEM_WIN32_DESC_OFFSET_UNSUPPORTED,
   /* 有表面描述时句柄给的修饰符不是线性（描述恒为线性） */
   PAN_RESOURCE_EXT_MEM_WIN32_DESC_MODIFIER_MISMATCH,
   /* 多层纹理的分配比它一级 mip 的布局大：导出没报级数，或报的级数少于底层纹理
    * 实际有的级数，层距算不对 */
   PAN_RESOURCE_EXT_MEM_WIN32_GL_MIP_LEVELS_UNKNOWN,
   /* 不是拒绝：资源级私有数据里没有本驱动（PanVK）导出的合格描述块，调用方照
    * 上面 OpenGL 一路走。只有这一个状态码表示\"这一路不适用\" */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC,
   /* 描述块带 VK_EXPORT，但不带资源描述（只建堆） */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_RESOURCE,
   /* 描述块的 flags 不带 VK_EXPORT：不是本驱动导出的分配 */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_NOT_EXPORT,
   /* 描述块按不可信输入核不过（pan_wddm_shared_desc_check 的第一处不合格，字段名
    * 与原因由它交回） */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_DESC_INVALID,
   /* 资源不是缓冲也不是二维纹理（一维、三维纹理不在这一路） */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_RESOURCE_UNSUPPORTED,
   /* 布局类别不在可共享布局表的三行里（线性、16x16 交错、AFBC 0x51），例如类别 4
    * 的 D3D12 重建布局与两平面视频布局 */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_UNSUPPORTED,
   /* 本进程按描述块的格式、尺寸与修饰符用共用布局函数重算不出布局，或重算出来的
    * 行距、层距、平面 1 起点与总长与描述块记的不是逐值相同 */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_MISMATCH,
   /* 两平面布局（视频格式）：这一路只收单平面，视频按头部一路的平面导入 */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_PLANE_UNSUPPORTED,
   /* 描述块的采样数大于 1：OpenCL 没有多重采样图像 */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_SAMPLES_UNSUPPORTED,
   /* 模板的目标与描述块的资源类型不同（描述块缓冲而模板是纹理，或反过来） */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_TARGET_MISMATCH,
   /* 模板的 mip 级数、层数或采样数与描述块不同 */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_SHAPE_MISMATCH,
   /* 模板的宽高与描述块不同 */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_EXTENT_MISMATCH,
   /* 模板格式的块几何（块宽、块高、每块字节数）与描述块的格式不同 */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_FORMAT_MISMATCH,
   /* 模板要的字节数（缓冲的宽度）或布局总长超出描述块记的大小 */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_SIZE_TOO_SMALL,
   /* 状态的个数，不是状态；拒绝计数按它定数组大小 */
   PAN_RESOURCE_EXT_MEM_WIN32_STATUS_COUNT,
};

/* 线性可用格式表的一行 */
struct pan_resource_ext_mem_win32_format {
   uint32_t dxgi_format; /* DXGI_FORMAT 原值 */
   uint32_t bpp;         /* 每像素字节数 */
};

static inline const struct pan_resource_ext_mem_win32_format *
pan_resource_ext_mem_win32_formats(uint32_t *count)
{
   static const struct pan_resource_ext_mem_win32_format formats[] = {
      /* DXGI 取值照 dxgiformat.h；这 8 种与本项目 Vulkan 驱动的导入表相同 */
      { 87, 4 }, /* B8G8R8A8_UNORM */
      { 91, 4 }, /* B8G8R8A8_UNORM_SRGB */
      { 28, 4 }, /* R8G8B8A8_UNORM */
      { 29, 4 }, /* R8G8B8A8_UNORM_SRGB */
      { 24, 4 }, /* R10G10B10A2_UNORM */
      { 10, 8 }, /* R16G16B16A16_FLOAT */
      { 85, 2 }, /* B5G6R5_UNORM */
      { 86, 2 }, /* B5G5R5A1_UNORM */
   };

   *count = (uint32_t)(sizeof(formats) / sizeof(formats[0]));
   return formats;
}

static inline const struct pan_resource_ext_mem_win32_format *
pan_resource_ext_mem_win32_format_from_dxgi(uint32_t dxgi_format)
{
   uint32_t count;
   const struct pan_resource_ext_mem_win32_format *formats =
      pan_resource_ext_mem_win32_formats(&count);

   for (uint32_t i = 0; i < count; i++) {
      if (formats[i].dxgi_format == dxgi_format)
         return &formats[i];
   }

   return NULL;
}

/* 只接受 WINSYS_HANDLE_TYPE_WIN32_HANDLE（NT 句柄）与 WINSYS_HANDLE_TYPE_SHARED
 * （Windows 上的全局共享句柄）：两者走同一套共享导入判定。fd、KMT 分配与这两格
 * 之外的值一律拒绝。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_handle_type(uint32_t handle_type)
{
   return (handle_type == PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_WIN32 ||
           handle_type == PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_SHARED)
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED;
}

/* 句柄为空时不做导入：空的 NT 句柄打不开任何分配。原因与 rusticl 一侧
 * （rusticl_ext_mem_win32.h 的 RUSTICL_EXT_MEM_WIN32_HANDLE_NULL）同名 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_handle(uint64_t handle)
{
   return handle != 0 ? PAN_RESOURCE_EXT_MEM_WIN32_OK
                      : PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_NULL;
}

/* 全局共享句柄是 32 位的 D3DKMT_HANDLE：为 0 按空句柄拒绝，高 32 位不为 0 的
 * 是调用方没截好，同样拒绝（kmod 的入口只收 32 位值）。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_global_handle(uint64_t handle)
{
   if (handle == 0)
      return PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_NULL;

   return handle <= PAN_RESOURCE_EXT_MEM_WIN32_GLOBAL_HANDLE_MAX
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_GLOBAL_HANDLE_TOO_WIDE;
}

/* 只收缓冲与二维纹理：三维纹理的线性布局与本项目的建侧不搭，立方体与数组不是
 * 单 mip 单 array 的资源 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_target(uint32_t target)
{
   return (target == PAN_RESOURCE_EXT_MEM_WIN32_TARGET_BUFFER ||
           target == PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D)
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_TARGET_UNSUPPORTED;
}

/* 建侧只共享单 mip、单 array 元素、无多重采样的二维纹理，所以模板也只能是这种
 * 形状 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_layers(uint32_t last_level, uint32_t array_size,
                                        uint32_t nr_samples, uint32_t depth)
{
   if (last_level != 0 || array_size != 1 || nr_samples > 1 || depth > 1)
      return PAN_RESOURCE_EXT_MEM_WIN32_LAYERS_UNSUPPORTED;

   return PAN_RESOURCE_EXT_MEM_WIN32_OK;
}

/* 行距：64 字节的整数倍，且装得下一行像素。width 与 bpp 来自导入侧的私有数据 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_pitch(uint32_t pitch, uint32_t width,
                                       uint32_t bpp)
{
   const uint64_t min_pitch = (uint64_t)width * bpp;

   if (pitch == 0 || (pitch % PAN_RESOURCE_EXT_MEM_WIN32_PITCH_ALIGN_B) != 0)
      return PAN_RESOURCE_EXT_MEM_WIN32_PITCH_NOT_ALIGNED;

   if (pitch < min_pitch)
      return PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL;

   return PAN_RESOURCE_EXT_MEM_WIN32_OK;
}

/* 一次判完二维纹理的两项：格式、行距 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_texture(uint32_t dxgi_format, uint32_t width,
                                         uint32_t pitch)
{
   const struct pan_resource_ext_mem_win32_format *fmt =
      pan_resource_ext_mem_win32_format_from_dxgi(dxgi_format);

   if (!fmt)
      return PAN_RESOURCE_EXT_MEM_WIN32_FORMAT_UNSUPPORTED;

   return pan_resource_ext_mem_win32_check_pitch(pitch, width, fmt->bpp);
}

/* ---- NV12 按平面导入 -----------------------------------------------------
 *
 * 一张 NV12 表面在一个分配里排两个平面：亮度在前（宽 × 高），交错的色度紧随其
 * 后（半宽 × 半高）。两个平面各导入一张线性图像，共用同一个 BO，引用计数由 BO
 * 自己管；色度平面的起点写进布局的起点，不另开一份分配。
 *
 * 色度起点 = 行距 × 对齐高度。对齐高度在 BindFlags 带解码位时为
 * align(Height, 64)，否则为 Height——与 VideoFormatLayout.h 的 vfmtComputeLayout 和
 * driver/surfdesc.h 的 RkgSurfYuvLayout 同一条规则。行距取私有数据的 Pitch，
 * 不按宽度重算。
 */

/* 对齐高度：解码表面的色度起点按 64 行对齐，其余按 Height */
static inline uint32_t
pan_resource_ext_mem_win32_nv12_aligned_height(uint32_t height,
                                               uint32_t bind_flags)
{
   if ((bind_flags & PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER) == 0)
      return height;

   return (uint32_t)(((uint64_t)height +
                      PAN_RESOURCE_EXT_MEM_WIN32_NV12_HEIGHT_ALIGN - 1) /
                     PAN_RESOURCE_EXT_MEM_WIN32_NV12_HEIGHT_ALIGN *
                     PAN_RESOURCE_EXT_MEM_WIN32_NV12_HEIGHT_ALIGN);
}

/* 格式与平面的搭配：NV12 只有平面 0、1；8 种线性格式只有平面 0。
 * 不把 NV12 加进线性格式表：整张 NV12 表面不能当一张线性图像导入，见上面的
 * 平面规则。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_plane(uint32_t dxgi_format, uint32_t plane)
{
   if (dxgi_format == PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12)
      return plane <= 1 ? PAN_RESOURCE_EXT_MEM_WIN32_OK
                        : PAN_RESOURCE_EXT_MEM_WIN32_PLANE_UNSUPPORTED;

   return plane == 0 ? PAN_RESOURCE_EXT_MEM_WIN32_OK
                     : PAN_RESOURCE_EXT_MEM_WIN32_PLANE_ON_NON_NV12;
}

/* 平面的起点、宽高与模板要用的 pipe 格式。输入是表面描述（宽、高、行距、
 * BindFlags）与平面号，输出平面 0 = R8_UNORM 宽 × 高、平面 1 = R8G8_UNORM
 * 半宽 × 半高，色度起点 = 行距 × 对齐高度。
 *
 * 宽高为奇数的 NV12 不按平面导：色度平面按半宽半高排，内核的 RkgSurfValidate
 * 也只收偶数宽高。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_nv12_plane(uint32_t width, uint32_t height,
                                      uint32_t pitch, uint32_t bind_flags,
                                      uint32_t plane, uint64_t *offset_B,
                                      uint32_t *plane_width,
                                      uint32_t *plane_height,
                                      uint32_t *pipe_format)
{
   const uint32_t aligned_height =
      pan_resource_ext_mem_win32_nv12_aligned_height(height, bind_flags);

   if (plane > 1)
      return PAN_RESOURCE_EXT_MEM_WIN32_PLANE_UNSUPPORTED;

   if ((width & 1u) != 0 || (height & 1u) != 0)
      return PAN_RESOURCE_EXT_MEM_WIN32_NV12_ODD_EXTENT;

   /* 两个平面的行都是 width 字节：亮度一行 width 个样本，色度一行 width / 2
    * 对交错的 UV，字节数相同 */
   enum pan_resource_ext_mem_win32_status status =
      pan_resource_ext_mem_win32_check_pitch(pitch, width, 1);
   if (status != PAN_RESOURCE_EXT_MEM_WIN32_OK)
      return status;

   if (plane == 0) {
      *offset_B = 0;
      *plane_width = width;
      *plane_height = height;
      *pipe_format = PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8_UNORM;
   } else {
      *offset_B = (uint64_t)pitch * aligned_height;
      *plane_width = width / 2;
      *plane_height = height / 2;
      *pipe_format = PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8G8_UNORM;
   }

   return PAN_RESOURCE_EXT_MEM_WIN32_OK;
}

/* 平面在分配内的末端（不含）：亮度到 行距 × 对齐高度，色度再接 行距 × 对齐高度
 * 的一半。平面号越界时返回 0，调用方先过 check_plane。 */
static inline uint64_t
pan_resource_ext_mem_win32_nv12_plane_end(uint32_t height, uint32_t pitch,
                                          uint32_t bind_flags, uint32_t plane)
{
   const uint32_t aligned_height =
      pan_resource_ext_mem_win32_nv12_aligned_height(height, bind_flags);
   const uint64_t luma_end = (uint64_t)pitch * aligned_height;

   if (plane == 0)
      return luma_end;
   if (plane == 1)
      return luma_end + (uint64_t)pitch * (aligned_height / 2u);

   return 0;
}

/* 模板的宽高要与导入侧表面描述的一致：布局是 D3D 一侧建的，按应用给的值重算会与
 * 真实布局不符，所以不一致就拒绝，不按哪一边改。NV12 的平面导入比的是平面的宽高
 * （平面 0 = 表面的宽高，平面 1 = 半宽半高）。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_extent(uint32_t width, uint32_t height,
                                        uint32_t imported_width,
                                        uint32_t imported_height)
{
   return (width == imported_width && height == imported_height)
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_EXTENT_MISMATCH;
}

/* 模板格式必须是该平面的格式：平面 0 是 R8_UNORM，平面 1 是 R8G8_UNORM。
 * 应用给的格式决定视图怎么解释样本，与真实平面不符时按拒绝处理。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_plane_format(uint32_t pipe_format,
                                              uint32_t plane_format)
{
   return pipe_format == plane_format
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_PLANE_FORMAT_MISMATCH;
}

/* 共享分配实际有多少字节：请求字节数按页向上取整 */
static inline uint64_t
pan_resource_ext_mem_win32_shared_capacity(uint64_t shared_size)
{
   return (shared_size + PAN_RESOURCE_EXT_MEM_WIN32_PAGE_B - 1) &
          ~(uint64_t)(PAN_RESOURCE_EXT_MEM_WIN32_PAGE_B - 1);
}

/* 对象要的字节数能不能放进共享分配。比的是按页取整后的大小：开发板 1920x1061 那一例
 * 要 8151040，私有数据里的请求字节数是 7680 × 1061 = 8148480，两者在同一页里。
 * 缓冲与图像共用这一条：缓冲要的字节数是资源的宽度，图像是行距 × 高。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_size(uint64_t wanted, uint64_t shared_size)
{
   return wanted <= pan_resource_ext_mem_win32_shared_capacity(shared_size)
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_SIZE_TOO_SMALL;
}

/* NV12 的平面能不能装进分配。按字节精确比，不按页取整：视频格式资源的分配大小
 * 已是布局总长按 4 KiB 取整的结果（拉长一点就会读到分配外），开发板实测的 320×240
 * 解码表面正是色度末端 196,608 等于分配大小。页取整会把少一字节的情形误放过去。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_plane_size(uint64_t plane_end,
                                            uint64_t shared_size)
{
   return plane_end <= shared_size
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_PLANE_SIZE_TOO_SMALL;
}

/* ---- 没有表面描述的分配（OpenGL 句柄） ------------------------------------
 *
 * OpenGL 一侧经 mesa 的 GL 互操作接口交出 NT 句柄、行距、偏移、修饰符与视图的
 * 宽高深；PanVK 导出的分配没有 RKG_SURF_PRIV（kmod 打开回来 head_valid 为假）。
 * 这类分配按 winsys_handle 的布局与模板算，布局用两个前端共用的那一份
 * （pan_wddm_shared_layout），这里只判目标、级数、修饰符与大小——都不碰
 * gallium 与布局库。
 *
 * 支持的形状：缓冲（单层）；二维、矩形（单层，可以有多级 mip）；二维数组、三维、
 * 立方体（只有一级 mip）。理由：层距依赖 mip 级数，glinterop 的导出结果只给视图
 * 的 view_numlevels，不给纹理的 mip 级数，多层纹理的层距算不对。
 */

/* 目标是不是上面列出的六种。缓冲与二维之外的目标在"有表面描述"一路不收，那条路
 * 用 check_target。立方体数组不在设计列出的形状里，按不收处理。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_gl_target(uint32_t target)
{
   switch (target) {
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_BUFFER:
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D:
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_RECT:
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D_ARRAY:
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_3D:
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_CUBE:
      return PAN_RESOURCE_EXT_MEM_WIN32_OK;
   default:
      return PAN_RESOURCE_EXT_MEM_WIN32_GL_TARGET_UNSUPPORTED;
   }
}

/* 采样数、级数与层数。mip_levels 是级数（从 0 起算的 last_level 加一）。多采样
 * 图像（nr_samples > 1）不收：GL 互操作交出的渲染缓冲与纹理按单采样导入，与有
 * 表面描述一路的 check_layers 同一口径。二维数组、三维与立方体只收一级 mip；
 * 任何目标上"多级 mip 加多层"的组合都拒绝。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_gl_levels(uint32_t target, uint32_t mip_levels,
                                           uint32_t depth_or_layers,
                                           uint32_t array_size,
                                           uint32_t nr_samples)
{
   if (nr_samples > 1)
      return PAN_RESOURCE_EXT_MEM_WIN32_GL_SAMPLES_UNSUPPORTED;

   if (mip_levels == 0 || depth_or_layers == 0 || array_size == 0)
      return PAN_RESOURCE_EXT_MEM_WIN32_GL_LEVELS_UNSUPPORTED;

   if ((mip_levels > 1) && (array_size > 1 || depth_or_layers > 1))
      return PAN_RESOURCE_EXT_MEM_WIN32_GL_LEVELS_UNSUPPORTED;

   switch (target) {
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D_ARRAY:
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_3D:
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_CUBE:
      return mip_levels == 1 ? PAN_RESOURCE_EXT_MEM_WIN32_OK
                             : PAN_RESOURCE_EXT_MEM_WIN32_GL_LEVELS_UNSUPPORTED;
   default:
      return PAN_RESOURCE_EXT_MEM_WIN32_OK;
   }
}

/* 修饰符：只收共用布局函数能算的三种，DRM_FORMAT_MOD_INVALID 按线性处理。理由：
 * 布局只有一份（pan_wddm_shared_layout 的表），这里收得比它宽就会落到它拒绝的
 * 一支上，收得比它窄则本来能导入的资源白拒。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_gl_modifier(uint64_t modifier)
{
   switch (modifier) {
   case PAN_RESOURCE_EXT_MEM_WIN32_MOD_LINEAR:
   case PAN_RESOURCE_EXT_MEM_WIN32_MOD_INVALID:
   case PAN_RESOURCE_EXT_MEM_WIN32_MOD_U_INTERLEAVED:
   case PAN_RESOURCE_EXT_MEM_WIN32_MOD_AFBC_0X51:
      return PAN_RESOURCE_EXT_MEM_WIN32_OK;
   default:
      return PAN_RESOURCE_EXT_MEM_WIN32_GL_MODIFIER_UNSUPPORTED;
   }
}

/* 线性图像的行距要装得下一行像素：min_row_bytes 是模板格式与宽度算出的最小行
 * 字节数（util_format_get_stride 的口径，块压缩格式按块算）。不在这里要求 64 的
 * 整数倍：布局函数按格式与修饰符的口径另判对齐，拒绝行由它写。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_gl_linear_pitch(uint32_t stride,
                                                 uint64_t min_row_bytes)
{
   return (stride != 0 && (uint64_t)stride >= min_row_bytes)
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL;
}

/* 布局总长加起点偏移能不能放进已打开的分配。按字节精确比，不按页取整：GL 一侧
 * 的分配由创建方按布局总长申请，打开方照它写；页取整会把"少一字节"误放过去
 * （单测里就有这一格）。偏移加总长回绕 64 位时同样拒绝。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_gl_size(uint64_t layout_size, uint64_t offset,
                                         uint64_t shared_size)
{
   if (offset > UINT64_MAX - layout_size)
      return PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL;

   return layout_size + offset <= shared_size
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL;
}

/* 层数大于 1 的多层纹理只收一级 mip：层距按 mip 级数排，导出没报级数时导入侧不
 * 知道真实级数。分配正好是一级 mip 的布局时按单级导入；更大说明还有没报出的 mip
 * （普通纹理的 view_numlevels 为 0，纹理视图也可能只报比底层少的级数），按不可信
 * 输入拒绝，不按单级层距读错层。分配比布局小时前面的 check_gl_size 已经拒绝。
 * 单层纹理（二维、矩形、缓冲）不看这一条：只导入第 0 级，第 0 级的布局与级数
 * 无关。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_gl_single_mip_allocation(
   uint64_t depth_or_layers, uint32_t array_size, uint64_t layout_size,
   uint64_t offset, uint64_t shared_size)
{
   if (depth_or_layers <= 1 && array_size <= 1)
      return PAN_RESOURCE_EXT_MEM_WIN32_OK;

   if (offset > UINT64_MAX - layout_size)
      return PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL;

   return offset + layout_size == shared_size
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_GL_MIP_LEVELS_UNKNOWN;
}

/* 有表面描述的分配：句柄给出的布局要与描述一致。描述恒为线性（kmod 的 NT 导入
 * 档要求 Modifier 为 0），所以句柄的修饰符只收线性与 INVALID；行距 0 表示调用方
 * 没给（外部内存与 D3D11 共享这一路都不给），非 0 时必须与描述的 Pitch 相同；
 * 偏移只收 0（描述的布局从 0 起，NV12 的色度偏移来自私有数据而不是句柄）。 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_desc_layout(uint32_t stride, uint64_t offset,
                                             uint64_t modifier,
                                             uint32_t surf_pitch,
                                             uint64_t surf_modifier)
{
   if (modifier != PAN_RESOURCE_EXT_MEM_WIN32_MOD_LINEAR &&
       modifier != PAN_RESOURCE_EXT_MEM_WIN32_MOD_INVALID)
      return PAN_RESOURCE_EXT_MEM_WIN32_DESC_MODIFIER_MISMATCH;

   if (surf_modifier != PAN_RESOURCE_EXT_MEM_WIN32_MOD_LINEAR)
      return PAN_RESOURCE_EXT_MEM_WIN32_DESC_MODIFIER_MISMATCH;

   if (offset != 0)
      return PAN_RESOURCE_EXT_MEM_WIN32_DESC_OFFSET_UNSUPPORTED;

   if (stride != 0 && stride != surf_pitch)
      return PAN_RESOURCE_EXT_MEM_WIN32_DESC_STRIDE_MISMATCH;

   return PAN_RESOURCE_EXT_MEM_WIN32_OK;
}

/* ---- 头部无效、描述块带 VK_EXPORT 时的还原（本驱动导出的分配） ------------
 *
 * PanVK 导出 Vulkan 内存时把资源级私有数据写成 56 字节头部加 152 字节描述块
 * （src/panfrost/vulkan/panvk_ext_mem_win32.h 的
 * panvk_ext_mem_win32_pack_export）：除专用的线性二维图像外头部 56 字节全 0
 * （kmod 打开回来 struct pan_wddm_shared_import 的 head_valid 为假，见
 * src/panfrost/lib/kmod/pan_wddm_shared_import.h 的 pan_wddm_shared_import），资源类型、
 * 缓冲的真实字节数、格式、宽高、层数、mip 级数与布局全在描述块里
 * （src/panfrost/lib/kmod/pan_wddm_shared_desc.h 的 struct
 * pan_wddm_shared_desc，第 2 版 152 字节）。panfrost_resource_from_handle 在
 * head_valid 为假时先按这里还原；资源级私有数据里没有带 VK_EXPORT 的合格描述块时
 * 仍走上面 OpenGL 一路，行为逐字节不变。
 *
 * 收什么（描述块口径）
 *   - 缓冲：真实字节数取 buffer_byte_size。32 位的 width 只装得下 4 GiB 以内的值
 *     （写者按 pan_wddm_shared_buffer_width 截到 UINT32_MAX），这里读 64 位的那一项。
 *   - 二维图像：线性、16x16 块交错与 AFBC 0x51 三种可共享布局（修饰符取
 *     pan_wddm_shared_mod_table 的行），单平面，可以有多级 mip 与多层。
 * 仍拒什么
 *   - 布局类别表外（含类别 4 的 PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD：这类描述块
 *     只由 D3D12 用户态驱动打开）与修饰符表外：原因行写类别或修饰符的取值；
 *   - 两平面视频布局：视频按头部一路的平面导入（上面 NV12 一节），这一路不收；
 *   - 一维与三维纹理、多重采样图像；
 *   - 模板与描述块不同的目标、mip 级数、层数、采样数、宽高与格式块几何。
 *
 * 分工：这一节只判描述块（不可信字节）与模板的整数取值，算出还原计划；布局的实算
 * 在 pan_resource.c 里调两个前端共用的 pan_wddm_shared_layout
 * （src/panfrost/lib/pan_wddm_shared_layout.h，与 D3D12 前端、PanVK 同一份），
 * 算出的行距、层距与总长再与描述块逐值核对（pan_wddm_shared_layout_check）。
 */

/* 描述块里这份资源是哪一类 */
enum pan_resource_ext_mem_win32_vk_kind {
   /* 没有还原计划（拒绝，或这一路不适用） */
   PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_NONE = 0,
   PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_BUFFER,
   PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_TEXTURE_2D,
};

/* 按描述块算出的还原计划。status 为 OK 时各项有效；拒绝时其余字段按下表取：
 * 与拒绝原因无关的项保持 0，原因行按有值的项写。 */
struct pan_resource_ext_mem_win32_vk_plan {
   enum pan_resource_ext_mem_win32_vk_kind kind;
   enum pan_resource_ext_mem_win32_status status;
   /* 资源（描述块口径） */
   uint32_t dxgi_format;      /* DXGI_FORMAT 原值；缓冲为 0 */
   uint32_t width;            /* 像素；缓冲为截到 32 位的字节数 */
   uint32_t height;           /* 像素；缓冲为 1 */
   uint32_t depth_or_layers;  /* 二维为层数；缓冲为 1 */
   uint32_t mip_levels;
   uint32_t sample_count;
   /* 布局（描述块口径） */
   uint32_t layout_class;     /* PAN_WDDM_SHARED_LAYOUT_* */
   uint64_t modifier;         /* DRM 修饰符原值 */
   uint64_t row_pitch;        /* mip 0、平面 0 的 WSI 行距；缓冲为 0 */
   uint64_t slice_pitch;      /* 层距；单层与缓冲为 0 */
   uint64_t offset_B;         /* 资源在分配内的起点；这一路只收单平面，恒 0 */
   uint64_t image_size;       /* 布局总长；缓冲为 0 */
   uint64_t buffer_byte_size; /* 缓冲的真实字节数，可以超过 4 GiB；图像为 0 */
   /* 描述块核不过时交回的第一处不合格：字段名、原值与英文原因短语 */
   const char *field;
   uint64_t value;
   const char *reason;
};

/* 计划清零：kind 为 NONE、status 为 OK、字段与原因为空 */
static inline void
pan_resource_ext_mem_win32_vk_plan_clear(
   struct pan_resource_ext_mem_win32_vk_plan *plan)
{
   *plan = (struct pan_resource_ext_mem_win32_vk_plan){
      .kind = PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_NONE,
      .status = PAN_RESOURCE_EXT_MEM_WIN32_OK,
   };
}

/* 拒绝一份计划：写原因、交回计划（kind 保持 NONE），回同一个状态码 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_vk_plan_reject(
   struct pan_resource_ext_mem_win32_vk_plan *plan,
   enum pan_resource_ext_mem_win32_status status, const char *field,
   uint64_t value, const char *reason)
{
   plan->status = status;
   plan->field = field;
   plan->value = value;
   plan->reason = reason;
   return status;
}

/*
 * 按资源级私有数据算还原计划。res_priv 是 struct pan_wddm_shared_import 的
 * res_priv（全文），res_priv_size 是它的长度，alloc_size 是这份分配在内核里的
 * 实际字节数（打开回来的 struct pan_wddm_shared_surf 的 size）。
 *
 * 判定次序（第一处不合格即返回）
 *   1. 长度不足 56 + 152 字节、或 56 字节之后的魔数不是 'D12S'：回
 *      PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC，不算拒绝——这份分配没有描述块，
 *      调用方照 OpenGL 一路走（D3D11 建的共享纹理只有头部，正是这一条）。
 *   2. 描述块带 VK_EXPORT；不带时拒绝（有描述块却不是本驱动写的，按 OpenGL 一路
 *      重算布局会读错）。
 *   3. pan_wddm_shared_desc_check 逐字段核（不可信输入），不合格时把字段名、原值
 *      与原因短语交回。布局类别 4 由它按专门的原因拒绝。
 *   4. 带资源描述（HAS_RESOURCE）。
 *   5. 资源类型是缓冲或二维纹理；缓冲的真实字节数取 buffer_byte_size。
 *   6. 布局：类别只收线性、16x16 交错与 AFBC 0x51；修饰符要在可共享布局表里；
 *      单平面；单采样。
 *
 * 纯函数：只看这些字节，不查设备、不写日志（原因由调用方写，见下面的原因行）。
 * 主机单测的第 8 组用例（pan_resource_ext_mem_win32_test.c 的
 * test_vk_desc_restore）把 kmod 的打包函数产出的私有数据喂进来；它与 PanVK 的
 * panvk_ext_mem_win32_pack_export 用同一个结构、同一份字节布局。
 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_plan_vk_export(
   const void *res_priv, uint32_t res_priv_size, uint64_t alloc_size,
   struct pan_resource_ext_mem_win32_vk_plan *plan)
{
   const struct pan_wddm_shared_desc *desc;
   const char *field = NULL;
   uint64_t value = 0;
   const char *reason = NULL;

   pan_resource_ext_mem_win32_vk_plan_clear(plan);

   /* 1. 有没有描述块。没有时不是拒绝：调用方照 OpenGL 一路走。 */
   if (res_priv == NULL || res_priv_size < PAN_WDDM_SHARED_PRIV_BYTES)
      return PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC;

   desc = (const struct pan_wddm_shared_desc *)((const uint8_t *)res_priv +
                                                PAN_WDDM_SHARED_HEAD_BYTES);
   if (desc->magic != PAN_WDDM_SHARED_DESC_MAGIC)
      return PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC;

   /* 2. 有描述块却是别的写者写的（D3D12 的跨 API 位、D3D11 的头部一路都不置这一
    * 位）：按拒绝处理，不退回 OpenGL 一路。 */
   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_VK_EXPORT) == 0)
      return pan_resource_ext_mem_win32_vk_plan_reject(
         plan, PAN_RESOURCE_EXT_MEM_WIN32_VK_NOT_EXPORT, "flags",
         desc->flags,
         "has no VK_EXPORT bit (0x8), so the resource was not exported by this "
         "driver");

   /* 3. 描述块按不可信输入逐字段核。长度给的是头部之后的字节数。 */
   if (!pan_wddm_shared_desc_check(
          (const uint8_t *)res_priv + PAN_WDDM_SHARED_HEAD_BYTES,
          res_priv_size - PAN_WDDM_SHARED_HEAD_BYTES, alloc_size, &field,
          &value, &reason))
      return pan_resource_ext_mem_win32_vk_plan_reject(
         plan, PAN_RESOURCE_EXT_MEM_WIN32_VK_DESC_INVALID, field, value,
         reason);

   /* 4. 只建堆的导出没有资源可还原（导出的非专用内存也写资源字段，走到这里的只
    * 有别的写者写的块） */
   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0)
      return pan_resource_ext_mem_win32_vk_plan_reject(
         plan, PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_RESOURCE, "flags", desc->flags,
         "has no resource description (HAS_RESOURCE is clear)");

   /* 5. 资源类型。缓冲的真实字节数在 buffer_byte_size，width 只是它截到 32 位的
    * 值（pan_wddm_shared_buffer_width）。 */
   if (desc->resource_type == PAN_WDDM_SHARED_RT_BUFFER) {
      if (desc->buffer_byte_size == 0)
         return pan_resource_ext_mem_win32_vk_plan_reject(
            plan, PAN_RESOURCE_EXT_MEM_WIN32_VK_DESC_INVALID,
            "buffer_byte_size", desc->buffer_byte_size, "is zero");

      plan->kind = PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_BUFFER;
      plan->width = desc->width;
      plan->height = 1;
      plan->depth_or_layers = 1;
      plan->mip_levels = 1;
      plan->sample_count = 1;
      plan->buffer_byte_size = desc->buffer_byte_size;
      return PAN_RESOURCE_EXT_MEM_WIN32_OK;
   }

   if (desc->resource_type != PAN_WDDM_SHARED_RT_TEXTURE2D)
      return pan_resource_ext_mem_win32_vk_plan_reject(
         plan, PAN_RESOURCE_EXT_MEM_WIN32_VK_RESOURCE_UNSUPPORTED,
         "resource_type", desc->resource_type,
         "is not a buffer or a 2D texture (1D and 3D textures are not imported)");

   /* 6. 布局。类别只收可共享布局表的三行；表外的修饰符与类别 4 已在第 3 步被
    * pan_wddm_shared_desc_check 拒掉，这里再按类别挑一遍，把视频与别的类别分开写
    * 原因。 */
   switch (desc->layout_class) {
   case PAN_WDDM_SHARED_LAYOUT_LINEAR:
   case PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED:
   case PAN_WDDM_SHARED_LAYOUT_AFBC:
      break;
   case PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR:
      return pan_resource_ext_mem_win32_vk_plan_reject(
         plan, PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_UNSUPPORTED, "layout_class",
         desc->layout_class,
         "is a two-plane video layout, which is imported from the surface "
         "description path");
   default:
      return pan_resource_ext_mem_win32_vk_plan_reject(
         plan, PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_UNSUPPORTED, "layout_class",
         desc->layout_class,
         "is not linear, 16x16 u-interleaved or AFBC 0x51");
   }

   if (desc->plane_count != 1)
      return pan_resource_ext_mem_win32_vk_plan_reject(
         plan, PAN_RESOURCE_EXT_MEM_WIN32_VK_PLANE_UNSUPPORTED, "plane_count",
         desc->plane_count,
         "is not 1; this import path takes single-plane images only");

   if (desc->sample_count > 1)
      return pan_resource_ext_mem_win32_vk_plan_reject(
         plan, PAN_RESOURCE_EXT_MEM_WIN32_VK_SAMPLES_UNSUPPORTED,
         "sample_count", desc->sample_count,
         "is more than 1; an external import is a single-sampled image");

   plan->kind = PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_TEXTURE_2D;
   plan->dxgi_format = desc->format;
   plan->width = desc->width;
   plan->height = desc->height;
   plan->depth_or_layers = desc->depth_or_array_size;
   plan->mip_levels = desc->mip_levels;
   plan->sample_count = desc->sample_count;
   plan->layout_class = desc->layout_class;
   plan->modifier = desc->modifier;
   plan->row_pitch = desc->row_pitch;
   plan->slice_pitch = desc->slice_pitch;
   /* 单平面：资源从分配起点排（两平面的色度起点在 plane1_offset，那一类不收） */
   plan->offset_B = 0;
   plan->image_size = desc->image_size;
   return PAN_RESOURCE_EXT_MEM_WIN32_OK;
}

/*
 * 还原计划与模板逐项核对。模板给出目标、宽高深、层数、级数与采样数，以及这个格式
 * 的块几何（util_format_get_blockwidth / get_blockheight / get_blocksize 的取值，
 * 块压缩格式按块）。
 *
 * 判定次序（第一处不同即返回）
 *   1. 目标：描述块缓冲要 PIPE_BUFFER，图像要 PIPE_TEXTURE_2D；
 *   2. 级数、层数、采样数三项与描述块相同（创建方按这些值排层距，取小的会按错的
 *      层距读下一层）；
 *   3. 宽高与描述块相同；
 *   4. 格式的块几何与描述块的格式相同。布局只由块几何决定，族内的 UNORM 与 SRGB
 *      这类同布局写法算相容；块几何不同则行距与总长都对不上。
 *
 * 描述块一侧的块几何取 pan_wddm_shared_dxgi_block_geometry（两个 D3D 前端与 PanVK
 * 同一份）；回答"未知"的格式（深度、视频与表外取值）按对不上处理，于是按格式不同
 * 拒绝。
 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_vk_template(
   const struct pan_resource_ext_mem_win32_vk_plan *plan, uint32_t target,
   uint32_t width, uint32_t height, uint32_t depth0, uint32_t array_size,
   uint32_t last_level, uint32_t nr_samples, uint32_t block_width,
   uint32_t block_height, uint32_t block_bytes)
{
   struct pan_wddm_shared_dxgi_block block;
   const bool is_buffer = plan->kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_BUFFER;
   const uint32_t samples = nr_samples == 0 ? 1 : nr_samples;

   if (plan->status != PAN_RESOURCE_EXT_MEM_WIN32_OK)
      return plan->status;

   if (is_buffer)
      return target == PAN_RESOURCE_EXT_MEM_WIN32_TARGET_BUFFER
                ? PAN_RESOURCE_EXT_MEM_WIN32_OK
                : PAN_RESOURCE_EXT_MEM_WIN32_VK_TARGET_MISMATCH;

   if (target != PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D)
      return PAN_RESOURCE_EXT_MEM_WIN32_VK_TARGET_MISMATCH;

   if (last_level + 1 != plan->mip_levels ||
       array_size != plan->depth_or_layers || samples != plan->sample_count)
      return PAN_RESOURCE_EXT_MEM_WIN32_VK_SHAPE_MISMATCH;

   /* 二维纹理的模板深度是 1（三维纹理不在这一路） */
   if (depth0 != 1)
      return PAN_RESOURCE_EXT_MEM_WIN32_VK_SHAPE_MISMATCH;

   if (width != plan->width || height != plan->height)
      return PAN_RESOURCE_EXT_MEM_WIN32_VK_EXTENT_MISMATCH;

   if (!pan_wddm_shared_dxgi_block_geometry(plan->dxgi_format, &block) ||
       block.bytes == 0)
      return PAN_RESOURCE_EXT_MEM_WIN32_VK_FORMAT_MISMATCH;

   return (block.width == block_width && block.height == block_height &&
           block.bytes == block_bytes)
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_VK_FORMAT_MISMATCH;
}

/*
 * 模板要的字节数能不能装进描述块记的大小：缓冲比模板的宽度（字节），图像比布局
 * 总长。都按字节精确比，不按页取整：描述块记的是创建方的布局总长，页取整会把
 * "少一字节"误放过去（单测里有这一格）。
 */
static inline enum pan_resource_ext_mem_win32_status
pan_resource_ext_mem_win32_check_vk_size(
   const struct pan_resource_ext_mem_win32_vk_plan *plan, uint64_t width0,
   uint64_t shared_size)
{
   if (plan->kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_BUFFER) {
      if (width0 > plan->buffer_byte_size || width0 > shared_size)
         return PAN_RESOURCE_EXT_MEM_WIN32_VK_SIZE_TOO_SMALL;
      return PAN_RESOURCE_EXT_MEM_WIN32_OK;
   }

   if (plan->offset_B > UINT64_MAX - plan->image_size)
      return PAN_RESOURCE_EXT_MEM_WIN32_VK_SIZE_TOO_SMALL;

   return plan->image_size + plan->offset_B <= shared_size
             ? PAN_RESOURCE_EXT_MEM_WIN32_OK
             : PAN_RESOURCE_EXT_MEM_WIN32_VK_SIZE_TOO_SMALL;
}

/* 拒绝的原因。日志里写名字与取值，同一原因只写第一次 */
static inline const char *
pan_resource_ext_mem_win32_status_name(
   enum pan_resource_ext_mem_win32_status status)
{
   switch (status) {
   case PAN_RESOURCE_EXT_MEM_WIN32_OK:
      return "ok";
   case PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED:
      return "handle type is neither an NT handle nor a global shared handle";
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_UNSUPPORTED:
      return "resource is neither a buffer nor a 2D texture";
   case PAN_RESOURCE_EXT_MEM_WIN32_LAYERS_UNSUPPORTED:
      return "resource has multiple mip levels, array layers or samples";
   case PAN_RESOURCE_EXT_MEM_WIN32_FORMAT_UNSUPPORTED:
      return "format is not in the linear import table";
   case PAN_RESOURCE_EXT_MEM_WIN32_PITCH_NOT_ALIGNED:
      return "row pitch is not a multiple of 64 bytes";
   case PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL:
      return "row pitch is smaller than one row of pixels";
   case PAN_RESOURCE_EXT_MEM_WIN32_EXTENT_MISMATCH:
      return "width and height differ from the imported surface";
   case PAN_RESOURCE_EXT_MEM_WIN32_SIZE_TOO_SMALL:
      return "size is larger than the shared allocation";
   case PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_NULL:
      return "handle is null";
   case PAN_RESOURCE_EXT_MEM_WIN32_GLOBAL_HANDLE_TOO_WIDE:
      return "global shared handle does not fit 32 bits";
   case PAN_RESOURCE_EXT_MEM_WIN32_PLANE_UNSUPPORTED:
      return "NV12 has only planar luma (0) and chroma (1)";
   case PAN_RESOURCE_EXT_MEM_WIN32_PLANE_ON_NON_NV12:
      return "plane is not 0 on a format other than NV12";
   case PAN_RESOURCE_EXT_MEM_WIN32_PLANE_FORMAT_MISMATCH:
      return "template format is not the format of the NV12 plane";
   case PAN_RESOURCE_EXT_MEM_WIN32_NV12_TARGET_UNSUPPORTED:
      return "NV12 planes can only be imported as a 2D texture";
   case PAN_RESOURCE_EXT_MEM_WIN32_NV12_ODD_EXTENT:
      return "NV12 width or height is odd";
   case PAN_RESOURCE_EXT_MEM_WIN32_PLANE_SIZE_TOO_SMALL:
      return "NV12 plane reaches past the shared allocation";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_TARGET_UNSUPPORTED:
      return "target is not one the layout import supports (buffer, 2D, "
             "rectangle, 2D array, 3D or cube)";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_LEVELS_UNSUPPORTED:
      return "a layered or 3D import needs a single mip level";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_SAMPLES_UNSUPPORTED:
      return "samples is more than 1; a GL import is a single-sampled image";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_MODIFIER_UNSUPPORTED:
      return "modifier is not in the shareable layout table (linear, 16x16 "
             "u-interleaved, AFBC 0x51)";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_PLANES:
      return "template format has several planes; a GL import is a "
             "single-plane image";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_NOT_SUPPORTED:
      return "the screen cannot create the template format for this target, "
             "samples and bind flags";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_LAYOUT_UNSUPPORTED:
      return "the shared layout function cannot lay out this target, format, "
             "modifier and shape, or the layout built here differs from it";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL:
      return "layout size plus offset is larger than the shared allocation";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_OFFSET_UNSUPPORTED:
      return "offset is only supported on a single-level 2D image with an "
             "explicit stride";
   case PAN_RESOURCE_EXT_MEM_WIN32_GL_MIP_LEVELS_UNKNOWN:
      return "a layered texture does not report all its mip levels and the "
             "allocation is larger than its single-level layout";
   case PAN_RESOURCE_EXT_MEM_WIN32_DESC_STRIDE_MISMATCH:
      return "handle stride differs from the pitch of the surface description";
   case PAN_RESOURCE_EXT_MEM_WIN32_DESC_OFFSET_UNSUPPORTED:
      return "handle offset is not 0 on an allocation with a surface "
             "description";
   case PAN_RESOURCE_EXT_MEM_WIN32_DESC_MODIFIER_MISMATCH:
      return "handle modifier differs from the linear modifier of the surface "
             "description";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC:
      return "the resource private data has no description block exported by "
             "this driver";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_RESOURCE:
      return "the exported description block has no resource description";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_NOT_EXPORT:
      return "the description block has no VK_EXPORT bit, so the resource was "
             "not exported by this driver";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_DESC_INVALID:
      return "the exported description block did not pass the field-by-field "
             "check";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_RESOURCE_UNSUPPORTED:
      return "the exported resource is neither a buffer nor a 2D texture";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_UNSUPPORTED:
      return "the layout class is not linear, 16x16 u-interleaved or AFBC 0x51 "
             "(a D3D12 rebuild layout and a two-plane video layout are not "
             "imported here)";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_MISMATCH:
      return "the layout built here differs from the layout the description "
             "block records";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_PLANE_UNSUPPORTED:
      return "the exported layout has two planes; this import path takes "
             "single-plane images only";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_SAMPLES_UNSUPPORTED:
      return "the exported image has more than one sample";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_TARGET_MISMATCH:
      return "the template target differs from the exported resource type";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_SHAPE_MISMATCH:
      return "the template mip levels, layers or samples differ from the "
             "exported resource";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_EXTENT_MISMATCH:
      return "the template width and height differ from the exported resource";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_FORMAT_MISMATCH:
      return "the template format block geometry differs from the format of "
             "the exported resource";
   case PAN_RESOURCE_EXT_MEM_WIN32_VK_SIZE_TOO_SMALL:
      return "the template needs more bytes than the exported description "
             "block records";
   default:
      return "unknown";
   }
}

/* 句柄类型转文字：日志里写名字，不写裸数 */
static inline const char *
pan_resource_ext_mem_win32_handle_type_name(uint32_t handle_type)
{
   switch (handle_type) {
   case 0: /* WINSYS_HANDLE_TYPE_SHARED */
      return "SHARED";
   case 1: /* WINSYS_HANDLE_TYPE_KMS */
      return "KMS";
   case PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_WIN32:
      return "WIN32_HANDLE";
   case 3: /* WINSYS_HANDLE_TYPE_SHMID */
      return "SHMID";
   case 4: /* WINSYS_HANDLE_TYPE_D3D12_RES */
      return "D3D12_RES";
   case 5: /* WINSYS_HANDLE_TYPE_WIN32_NAME / UNBACKED */
      return "WIN32_NAME";
   case 6: /* WINSYS_HANDLE_TYPE_WDDM_ALLOCATION */
      return "WDDM_ALLOCATION";
   default:
      return "unknown handle type";
   }
}

/* 资源目标转文字：日志里写名字。NV12 只按平面导入二维纹理，别的目标按拒绝处理 */
static inline const char *
pan_resource_ext_mem_win32_target_name(uint32_t target)
{
   switch (target) {
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_BUFFER:
      return "BUFFER";
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D:
      return "TEXTURE_2D";
   default:
      return "other target";
   }
}

/* 没有表面描述的目标转文字：这一支收的目标多，日志里逐个写名字 */
static inline const char *
pan_resource_ext_mem_win32_gl_target_name(uint32_t target)
{
   switch (target) {
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_BUFFER:
      return "BUFFER";
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D:
      return "TEXTURE_2D";
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_RECT:
      return "TEXTURE_RECT";
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D_ARRAY:
      return "TEXTURE_2D_ARRAY";
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_3D:
      return "TEXTURE_3D";
   case PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_CUBE:
      return "TEXTURE_CUBE";
   default:
      return "other target";
   }
}

/* ---- 拒绝时的原因行 ------------------------------------------------------
 *
 * 实现在 pan_resource_wddm.c（要一把锁与计数）。一个结构传全部相关取值，不适用的项
 * 为 0；同一个原因第一次写全，之后只计数。
 */
struct pan_resource_ext_mem_win32_reject {
   const char *object;      /* 谁拒绝的，例如 "resource_from_handle" */
   uint64_t handle;         /* winsys_handle.handle 原值；0 = 空句柄 */
   uint32_t handle_type;    /* winsys_handle.type 原值 */
   uint32_t plane;          /* winsys_handle.plane 原值 */
   uint32_t dxgi_format;    /* 导入侧的 DXGI_FORMAT；与格式无关时为 0 */
   uint32_t pipe_format;    /* 模板的 pipe 格式；与格式无关时为 0 */
   uint32_t target;         /* 模板的 pipe_texture_target 原值 */
   uint32_t width;          /* 模板（应用给的）宽 */
   uint32_t height;         /* 模板（应用给的）高 */
   uint32_t imported_width; /* 导入侧表面描述的宽；与宽高无关时为 0 */
   uint32_t imported_height;
   uint32_t pitch;   /* 导入侧表面描述的行距，字节；0 = 不适用 */
   /* 句柄给出的布局。设置描述路径上的一致性核对用，日志逐项写出原值，不把
    * DRM_FORMAT_MOD_INVALID 换成线性，调用方才能看到自己传的是什么。 */
   uint32_t handle_stride;
   uint64_t handle_offset;
   uint64_t handle_modifier;
   uint64_t surface_modifier; /* 表面描述的修饰符；与修饰符无关时为 0 */
   uint64_t wanted;  /* 对象要的字节数 */
   uint64_t shared;  /* 共享分配的请求字节数 */
   enum pan_resource_ext_mem_win32_status status;
};

void pan_resource_ext_mem_win32_log_reject(
   const struct pan_resource_ext_mem_win32_reject *reject);

/* ---- 没有表面描述时的原因行 ----------------------------------------------
 *
 * 这一支的取值比上面多：修饰符、深与层数、级数、偏移，所以单列一个结构与一行
 * 日志。实现在 pan_resource_wddm.c，同一个原因第一次写全、之后每 1000 次补一行计数。
 */
struct pan_resource_ext_mem_win32_gl_reject {
   const char *object;  /* 谁拒绝的，例如 "resource_from_handle" */
   uint64_t handle;     /* winsys_handle.handle 原值 */
   uint64_t modifier;   /* winsys_handle.modifier 原值；不在这里把 INVALID 换成
                         * 线性，日志写调用方给的值 */
   uint32_t target;     /* 模板的 pipe_texture_target 原值 */
   uint32_t pipe_format; /* 模板的 pipe 格式 */
   uint32_t width;      /* 模板宽 */
   uint32_t height;     /* 模板高 */
   uint32_t depth;      /* 模板深（三维为层数，其余为 1） */
   uint32_t array_size; /* 模板的层数 */
   uint32_t mip_levels; /* 模板的级数（last_level + 1） */
   uint32_t nr_samples; /* 模板的采样数 */
   uint32_t pitch;      /* winsys_handle.stride 原值 */
   uint64_t offset;     /* winsys_handle.offset 原值 */
   uint64_t wanted;     /* 布局总长（比对失败时是它；算不出布局时为 0） */
   uint64_t shared;     /* 已打开的分配字节数 */
   enum pan_resource_ext_mem_win32_status status;
};

void pan_resource_ext_mem_win32_log_reject_gl(
   const struct pan_resource_ext_mem_win32_gl_reject *reject);

/* ---- 头部无效、描述块带 VK_EXPORT 时的原因行 ------------------------------
 *
 * 这一支的取值与前两支都不同：描述块记的资源（格式、宽高、层数、级数、采样数、
 * 布局类别、修饰符、行距、层距、总长）与模板都要写，描述块核不过时另写它交回的
 * 字段名、原值与原因短语。实现在 pan_resource_wddm.c，同一个原因第一次写全、之后每
 * 1000 次补一行计数（与上面两支同口径）。
 */
struct pan_resource_ext_mem_win32_vk_reject {
   const char *object;  /* 谁拒绝的，例如 "resource_from_handle" */
   uint64_t handle;     /* winsys_handle.handle 原值 */
   uint32_t handle_type; /* winsys_handle.type 原值 */
   /* 模板一侧 */
   uint32_t target;
   uint32_t pipe_format;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
   uint32_t array_size;
   uint32_t mip_levels;
   uint32_t nr_samples;
   /* 描述块一侧 */
   uint32_t dxgi_format;
   uint32_t desc_width;
   uint32_t desc_height;
   uint32_t desc_layers;
   uint32_t desc_mip_levels;
   uint32_t desc_sample_count;
   uint32_t layout_class;
   uint64_t modifier;
   uint64_t row_pitch;
   uint64_t slice_pitch;
   uint64_t offset;
   uint64_t wanted;  /* 布局总长（描述块记的）；缓冲为 0 */
   uint64_t buffer_byte_size; /* 描述块记的缓冲字节数；图像为 0 */
   uint64_t shared;  /* 已打开的分配字节数 */
   /* 描述块核不过时的第一处不合格：字段名、原值与英文原因短语 */
   const char *field;
   uint64_t value;
   const char *reason;
   enum pan_resource_ext_mem_win32_status status;
};

void pan_resource_ext_mem_win32_log_reject_vk(
   const struct pan_resource_ext_mem_win32_vk_reject *reject);

#endif /* PAN_RESOURCE_EXT_MEM_WIN32_H */
