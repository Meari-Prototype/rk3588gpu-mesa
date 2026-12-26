/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PVK-API
 *
 * D3D12 适配层按 v10 读的 PanVK 结构布局，在每个架构的 PanVK 库里编译期核对。
 *
 * 适配文件 panvk_d3d12_shader.c、panvk_d3d12_bind.c、panvk_d3d12_view.c 等只编一份：
 * 在 src/panfrost/d3d12/meson.build 的 d3d12_panvk_dev_shader 静态库里按
 * -DPAN_ARCH=10 展开 PanVK 的头。它们读写的对象（着色器、描述符集、图像视图）却由
 * 运行中那个架构的 panvk_vX 库建出，两边的偏移必须相同，读到的字段才对。本文件登记
 * 在 vulkan/meson.build 的 common_per_arch_files 里，每个 panvk_vX 库都编一份：
 * 适配层读的偏移与大小在这里写成常量，v12、v13 的布局一旦与 v10 分化，那一份库就
 * 编译失败；改了这些结构的人据此回头核对适配层（以及 D3D12 前端经
 * panvk_d3d12_internal_shader_summary 读的摘要）。
 *
 * 期望值是一次性探针实测的：按 d-d12-x64 构建目录里 panvk_v10、v12、v13 三个库的
 * 编译命令（clang-cl）编一份只取 offsetof/sizeof 的文件，目标分别取
 * x86_64-pc-windows-msvc、aarch64-pc-windows-msvc 与 i686-pc-windows-msvc，读汇编里
 * 的常量。三个 PanVK 架构的下列各值相同；x86_64-pc-windows-msvc 与
 * aarch64-pc-windows-msvc 两个目标相同，i686-pc-windows-msvc 因指针 4 字节另为一组，
 * 按 sizeof(void *) 选。
 *
 * 断言只在 Windows 档（_WIN32，MSVC ABI）执行。D3D12 适配层只在 Windows 上编，
 * 期望值也只在上面三个 windows-msvc 目标上量过。Linux 档（例如
 * tools/wsl/build-panvk-linux.ps1 的 panthor-linux-guest，aarch64-linux-gnu-gcc）
 * 的布局不同，不核对：
 * - struct pan_earlyzs_state 的 unsigned/bool 混合位域在 MSVC ABI 下是 12 字节，在
 *   Linux 的 gcc 下是 4 字节，变体里 fs.earlyzs_lut 的 24 项因此少 192 字节；
 * - nir_alu_type 是 ENUM_PACKED 枚举，gcc 下 1 字节，clang-cl 下仍是 4 字节，
 *   struct panvk_mesh_layout 的两张 32 项类型表因此少 192 字节。
 * Linux aarch64 v10 实测 sizeof(struct panvk_shader) 与 variants 的偏移 584、
 * desc_info.used_set_mask 2136、bin_size 2272（v12、v13 相同），与下面的值不同。
 *
 * 核对的项：
 * - struct panvk_shader：大小、vk 的偏移（container_of 与 vk_shader 互转）、
 *   variants 的偏移（变体数组接在结构末尾）。
 * - struct panvk_shader_variant：info、cs（cs.local_size）、desc_info
 *   （desc_info.used_set_mask）与 bin_size 的偏移。
 * - struct panvk_descriptor_set：大小（panvk_d3d12_bind.c 自己分配集合）与 pool、
 *   layout、descs、dyn_bufs、desc_count 五项的偏移；struct
 *   panvk_descriptor_set_layout 的 desc_count 与 dyn_buf_count（bind.c 建集合前读）。
 * - struct panvk_image_view：descs、descs.tex、descs.storage_tex 的偏移与 descs 的
 *   大小（panvk_d3d12_view.c 拷出纹理与存储描述符）。
 *
 * 不核对 struct panvk_shader_variant 的大小：v10 是 2584 字节（i686 2544），v12、v13
 * 是 2568（i686 2536），差在变体末尾的 spds 联合（v10 三块 panvk_priv_mem，v12 起两
 * 块）。按下标取 variants[1] 及以后（顶点段的软件变体：panvk_d3d12_shader.c 的
 * panvk_d3d12_internal_shader_summary、panvk_d3d12_gfx_shader.c 的编译摘要）的偏移
 * 因此只在 v10 上对；那几处靠 D3D12 驱动只在 v10 上运行（开发板与假 kmod 设备都是
 * v10，读命令缓冲的入口另在运行期核对架构）。这里断言它会让非 v10-only 档的 v12、
 * v13 库编不过，所以只写在说明里。
 *
 * 整个文件体只在 PAN_ARCH >= 10 且 _WIN32 时编：非 v10-only 档的 panvk_build_archs
 * 是 [6, 7, 10, 12, 13]，v6、v7 是 Bifrost/JM，这些结构的布局本来就不同（变体与
 * descs 都按 PAN_ARCH < 9 另排），D3D12 适配层也不在 JM 上运行；Linux 档见上文。
 * v6、v7 与 Linux 档走空分支。
 *
 * 文件只有断言，不定义、不导出任何符号。
 */

