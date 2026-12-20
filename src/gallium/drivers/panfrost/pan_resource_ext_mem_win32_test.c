/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 按共享句柄导入 D3D 共享分配的判定，主机单测。
 *
 * 主机上建不了 panfrost 屏（要 WDDM 设备与分配），所以这里只传入纯判定函数，
 * 输入用真常量与开发板的真实数字：
 *   - winsys_handle 的类型值逐个输入，只有 WINSYS_HANDLE_TYPE_WIN32_HANDLE 与
 *     WINSYS_HANDLE_TYPE_SHARED 被接受；本文件的常量与 frontend/winsys_handle.h
 *     逐值比对，头文件改了这个测试先失败。
 *   - 全局共享句柄是 32 位的 D3DKMT_HANDLE：0 与高 32 位不为 0 各拒绝一次。
 *   - 句柄为空：类型是 NT 句柄而 handle 为 0 时原因是"句柄为空"，不是"不是 NT
 *     句柄"。
 *   - 资源目标与层数：PIPE_BUFFER、PIPE_TEXTURE_2D 通过；三维、立方体、数组、
 *     多 mip、多重采样各拒绝一组。
 *   - 格式表：表内 8 种通过，表外（DXGI 0、2、45、103）拒绝；NV12 只在平面导入
 *     一支收。
 *   - 行距：64 的倍数通过；不是 64 的倍数、0、装不下一行像素各拒绝一组。
 *   - 大小：按页比。开发板 1920×1061 那一例的原值（请求 8148480 字节、取整后
 *     8151040 字节、行距 7680）要通过；多 1 字节、多 1 页、1920×1080 装进
 *     1920×1061 都要拒绝。缓冲一侧同样按页比。
 *   - NV12 的平面：320×240 设解码位的表面按开发板实测排（行距 512、色度偏移
 *     131,072、分配 196,608，色度平面末端正好等于分配）；离屏表面的同尺寸
 *     （184,320）；64×64、1920×1080 两种用途、66×34 与期望值脚本逐项相同。
 *     平面 2、线性格式上的平面 1、模板格式不符、宽高不符、分配少 1 字节、奇数
 *     宽高各拒绝一组。
 *
 *   - 头部无效、描述块带 VK_EXPORT（A6.11，PanVK 导出的分配）：按描述块还原缓冲
 *     （5 GiB，32 位的 width 装不下）与二维图像（线性 256×256、16×16 交错
 *     100×100、AFBC 0x51 64×64、4 层 3 级的多层多 mip），逐项核对资源类型、格式、
 *     宽高、层数、级数、采样数、修饰符、布局类别、行距、层距、起点与布局总长；表外
 *     布局类别（类别 4）、表外修饰符、两平面视频、三维纹理、多采样、缺 VK_EXPORT
 *     位各拒一组，并核对原因行交回的字段名与取值。没有描述块的 56 字节头部、全 0
 *     的私有数据与空指针回 VK_NO_DESC（不是拒绝，调用方走 OpenGL 一路）。
 *
 * 私有数据用 kmod 的 pan_wddm_shared_priv_pack 与 struct pan_wddm_shared_desc 打包，
 * 布局各项由两个前端共用的 pan_wddm_shared_layout 算出（与 PanVK 导出同一口径）。
 *
 * 开发板取值的来源：
 * （Vulkan 驱动导入同一张 D3D11 共享纹理时的日志；kmod 的打开与核对与这里同一套）。
 * NV12 的取值见 rk3588gpu-win/docs/d3d9/resources/alloc/README.md 的"开发板实测"一节。
 * 文档：CMP-FEAT-D3D11
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 只在单测里引 gallium 的头，用来核对纯函数里的常量；判定函数本身不带它们 */
#include "drm-uapi/drm_fourcc.h"
#include "frontend/winsys_handle.h"
#include "pipe/p_defines.h"
#include "util/format/u_format.h"

#include "lib/pan_wddm_shared_layout.h"

#include "pan_resource_ext_mem_win32.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 本文件的常量必须与 winsys_handle.h、p_defines.h 一致：不一致说明抄错了 */
static void
test_constants(void)
{
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_WIN32 ==
            WINSYS_HANDLE_TYPE_WIN32_HANDLE,
         "WIN32_HANDLE %u != winsys_handle.h 的 %u",
         PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_WIN32,
         WINSYS_HANDLE_TYPE_WIN32_HANDLE);
   /* 两个编号相同：Windows 上 WINSYS_HANDLE_TYPE_WIN32_HANDLE 就是 FD 那一格 */
   CHECK(WINSYS_HANDLE_TYPE_WIN32_HANDLE == WINSYS_HANDLE_TYPE_FD,
         "WIN32_HANDLE and FD must share the value");
   /* Windows 上的全局共享句柄：winsys_handle.h 的原值 0 */
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_SHARED == WINSYS_HANDLE_TYPE_SHARED,
         "SHARED %u != winsys_handle.h 的 %u",
         PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_SHARED, WINSYS_HANDLE_TYPE_SHARED);

   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_TARGET_BUFFER == PIPE_BUFFER,
         "TARGET_BUFFER %u != PIPE_BUFFER %u",
         PAN_RESOURCE_EXT_MEM_WIN32_TARGET_BUFFER, (unsigned)PIPE_BUFFER);
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D == PIPE_TEXTURE_2D,
         "TARGET_TEXTURE_2D %u != PIPE_TEXTURE_2D %u",
         PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D,
         (unsigned)PIPE_TEXTURE_2D);
   /* 没有表面描述的 GL 一路另收的四个目标，取值同样照 p_defines.h */
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_3D == PIPE_TEXTURE_3D,
         "TARGET_TEXTURE_3D %u != PIPE_TEXTURE_3D %u",
         PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_3D, (unsigned)PIPE_TEXTURE_3D);
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_CUBE == PIPE_TEXTURE_CUBE,
         "TARGET_TEXTURE_CUBE %u != PIPE_TEXTURE_CUBE %u",
         PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_CUBE,
         (unsigned)PIPE_TEXTURE_CUBE);
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_RECT == PIPE_TEXTURE_RECT,
         "TARGET_TEXTURE_RECT %u != PIPE_TEXTURE_RECT %u",
         PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_RECT,
         (unsigned)PIPE_TEXTURE_RECT);
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D_ARRAY ==
            PIPE_TEXTURE_2D_ARRAY,
         "TARGET_TEXTURE_2D_ARRAY %u != PIPE_TEXTURE_2D_ARRAY %u",
         PAN_RESOURCE_EXT_MEM_WIN32_TARGET_TEXTURE_2D_ARRAY,
         (unsigned)PIPE_TEXTURE_2D_ARRAY);

   /* 修饰符：与 drm_fourcc.h 的原值逐个比对 */
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_MOD_LINEAR == DRM_FORMAT_MOD_LINEAR,
         "linear modifier 0x%016" PRIx64 " != drm_fourcc.h 的 0x%016" PRIx64,
         PAN_RESOURCE_EXT_MEM_WIN32_MOD_LINEAR,
         (uint64_t)DRM_FORMAT_MOD_LINEAR);
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_MOD_INVALID == DRM_FORMAT_MOD_INVALID,
         "invalid modifier 0x%016" PRIx64 " != drm_fourcc.h 的 0x%016" PRIx64,
         PAN_RESOURCE_EXT_MEM_WIN32_MOD_INVALID,
         (uint64_t)DRM_FORMAT_MOD_INVALID);
   /* 16x16 交错与 AFBC 0x51 是本项目 kmod 的可共享布局表里的值：ARM 的厂商号
    * 0x08 在第 56～63 位，类别在第 52～55 位。drm_fourcc.h 的
    * DRM_FORMAT_MOD_ARM_CODE 拼这两段，直接用它核对。 */
   CHECK(((uint64_t)DRM_FORMAT_MOD_VENDOR_ARM << 56) == 0x0800000000000000ull,
         "ARM vendor bits moved");
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_MOD_U_INTERLEAVED ==
            (uint64_t)DRM_FORMAT_MOD_ARM_CODE(DRM_FORMAT_MOD_ARM_TYPE_MISC,
                                              1ULL),
         "u-interleaved modifier 0x%016" PRIx64,
         PAN_RESOURCE_EXT_MEM_WIN32_MOD_U_INTERLEAVED);
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_MOD_AFBC_0X51 ==
            (uint64_t)DRM_FORMAT_MOD_ARM_CODE(DRM_FORMAT_MOD_ARM_TYPE_AFBC,
                                              0x51ULL),
         "AFBC modifier 0x%016" PRIx64,
         PAN_RESOURCE_EXT_MEM_WIN32_MOD_AFBC_0X51);

   /* 解码位：UmdPolicy.h 的 DDI_BIND_DECODER（0x00000200）、D3D9VideoState.h 的
    * BIND_DECODER（0x00000200）与 D3D11_DDI_BIND_DECODER 同值。d3d10umd 的头是
    * C++ 命名空间写法，C 单测不能包含，这里按源码取值写死并核对。 */
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER == 0x00000200u,
         "BIND_DECODER 0x%x != DDI_BIND_DECODER 0x00000200",
         PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER);
   /* DXGI_FORMAT_NV12 的原值 [SDK: shared/dxgiformat.h] */
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12 == 103u,
         "DXGI NV12 is %u, expected 103", PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12);

   /* 平面的 pipe 格式与 util/format 的枚举逐个比对 */
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8_UNORM ==
            (uint32_t)PIPE_FORMAT_R8_UNORM,
         "R8_UNORM %u != PIPE_FORMAT_R8_UNORM %u",
         PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8_UNORM,
         (unsigned)PIPE_FORMAT_R8_UNORM);
   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8G8_UNORM ==
            (uint32_t)PIPE_FORMAT_R8G8_UNORM,
         "R8G8_UNORM %u != PIPE_FORMAT_R8G8_UNORM %u",
         PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8G8_UNORM,
         (unsigned)PIPE_FORMAT_R8G8_UNORM);

   /* 格式表：DXGI 取值照 dxgiformat.h 的原值，每像素字节数照 DXGI 的定义 */
   const struct {
      uint32_t dxgi, bpp;
   } table[] = {
      { 87, 4 }, { 91, 4 }, { 28, 4 }, { 29, 4 },
      { 24, 4 }, { 10, 8 }, { 85, 2 }, { 86, 2 },
   };

   for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      const struct pan_resource_ext_mem_win32_format *fmt =
         pan_resource_ext_mem_win32_format_from_dxgi(table[i].dxgi);

      CHECK(fmt != NULL, "DXGI_FORMAT %u missing from the table", table[i].dxgi);
      if (fmt)
         CHECK(fmt->bpp == table[i].bpp, "DXGI_FORMAT %u bpp %u, expected %u",
               table[i].dxgi, fmt->bpp, table[i].bpp);
   }

   uint32_t count = 0;
   pan_resource_ext_mem_win32_formats(&count);
   CHECK(count == sizeof(table) / sizeof(table[0]), "table has %u entries", count);
   /* NV12 不进 8 种线性格式表：整张表面不能当一张线性图像导入 */
   CHECK(pan_resource_ext_mem_win32_format_from_dxgi(
            PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12) == NULL,
         "NV12 must not be in the linear table");
}

