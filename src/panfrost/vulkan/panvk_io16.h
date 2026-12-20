/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-GFX

#ifndef PANVK_IO16_H
#define PANVK_IO16_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler/nir/nir_defines.h"
#include "compiler/pan_compiler.h"
#include "compiler/pan_nir_poly.h"
#include "compiler/shader_enums.h"

/* 着色器阶段之间 16 位输入输出（storageInputOutput16）的两条路。
 *
 * 硬件 varying：IDVS 的顶点程序（应用的顶点着色器、域着色器的硬件变体、几何着色器
 * 的 rast 段）写，片元着色器读。后端按 F16 写进、按 F16 读出，16 位整数也使用 F16 的
 * 寄存器格式，位不变；每个槽 16 字节，16 位分量按 2 字节排。这一路原样支持 16 位。
 *
 * poly 的内存：顶点或域着色器的软件变体写顶点输出缓冲，外壳着色器写外壳输出缓冲，
 * 几何、外壳、域着色器从这两个缓冲读；几何着色器的输出先写进临时变量，再由 rast 段
 * 选出写硬件 varying。src/poly 只按 32 位处理这一路：
 * - 写顶点输出缓冲断言值是 32 位（poly_nir_lower_vs_before_gs）；
 * - 几何着色器的输出用 32 位的未定义向量拼（lower_store_to_var），16 位的值在
 *   nir_builder 里触发位宽断言；
 * - 读写都按"槽 × 16 字节 + 分量 × 4 字节"定址、按指令的位宽读写，16 位的向量
 *   一条指令读写相邻的 2 字节，与 32 位步长的布局对不上。
 *
 * 所以 poly 那一路上的 16 位读写在交给 poly 之前一律放宽：写之前按位零扩展成 32 位，
 * 读按 32 位读、再取低 16 位。f16 与 16 位整数都只是 16 个位，两端对称，值不变。
 * 几何着色器的 rast 段写硬件 varying 时，把原来写 16 位的槽收窄回 16 位，片元着色器
 * 按 F16 读到的与没有几何着色器时相同。
 *
 * 驱动内部生成的两种几何着色器（直通与多边形模式）也是几何着色器，但它们的输入输出
 * 是驱动自己写的：它们搬顶点（或域）着色器写在顶点输出缓冲里的值，按槽各是什么位宽
 * 只有那个阶段的硬件变体知道。所以这两种键里带一份"16 位槽"掩码，绘制时按顶点（或
 * 域）着色器硬件变体的 varying 输出表算出（panvk_io16_slots_from_varyings），生成器
 * 对这些槽按 16 位读写、其余槽按 32 位。16 位的写在这之后同样被放宽、由 rast 段收窄
 * 回 16 位，两条路一致。
 */

/* 一个阶段（或它的某个变体）哪一侧的输入输出经过 poly 的内存。sw 表示顶点或域着色器
 * 的软件变体（写顶点输出缓冲、由计算派发）。 */
struct panvk_io16_route {
   /* 输入从 poly 的缓冲读：load_input、load_per_vertex_input。 */
   bool inputs;

   /* 输出写进 poly 的缓冲或几何着色器的临时变量：store_output、
    * store_per_vertex_output，以及外壳着色器读回自己输出的 load_output、
    * load_per_vertex_output。 */
   bool outputs;
};

static inline struct panvk_io16_route
panvk_io16_route_get(mesa_shader_stage stage, bool sw)
{
   struct panvk_io16_route r = {false, false};

   switch (stage) {
   case MESA_SHADER_VERTEX:
      /* 输入是顶点属性，不经 poly。硬件变体的输出是硬件 varying。 */
      r.outputs = sw;
      break;
   case MESA_SHADER_TESS_CTRL:
      /* 读顶点输出缓冲，写外壳输出缓冲。 */
      r.inputs = true;
      r.outputs = true;
      break;
   case MESA_SHADER_TESS_EVAL:
      /* 两个变体都从外壳输出缓冲读；只有软件变体写顶点输出缓冲。 */
      r.inputs = true;
      r.outputs = sw;
      break;
   case MESA_SHADER_GEOMETRY:
      /* 读顶点输出缓冲，输出先进临时变量。 */
      r.inputs = true;
      r.outputs = true;
      break;
   default:
      break;
   }

   return r;
}

/* 几何着色器原来写 16 位的槽（gl_varying_slot 的位）。float_slots 是其中分量类型为
 * 浮点的槽，其余是 16 位整数。 */
struct panvk_io16_slots {
   uint64_t slots;
   uint64_t float_slots;
};

/* 某个 varying 槽是不是 16 位，以及是浮点还是整数。 */
static inline bool
panvk_io16_slot_is16(unsigned slot, struct panvk_io16_slots io16)
{
   return slot < 64 && (io16.slots & (UINT64_C(1) << slot)) != 0;
}