#include <assert.h>
#include <stddef.h>

#if PAN_ARCH >= 10 && defined(_WIN32)

#include "panvk_device.h"
#include "panvk_descriptor_set.h"
#include "panvk_descriptor_set_layout.h"
#include "panvk_image_view.h"
#include "panvk_shader.h"

/* 期望值按 sizeof(void *) 分两组：第一个实参是指针 8 字节的值
 * （x86_64-pc-windows-msvc 与 aarch64-pc-windows-msvc），第二个是指针 4 字节的值
 * （i686-pc-windows-msvc）。 */
#define PANVK_D3D12_LAYOUT(p64, p32) (sizeof(void *) == 8 ? (p64) : (p32))

static_assert(sizeof(void *) == 8 || sizeof(void *) == 4,
              "no expected D3D12 adapter layout for this pointer size");

#define PANVK_D3D12_LAYOUT_SHADER_SIZE              PANVK_D3D12_LAYOUT(776, 704)
#define PANVK_D3D12_LAYOUT_SHADER_VARIANTS          PANVK_D3D12_LAYOUT(776, 704)
#define PANVK_D3D12_LAYOUT_VARIANT_BIN_SIZE         PANVK_D3D12_LAYOUT(2464, 2460)
#define PANVK_D3D12_LAYOUT_SET_SIZE                 PANVK_D3D12_LAYOUT(504, 464)
#define PANVK_D3D12_LAYOUT_SET_POOL                 PANVK_D3D12_LAYOUT(64, 36)
#define PANVK_D3D12_LAYOUT_SET_LAYOUT               PANVK_D3D12_LAYOUT(72, 40)
#define PANVK_D3D12_LAYOUT_SET_DESCS                PANVK_D3D12_LAYOUT(80, 48)
#define PANVK_D3D12_LAYOUT_SET_DYN_BUFS             PANVK_D3D12_LAYOUT(112, 72)
#define PANVK_D3D12_LAYOUT_SET_DESC_COUNT           PANVK_D3D12_LAYOUT(496, 456)
#define PANVK_D3D12_LAYOUT_SET_LAYOUT_DESC_COUNT    PANVK_D3D12_LAYOUT(124, 88)
#define PANVK_D3D12_LAYOUT_SET_LAYOUT_DYN_BUF_COUNT PANVK_D3D12_LAYOUT(128, 92)
#define PANVK_D3D12_LAYOUT_IMAGE_VIEW_DESCS         PANVK_D3D12_LAYOUT(272, 196)
#define PANVK_D3D12_LAYOUT_IMAGE_VIEW_STORAGE_TEX   PANVK_D3D12_LAYOUT(368, 292)

/* 与指针大小无关的项：变体里 cs 与 desc_info 前面只有定长成员（pan_shader_info
 * 是 2024 字节），descs 是六个 32 字节的纹理描述符。 */
#define PANVK_D3D12_LAYOUT_VARIANT_CS               2024
#define PANVK_D3D12_LAYOUT_VARIANT_USED_SET_MASK    2328
#define PANVK_D3D12_LAYOUT_IMAGE_VIEW_DESCS_SIZE    192

/* struct panvk_shader */
static_assert(sizeof(struct panvk_shader) == PANVK_D3D12_LAYOUT_SHADER_SIZE,
              "struct panvk_shader size differs from the v10 layout read by "
              "the D3D12 adapter");
static_assert(offsetof(struct panvk_shader, vk) == 0,
              "struct panvk_shader::vk is not the first member");
static_assert(offsetof(struct panvk_shader, variants) ==
                 PANVK_D3D12_LAYOUT_SHADER_VARIANTS,
              "struct panvk_shader::variants offset differs from v10");