/* winsys_handle 的每个类型都传入一遍：NT 句柄与 Windows 上的全局共享句柄被接受，
 * 其余拒绝（WDDM 分配句柄由 resource_from_handle 另走一支，不走这份判定） */
static void
test_handle_types(void)
{
   const struct {
      uint32_t type;
      const char *name;
      bool accepted;
   } cases[] = {
      { WINSYS_HANDLE_TYPE_SHARED, "SHARED", true },
      { WINSYS_HANDLE_TYPE_KMS, "KMS", false },
      { WINSYS_HANDLE_TYPE_WIN32_HANDLE, "WIN32_HANDLE", true },
      { WINSYS_HANDLE_TYPE_SHMID, "SHMID", false },
      { WINSYS_HANDLE_TYPE_D3D12_RES, "D3D12_RES", false },
      { WINSYS_HANDLE_TYPE_WIN32_NAME, "WIN32_NAME", false },
#ifdef _WIN32
      /* d3d10umd 那条路的分配句柄：同设备内用，不能跨进程 */
      { WINSYS_HANDLE_TYPE_WDDM_ALLOCATION, "WDDM_ALLOCATION", false },
#endif
      { 7, "out of range", false },
      { 0x40000000u, "bit 30", false },
      { 0xffffffffu, "all bits", false },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const enum pan_resource_ext_mem_win32_status st =
         pan_resource_ext_mem_win32_check_handle_type(cases[i].type);

      if (cases[i].accepted)
         CHECK(st == PAN_RESOURCE_EXT_MEM_WIN32_OK, "%s should be accepted, got %s",
               cases[i].name, pan_resource_ext_mem_win32_status_name(st));
      else
         CHECK(st == PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
               "%s should be rejected, got %s", cases[i].name,
               pan_resource_ext_mem_win32_status_name(st));
   }

   CHECK(strcmp(pan_resource_ext_mem_win32_handle_type_name(
                   WINSYS_HANDLE_TYPE_WIN32_HANDLE),
                "WIN32_HANDLE") == 0,
         "WIN32_HANDLE name is %s",
         pan_resource_ext_mem_win32_handle_type_name(
            WINSYS_HANDLE_TYPE_WIN32_HANDLE));
   CHECK(strcmp(pan_resource_ext_mem_win32_handle_type_name(
                   WINSYS_HANDLE_TYPE_SHARED),
                "SHARED") == 0,
         "SHARED name is %s",
         pan_resource_ext_mem_win32_handle_type_name(WINSYS_HANDLE_TYPE_SHARED));
   CHECK(strstr(pan_resource_ext_mem_win32_handle_type_name(0x40000000u),
                "unknown") != NULL,
         "unknown handle type has no name");
}

/* 全局共享句柄是 32 位的 D3DKMT_HANDLE：0 与高 32 位不为 0 各拒绝一次，32 位内的
 * 非零值放行。开发板 D3D10 MISC_SHARED 与 D3D9Ex pSharedHandle 给出的都是这种形状。 */
