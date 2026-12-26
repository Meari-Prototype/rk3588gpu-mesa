/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-XFB

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "compiler/shader_enums.h"
#include "compiler/shader_info.h"
#include "compiler/nir/nir_xfb_info.h"
#include "util/macros.h"

#include "panvk_io16.h"

/* rk3588gpu-win：内部直通几何着色器。
 *
 * 有的情形要把顶点着色器运行成计算、再由 rast 画，而应用没有几何着色器：没有
 * 几何着色器的流输出、邻接拓扑。这些情形绑定一个驱动生成的几何着色器，把每个
 * 输入图元原样输出。语义移植自 Asahi 的 hk_nir_passthrough_gs（MIT）。
 *
 * 键照 hk_handle_passthrough_gs：输入图元、顶点着色器的输出位、裁剪与剔除距离
 * 个数、流输出信息。同一设备相同的键只编一次（缓存与锁在 panvk_device.h 与
 * panvk_vX_internal_gs.c）。本文件不依赖 PAN_ARCH，只生成 NIR 与比较键。
 */

struct nir_builder;

/* 直通几何着色器的 NIR 名字。编译入口按它认出驱动内部的直通几何着色器（不编
 * 应用几何着色器的多边形模式变体，见 panvk_polygon_mode_gs.h）。 */
#define PANVK_PASSTHROUGH_GS_NAME "panvk passthrough GS"

struct panvk_passthrough_gs_key {
   /* 源阶段（顶点或域着色器）写进顶点输出缓冲的输出位，直通几何着色器原样输出
    * 这些。取法见 panvk_internal_gs_source_outputs。 */
   uint64_t outputs;

   /* 其中写 16 位向量的槽（storageInputOutput16）：着色器对这些槽按 16 位读、按
    * 16 位写，其余槽按 32 位。绘制时按顶点（或域）着色器硬件变体的 varying 输出表
    * 算出（panvk_io16.h）。 */
   struct panvk_io16_slots io16;

   /* 裁剪与剔除距离的个数，隐含输出里写了这两项。 */
   uint8_t clip_distance_array_size;
   uint8_t cull_distance_array_size;

   /* 流输出各缓冲的步长，单位是 dword。没有流输出时全 0。 */
   uint16_t xfb_stride[MAX_XFB_BUFFERS];

   /* prim 是 PATCHES 时每个补丁的控制点数（1～32），其余图元为 0。
    * panvk_passthrough_gs_key_init 填 0，补丁的调用方在它之后填。放在 prim 之前
    * 原有的填隙里：不是补丁时键的字节与没有这一项时相同。 */
   uint8_t patch_vertices;

   /* rk3588gpu-win：重心坐标与按顶点读的输入两项，供片元段读这两类输入的绘制用
    * （见 panvk_bary_route.h）。放在 prim 之前的对齐填隙（第 31 字节，与
    * patch_vertices 相邻）：缺省为 0，缺省的键参与哈希与比较的字节与没有这一项
    * 时逐字相同。各位见 PANVK_BARY_FLAG_*。 */
   uint8_t bary_flags;

   /* 分解后的输入图元（u_decomposed_prim 的结果）。PATCHES 只用于没有细分的
    * 补丁列表直送流输出（D3D11.3 功能规范 11.8.1.2）：每个控制点作一个点输出。 */
   enum mesa_prim prim;

   /* 流输出信息。变长，键的大小用 panvk_passthrough_gs_key_size 算；键的
    * 余下部分按这个 output_count 分配。 */
   nir_xfb_info xfb_info;
};

/* rk3588gpu-win：bary_flags 的两位。第 0 位是片元段读重心坐标（poly_gs_debug 的
 * barycentric）；第 1 位表示键的末尾还有 struct panvk_passthrough_gs_key_bary，
 * 也就是 per_vertex_slots 或片元段的输入掩码不为 0。 */
#define PANVK_BARY_FLAG_READS 0x1u
#define PANVK_BARY_FLAG_TAIL  0x2u

/* rk3588gpu-win：键末尾的尾部，只在 PANVK_BARY_FLAG_TAIL 置位时存在。两项都是两侧
 * 调 panvk_bary_assign_slots 时逐项相同的入参（见 panvk_nir_lower_fs_bary.h）：
 * rast 段用它们重建与片元段同一份槽表。 */
struct panvk_passthrough_gs_key_bary {
   /* 片元段按顶点读的槽（VARYING_SLOT 的位掩码）。 */
   uint64_t per_vertex_slots;

   /* 片元段在一般 varying 槽（VAR0～VAR31）读的槽。两侧的 prev_outputs 与
    * fs_inputs 都传这一份：应用给前一个阶段写的槽就是片元段读的槽，几何链的
    * varying 编号本来就要求这两个集合相同。 */
   uint64_t varying_mask;
};

