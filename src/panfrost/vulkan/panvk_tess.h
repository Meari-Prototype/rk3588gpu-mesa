/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 细分的静态信息：域、间隔、绕向、点模式，外壳着色器的输出布局，以及两个软件
 * 变体的判据。这里只放纯数据与纯函数，不碰设备与命令缓冲：驱动在编译着色器时
 * 存一份、序列化时带上，绘制时拿来填 poly_tess_params；离线单测也
 * 直接调这些函数。补丁控制点数是动态状态，不在这个头里。
 */
// 文档：VK-GTS-TESS

#ifndef PANVK_TESS_H
#define PANVK_TESS_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include "poly/nir/poly_nir.h"
#include "util/bitscan.h"
#include "util/blob.h"
#include "util/macros.h"

#include "panvk_io16.h"

/* 细分的静态信息。外壳与域着色器各存一份：域、间隔、绕向与点模式可以写在两个阶段
 * 中的任一个里，没声明的那个阶段这一份是零值（未指定）。
 */
struct panvk_tess_info {
   enum tess_primitive_mode mode;
   enum gl_tess_spacing spacing;

   /* 点模式：域着色器的执行模式，只影响硬件变体的点大小 */
   bool points;

   /* 绕向：true 为逆时针。点模式与等值线域不看它 */
   bool ccw;
};

/* 外壳着色器的输出布局，字段照 hk 的 hk_shader_info::tess：
 * - per_vertex_outputs 是逐顶点输出的位图（poly_tcs_per_vertex_outputs）；
 * - output_stride 是每个补丁的字节步长（poly_tcs_output_stride），布局为
 *   细分级别 4+2 个字、补丁常量、逐顶点输出，见 src/poly/geometry.h；
 * - output_patch_size 是输出补丁顶点数，也是外壳着色器的工作组宽度；
 * - nr_patch_outputs 是补丁常量占的槽数上限。
 */
struct panvk_tess_layout {
   uint64_t per_vertex_outputs;
   uint32_t output_stride;
   uint8_t output_patch_size;
   uint8_t nr_patch_outputs;
};

/* 合并外壳与域着色器各一份信息。两边的字段不会有相反的取值（Vulkan 要求外壳与
 * 域着色器的域、间隔、绕向一致），零值表示未指定，取有值的那一份。
 *
 * 点模式与绕向是布尔值，没有"未指定"的取值：两份都取或。Vulkan 要求两边声明时
 * 一致，因此"一边声明、另一边是默认值"与"两边一致"两种情形都得到声明的那个值。
 */
static inline struct panvk_tess_info
panvk_tess_info_merge(struct panvk_tess_info a, struct panvk_tess_info b)
{
   static_assert(TESS_PRIMITIVE_UNSPECIFIED == 0, "zero state");
   static_assert(TESS_SPACING_UNSPECIFIED == 0, "zero state");

   struct panvk_tess_info out = {
      .mode = a.mode != TESS_PRIMITIVE_UNSPECIFIED ? a.mode : b.mode,
      .spacing = a.spacing != TESS_SPACING_UNSPECIFIED ? a.spacing : b.spacing,
      .points = a.points || b.points,
      .ccw = a.ccw || b.ccw,
   };

   return out;
}

/* 把外壳着色器声明的一份执行模式并进域着色器的 NIR。
 *
 * Vulkan 允许域、间隔、绕向与点模式写在外壳与域着色器中的任一个里（HLSL 的写法是
 * 全写在外壳着色器上），管线内两份取并集。编译期 poly 的降低读的是域着色器自己的
 * NIR：这几项是"未指定"时，gl_TessCoord 的 z 按非三角形算成 0，点模式不补
 * gl_PointSize。管线编译时在编译域着色器之前调这里，两个阶段看到同一份合并值，
 * 绘制期填 poly_tess_params 的也是这一份。
 *
 * 只改这四个字段。tcs_vertices_out 是外壳着色器独有的，不动。
 */