/* struct panvk_shader_variant */
static_assert(offsetof(struct panvk_shader_variant, info) == 0,
              "struct panvk_shader_variant::info offset differs from v10");
static_assert(offsetof(struct panvk_shader_variant, cs) ==
                 PANVK_D3D12_LAYOUT_VARIANT_CS,
              "struct panvk_shader_variant::cs offset differs from v10");
static_assert(offsetof(struct panvk_shader_variant, cs.local_size) ==
                 PANVK_D3D12_LAYOUT_VARIANT_CS,
              "struct panvk_shader_variant::cs.local_size offset differs from "
              "v10");
static_assert(offsetof(struct panvk_shader_variant, desc_info.used_set_mask) ==
                 PANVK_D3D12_LAYOUT_VARIANT_USED_SET_MASK,
              "struct panvk_shader_variant::desc_info.used_set_mask offset "
              "differs from v10");
static_assert(offsetof(struct panvk_shader_variant, bin_size) ==
                 PANVK_D3D12_LAYOUT_VARIANT_BIN_SIZE,
              "struct panvk_shader_variant::bin_size offset differs from v10");

/* struct panvk_descriptor_set 与它的布局 */
static_assert(sizeof(struct panvk_descriptor_set) ==
                 PANVK_D3D12_LAYOUT_SET_SIZE,
              "struct panvk_descriptor_set size differs from v10");
static_assert(offsetof(struct panvk_descriptor_set, pool) ==
                 PANVK_D3D12_LAYOUT_SET_POOL,
              "struct panvk_descriptor_set::pool offset differs from v10");
static_assert(offsetof(struct panvk_descriptor_set, layout) ==
                 PANVK_D3D12_LAYOUT_SET_LAYOUT,
              "struct panvk_descriptor_set::layout offset differs from v10");
static_assert(offsetof(struct panvk_descriptor_set, descs) ==
                 PANVK_D3D12_LAYOUT_SET_DESCS,
              "struct panvk_descriptor_set::descs offset differs from v10");
static_assert(offsetof(struct panvk_descriptor_set, dyn_bufs) ==
                 PANVK_D3D12_LAYOUT_SET_DYN_BUFS,
              "struct panvk_descriptor_set::dyn_bufs offset differs from v10");
static_assert(offsetof(struct panvk_descriptor_set, desc_count) ==
                 PANVK_D3D12_LAYOUT_SET_DESC_COUNT,
              "struct panvk_descriptor_set::desc_count offset differs from "
              "v10");
static_assert(offsetof(struct panvk_descriptor_set_layout, desc_count) ==
                 PANVK_D3D12_LAYOUT_SET_LAYOUT_DESC_COUNT,
              "struct panvk_descriptor_set_layout::desc_count offset differs "
              "from v10");
static_assert(offsetof(struct panvk_descriptor_set_layout, dyn_buf_count) ==
                 PANVK_D3D12_LAYOUT_SET_LAYOUT_DYN_BUF_COUNT,
              "struct panvk_descriptor_set_layout::dyn_buf_count offset "
              "differs from v10");

/* struct panvk_image_view */
static_assert(offsetof(struct panvk_image_view, descs) ==
                 PANVK_D3D12_LAYOUT_IMAGE_VIEW_DESCS,
              "struct panvk_image_view::descs offset differs from v10");
static_assert(offsetof(struct panvk_image_view, descs.tex) ==
                 PANVK_D3D12_LAYOUT_IMAGE_VIEW_DESCS,
              "struct panvk_image_view::descs.tex offset differs from v10");
static_assert(offsetof(struct panvk_image_view, descs.storage_tex) ==
                 PANVK_D3D12_LAYOUT_IMAGE_VIEW_STORAGE_TEX,
              "struct panvk_image_view::descs.storage_tex offset differs from "
              "v10");
static_assert(sizeof(((struct panvk_image_view *)NULL)->descs) ==
                 PANVK_D3D12_LAYOUT_IMAGE_VIEW_DESCS_SIZE,
              "struct panvk_image_view::descs size differs from v10");

#else /* PAN_ARCH < 10 || !defined(_WIN32) */

/* v6、v7（Bifrost/JM）与 Linux 档：不核对，见文件头。ISO C 要求翻译单元至少有一个
 * 声明。 */
typedef int panvk_d3d12_layout_check_unused;

#endif