static void
test_global_handle(void)
{
   CHECK(pan_resource_ext_mem_win32_check_global_handle(0) ==
            PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_NULL,
         "null global handle should be rejected as null");
   CHECK(pan_resource_ext_mem_win32_check_global_handle(0x2a4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a 32-bit global handle should pass");
   CHECK(pan_resource_ext_mem_win32_check_global_handle(0xffffffffu) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "the highest 32-bit handle should pass");
   CHECK(pan_resource_ext_mem_win32_check_global_handle(0x100000000ull) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GLOBAL_HANDLE_TOO_WIDE,
         "a handle with bit 32 set must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_global_handle(0x1ffffffffull) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GLOBAL_HANDLE_TOO_WIDE,
         "a 33-bit handle must be rejected");
   CHECK(strcmp(pan_resource_ext_mem_win32_status_name(
                   PAN_RESOURCE_EXT_MEM_WIN32_GLOBAL_HANDLE_TOO_WIDE),
                "unknown") != 0,
         "the too-wide reason has no text");
}

/* 只有缓冲与单 mip 单 array 无多重采样的二维纹理能导入 */
static void
test_target_and_layers(void)
{
   CHECK(pan_resource_ext_mem_win32_check_target(PIPE_BUFFER) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "PIPE_BUFFER should be accepted");
   CHECK(pan_resource_ext_mem_win32_check_target(PIPE_TEXTURE_2D) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "PIPE_TEXTURE_2D should be accepted");

   const struct {
      uint32_t target;
      const char *name;
   } rejected_targets[] = {
      { PIPE_TEXTURE_1D, "PIPE_TEXTURE_1D" },
      { PIPE_TEXTURE_3D, "PIPE_TEXTURE_3D" },
      { PIPE_TEXTURE_CUBE, "PIPE_TEXTURE_CUBE" },
      { PIPE_TEXTURE_RECT, "PIPE_TEXTURE_RECT" },
      { PIPE_TEXTURE_1D_ARRAY, "PIPE_TEXTURE_1D_ARRAY" },
      { PIPE_TEXTURE_2D_ARRAY, "PIPE_TEXTURE_2D_ARRAY" },
      { PIPE_TEXTURE_CUBE_ARRAY, "PIPE_TEXTURE_CUBE_ARRAY" },
      { 999, "out of range" },
   };

   for (unsigned i = 0;
        i < sizeof(rejected_targets) / sizeof(rejected_targets[0]); i++)
      CHECK(pan_resource_ext_mem_win32_check_target(rejected_targets[i].target) ==
               PAN_RESOURCE_EXT_MEM_WIN32_TARGET_UNSUPPORTED,
            "%s should be rejected", rejected_targets[i].name);

   /* 单 mip、单 array、无多重采样、单层 */
   CHECK(pan_resource_ext_mem_win32_check_layers(0, 1, 0, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "buffer shape should be accepted");
   CHECK(pan_resource_ext_mem_win32_check_layers(0, 1, 1, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "single-sample 2D shape should be accepted");
   /* 多 mip、多 array、多重采样、多层各拒绝一次 */
   CHECK(pan_resource_ext_mem_win32_check_layers(1, 1, 0, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_LAYERS_UNSUPPORTED,
         "two mip levels must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_layers(0, 2, 0, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_LAYERS_UNSUPPORTED,
         "two array layers must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_layers(0, 1, 4, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_LAYERS_UNSUPPORTED,
         "4x MSAA must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_layers(0, 1, 0, 2) ==
            PAN_RESOURCE_EXT_MEM_WIN32_LAYERS_UNSUPPORTED,
         "two slices must be rejected");
}

/* 格式：表内的通过，表外的按格式拒绝 */
static void
test_formats(void)
{
   /* 导入侧按 DXGI 判：0（UNKNOWN）、2（R32G32B32A32_FLOAT）、45（D24S8）、
    * 103（NV12）都不在线性表里 */
   const uint32_t rejected_dxgi[] = { 0, 2, 45, 103 };

   for (unsigned i = 0; i < sizeof(rejected_dxgi) / sizeof(rejected_dxgi[0]); i++) {
      CHECK(pan_resource_ext_mem_win32_format_from_dxgi(rejected_dxgi[i]) == NULL,
            "DXGI_FORMAT %u should not be in the linear table",
            rejected_dxgi[i]);
      CHECK(pan_resource_ext_mem_win32_check_texture(rejected_dxgi[i], 1920,
                                                      7680) ==
               PAN_RESOURCE_EXT_MEM_WIN32_FORMAT_UNSUPPORTED,
            "DXGI_FORMAT %u should be rejected as a format", rejected_dxgi[i]);
   }

   /* 表内 8 种：1920 宽、行距 7680 都通过 */
   const uint32_t accepted_dxgi[] = { 87, 91, 28, 29, 24, 85, 86 };
   for (unsigned i = 0; i < sizeof(accepted_dxgi) / sizeof(accepted_dxgi[0]); i++)
      CHECK(pan_resource_ext_mem_win32_check_texture(accepted_dxgi[i], 1920,
                                                      7680) ==
               PAN_RESOURCE_EXT_MEM_WIN32_OK,
            "DXGI_FORMAT %u with pitch 7680 should pass", accepted_dxgi[i]);
   /* 16 位浮点每像素 8 字节：1920 × 8 = 15360，行距 7680 装不下 */
   CHECK(pan_resource_ext_mem_win32_check_texture(10, 1920, 7680) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL,
         "R16G16B16A16_FLOAT needs 15360 bytes per row");
}

/* 行距：64 的倍数通过；不是 64 的倍数、0、装不下一行像素各一组 */
static void
test_pitch(void)
{
   /* 1920 宽的 BGRA8：一行 7680 字节，正好 120 × 64。开发板的行距就是这个值
 */
   CHECK(pan_resource_ext_mem_win32_check_pitch(7680, 1920, 4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "7680 should be accepted for 1920x4");
   /* D3D 建侧按 256 字节对齐，7680 向上对齐到 7936 也要通过 */
   CHECK(pan_resource_ext_mem_win32_check_pitch(7936, 1920, 4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "7936 (256-aligned) should be accepted");
   CHECK(pan_resource_ext_mem_win32_check_pitch(64, 16, 4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "64 should be accepted for 16 pixels of BGRA8");

   CHECK(pan_resource_ext_mem_win32_check_pitch(7681, 1920, 4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
         "7681 is not a multiple of 64");
   CHECK(pan_resource_ext_mem_win32_check_pitch(1008, 250, 4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
         "1008 is not a multiple of 64");
   CHECK(pan_resource_ext_mem_win32_check_pitch(0, 1920, 4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
         "pitch 0 must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_pitch(7616, 1920, 4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL,
         "7616 is too small for 1920 pixels of BGRA8");
   CHECK(pan_resource_ext_mem_win32_check_pitch(64, 32, 4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL,
         "64 is too small for 32 pixels of BGRA8");
}

/* 宽高要与导入侧表面描述一致 */
static void
test_extent(void)
{
   CHECK(pan_resource_ext_mem_win32_check_extent(1920, 1061, 1920, 1061) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "same extent should pass");
   CHECK(pan_resource_ext_mem_win32_check_extent(1920, 1080, 1920, 1061) ==
            PAN_RESOURCE_EXT_MEM_WIN32_EXTENT_MISMATCH,
         "height 1080 against an imported 1061 must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_extent(256, 256, 1920, 1061) ==
            PAN_RESOURCE_EXT_MEM_WIN32_EXTENT_MISMATCH,
         "256x256 against an imported 1920x1061 must be rejected");
}

/* 大小按页比：对象大小与请求字节数在同一页内算装得下 */
static void
test_size(void)
{
   /* 开发板原值：D3D11 建的共享纹理 1920×1061，行距 7680，私有数据里的请求字节数
    * 8148480，KMD 按页取整后 8151040（0x7C6000）
 */
   const uint64_t board_shared = 8148480;
   const uint64_t board_pitch = 7680;
   const uint32_t board_width = 1920;
   const uint32_t board_height = 1061;

   CHECK(board_shared == board_pitch * board_height,
         "board shared size %" PRIu64, board_shared);
   CHECK(pan_resource_ext_mem_win32_shared_capacity(board_shared) == 8151040,
         "capacity of %" PRIu64 " is %" PRIu64, board_shared,
         pan_resource_ext_mem_win32_shared_capacity(board_shared));

   /* 二维纹理：先过格式与行距，再比大小 */
   CHECK(pan_resource_ext_mem_win32_check_texture(87, board_width, board_pitch) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "board texture should pass the format and pitch checks");
   CHECK(pan_resource_ext_mem_win32_check_size(board_pitch * board_height,
                                                board_shared) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "pitch x height should fit the board allocation");

   /* 缓冲：对象大小就是资源宽度。取整后的 8151040 装得下，多 1 字节跨页就拒绝 */
   CHECK(pan_resource_ext_mem_win32_check_size(8151040, board_shared) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "8151040 bytes should fit the board allocation");
   CHECK(pan_resource_ext_mem_win32_check_size(8148480, board_shared) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "the requested byte count should fit its own allocation");
   CHECK(pan_resource_ext_mem_win32_check_size(8151041, board_shared) ==
            PAN_RESOURCE_EXT_MEM_WIN32_SIZE_TOO_SMALL,
         "one byte past the last page must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_size(8151040 + 4096, board_shared) ==
            PAN_RESOURCE_EXT_MEM_WIN32_SIZE_TOO_SMALL,
         "one page past the allocation must be rejected");
   /* 不取整的比法正是开发板那次拒绝：8151040 > 8148480 */
   CHECK(8151040 > board_shared,
         "the board rejection needs the un-rounded comparison");

   /* 别的纹理导进来：1920×1080 装进 1920×1061 的分配够，反过来不够 */
   CHECK(pan_resource_ext_mem_win32_check_size(board_pitch * board_height,
                                                7680ull * 1080) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "1920x1061 fits a 1920x1080 allocation");
   CHECK(pan_resource_ext_mem_win32_check_size(7680ull * 1080, board_shared) ==
            PAN_RESOURCE_EXT_MEM_WIN32_SIZE_TOO_SMALL,
         "1920x1080 must not fit the 1920x1061 allocation");

   /* 开发板原值：vkinterop 的 256×256，请求字节数本来就是整页
 */
   CHECK(pan_resource_ext_mem_win32_check_size(256 * 4 * 256, 262144) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "256x256 should fit 262144 bytes");

   /* 缓冲的常见大小：整页、比整页多 1 字节、比分配小 */
   CHECK(pan_resource_ext_mem_win32_check_size(4096, 4096) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "4096 bytes fit 4096");
   CHECK(pan_resource_ext_mem_win32_check_size(4097, 4096) ==
            PAN_RESOURCE_EXT_MEM_WIN32_SIZE_TOO_SMALL,
         "4097 bytes do not fit 4096");
   CHECK(pan_resource_ext_mem_win32_check_size(1024, 4096) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "1024 bytes fit 4096");

   /* 取整的边界：0、1、正好一页、一页加 1 */
   CHECK(pan_resource_ext_mem_win32_shared_capacity(0) == 0, "capacity of 0");
   CHECK(pan_resource_ext_mem_win32_shared_capacity(1) == 4096, "capacity of 1");
   CHECK(pan_resource_ext_mem_win32_shared_capacity(4096) == 4096,
         "capacity of 4096");
   CHECK(pan_resource_ext_mem_win32_shared_capacity(4097) == 8192,
         "capacity of 4097");
   CHECK(pan_resource_ext_mem_win32_check_size(0, 0) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "0 bytes fit 0 bytes");
   CHECK(pan_resource_ext_mem_win32_check_size(1, 0) ==
            PAN_RESOURCE_EXT_MEM_WIN32_SIZE_TOO_SMALL,
         "1 byte does not fit an empty allocation");

   /* 被拒的每一类都有一句原因文字，日志里不写 "unknown" */
   const enum pan_resource_ext_mem_win32_status rejected[] = {
      PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_TARGET_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_LAYERS_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_FORMAT_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
      PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL,
      PAN_RESOURCE_EXT_MEM_WIN32_EXTENT_MISMATCH,
      PAN_RESOURCE_EXT_MEM_WIN32_SIZE_TOO_SMALL,
      PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_NULL,
   };

   for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++)
      CHECK(strcmp(pan_resource_ext_mem_win32_status_name(rejected[i]),
                   "unknown") != 0,
            "status %d has no reason text", (int)rejected[i]);
}

/* NV12 的平面规则。期望值取自 rk3588gpu-win/docs/d3d9/resources/alloc/design.md 的"视频格式资源"
 * （同一组规则）：
 *   行距 = align(宽, 256)；对齐高度 = 带解码位时 align(高, 64)，否则高；
 *   色度起点 = 行距 × 对齐高度；层大小 = 色度起点 + 行距 × 对齐高度 ÷ 2，
 *   再按 4096 取整（分配大小）。
 * 320×240 设解码位的一组是开发板实测（行距 512、色度偏移 131,072、分配 196,608），
 * 同尺寸的离屏表面 184,320。 */
static void
test_nv12_planes(void)
{
   const struct {
      uint32_t width, height;
      bool decoder;
      uint32_t pitch;
      uint64_t chroma_offset;
      uint64_t allocation;
   } rows[] = {
      /* 开发板 320×240 的解码表面与离屏表面 */
      { 320, 240, true, 512, 131072, 196608 },
      { 320, 240, false, 512, 122880, 184320 },
      { 64, 64, false, 256, 16384, 24576 },
      { 64, 64, true, 256, 16384, 24576 },
      { 1920, 1080, false, 2048, 2211840, 3317760 },
      { 1920, 1080, true, 2048, 2228224, 3342336 },
      /* 66×34：色度起点 8704，层大小按 4096 取整为 16384 */
      { 66, 34, false, 256, 8704, 16384 },
   };

   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      const uint32_t bind_flags =
         rows[i].decoder ? PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER : 0;
      uint64_t offset_B = 0;
      uint32_t plane_width = 0, plane_height = 0, pipe_format = 0;

      /* 平面 0：亮度，起点 0，宽高等于表面 */
      CHECK(pan_resource_ext_mem_win32_nv12_plane(
               rows[i].width, rows[i].height, rows[i].pitch, bind_flags, 0,
               &offset_B, &plane_width, &plane_height, &pipe_format) ==
               PAN_RESOURCE_EXT_MEM_WIN32_OK,
            "%ux%u pitch %u plane 0 should pass", rows[i].width, rows[i].height,
            rows[i].pitch);
      CHECK(offset_B == 0, "%ux%u plane 0 offset %" PRIu64, rows[i].width,
            rows[i].height, offset_B);
      CHECK(plane_width == rows[i].width && plane_height == rows[i].height,
            "%ux%u plane 0 extent %ux%u", rows[i].width, rows[i].height,
            plane_width, plane_height);
      CHECK(pipe_format == (uint32_t)PIPE_FORMAT_R8_UNORM,
            "%ux%u plane 0 format %u", rows[i].width, rows[i].height, pipe_format);

      /* 平面 1：色度，起点 = 行距 × 对齐高度，半宽半高 */
      CHECK(pan_resource_ext_mem_win32_nv12_plane(
               rows[i].width, rows[i].height, rows[i].pitch, bind_flags, 1,
               &offset_B, &plane_width, &plane_height, &pipe_format) ==
               PAN_RESOURCE_EXT_MEM_WIN32_OK,
            "%ux%u pitch %u plane 1 should pass", rows[i].width, rows[i].height,
            rows[i].pitch);
      CHECK(offset_B == rows[i].chroma_offset,
            "%ux%u decoder=%d chroma offset %" PRIu64 ", expected %" PRIu64,
            rows[i].width, rows[i].height, (int)rows[i].decoder, offset_B,
            rows[i].chroma_offset);
      CHECK(plane_width == rows[i].width / 2 &&
               plane_height == rows[i].height / 2,
            "%ux%u plane 1 extent %ux%u", rows[i].width, rows[i].height,
            plane_width, plane_height);
      CHECK(pipe_format == (uint32_t)PIPE_FORMAT_R8G8_UNORM,
            "%ux%u plane 1 format %u", rows[i].width, rows[i].height, pipe_format);

      /* 平面要到的末端：亮度到色度起点，色度再接行距 × 半高。装进分配 */
      CHECK(pan_resource_ext_mem_win32_nv12_plane_end(
               rows[i].height, rows[i].pitch, bind_flags, 0) ==
               rows[i].chroma_offset,
            "%ux%u luma end", rows[i].width, rows[i].height);
      CHECK(pan_resource_ext_mem_win32_check_plane_size(
               pan_resource_ext_mem_win32_nv12_plane_end(
                  rows[i].height, rows[i].pitch, bind_flags, 1),
               rows[i].allocation) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
            "%ux%u decoder=%d does not fit the %" PRIu64 " byte allocation",
            rows[i].width, rows[i].height, (int)rows[i].decoder,
            rows[i].allocation);
   }

   /* 对齐高度：带解码位时 align(高, 64)，其余位不影响 */
   CHECK(pan_resource_ext_mem_win32_nv12_aligned_height(240, 0) == 240,
         "aligned height of 240 without the decoder bit");
   CHECK(pan_resource_ext_mem_win32_nv12_aligned_height(
            (240), PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER) == 256,
         "aligned height of 240 with the decoder bit");
   CHECK(pan_resource_ext_mem_win32_nv12_aligned_height(
            240, PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER | 0x8u) == 256,
         "the shader-resource bit next to the decoder bit");
   CHECK(pan_resource_ext_mem_win32_nv12_aligned_height(
            1080, PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER) == 1088,
         "aligned height of 1080 with the decoder bit");
   CHECK(pan_resource_ext_mem_win32_nv12_aligned_height(
            64, PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER) == 64,
         "64 is already aligned");
   CHECK(pan_resource_ext_mem_win32_nv12_aligned_height(34, 0) == 34,
         "odd-looking but even height 34 without the decoder bit");

   /* 开发板实测的 320×240 解码表面：色度平面末端正好等于分配，少 1 字节拒绝；
    * 离屏表面同理（184,320）。 */
   CHECK(pan_resource_ext_mem_win32_nv12_plane_end(
            240, 512, PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER, 1) == 196608,
         "board decode surface chroma end");
   CHECK(pan_resource_ext_mem_win32_check_plane_size(196608, 196608) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "196608 bytes fit the board allocation");
   CHECK(pan_resource_ext_mem_win32_check_plane_size(196608, 196607) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PLANE_SIZE_TOO_SMALL,
         "one byte short must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_plane_size(184320, 184320) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "184320 bytes fit the offscreen allocation");
   CHECK(pan_resource_ext_mem_win32_check_plane_size(184320, 184319) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PLANE_SIZE_TOO_SMALL,
         "one byte short of the offscreen allocation must be rejected");
}

/* 格式与平面的搭配，以及各类拒绝各有一个原因 */
static void
test_nv12_rejects(void)
{
   /* NV12 只有平面 0、1 */
   CHECK(pan_resource_ext_mem_win32_check_plane(
            PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12, 0) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "NV12 plane 0 should pass");
   CHECK(pan_resource_ext_mem_win32_check_plane(
            PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "NV12 plane 1 should pass");
   CHECK(pan_resource_ext_mem_win32_check_plane(
            PAN_RESOURCE_EXT_MEM_WIN32_DXGI_NV12, 2) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PLANE_UNSUPPORTED,
         "NV12 plane 2 must be rejected");

   uint64_t offset_B = 0;
   uint32_t plane_width = 0, plane_height = 0, pipe_format = 0;
   CHECK(pan_resource_ext_mem_win32_nv12_plane(320, 240, 512, 0, 2, &offset_B,
                                               &plane_width, &plane_height,
                                               &pipe_format) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PLANE_UNSUPPORTED,
         "nv12_plane must reject plane 2");
   CHECK(pan_resource_ext_mem_win32_nv12_plane(320, 240, 512, 0, 0, &offset_B,
                                               &plane_width, &plane_height,
                                               &pipe_format) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "nv12_plane must accept plane 0");

   /* 8 种线性格式只有平面 0 */
   CHECK(pan_resource_ext_mem_win32_check_plane(87, 0) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "BGRA8 plane 0 should pass");
   CHECK(pan_resource_ext_mem_win32_check_plane(87, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PLANE_ON_NON_NV12,
         "BGRA8 plane 1 must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_plane(10, 3) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PLANE_ON_NON_NV12,
         "R16G16B16A16_FLOAT plane 3 must be rejected");

   /* 模板格式必须是该平面的格式 */
   CHECK(pan_resource_ext_mem_win32_check_plane_format(
            (uint32_t)PIPE_FORMAT_R8_UNORM,
            PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8_UNORM) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "R8_UNORM matches plane 0");
   CHECK(pan_resource_ext_mem_win32_check_plane_format(
            (uint32_t)PIPE_FORMAT_R8G8_UNORM,
            PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8G8_UNORM) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "R8G8_UNORM matches plane 1");
   CHECK(pan_resource_ext_mem_win32_check_plane_format(
            (uint32_t)PIPE_FORMAT_R8G8B8A8_UNORM,
            PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8_UNORM) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PLANE_FORMAT_MISMATCH,
         "RGBA8 is not plane 0");
   CHECK(pan_resource_ext_mem_win32_check_plane_format(
            (uint32_t)PIPE_FORMAT_R8_UNORM,
            PAN_RESOURCE_EXT_MEM_WIN32_PIPE_FORMAT_R8G8_UNORM) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PLANE_FORMAT_MISMATCH,
         "R8_UNORM is not plane 1");

   /* 模板宽高要与平面宽高一致：平面 1 是 160×120，不是表面 320×240 */
   CHECK(pan_resource_ext_mem_win32_check_extent(160, 120, 160, 120) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "plane 1 extent should pass");
   CHECK(pan_resource_ext_mem_win32_check_extent(320, 240, 160, 120) ==
            PAN_RESOURCE_EXT_MEM_WIN32_EXTENT_MISMATCH,
         "the surface extent is not the chroma plane extent");
   CHECK(pan_resource_ext_mem_win32_check_extent(160, 121, 160, 120) ==
            PAN_RESOURCE_EXT_MEM_WIN32_EXTENT_MISMATCH,
         "one row more must be rejected");

   /* 奇数宽高的 NV12 不按平面导（内核也只收偶数宽高） */
   CHECK(pan_resource_ext_mem_win32_nv12_plane(67, 34, 256, 0, 0, &offset_B,
                                               &plane_width, &plane_height,
                                               &pipe_format) ==
            PAN_RESOURCE_EXT_MEM_WIN32_NV12_ODD_EXTENT,
         "odd width must be rejected");
   CHECK(pan_resource_ext_mem_win32_nv12_plane(66, 35, 256, 0, 1, &offset_B,
                                               &plane_width, &plane_height,
                                               &pipe_format) ==
            PAN_RESOURCE_EXT_MEM_WIN32_NV12_ODD_EXTENT,
         "odd height must be rejected");

   /* 行距照表面的 Pitch：不是 64 的倍数、装不下一行像素各一组 */
   CHECK(pan_resource_ext_mem_win32_nv12_plane(320, 240, 500, 0, 0, &offset_B,
                                               &plane_width, &plane_height,
                                               &pipe_format) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
         "500 is not a multiple of 64");
   CHECK(pan_resource_ext_mem_win32_nv12_plane(320, 240, 256, 0, 0, &offset_B,
                                               &plane_width, &plane_height,
                                               &pipe_format) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL,
         "256 bytes cannot hold a 320 byte luma row");

   /* 被拒的每一类都有一句原因文字，日志里不写 "unknown" */
   const enum pan_resource_ext_mem_win32_status rejected[] = {
      PAN_RESOURCE_EXT_MEM_WIN32_PLANE_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_PLANE_ON_NON_NV12,
      PAN_RESOURCE_EXT_MEM_WIN32_PLANE_FORMAT_MISMATCH,
      PAN_RESOURCE_EXT_MEM_WIN32_NV12_TARGET_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_NV12_ODD_EXTENT,
      PAN_RESOURCE_EXT_MEM_WIN32_PLANE_SIZE_TOO_SMALL,
      PAN_RESOURCE_EXT_MEM_WIN32_GLOBAL_HANDLE_TOO_WIDE,
   };

   for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++)
      CHECK(strcmp(pan_resource_ext_mem_win32_status_name(rejected[i]),
                   "unknown") != 0,
            "status %d has no reason text", (int)rejected[i]);
}

/* 句柄为空时的拒绝原因。改前 panfrost_resource_from_handle 在调用点把空句柄记成
 * HANDLE_TYPE_UNSUPPORTED，日志行是 handle_type=WIN32_HANDLE … : handle is not a
 * Win32 NT handle，同一行里类型与原因互相矛盾。编译时加
 * -DPAN_RESOURCE_EXT_MEM_WIN32_TEST_PRE_FIX 换成改前的判定，下面的检查应当失败。 */
#ifdef PAN_RESOURCE_EXT_MEM_WIN32_TEST_PRE_FIX
static enum pan_resource_ext_mem_win32_status
test_check_handle(uint64_t handle)
{
   return handle != 0 ? PAN_RESOURCE_EXT_MEM_WIN32_OK
                      : PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED;
}
#else
#define test_check_handle pan_resource_ext_mem_win32_check_handle
#endif

static void
test_handle_null(void)
{
   const enum pan_resource_ext_mem_win32_status st = test_check_handle(0);

   CHECK(st == PAN_RESOURCE_EXT_MEM_WIN32_HANDLE_NULL,
         "null NT handle: got %s", pan_resource_ext_mem_win32_status_name(st));
   CHECK(strcmp(pan_resource_ext_mem_win32_status_name(st), "handle is null") ==
            0,
         "null NT handle reason is \"%s\"",
         pan_resource_ext_mem_win32_status_name(st));

   /* 非空句柄放行，由随后的打开分配判它是否有效。0x2a4 是 NT 句柄的形状
    * （4 的倍数） */
   CHECK(test_check_handle(0x2a4) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "non-null NT handle rejected");
}

/* 没有表面描述的一路收的目标：缓冲、二维、矩形、二维数组、三维、立方体；
 * 一维、一维数组与立方体数组不收（设计列出的形状里没有它们）。 */
static void
test_gl_targets(void)
{
   const uint32_t accepted[] = {
      PIPE_BUFFER,     PIPE_TEXTURE_2D,       PIPE_TEXTURE_RECT,
      PIPE_TEXTURE_2D_ARRAY, PIPE_TEXTURE_3D, PIPE_TEXTURE_CUBE,
   };

   for (unsigned i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
      CHECK(pan_resource_ext_mem_win32_check_gl_target(accepted[i]) ==
               PAN_RESOURCE_EXT_MEM_WIN32_OK,
            "target %u should be accepted by the layout import", accepted[i]);
   }

   const uint32_t rejected[] = {
      PIPE_TEXTURE_1D, PIPE_TEXTURE_1D_ARRAY, PIPE_TEXTURE_CUBE_ARRAY,
      PIPE_TEXTURE_2D | 0x1000u,
   };

   for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      CHECK(pan_resource_ext_mem_win32_check_gl_target(rejected[i]) ==
               PAN_RESOURCE_EXT_MEM_WIN32_GL_TARGET_UNSUPPORTED,
            "target %u must be rejected", rejected[i]);
   }
}

/* 级数与层数：二维与矩形可以有多级 mip；二维数组、三维、立方体只收一级。 */
static void
test_gl_levels(void)
{
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_2D, 1, 1, 1,
                                                    1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "2D with one mip");
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_2D, 7, 1, 1,
                                                    1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "2D with 7 mips");
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_RECT, 2, 1, 1,
                                                    1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "rectangle with 2 mips");
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_2D_ARRAY, 1, 1,
                                                    4, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "2D array of 4 layers with one mip");
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_3D, 1, 8, 1,
                                                    1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "3D of depth 8 with one mip");
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_CUBE, 1, 1, 6,
                                                    1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "cube with one mip");

   /* 多采样：GL 的渲染缓冲与纹理可以是 4 采样；GL 一路只收单采样，与有表面
    * 描述一路的 check_layers 同一口径。nr_samples 为 0 与 1 都按单采样处理。 */
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_2D, 1, 1, 1,
                                                    4) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GL_SAMPLES_UNSUPPORTED,
         "4x MSAA must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_2D, 1, 1, 1,
                                                    0) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "nr_samples 0 is treated as single-sampled");
   CHECK(strstr(pan_resource_ext_mem_win32_status_name(
                   PAN_RESOURCE_EXT_MEM_WIN32_GL_SAMPLES_UNSUPPORTED),
                "samples") != NULL,
         "the samples reason must name samples");

   /* 单测第 3 条：二维数组 4 层、视图 2 级；三维 2 级 */
   const struct {
      uint32_t target, mips, depth, layers;
   } layered[] = {
      { PIPE_TEXTURE_2D_ARRAY, 2, 1, 4 },
      { PIPE_TEXTURE_3D, 2, 8, 1 },
      { PIPE_TEXTURE_CUBE, 2, 1, 6 },
   };

   for (unsigned i = 0; i < sizeof(layered) / sizeof(layered[0]); i++) {
      const enum pan_resource_ext_mem_win32_status st =
         pan_resource_ext_mem_win32_check_gl_levels(
            layered[i].target, layered[i].mips, layered[i].depth,
            layered[i].layers, 1);

      CHECK(st == PAN_RESOURCE_EXT_MEM_WIN32_GL_LEVELS_UNSUPPORTED,
            "target %u mips %u depth %u layers %u must be rejected",
            layered[i].target, layered[i].mips, layered[i].depth,
            layered[i].layers);
      CHECK(strstr(pan_resource_ext_mem_win32_status_name(st), "single mip") !=
               NULL,
            "reason must name the mip level: %s",
            pan_resource_ext_mem_win32_status_name(st));
   }

   /* 级数或层数为 0：上游没给，按拒绝处理 */
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_2D, 0, 1, 1,
                                                    1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GL_LEVELS_UNSUPPORTED,
         "zero mip levels must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_gl_levels(PIPE_TEXTURE_2D_ARRAY, 1, 1,
                                                    0, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GL_LEVELS_UNSUPPORTED,
         "zero array layers must be rejected");
}

/* 模板格式的两条拒绝各有原因：多平面（NV12 的模板）与屏无法创建。GL 一路只导入
 * 单平面图像，模板是多平面格式时按平面数拒；单平面格式再由屏判能不能建。两条
 * 原因文字不同，日志都带模板格式。 */
static void
test_gl_format_reasons(void)
{
   /* NV12 的模板格式有三个平面（Y、U、V），RGBA8 只有一个 */
   CHECK(util_format_get_num_planes(PIPE_FORMAT_NV12) != 1,
         "NV12 must have several planes");
   CHECK(util_format_get_num_planes(PIPE_FORMAT_R8G8B8A8_UNORM) == 1,
         "RGBA8 must have one plane");

   const char *planes = pan_resource_ext_mem_win32_status_name(
      PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_PLANES);
   const char *not_supported = pan_resource_ext_mem_win32_status_name(
      PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_NOT_SUPPORTED);

   CHECK(strcmp(planes, not_supported) != 0,
         "the two format reasons must differ: %s", planes);
   CHECK(strstr(planes, "several planes") != NULL,
         "the plane reason must say the format has several planes: %s", planes);
   CHECK(strstr(not_supported, "screen cannot create") != NULL,
         "the unsupported reason must say the screen cannot create it: %s",
         not_supported);
}

/* 修饰符：线性、INVALID（按线性）、16x16 交错、AFBC 0x51 收；表外的值拒。 */
static void
test_gl_modifiers(void)
{
   CHECK(pan_resource_ext_mem_win32_check_gl_modifier(
            DRM_FORMAT_MOD_LINEAR) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "linear modifier");
   CHECK(pan_resource_ext_mem_win32_check_gl_modifier(
            DRM_FORMAT_MOD_INVALID) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "invalid modifier is treated as linear");
   CHECK(pan_resource_ext_mem_win32_check_gl_modifier(
            PAN_RESOURCE_EXT_MEM_WIN32_MOD_U_INTERLEAVED) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "u-interleaved modifier");
   CHECK(pan_resource_ext_mem_win32_check_gl_modifier(
            PAN_RESOURCE_EXT_MEM_WIN32_MOD_AFBC_0X51) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "AFBC 0x51 modifier");

   /* 表外：AFBC 的另一个变体（0x11）与一个完全随机的值 */
   const uint64_t unsupported[] = {
      (uint64_t)DRM_FORMAT_MOD_ARM_CODE(DRM_FORMAT_MOD_ARM_TYPE_AFBC, 0x11ULL),
      0x123456789abcdef0ull,
   };

   for (unsigned i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); i++) {
      CHECK(pan_resource_ext_mem_win32_check_gl_modifier(unsupported[i]) ==
               PAN_RESOURCE_EXT_MEM_WIN32_GL_MODIFIER_UNSUPPORTED,
            "modifier 0x%016" PRIx64 " must be rejected", unsupported[i]);
   }
}