/* 内部几何着色器（直通与多边形模式）搬的输出位：源阶段软件变体的输出位。
 *
 * 内部几何着色器的输入是源阶段（顶点着色器，有细分时是域着色器）的软件变体写进
 * 顶点输出缓冲的值。缓冲里每个顶点一行，行内各输出的槽号是"输出位掩码里比它低的
 * 位数"，写的一侧（软件变体）与读的一侧（绘制时填的 poly_vertex_params::outputs）
 * 用的都是软件变体的输出位。键取同一份，三处才对得上；顶点与域两种源阶段用同一个
 * 取法。
 *
 * 软件变体没有二进制时（没有编这个变体，或源阶段什么都不写）顶点输出缓冲里没有
 * 可搬的值，这时返回硬件变体的输出位，键仍按源阶段声明的输出区分。 */
static inline uint64_t
panvk_internal_gs_source_outputs(uint64_t sw_outputs_written,
                                 bool sw_has_binary,
                                 uint64_t hw_outputs_written)
{
   return sw_has_binary ? sw_outputs_written : hw_outputs_written;
}

/* 键的字节数。output_count 是 xfb_info.output_count，没有流输出时 0。 */
static inline size_t
panvk_passthrough_gs_key_size(uint16_t output_count)
{
   return offsetof(struct panvk_passthrough_gs_key, xfb_info) +
          nir_xfb_info_size(output_count);
}

/* rk3588gpu-win：尾部在键里的偏移。按 8 字节对齐：尾部里是 64 位的掩码。中间的对齐
 * 填隙也参与哈希（键被整块清零，那些字节总是 0）。 */
static inline size_t
panvk_passthrough_gs_key_tail_offset(uint16_t output_count)
{
   return ALIGN_POT(panvk_passthrough_gs_key_size(output_count), 8);
}

/* 存放一个键要分配的字节数：总是按带尾部的上限留。没有尾部的键只用到前
 * panvk_passthrough_gs_key_size 字节，尾部不被读。 */
static inline size_t
panvk_passthrough_gs_key_alloc_size(uint16_t output_count)
{
   return panvk_passthrough_gs_key_tail_offset(output_count) +
          sizeof(struct panvk_passthrough_gs_key_bary);
}

/* 键实际参与哈希与比较的字节数：没有尾部时与 panvk_passthrough_gs_key_size 相同
 * （缺省键的字节与哈希因此与没有这两项时相同），有尾部时再加上尾部。 */
static inline size_t
panvk_passthrough_gs_key_total_size(const struct panvk_passthrough_gs_key *key)
{
   const size_t base = panvk_passthrough_gs_key_size(key->xfb_info.output_count);

   if (!(key->bary_flags & PANVK_BARY_FLAG_TAIL))
      return base;

   return panvk_passthrough_gs_key_tail_offset(key->xfb_info.output_count) +
          sizeof(struct panvk_passthrough_gs_key_bary);
}

/* 键的尾部。只在 bary_flags 的 PANVK_BARY_FLAG_TAIL 置位时有效，调用方要按
 * panvk_passthrough_gs_key_alloc_size 分配。 */
static inline struct panvk_passthrough_gs_key_bary *
panvk_passthrough_gs_key_tail(const struct panvk_passthrough_gs_key *key)
{
   return (struct panvk_passthrough_gs_key_bary
              *)((char *)key +
                 panvk_passthrough_gs_key_tail_offset(
                    key->xfb_info.output_count));
}

/* 填一个键，键的缓冲至少有 panvk_passthrough_gs_key_alloc_size(output_count)
 * 字节（键本身只清零前 panvk_passthrough_gs_key_size 字节）。先把整块清零，
 * 否则字段之间的填隙带着栈上的旧值，同一个键算出的哈希不同。xfb_info 为 NULL
 * 表示没有流输出。
 */
void panvk_passthrough_gs_key_init(
   struct panvk_passthrough_gs_key *key, enum mesa_prim prim, uint64_t outputs,
   struct panvk_io16_slots io16, uint8_t clip_distance_array_size,
   uint8_t cull_distance_array_size, const nir_xfb_info *xfb_info,
   const uint16_t xfb_stride[MAX_XFB_BUFFERS]);

/* rk3588gpu-win：在 key_init 之后填重心坐标与按顶点读的两项。barycentric 为假、
 * per_vertex_slots 与 varying_mask 都为 0 时不写尾部，键与没有这一项时相同。
 * 尾部与它前面的对齐填隙一并清零：它们参与哈希。 */
void panvk_passthrough_gs_key_set_bary(struct panvk_passthrough_gs_key *key,
                                       bool barycentric,
                                       uint64_t per_vertex_slots,
                                       uint64_t varying_mask);

/* 设备级缓存用的哈希与比较。键的大小由两侧的 xfb_info.output_count 一致推出。 */
uint32_t panvk_passthrough_gs_key_hash(const void *key);
bool panvk_passthrough_gs_key_equal(const void *a, const void *b);

/* 在 b 上生成直通几何着色器：输入图元原样输出，每个输出顶点把一个输入顶点
 * 的各个输出搬到同名输出上。带流输出时把键里的流输出信息拷进着色器。 */
void panvk_nir_passthrough_gs(struct nir_builder *b, const void *key);