static inline void
panvk_tess_merge_nir_info(nir_shader *tcs, nir_shader *tes)
{
   const struct panvk_tess_info merged = panvk_tess_info_merge(
      (struct panvk_tess_info){
         .mode = tcs->info.tess._primitive_mode,
         .spacing = tcs->info.tess.spacing,
         .points = tcs->info.tess.point_mode,
         .ccw = tcs->info.tess.ccw,
      },
      (struct panvk_tess_info){
         .mode = tes->info.tess._primitive_mode,
         .spacing = tes->info.tess.spacing,
         .points = tes->info.tess.point_mode,
         .ccw = tes->info.tess.ccw,
      });

   tes->info.tess._primitive_mode = merged.mode;
   tes->info.tess.spacing = merged.spacing;
   tes->info.tess.point_mode = merged.points;
   tes->info.tess.ccw = merged.ccw;
}

/* 从 NIR 取一份信息与布局。要在 poly 降低之前调：域着色器的 poly_nir_lower_tes
 * 会清掉 info.tess，外壳着色器的逐顶点输出改写成全局写之后也取不回布局。
 */
static inline void
panvk_tess_info_fill(struct panvk_tess_info *info,
                     struct panvk_tess_layout *layout, const nir_shader *nir)
{
   *info = (struct panvk_tess_info){
      .mode = nir->info.tess._primitive_mode,
      .spacing = nir->info.tess.spacing,
      .points = nir->info.tess.point_mode,
      .ccw = nir->info.tess.ccw,
   };

   *layout = (struct panvk_tess_layout){0};

   if (nir->info.stage == MESA_SHADER_TESS_CTRL) {
      layout->output_patch_size = nir->info.tess.tcs_vertices_out;
      layout->nr_patch_outputs = util_last_bit(nir->info.patch_outputs_written);
      layout->per_vertex_outputs = poly_tcs_per_vertex_outputs(nir);
      layout->output_stride = poly_tcs_output_stride(nir);
   }
}

/* 序列化逐字段写字节，不整块拷贝结构体：结构体的补齐字节随编译器变，字节序与
 * 布局变了以后管道缓存里的旧二进制就读错。
 */
static inline void
panvk_tess_serialize(struct blob *blob, const struct panvk_tess_info *info,
                     const struct panvk_tess_layout *layout)
{
   blob_write_uint8(blob, (uint8_t)info->mode);
   blob_write_uint8(blob, (uint8_t)info->spacing);
   blob_write_uint8(blob, info->points ? 1 : 0);
   blob_write_uint8(blob, info->ccw ? 1 : 0);

   blob_write_uint64(blob, layout->per_vertex_outputs);
   blob_write_uint32(blob, layout->output_stride);
   blob_write_uint8(blob, layout->output_patch_size);
   blob_write_uint8(blob, layout->nr_patch_outputs);
}

/* 读回。成败由调用方看 blob 的 overrun 判。 */
static inline void
panvk_tess_deserialize(struct blob_reader *blob, struct panvk_tess_info *info,
                       struct panvk_tess_layout *layout)
{
   info->mode = (enum tess_primitive_mode)blob_read_uint8(blob);
   info->spacing = (enum gl_tess_spacing)blob_read_uint8(blob);
   info->points = blob_read_uint8(blob) != 0;
   info->ccw = blob_read_uint8(blob) != 0;

   layout->per_vertex_outputs = blob_read_uint64(blob);
   layout->output_stride = blob_read_uint32(blob);
   layout->output_patch_size = blob_read_uint8(blob);
   layout->nr_patch_outputs = blob_read_uint8(blob);
}