/* 行距与大小。大小走两个前端共用的布局函数算，单测链 libpanfrost_dep：
 * 线性二维 64×64 RGBA8 行距 256 要 16,384；60×40 行距 256 要 10,240；
 * 二维数组 4 层与三维 16×16×8 单级 mip 的下界分别是 65,536 与 8,192（脚本
 * 第 3 节），布局函数算出的总长不小于它们。 */
static void
test_gl_layout_and_size(void)
{
   struct pan_image_layout layout_64 = { 0 };
   struct pan_image_layout layout_60 = { 0 };

   CHECK(PAN_RESOURCE_EXT_MEM_WIN32_BIND_DECODER == 0x200u,
         "decoder bit moved");

   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
            1, DRM_FORMAT_MOD_LINEAR, 256, &layout_64),
         "64x64 RGBA8 linear layout");
   CHECK(layout_64.data_size_B == 16384,
         "64x64 RGBA8 needs %" PRIu64 ", expected 16384",
         layout_64.data_size_B);

   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 60, 40, 1,
            1, DRM_FORMAT_MOD_LINEAR, 256, &layout_60),
         "60x40 RGBA8 linear layout");
   CHECK(layout_60.data_size_B == 10240,
         "60x40 RGBA8 needs %" PRIu64 ", expected 10240",
         layout_60.data_size_B);

   /* 行距 236 装不下 60 像素 × 4 字节 = 240 的一行 */
   CHECK(pan_resource_ext_mem_win32_check_gl_linear_pitch(
            236, util_format_get_stride(PIPE_FORMAT_R8G8B8A8_UNORM, 60)) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL,
         "236-byte stride cannot hold a 60 pixel RGBA8 row");
   CHECK(pan_resource_ext_mem_win32_check_gl_linear_pitch(
            256, util_format_get_stride(PIPE_FORMAT_R8G8B8A8_UNORM, 60)) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "256-byte stride fits a 60 pixel RGBA8 row");
   CHECK(pan_resource_ext_mem_win32_check_gl_linear_pitch(
            0, util_format_get_stride(PIPE_FORMAT_R8G8B8A8_UNORM, 64)) ==
            PAN_RESOURCE_EXT_MEM_WIN32_PITCH_TOO_SMALL,
         "zero stride must be rejected");

   /* 二维数组 4 层、三维 16×16×8：单级 mip，布局函数按隐式布局算，总长不小于
    * 线性紧密排列的下界 */
   struct pan_image_layout layout_array = { 0 };
   struct pan_image_layout layout_3d = { 0 };

   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 64, 64, 4,
            1, DRM_FORMAT_MOD_LINEAR, 0, &layout_array),
         "64x64x4 2D array layout");
   CHECK(layout_array.data_size_B >= 65536,
         "4 layers of 64x64 need at least 65536 bytes, got %" PRIu64,
         layout_array.data_size_B);

   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_3D, 16, 16, 8,
            1, DRM_FORMAT_MOD_LINEAR, 0, &layout_3d),
         "16x16x8 3D layout");
   CHECK(layout_3d.data_size_B >= 8192,
         "16x16x8 needs at least 8192 bytes, got %" PRIu64,
         layout_3d.data_size_B);

   /* 共用布局表里只有线性、16x16 交错与 AFBC 0x51 三行，DRM_FORMAT_MOD_INVALID
    * 不在表内：调用方取修饰符时先把它换成线性再调布局函数（缓冲的导出报
    * DRM_FORMAT_MOD_INVALID）。这一格钉住这个前提，拒绝时布局函数写一行原因。 */
   struct pan_image_layout layout_invalid = { 0 };

   CHECK(!pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 64, 64, 1,
            1, DRM_FORMAT_MOD_INVALID, 256, &layout_invalid),
         "the shared layout table must not list DRM_FORMAT_MOD_INVALID");

   /* 单测第 5 条：分配比需要的少 1 字节；偏移使总长超出 */
   CHECK(pan_resource_ext_mem_win32_check_gl_size(16384, 0, 16384) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "exact size fits");
   CHECK(pan_resource_ext_mem_win32_check_gl_size(16384, 0, 16383) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL,
         "one byte short must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_gl_size(16384, 4096, 20480) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "layout plus offset fits");
   CHECK(pan_resource_ext_mem_win32_check_gl_size(16384, 4097, 20480) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL,
         "layout plus offset one byte over must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_gl_size(UINT64_MAX, 1, UINT64_MAX) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL,
         "offset plus size wrapping around must be rejected");
}