static inline bool
panvk_io16_slot_is_float(unsigned slot, struct panvk_io16_slots io16)
{
   return slot < 64 && (io16.float_slots & (UINT64_C(1) << slot)) != 0;
}

/* rast 段写某个槽时用的分量类型。取法与 gallium 共用（pan_nir_poly.h 的
 * pan_nir_rast_output_type）：图层号、视口号、图元号写 32 位无符号数；原来写 16 位
 * 的槽收窄回 16 位，类型按原有的浮点或整数；其余写 32 位浮点。 */
static inline nir_alu_type
panvk_io16_rast_src_type(unsigned slot, struct panvk_io16_slots io16)
{
   const struct pan_nir_io16_slots slots = {
      .slots = io16.slots,
      .float_slots = io16.float_slots,
   };

   return pan_nir_rast_output_type(slot, &slots);
}

/* 顶点或域着色器硬件变体的 varying 输出表 → 16 位槽掩码。内部几何着色器搬这些槽
 * 时按 16 位读写，其余槽按 32 位（见本文件的说明）。
 *
 * 表由 pan_nir_collect_varyings 按每条 store_output 的分量类型填
 * （pan_nir_collect_varyings.c 的 walk_varyings 与 varying_format），location 是
 * varying 槽号，没写过输出的项格式为 PIPE_FORMAT_NONE。有三处要注意：
 * - 表里也有位置这类内置输出，所以不能按下标当槽号用，只能读 location。
 * - 表的下标是输出的驱动位置（nir_assign_io_var_locations 按槽号顺序紧凑编号），
 *   位置这类写在一般 varying 之前的内置输出占前面的下标，一般 varying 从它们后面
 *   排起。而 v9+ 的 output_count 只数一般 varying 的槽
 *   （pan_compiler.c 的 pan_shader_update_info 按 outputs_written >> VAR0 重写），
 *   不含那些内置输出：按 [0, output_count) 扫表扫不到一般 varying（vkgfx 的
 *   io16poly/io16store 掩码算成 0x0 因此而来，开发板实测 output_count 1、掩码
 *   0x0，扫到的唯一一项是 VARYING_SLOT_POS）。所以 count 要给整张表的项数
 *   （PAN_MAX_VARYINGS），没写过的项（PIPE_FORMAT_NONE）跳过；v6/v7 的
 *   output_count 含全部表项，给整张表结果相同。
 * - 顶点（或域）阶段的表只分 32 位与 16 位，16 位一律记成浮点格式（该文件的
 *   auto32 判断）。这对硬件没有影响：bifrost 把 16 位 varying 一律按 F16 读写，
 *   浮点与整数用的是同一个寄存器格式（bifrost_compile.c 的 bi_emit_store_vary），
 *   所以掩码里 16 位槽的浮点与整数两类对内部几何着色器来说是同一组槽。
 *
 * bifrost 一侧按 PAN_MEDIUMP_VARY_32BIT 收：仍带 mediump 标记的读写记成 32 位，
 * 与实际按 32 位读写一致。格式的分量是 16 位的槽有两种来源，都是实际按 16 位读写
 * 的槽：在 SPIR-V 里声明成 16 位（storageInputOutput16）；顶点段与片元段在同一批里
 * 编时两段约定按 16 位读写的 mediump 浮点槽（pan_nir.h 的
 * pan_nir_lower_mediump_vary16_vs，降低后清掉 mediump 标记）。后一种在顶点段的硬件
 * 与软件变体上是同一组槽，所以内部几何着色器按这张表搬软件变体写的值时位宽一致。
 * 16 位的格式只有 varying_format 的八个（一到四个分量的浮点与无符号整数各四个）。
 */
static inline struct panvk_io16_slots
panvk_io16_slots_from_varyings(const struct pan_shader_varying *varyings,
                               unsigned count)
{
   struct panvk_io16_slots io16 = {0, 0};

   for (unsigned i = 0; i < count; i++) {
      const unsigned slot = varyings[i].location;

      if (varyings[i].format == PIPE_FORMAT_NONE)
         continue;

      if (slot >= 64)
         continue;

      const uint64_t bit = UINT64_C(1) << slot;

      switch (varyings[i].format) {
      case PIPE_FORMAT_R16_FLOAT:
      case PIPE_FORMAT_R16G16_FLOAT:
      case PIPE_FORMAT_R16G16B16_FLOAT:
      case PIPE_FORMAT_R16G16B16A16_FLOAT:
         io16.slots |= bit;
         io16.float_slots |= bit;
         break;
      case PIPE_FORMAT_R16_UINT:
      case PIPE_FORMAT_R16G16_UINT:
      case PIPE_FORMAT_R16G16B16_UINT:
      case PIPE_FORMAT_R16G16B16A16_UINT:
         io16.slots |= bit;
         break;
      default:
         break;
      }
   }

   return io16;
}

#endif