/* 顶点着色器的输出要不要经软件变体写进顶点输出缓冲（而不是由硬件顶点阶段直接
 * 画）。一共五种用途，任何一种成立就要：
 * - 下一阶段是外壳或几何着色器，它们的输入是顶点输出缓冲；
 * - 流输出：没有几何着色器时由内部直通几何着色器的 rast 段捕获；
 * - 多边形模式 LINE/POINT：由内部多边形模式几何着色器画；
 * - 顶点着色器写内存（有副作用的顶点着色器）：由内部直通几何着色器搬；
 * - 邻接拓扑：硬件的绘制模式没有邻接取值，由内部直通几何着色器只取属于图元的
 *   顶点。
 *
 * "编译时要不要编软件变体"（panvk_vs_sw_variant_needed）与"绘制时要不要绑内部
 * 直通几何着色器"（panvk_vs_passthrough_needed）是这一件事在两个时刻的判断，
 * 都只调本函数，各项的含义相同：编译时填"这种用途可能出现"，绘制时填"这种用途
 * 这次出现了"。增加一种用途时在这里加一个参数，两处调用都必须填，不会只改一处。
 */
static inline bool
panvk_vs_chain_needed(VkShaderStageFlags next_stage_mask, bool xfb,
                      bool polygon_mode, bool sidefx, bool adjacency)
{
   return (next_stage_mask & (VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
                              VK_SHADER_STAGE_GEOMETRY_BIT)) ||
          xfb || polygon_mode || sidefx || adjacency;
}

/* 邻接拓扑这一种用途。Vulkan 规定只有打开 geometryShader 的设备才能用四种邻接
 * 拓扑（VkPipelineInputAssemblyStateCreateInfo 的 VUID 00429），所以能力没开时
 * 这种用途不存在：绘制时不为它绑直通几何着色器，编译时也不为它编软件变体。
 *
 * 拓扑可以是动态状态，着色器对象没有管线，编译时都不知道拓扑：编译时
 * topology_has_adjacency 填 true（可能出现），绘制时填这次绘制的拓扑。
 */
static inline bool
panvk_vs_adjacency_use(bool geometry_shader_feature, bool topology_has_adjacency)
{
   return geometry_shader_feature && topology_has_adjacency;
}

/* 编译时：顶点着色器要不要编软件变体。下一阶段取自管线里的阶段；流输出取
 * 着色器自己带不带流输出信息；多边形模式与邻接拓扑是绘制时才知道的状态，按应用
 * 打开的能力（fillModeNonSolid、geometryShader）编；写内存一项由调用方把能力位
 * 与 writes_memory 合成（panvk_vs_sidefx_sw_variant_needed）。
 */
static inline bool
panvk_vs_sw_variant_needed(VkShaderStageFlags next_stage_mask, bool has_xfb,
                           bool fill_non_solid, bool writes_memory_sidefx,
                           bool geometry_shader_feature)
{
   return panvk_vs_chain_needed(
      next_stage_mask, has_xfb, fill_non_solid, writes_memory_sidefx,
      panvk_vs_adjacency_use(geometry_shader_feature, true));
}

/* 绘制时：没有应用的几何着色器、没有细分、也没有绑多边形模式几何着色器时，这次
 * 绘制要不要绑内部直通几何着色器。下一阶段与多边形模式两项在这个位置恒为假
 * （那两种情形不由直通几何着色器接）。sidefx_passthrough 是
 * panvk_vs_sidefx_sw_variant_needed 的结果，与编译时传的是同一个值。
 *
 * 本函数为真时 panvk_vs_sw_variant_needed 对同一个着色器、同一组能力位必为真：
 * 两者是同一个算式，绘制时的每一项都不大于编译时的对应项。
 */
static inline bool
panvk_vs_passthrough_needed(bool has_xfb, bool sidefx_passthrough,
                            bool geometry_shader_feature,
                            bool topology_has_adjacency)
{
   return panvk_vs_chain_needed(
      0, has_xfb, false, sidefx_passthrough,
      panvk_vs_adjacency_use(geometry_shader_feature, topology_has_adjacency));
}