/* 多层纹理只收一级 mip：导出的 view_numlevels 为 0（普通纹理）或报得比底层少时，
 * 用分配大小判实际有几级。分配正好等于一级 mip 的布局时空过；更大说明还有没报出
 * 的 mip，按拒绝处理。单层纹理不看这一条。 */
static void
test_gl_single_mip_allocation(void)
{
   struct pan_image_layout array_1mip = { 0 };
   struct pan_image_layout array_2mips = { 0 };
   struct pan_image_layout array6_1mip = { 0 };
   struct pan_image_layout array6_2mips = { 0 };
   struct pan_image_layout volume_1mip = { 0 };
   struct pan_image_layout volume_2mips = { 0 };

   /* 4 层 64×64 RGBA8、线性：一级与两级的真实布局总长 */
   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 64, 64, 4,
            1, DRM_FORMAT_MOD_LINEAR, 0, &array_1mip),
         "4-layer 64x64 array with one mip");
   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 64, 64, 4,
            2, DRM_FORMAT_MOD_LINEAR, 0, &array_2mips),
         "4-layer 64x64 array with two mips");
   CHECK(array_2mips.data_size_B > array_1mip.data_size_B,
         "two mips must need more bytes than one: %" PRIu64 " vs %" PRIu64,
         array_2mips.data_size_B, array_1mip.data_size_B);

   /* 立方体 6 层同口径 */
   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 64, 64, 6,
            1, DRM_FORMAT_MOD_LINEAR, 0, &array6_1mip),
         "6-layer cube with one mip");
   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_2D, 64, 64, 6,
            2, DRM_FORMAT_MOD_LINEAR, 0, &array6_2mips),
         "6-layer cube with two mips");
   CHECK(array6_2mips.data_size_B > array6_1mip.data_size_B,
         "two mips of a cube must need more bytes");

   /* 三维 16×16×8 同口径 */
   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_3D, 16, 16, 8,
            1, DRM_FORMAT_MOD_LINEAR, 0, &volume_1mip),
         "16x16x8 volume with one mip");
   CHECK(pan_wddm_shared_layout(
            10, PIPE_FORMAT_R8G8B8A8_UNORM, MALI_TEXTURE_DIMENSION_3D, 16, 16, 8,
            2, DRM_FORMAT_MOD_LINEAR, 0, &volume_2mips),
         "16x16x8 volume with two mips");
   CHECK(volume_2mips.data_size_B > volume_1mip.data_size_B,
         "two mips of a volume must need more bytes");

   /* 4 层 + 1 级：分配正好是一级布局，收 */
   CHECK(pan_resource_ext_mem_win32_check_gl_single_mip_allocation(
            4, 4, array_1mip.data_size_B, 0, array_1mip.data_size_B) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "4 layers with one mip and the matching allocation");
   /* 4 层 + 2 级：分配是两级的布局，比单级大，拒 */
   const enum pan_resource_ext_mem_win32_status st_array =
      pan_resource_ext_mem_win32_check_gl_single_mip_allocation(
         4, 4, array_1mip.data_size_B, 0, array_2mips.data_size_B);
   CHECK(st_array == PAN_RESOURCE_EXT_MEM_WIN32_GL_MIP_LEVELS_UNKNOWN,
         "4 layers with an unrolled mip must be rejected");
   CHECK(strstr(pan_resource_ext_mem_win32_status_name(st_array), "mip levels") !=
            NULL,
         "the reason must name the mip levels: %s",
         pan_resource_ext_mem_win32_status_name(st_array));

   /* 立方体 6 层 + 2 级同样拒 */
   CHECK(pan_resource_ext_mem_win32_check_gl_single_mip_allocation(
            6, 6, array6_1mip.data_size_B, 0, array6_2mips.data_size_B) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GL_MIP_LEVELS_UNKNOWN,
         "a cube with more than one mip must be rejected");

   /* 三维 8 层 + 2 级同样拒 */
   CHECK(pan_resource_ext_mem_win32_check_gl_single_mip_allocation(
            8, 1, volume_1mip.data_size_B, 0, volume_2mips.data_size_B) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GL_MIP_LEVELS_UNKNOWN,
         "a volume with more than one mip must be rejected");

   /* 单层 + 2 级：二维、矩形与缓冲只看第 0 级，放行；分配更大也不在这里拒 */
   CHECK(pan_resource_ext_mem_win32_check_gl_single_mip_allocation(
            1, 1, 16384, 0, 20480) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a single-layer image with several mips is not layered");

   /* 偏移加布局总长回绕：按已有的尺寸拒绝原因处理 */
   CHECK(pan_resource_ext_mem_win32_check_gl_single_mip_allocation(
            4, 4, UINT64_MAX, 1, UINT64_MAX) ==
            PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL,
         "offset plus layout wrapping around must be rejected");
}

/* 单测第 6 条：有表面描述的分配（D3D11 共享纹理）加一个与描述不一致的 stride
 * 要拒；与描述一致、调用方不给（0）时按这一路继续。 */
static void
test_desc_layout(void)
{
   /* 开发板实测的 D3D11 建的 256×256 共享纹理，行距 1024 字节（256 像素 × 4 字节）
    * 这里只用描述的 Pitch 与 Modifier 两项。 */
   CHECK(pan_resource_ext_mem_win32_check_desc_layout(
            0, 0, DRM_FORMAT_MOD_LINEAR, 1024, DRM_FORMAT_MOD_LINEAR) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a caller that gives no stride follows the description");
   CHECK(pan_resource_ext_mem_win32_check_desc_layout(
            1024, 0, DRM_FORMAT_MOD_INVALID, 1024, DRM_FORMAT_MOD_LINEAR) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a matching stride and the invalid modifier fit the description");
   CHECK(pan_resource_ext_mem_win32_check_desc_layout(
            1280, 0, DRM_FORMAT_MOD_LINEAR, 1024, DRM_FORMAT_MOD_LINEAR) ==
            PAN_RESOURCE_EXT_MEM_WIN32_DESC_STRIDE_MISMATCH,
         "a stride different from the description must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_desc_layout(
            1024, 4, DRM_FORMAT_MOD_LINEAR, 1024, DRM_FORMAT_MOD_LINEAR) ==
            PAN_RESOURCE_EXT_MEM_WIN32_DESC_OFFSET_UNSUPPORTED,
         "a non-zero offset on a described allocation must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_desc_layout(
            1024, 0, PAN_RESOURCE_EXT_MEM_WIN32_MOD_U_INTERLEAVED, 1024,
            DRM_FORMAT_MOD_LINEAR) ==
            PAN_RESOURCE_EXT_MEM_WIN32_DESC_MODIFIER_MISMATCH,
         "a modifier other than linear must be rejected");
   CHECK(pan_resource_ext_mem_win32_check_desc_layout(
            1024, 0, DRM_FORMAT_MOD_LINEAR, 1024,
            PAN_RESOURCE_EXT_MEM_WIN32_MOD_AFBC_0X51) ==
            PAN_RESOURCE_EXT_MEM_WIN32_DESC_MODIFIER_MISMATCH,
         "a surface description that is not linear must be rejected");

   /* 新增的每个拒绝原因都有一句原因文字 */
   const enum pan_resource_ext_mem_win32_status rejected[] = {
      PAN_RESOURCE_EXT_MEM_WIN32_GL_TARGET_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_GL_LEVELS_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_GL_SAMPLES_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_GL_MODIFIER_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_PLANES,
      PAN_RESOURCE_EXT_MEM_WIN32_GL_FORMAT_NOT_SUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_GL_LAYOUT_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_GL_SIZE_TOO_SMALL,
      PAN_RESOURCE_EXT_MEM_WIN32_GL_OFFSET_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_GL_MIP_LEVELS_UNKNOWN,
      PAN_RESOURCE_EXT_MEM_WIN32_DESC_STRIDE_MISMATCH,
      PAN_RESOURCE_EXT_MEM_WIN32_DESC_OFFSET_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_DESC_MODIFIER_MISMATCH,
   };

   for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      CHECK(strcmp(pan_resource_ext_mem_win32_status_name(rejected[i]),
                   "unknown") != 0,
            "status %d has no reason text", (int)rejected[i]);
   }
}

/* 单测第 8 条（A6.11）：头部无效、描述块带 VK_EXPORT 时的还原路。
 *
 * 私有数据用 kmod 的打包函数（src/panfrost/lib/kmod/pan_wddm_shared_desc.h 的
 * pan_wddm_shared_priv_pack 与 struct pan_wddm_shared_desc）产出，不用 PanVK 的
 * panvk_ext_mem_win32_pack_export：那个头在 src/panfrost/vulkan 下，本测试目标的
 * 包含目录里没有那一份（meson 只给 inc_include、inc_src、inc_panfrost、inc_gallium
 * 与 gallium/drivers/panfrost），而两个写者按同一个结构、同一组字段偏移打包，用
 * kmod 的打包得到的字节与 PanVK 导出的逐字节同形（两侧都走
 * pan_wddm_shared_priv_pack）。
 *
 * 布局各项（row_pitch、slice_pitch、image_size）由两个前端共用的
 * pan_wddm_shared_layout 算出来，与 PanVK 导出时取
 * pan_wddm_shared_layout_facts_of 的口径相同，断言的就是"描述块记的 == 共用布局
 * 函数算的"这一条。
 */

/* 一份打包好的导出：描述块、它的布局事实与资源级私有数据全文 */
struct vk_export_case {
   struct pan_wddm_shared_desc desc;
   struct pan_wddm_shared_layout_facts facts;
   uint8_t priv[PAN_WDDM_SHARED_PRIV_BYTES];
   uint64_t alloc_size;
};

/* 缓冲的导出：覆盖整个堆的缓冲，heap_byte_size 与 buffer_byte_size 都是同一份
 * 字节数（PanVK 的 panvk_ext_mem_win32_pack_export 在 image 为空时这样写） */
static void
vk_export_pack_buffer(struct vk_export_case *c, uint64_t size)
{
   memset(c, 0, sizeof(*c));

   c->desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   c->desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   c->desc.size = (uint16_t)sizeof(c->desc);
   c->desc.flags =
      PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE | PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   c->desc.heap_byte_size = size;
   c->desc.heap_alignment = 65536;
   c->desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   c->desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   c->desc.heap_flags = PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL;
   c->desc.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   c->desc.width = pan_wddm_shared_buffer_width(size);
   c->desc.buffer_byte_size = size;
   c->desc.height = 1;
   c->desc.depth_or_array_size = 1;
   c->desc.mip_levels = 1;
   c->desc.sample_count = 1;
   c->desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   c->desc.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                            PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;

   c->alloc_size = size;
   (void)pan_wddm_shared_priv_pack(NULL, &c->desc, c->priv, sizeof(c->priv));
}