/* 域着色器要不要编软件变体：下一阶段是几何着色器（域输出的顶点要进几何链）、
 * 域着色器自己带流输出信息（要经过直通几何着色器写流输出）、应用打开
 * fillModeNonSolid（rk3588gpu-win：多边形模式几何着色器沿细分接几何链运行，
 * 第一步就是域着色器的软件变体；多边形模式是绘制时的动态状态，管线编译时
 * 不知道应用会不会把它设成 LINE/POINT，只按能力位编），或域着色器写内存
 * （有副作用的域着色器，同 panvk_vs_sidefx_sw_variant_needed 的规则，调用方已把
 * 能力位与 writes_memory 合成第三个参数）。其余情形用硬件变体，作 IDVS 的顶点
 * 着色器。
 */
static inline bool
panvk_tes_sw_variant_needed(VkShaderStageFlags next_stage_mask, bool has_xfb,
                            bool fill_non_solid, bool writes_memory_sidefx)
{
   return (next_stage_mask & VK_SHADER_STAGE_GEOMETRY_BIT) || has_xfb ||
          fill_non_solid || writes_memory_sidefx;
}

/* 内部几何着色器（直通与多边形模式）搬顶点或域着色器输出时的 16 位槽掩码。
 *
 * 掩码按顶点（或域）着色器硬件变体的 varying 输出表算
 * （panvk_io16_slots_from_varyings），扫整张表、不按 output_count 划范围：表的下标
 * 是输出的驱动位置，位置这类内置输出占前面的下标，而 v9+ 的 output_count 只数一般
 * varying 的槽（pan_compiler.c 的 pan_shader_update_info 重写）。按
 * [0, output_count) 扫时 vkgfx 的 io16poly/io16store 把掩码算成 0x0（开发板实测：
 * output_count 1、掩码 0x0，扫到的唯一一项是 VARYING_SLOT_POS，VAR0 的 16 位项在
 * 下标 1）。见 panvk_io16_slots_from_varyings 的说明。
 *
 * 一般 varying 的 16 位槽照用：软件变体把它们按 32 位零扩展写进顶点输出缓冲，按
 * 16 位读回低半字就是原值。点大小例外，要从掩码里去掉：
 *
 * - 软件变体把 gl_PointSize 按 32 位浮点写进顶点输出缓冲（驱动只在硬件变体里收窄，
 *   见下一条），按 16 位搬只读到 f32 的低半字，值错。
 * - 硬件变体的点大小是后端收窄的：bifrost 的 nir_lower_point_size 先用 32 位常量
 *   夹取，再转 f16。内部几何着色器的 rast 段若先把点大小收窄成 16 位，后端夹取时
 *   16 位的值与 32 位常量混在一个算式里，触发 nir_builder 的位宽断言
 *   （`src_bit_size == bit_size`），进程中止。
 *
 * 三条模拟路径都会碰到点大小，本函数在四条调用点各去掉这一位：
 *
 * - 细分点模式：poly 在域着色器的硬件变体里补一条 gl_PointSize = 1.0 的写，应用
 *   自己写的那条也留着；域着色器写内存或带流输出时，细分链之后绑直通几何着色器。
 * - 没有几何着色器的邻接拓扑：顶点着色器写 gl_PointSize 时，直通几何着色器搬它。
 * - 写内存的顶点着色器：软件变体把 gl_PointSize 写进顶点输出缓冲，直通几何着色器
 *   搬它。
 *
 * 多边形模式的两条调用点（域着色器、顶点着色器）同理。应用不写 gl_PointSize、poly
 * 也不补时，键里本来就没有这一位，本条不起作用。
 *
 * 去掉这一位后，两种内部几何着色器把点大小按 32 位搬，rast 段写 32 位，后端仍然
 * 夹取并收窄成 f16，硬件 varying 里的点大小与没有内部几何着色器时相同。
 */
static inline struct panvk_io16_slots
panvk_poly_buffer_io16_slots(const struct pan_shader_varying *varyings)
{
   struct panvk_io16_slots io16 =
      panvk_io16_slots_from_varyings(varyings, PAN_MAX_VARYINGS);
   const uint64_t psiz = BITFIELD64_BIT(VARYING_SLOT_PSIZ);

   io16.slots &= ~psiz;
   io16.float_slots &= ~psiz;
   return io16;
}

#endif