/* 图像的导出：格式、尺寸与修饰符交给共用布局函数算，六项事实照写进描述块 */
static bool
vk_export_pack_image(struct vk_export_case *c, enum pipe_format format,
                     uint64_t modifier, uint32_t width, uint32_t height,
                     uint32_t layers, uint32_t mips, uint32_t dxgi_format,
                     bool head_valid)
{
   struct pan_image_layout layout = { 0 };
   struct pan_wddm_shared_head head;

   memset(c, 0, sizeof(*c));

   if (!pan_wddm_shared_layout(10, format, MALI_TEXTURE_DIMENSION_2D, width,
                               height, layers, mips, modifier, 0, &layout))
      return false;
   if (!pan_wddm_shared_layout_facts_of(10, format, modifier, layers, 1,
                                        &layout, NULL, &c->facts))
      return false;

   c->desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   c->desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   c->desc.size = (uint16_t)sizeof(c->desc);
   c->desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                   PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   if (head_valid) {
      /* 专用线性图像：PanVK 另写有效的 RKG_SURF_PRIV 头部（A6.11 之前就有的
       * 一路），描述块同时带 HEAD_VALID */
      c->desc.flags |= PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
      memset(&head, 0, sizeof(head));
      head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
      head.version = PAN_WDDM_SHARED_HEAD_VERSION;
      head.width = width;
      head.height = height;
      head.pitch = (uint32_t)c->facts.row_pitch;
      head.format = dxgi_format;
      head.mip_levels = mips;
      head.array_size = layers;
      head.sample_count = 1;
      head.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   }
   c->desc.heap_byte_size = c->facts.image_size;
   c->desc.heap_alignment = 65536;
   c->desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   c->desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   c->desc.heap_flags = PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL;
   c->desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   c->desc.format = dxgi_format;
   c->desc.width = width;
   c->desc.height = height;
   c->desc.depth_or_array_size = layers;
   c->desc.mip_levels = mips;
   c->desc.sample_count = 1;
   c->desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   c->desc.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE;
   c->desc.plane_count = 1;
   c->desc.layout_class = pan_wddm_shared_layout_class_of(modifier);
   c->desc.modifier = modifier;
   c->desc.image_size = c->facts.image_size;
   c->desc.row_pitch = c->facts.row_pitch;
   c->desc.slice_pitch = c->facts.slice_pitch;
   c->desc.plane1_offset = c->facts.plane1_offset;

   c->alloc_size = c->facts.image_size;

   return pan_wddm_shared_priv_pack(head_valid ? &head : NULL, &c->desc, c->priv,
                                    sizeof(c->priv)) != 0;
}

/* 按模板的格式取块几何，交给 check_vk_template（pan_resource.c 里同一组取值） */
static enum pan_resource_ext_mem_win32_status
vk_template(const struct pan_resource_ext_mem_win32_vk_plan *plan,
            enum pipe_format format, uint32_t target, uint32_t width,
            uint32_t height, uint32_t layers, uint32_t last_level,
            uint32_t nr_samples)
{
   return pan_resource_ext_mem_win32_check_vk_template(
      plan, target, width, height, 1, layers, last_level, nr_samples,
      util_format_get_blockwidth(format), util_format_get_blockheight(format),
      util_format_get_blocksize(format));
}

static void
test_vk_desc_restore(void)
{
   struct vk_export_case c;
   struct pan_resource_ext_mem_win32_vk_plan plan;

   /* ---- 一、缓冲：真实字节数在 buffer_byte_size，width 只是截到 32 位的值 ---- */
   const uint64_t buffer_size = UINT64_C(5) << 32; /* 20 GiB，32 位的 width 装不下 */

   vk_export_pack_buffer(&c, buffer_size);
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a heap-and-buffer export must restore as a buffer");
   CHECK(plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_BUFFER,
         "kind %d is not BUFFER", (int)plan.kind);
   CHECK(plan.buffer_byte_size == buffer_size,
         "buffer_byte_size %" PRIu64 " != %" PRIu64, plan.buffer_byte_size,
         buffer_size);
   CHECK(plan.width == 0xFFFFFFFFu, "width %u is not the clamped 32-bit value",
         plan.width);
   CHECK(plan.modifier == DRM_FORMAT_MOD_LINEAR && plan.row_pitch == 0 &&
            plan.image_size == 0 && plan.offset_B == 0,
         "a buffer has no image layout");
   /* 模板：缓冲通过，纹理按目标不符拒 */
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_BUFFER, 4096, 1, 1,
                     0, 1) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a buffer template fits a buffer export");
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 4096, 1,
                     1, 0, 1) == PAN_RESOURCE_EXT_MEM_WIN32_VK_TARGET_MISMATCH,
         "a texture template must be rejected for a buffer export");
   /* 大小：描述块记的字节数与分配两项都要装得下模板的宽度 */
   CHECK(pan_resource_ext_mem_win32_check_vk_size(&plan, buffer_size,
                                                  buffer_size) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "the buffer size fits the export");
   CHECK(pan_resource_ext_mem_win32_check_vk_size(&plan, buffer_size + 1,
                                                  buffer_size + 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_SIZE_TOO_SMALL,
         "one byte more than buffer_byte_size must be rejected");

   /* ---- 二、线性图像 256×256 RGBA8：单级 mip、单层 ---- */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              DRM_FORMAT_MOD_LINEAR, 256, 256, 1, 1, 28, false),
         "256x256 RGBA8 linear export");
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a linear image export must restore as a 2D texture");
   CHECK(plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_TEXTURE_2D,
         "kind %d is not TEXTURE_2D", (int)plan.kind);
   CHECK(plan.dxgi_format == 28 && plan.width == 256 && plan.height == 256 &&
            plan.depth_or_layers == 1 && plan.mip_levels == 1 &&
            plan.sample_count == 1,
         "desc format or extent restored wrong");
   CHECK(plan.modifier == DRM_FORMAT_MOD_LINEAR,
         "modifier 0x%016" PRIx64 " is not linear", plan.modifier);
   CHECK(plan.layout_class == PAN_WDDM_SHARED_LAYOUT_LINEAR,
         "layout class %u is not linear", plan.layout_class);
   /* 行距与总长等于共用布局函数算的值（开发板 256×256 RGBA8 是 1024 字节行距） */
   CHECK(plan.row_pitch == c.facts.row_pitch && plan.row_pitch == 1024,
         "row pitch %" PRIu64 " != %" PRIu64 " (expected 1024)", plan.row_pitch,
         c.facts.row_pitch);
   CHECK(plan.image_size == c.facts.image_size && plan.image_size == 262144,
         "image size %" PRIu64 " != 262144", plan.image_size);
   CHECK(plan.slice_pitch == 0 && plan.offset_B == 0,
         "a single-level, single-layer image has no layer pitch or offset");
   /* 三个打开方共用的那一份核对：描述块与本进程算出的布局逐值相同 */
   struct pan_wddm_shared_layout_facts facts;
   struct pan_wddm_shared_diff diff;
   struct pan_image_layout layout = { 0 };

   CHECK(pan_wddm_shared_layout(10, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                plan.modifier, (uint32_t)plan.row_pitch,
                                &layout),
         "the shared layout function must lay out the recorded image");
   (void)pan_wddm_shared_layout_facts_of(10, PIPE_FORMAT_R8G8B8A8_UNORM,
                                         plan.modifier, 1, 1, &layout, NULL,
                                         &facts);
   CHECK(pan_wddm_shared_layout_check(&c.desc, &facts, &diff),
         "the description block must match the recomputed layout: %s",
         diff.reason != NULL ? diff.reason : "none");
   /* 模板逐项：宽高、目标、格式任一项不同都拒 */
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 256,
                     256, 1, 0, 1) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "the matching template must be accepted");
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 128,
                     256, 1, 0, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_EXTENT_MISMATCH,
         "half the width must be rejected");
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 256,
                     256, 1, 1, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_SHAPE_MISMATCH,
         "two mip levels on a single-level export must be rejected");
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 256,
                     256, 2, 0, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_SHAPE_MISMATCH,
         "two layers on a single-layer export must be rejected");
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_RECT, 256,
                     256, 1, 0, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_TARGET_MISMATCH,
         "a rectangle template must be rejected");
   /* 格式按块几何核：RGBA8 是 1×1 块 4 字节，RG8（2 字节）与 R8（1 字节）
    * 都对不上 */
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8_UNORM, PIPE_TEXTURE_2D, 256, 256, 1,
                     0, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_FORMAT_MISMATCH,
         "a narrower template format must be rejected");
   /* 族内的同布局写法算相容（UNORM 与 SRGB 都是 1×1 块 4 字节） */
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_TEXTURE_2D, 256,
                     256, 1, 0, 1) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a same-layout sRGB template format fits");
   /* 大小：布局总长按字节精确比 */
   CHECK(pan_resource_ext_mem_win32_check_vk_size(&plan, 256, plan.image_size) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "the exact layout size fits");
   CHECK(pan_resource_ext_mem_win32_check_vk_size(&plan, 256,
                                                  plan.image_size - 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_SIZE_TOO_SMALL,
         "one byte short must be rejected");

   /* ---- 三、16×16 块交错图像 100×100 RGBA8 ---- */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              PAN_RESOURCE_EXT_MEM_WIN32_MOD_U_INTERLEAVED, 100,
                              100, 1, 1, 28, false),
         "100x100 RGBA8 u-interleaved export");
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a u-interleaved image must restore");
   CHECK(plan.modifier == PAN_RESOURCE_EXT_MEM_WIN32_MOD_U_INTERLEAVED,
         "modifier 0x%016" PRIx64 " is not 16x16 u-interleaved", plan.modifier);
   CHECK(plan.layout_class == PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED,
         "layout class %u is not u-interleaved", plan.layout_class);
   /* 行距是交错块的行字节除以 16（宽 100 RGBA8 是 4 块 × 64 × 4 字节 = 1024 的
    * 整数倍），总长按交错块排 */
   CHECK(plan.row_pitch == c.facts.row_pitch && plan.row_pitch != 0,
         "u-interleaved row pitch %" PRIu64 " != %" PRIu64, plan.row_pitch,
         c.facts.row_pitch);
   CHECK(plan.row_pitch % 4 == 0,
         "u-interleaved row pitch %" PRIu64 " is not a multiple of 4",
         plan.row_pitch);
   CHECK(plan.image_size == c.facts.image_size,
         "u-interleaved image size %" PRIu64 " != %" PRIu64, plan.image_size,
         c.facts.image_size);
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 100,
                     100, 1, 0, 1) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "the u-interleaved export fits its own template");

   /* ---- 四、AFBC 0x51 图像 64×64 BGRA8 ---- */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_B8G8R8A8_UNORM,
                              PAN_RESOURCE_EXT_MEM_WIN32_MOD_AFBC_0X51, 64, 64,
                              1, 1, 87, false),
         "64x64 BGRA8 AFBC 0x51 export");
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "an AFBC image must restore");
   CHECK(plan.modifier == PAN_RESOURCE_EXT_MEM_WIN32_MOD_AFBC_0X51,
         "modifier 0x%016" PRIx64 " is not AFBC 0x51", plan.modifier);
   CHECK(plan.layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC,
         "layout class %u is not AFBC", plan.layout_class);
   /* AFBC 的行距是超级块列数 × 超级块载荷 ÷ 超级块高：64×64 RGBA8 是 4 × 64。 */
   CHECK(plan.row_pitch == c.facts.row_pitch && plan.row_pitch == 256,
         "AFBC row pitch %" PRIu64 " != 256", plan.row_pitch);
   CHECK(plan.row_pitch % 16 == 0,
         "AFBC row pitch %" PRIu64 " is not a multiple of 16", plan.row_pitch);
   CHECK(plan.image_size == c.facts.image_size && plan.image_size != 0,
         "AFBC image size %" PRIu64 " != %" PRIu64, plan.image_size,
         c.facts.image_size);

   /* ---- 五、多层多 mip 的线性图像 64×64 RGBA8，4 层 3 级 ---- */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              DRM_FORMAT_MOD_LINEAR, 64, 64, 4, 3, 28, false),
         "64x64 RGBA8 4 layers 3 mips export");
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a multi-layer, multi-mip image must restore");
   CHECK(plan.depth_or_layers == 4 && plan.mip_levels == 3,
         "layers %u mips %u restored wrong", plan.depth_or_layers,
         plan.mip_levels);
   CHECK(plan.slice_pitch == c.facts.slice_pitch && plan.slice_pitch != 0,
         "layer pitch %" PRIu64 " != %" PRIu64, plan.slice_pitch,
         c.facts.slice_pitch);
   CHECK(plan.image_size == c.facts.image_size,
         "layered image size %" PRIu64 " != %" PRIu64, plan.image_size,
         c.facts.image_size);
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 64, 64,
                     4, 2, 1) == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "4 layers and 3 mips fit the export");
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 64, 64,
                     4, 0, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_SHAPE_MISMATCH,
         "one mip on a three-mip export must be rejected");
   CHECK(vk_template(&plan, PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, 64, 64,
                     1, 2, 1) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_SHAPE_MISMATCH,
         "one layer on a four-layer export must be rejected");

   /* ---- 六、表外布局类别：类别 4（D3D12 重建布局）---- */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              DRM_FORMAT_MOD_LINEAR, 64, 64, 1, 1, 28, false),
         "64x64 RGBA8 linear export for the layout class case");
   c.desc.layout_class = PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD;
   (void)pan_wddm_shared_priv_pack(NULL, &c.desc, c.priv, sizeof(c.priv));
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_DESC_INVALID,
         "the D3D12 rebuild layout class must be rejected");
   CHECK(plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_NONE,
         "a rejected plan must not name a resource kind");
   CHECK(plan.field != NULL && strcmp(plan.field, "layout_class") == 0,
         "the reason must name the layout_class field, got %s",
         plan.field != NULL ? plan.field : "(null)");
   CHECK(plan.value == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD,
         "the reason must carry the layout class %" PRIu64, plan.value);
   CHECK(plan.reason != NULL && strstr(plan.reason, "D3D12") != NULL,
         "the reason must say the D3D12 driver opens it: %s",
         plan.reason != NULL ? plan.reason : "(null)");

   /* 表外的修饰符（AFBC 16x16 SPARSE 0x41）同样由描述块核对拒掉 */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              DRM_FORMAT_MOD_LINEAR, 64, 64, 1, 1, 28, false),
         "64x64 RGBA8 linear export for the modifier case");
   c.desc.modifier = 0x0800000000000041ull;
   (void)pan_wddm_shared_priv_pack(NULL, &c.desc, c.priv, sizeof(c.priv));
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_DESC_INVALID,
         "a modifier outside the shareable layout table must be rejected");
   CHECK(plan.field != NULL && strcmp(plan.field, "modifier") == 0,
         "the reason must name the modifier field, got %s",
         plan.field != NULL ? plan.field : "(null)");

   /* ---- 七、两平面视频布局：这一路不收（视频按头部的平面导入）---- */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              DRM_FORMAT_MOD_LINEAR, 64, 64, 1, 1, 28, false),
         "64x64 RGBA8 linear export for the video layout case");
   c.desc.layout_class = PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR;
   c.desc.plane_count = 2;
   c.desc.plane1_offset = c.desc.image_size / 2;
   (void)pan_wddm_shared_priv_pack(NULL, &c.desc, c.priv, sizeof(c.priv));
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_UNSUPPORTED,
         "a two-plane video layout must be rejected");
   CHECK(plan.value == PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR,
         "the reason must carry the video layout class %" PRIu64, plan.value);

   /* ---- 八、一维与三维纹理、多采样 ---- */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              DRM_FORMAT_MOD_LINEAR, 64, 64, 1, 1, 28, false),
         "64x64 RGBA8 linear export for the resource type case");
   c.desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE3D;
   (void)pan_wddm_shared_priv_pack(NULL, &c.desc, c.priv, sizeof(c.priv));
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_RESOURCE_UNSUPPORTED,
         "a 3D texture export must be rejected");

   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              DRM_FORMAT_MOD_LINEAR, 64, 64, 1, 1, 28, false),
         "64x64 RGBA8 linear export for the sample count case");
   c.desc.sample_count = 4;
   (void)pan_wddm_shared_priv_pack(NULL, &c.desc, c.priv, sizeof(c.priv));
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_SAMPLES_UNSUPPORTED,
         "a four-sample export must be rejected");

   /* ---- 九、没有 VK_EXPORT 位的描述块：不是本驱动写的 ---- */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              DRM_FORMAT_MOD_LINEAR, 64, 64, 1, 1, 28, false),
         "64x64 RGBA8 linear export for the flags case");
   c.desc.flags &= ~(uint32_t)PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   (void)pan_wddm_shared_priv_pack(NULL, &c.desc, c.priv, sizeof(c.priv));
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_NOT_EXPORT,
         "a description block without VK_EXPORT must be rejected");
   CHECK(plan.field != NULL && strcmp(plan.field, "flags") == 0,
         "the reason must name the flags field, got %s",
         plan.field != NULL ? plan.field : "(null)");

   /* ---- 十、没有描述块：D3D11 的 56 字节头部与全 0 的资源级私有数据都走
    * OpenGL 一路（VK_NO_DESC 不是拒绝）---- */
   uint8_t zero_priv[PAN_WDDM_SHARED_PRIV_BYTES];

   memset(zero_priv, 0, sizeof(zero_priv));
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            zero_priv, sizeof(zero_priv), 4096, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC,
         "a resource private data of all zeroes has no description block");
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            zero_priv, PAN_WDDM_SHARED_HEAD_BYTES, 4096, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC,
         "a 56-byte head only (D3D11) has no description block");
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(NULL, 0, 4096, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC,
         "no private data has no description block");
   CHECK(plan.kind == PAN_RESOURCE_EXT_MEM_WIN32_VK_KIND_NONE &&
            plan.status == PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "VK_NO_DESC must not look like a rejection");

   /* ---- 十一、头部有效的线性图像：PanVK 写有效头部的一路。
    * 判定函数不看头部（分路由调用方按 import.head_valid 决定，头部有效时走 D3D
    * 表面描述一路），所以这里断言的是"描述块本身照样还原"，以及描述块自带的
    * HEAD_VALID 位不影响计划。 ---- */
   CHECK(vk_export_pack_image(&c, PIPE_FORMAT_R8G8B8A8_UNORM,
                              DRM_FORMAT_MOD_LINEAR, 128, 64, 1, 1, 28, true),
         "128x64 RGBA8 linear export with a valid head");
   CHECK((c.desc.flags & PAN_WDDM_SHARED_DESC_F_HEAD_VALID) != 0,
         "the head-valid case must set HEAD_VALID");
   CHECK(pan_resource_ext_mem_win32_plan_vk_export(
            c.priv, sizeof(c.priv), c.alloc_size, &plan) ==
            PAN_RESOURCE_EXT_MEM_WIN32_OK,
         "a head-valid export still restores from its description block");
   CHECK(plan.width == 128 && plan.height == 64 &&
            plan.row_pitch == c.facts.row_pitch,
         "the head-valid export restored the wrong extent or pitch");
   CHECK(plan.modifier == DRM_FORMAT_MOD_LINEAR,
         "a head-valid linear export restores the linear modifier");

   /* ---- 十二、每个新拒绝原因都有一句原因文字 ---- */
   const enum pan_resource_ext_mem_win32_status rejected[] = {
      PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_DESC,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_NO_RESOURCE,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_NOT_EXPORT,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_DESC_INVALID,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_RESOURCE_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_LAYOUT_MISMATCH,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_PLANE_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_SAMPLES_UNSUPPORTED,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_TARGET_MISMATCH,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_SHAPE_MISMATCH,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_EXTENT_MISMATCH,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_FORMAT_MISMATCH,
      PAN_RESOURCE_EXT_MEM_WIN32_VK_SIZE_TOO_SMALL,
   };

   for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      CHECK(strcmp(pan_resource_ext_mem_win32_status_name(rejected[i]),
                   "unknown") != 0,
            "status %d has no reason text", (int)rejected[i]);
   }
}

int
main(void)
{
   test_constants();
   fflush(stdout);
   test_handle_types();
   fflush(stdout);
   test_global_handle();
   fflush(stdout);
   test_handle_null();
   fflush(stdout);
   test_target_and_layers();
   fflush(stdout);
   test_formats();
   fflush(stdout);
   test_pitch();
   fflush(stdout);
   test_extent();
   fflush(stdout);
   test_size();
   fflush(stdout);
   test_nv12_planes();
   fflush(stdout);
   test_nv12_rejects();
   fflush(stdout);
   test_gl_targets();
   fflush(stdout);
   test_gl_levels();
   fflush(stdout);
   test_gl_format_reasons();
   fflush(stdout);
   test_gl_modifiers();
   fflush(stdout);
   test_gl_layout_and_size();
   fflush(stdout);
   test_gl_single_mip_allocation();
   fflush(stdout);
   test_desc_layout();
   fflush(stdout);
   test_vk_desc_restore();
   fflush(stdout);

   if (failures) {
      printf("pan_resource_ext_mem_win32: %d check(s) failed\n", failures);
      return 1;
   }

   printf("pan_resource_ext_mem_win32: all checks passed\n");
   return 0;
}
