/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D11-TESS-DS、VK-GTS-TESS、D3D-PIPE-STATE、VK-RAST-FILL

/*
 * src/poly 改写之后、bifrost 编译之前的通用 NIR 步骤，以及内部直通几何着色器的
 * 生成器。gallium（src/gallium/drivers/panfrost 的 pan_gs.c）与 PanVK
 * （src/panfrost/vulkan 的 panvk_nir_lower_gs.c、panvk_vX_device.c）调用同一份。
 *
 * 本文件不依赖 PAN_ARCH、gallium 与 Vulkan 的对象，只改 NIR：
 *   - pan_nir_lower_poly_to_compute：poly 建的程序改成计算阶段；
 *   - pan_nir_guard_poly_threads：按参数缓冲里的网格丢掉多出来的线程；
 *   - pan_nir_fixup_rast_outputs：补齐 rast 程序 store_output 的 base、分量类型与槽数；
 *   - pan_nir_guard_rast_writes：rast 的内存写只在 IDVS 的位置段执行；
 *   - pan_nir_next_output_base、pan_nir_move_point_size_after_outputs、
 *     pan_nir_add_primitive_id_output：域段硬件变体在 I/O 降低之后补的输出写
 *     （点大小、补丁号）排在已有输出之后；
 *   - pan_nir_passthrough_gs：内部直通几何着色器（移植自 Asahi 的
 *     hk_nir_passthrough_gs，见 .c 的文件头）；
 *   - pan_nir_pm_screen_area_sign、pan_nir_pm_depth_bias、pan_nir_pm_biased_position：
 *     多边形模式几何着色器的三个算式（屏幕有向面积符号、原三角形的深度偏移、加偏移
 *     后的裁剪坐标），gallium 的 pan_polygon_mode_gs.c 与 PanVK 的
 *     panvk_polygon_mode_gs.c 共用。
 */

#ifndef PAN_NIR_POLY_H
#define PAN_NIR_POLY_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler/nir/nir_defines.h"
#include "compiler/nir/nir_xfb_info.h"
#include "compiler/shader_enums.h"

struct nir_builder;

/* 写 16 位值的 varying 槽。slots 的第 i 位对应槽号 i；float_slots 是其中按浮点写的
 * 那些。只有 PanVK 的 storageInputOutput16 会产生 16 位输出，gallium 传空。 */
struct pan_nir_io16_slots {
   uint64_t slots;
   uint64_t float_slots;
};

/* poly 改写完的程序改成计算阶段：stage 换 COMPUTE、工作组宽度 wg_size、去掉几何
 * 与细分阶段的输入输出信息。info.cs 与 info.gs / info.tess 共用联合体，调用方在这之后
 * 读不到几何着色器的图元数与外壳的输出控制点数，要先取。 */
void pan_nir_lower_poly_to_compute(nir_shader *s, unsigned wg_size);

/* panfrost 按整个工作组派发，poly 的网格按线程数算（poly/geometry.h 的 grid[0..2] 是
 * 线程数，grid[3..5] 是工作组大小）。多出来的线程在这里丢掉：整个程序包进
 * if (x < grid[0] && y < grid[1])。
 *
 * vertex 为真时是软件顶点（或域）着色器：x、y 取原始顶点号与实例号，网格取自
 * poly_vertex_params；否则 x、y 取全局线程号，网格取自 poly_geometry_params。两个
 * 参数缓冲都在 GPU 内存里，网格可以由 libpan 的 setup 内核在 GPU 上写。 */
void pan_nir_guard_poly_threads(nir_shader *s, bool vertex);

/* rast 段写某个槽时用的分量类型：图层号、视口号、图元号写 32 位无符号数（后端对这
 * 三个槽只收单分量 32 位）io16 里的槽按既有的浮点或整数写 16 位；其余写 32 位
 * 浮点。io16 为 NULL 时没有 16 位槽。 */
nir_alu_type pan_nir_rast_output_type(unsigned slot,
                                      const struct pan_nir_io16_slots *io16);

/* 补齐 rast 程序 store_output 的 base（按槽号顺序编号）、分量类型
 * （pan_nir_rast_output_type）与槽数（1）。poly 用 nir_store_output 直接造这些写，
 * 只带 io_semantics.location；bifrost 要求 32 或 16 位的 src_type，
 * pan_nir_collect_varyings 按 base 排 varying 表、按 num_slots 收槽。io16 为 NULL 时
 * 没有 16 位槽。 */
void pan_nir_fixup_rast_outputs(nir_shader *rast,
                                const struct pan_nir_io16_slots *io16);

/* rast 编成 IDVS 的位置段与 varying 段，两段都执行不写 shader output 的内存写。
 * 这里把这些写（流输出的 store_global、几何着色器自己的存储、图像写与结果没人用的
 * 原子）包进 load_shader_output_pan 的位置段位，只在位置段执行。结果被用到的写不包：
 * 条件外拿到的是未定义值。对所有 rast 程序无条件调用。 */
void pan_nir_guard_rast_writes(nir_shader *s);

/* 域段硬件变体（IDVS 的顶点着色器）在 I/O 降低之后补的输出写取哪个驱动位置
 * （base）。pan_nir_collect_varyings 按 base + 常量偏移作下标，
 * pan_nir_lower_store_component 按同一个值把同槽的写并成一条四分量写；补的写
 * 与已有的写同槽时，后写的分量覆盖前一条，图元号的写还会触发 bifrost 对
 * PRIMITIVE_ID 输出写"单分量、32 位"的断言。所以补的写排在已有写占用的驱动
 * 位置之后。
 *
 * 一条输出写占 [base, base + num_slots)，数组输出的 num_slots 是整个数组的槽数；
 * const_offset 是写的常量偏移，动态偏移传 -1（只说明至少用到 base 那一个）
 * 常量偏移越过 num_slots（驱动插入的写可能不带 num_slots）时按偏移算。 */
static inline unsigned
pan_nir_output_slot_end(unsigned base, unsigned num_slots, int const_offset)
{
   const unsigned used = const_offset >= 0 ? (unsigned)const_offset + 1u : 1u;

   return base + (num_slots > used ? num_slots : used);
}

/* 已有各条 store_output 占用的驱动位置末端的最大值，即补一条输出写时取的 base。
 * 没有输出写时取 0（取 1 会在 varying 表的 0 号下标留一个空项）。skip_point_size
 * 为真时不计点大小的写（给点大小挪位置时它自己就是要排的那一条）。 */
unsigned pan_nir_next_output_base(nir_shader *s, bool skip_point_size);

/* 点模式下 poly 调 nir_lower_default_point_size 补的 gl_PointSize = 1.0 没有驱动
 * 位置（base 为 0），与 gl_Position 同槽；点大小随后转成 16 位，与位置的 32 位
 * 并在一个向量里会触发 nir_builder 的位宽断言。这里把每条点大小的写挪到其它
 * 输出之后（pan_nir_next_output_base），补上 num_slots 1 与缺省的源类型
 * float32。应用自己写的点大小挪到同一位置，也只有一条写占那个槽。在
 * poly_nir_lower_tes(s, true) 之后调用。 */
void pan_nir_move_point_size_after_outputs(nir_shader *s);

/* 片元段读图元号、细分之后没有几何段时，tiler 按 Primitive Index Override 把
 * 顶点阶段写的图元号装进片元段读到的那一位；这里给域段补那一条写：入口末尾写
 * load_primitive_id（单分量、uint32，VARYING_SLOT_PRIMITIVE_ID），base 取
 * pan_nir_next_output_base，outputs_written 置 PRIMITIVE_ID 一位。要在 I/O
 * 降低之后（已有输出都已是 store_output、base 已分配）、poly_nir_lower_tes 之前
 * 调用：poly 随后把 load_primitive_id 落成补丁号（poly_tes_patch_id），与应用
 * 自己读图元号落的是同一段计算。 */
void pan_nir_add_primitive_id_output(nir_shader *s);

/* 内部直通几何着色器的描述。
 *  - prim：分解后的输入图元（u_decomposed_prim 的结果），不能是 PATCHES；
 *  - outputs：源阶段（顶点或域着色器）写进顶点输出缓冲的输出位，与软件变体的
 *    outputs_written 同一份（顶点输出缓冲的行按它排）
 *  - io16：其中写 16 位向量的槽，NULL 表示没有；
 *  - clip_distance_array_size、cull_distance_array_size：源阶段的两个个数；
 *  - xfb_info：流输出信息，NULL 表示没有；拷进生成的着色器；
 *  - xfb_stride：各缓冲的 dword 步长（MAX_XFB_BUFFERS 项），写进 info.xfb_stride；
 *    NULL 时不写。poly 按 xfb_info 的字节步长算地址，不读这一项。 */
struct pan_nir_passthrough_gs_desc {
   enum mesa_prim prim;
   /* prim 是 MESA_PRIM_PATCHES 时每个补丁的控制点数（1～32），其余图元不读。 */
   uint8_t patch_vertices;
   uint64_t outputs;
   const struct pan_nir_io16_slots *io16;
   uint8_t clip_distance_array_size;
   uint8_t cull_distance_array_size;
   const nir_xfb_info *xfb_info;
   const uint16_t *xfb_stride;
};

/* 把输入顶点 vertex 的各个输出（inputs 位）搬到当前输出顶点的同名输出；pos 非 NULL
 * 时位置改写 pos。直通几何着色器的每个输出顶点与 gallium 的多边形模式几何着色器
 * （pan_polygon_mode_gs.c）共用这一份。 */
void pan_nir_passthrough_vertex(struct nir_builder *b, uint64_t inputs,
                                const struct pan_nir_io16_slots *io16,
                                uint8_t clip_distance_array_size,
                                uint8_t cull_distance_array_size,
                                struct nir_def *vertex, struct nir_def *pos);

/* 在 b 上生成直通几何着色器：每个输入图元原样输出一个同形图元，每个输出顶点把一个
 * 输入顶点的各个输出搬到同名输出上。源阶段不写位置时每个输出顶点写一个 NaN 位置。
 * b 由 nir_builder_init_simple_shader 建，阶段在这里改成 GEOMETRY。 */
void pan_nir_passthrough_gs(struct nir_builder *b,
                            const struct pan_nir_passthrough_gs_desc *desc);

/* 多边形模式（线框、点填充）几何着色器的三个算式。参数一律是 nir_def *：PanVK 取自
 * 图形 sysval（运行期值），gallium 取自键（nir_imm_* 常量，常量折叠后与按键分支的
 * 写法相同）。pos 是裁剪坐标（vec4）。 */

/* 屏幕上有向面积的符号：小于 0 是屏幕上的逆时针（帧缓冲坐标 y 向下），大于 0 是
 * 顺时针，0 是退化三角形。scale_x、scale_y 是视口缩放的 x、y。 */
nir_def *pan_nir_pm_screen_area_sign(struct nir_builder *b, nir_def *const pos[3],
                                     nir_def *scale_x, nir_def *scale_y);

/* pan_nir_pm_depth_bias 的输入。 */
struct pan_nir_pm_depth_bias_params {
   nir_def *scale_x, *scale_y, *scale_z; /* 视口缩放 */
   nir_def *offset_z;                    /* 视口偏移的 z（浮点深度的 r 用） */
   nir_def *constant, *slope, *clamp;    /* 32 位浮点；定点深度时 constant 已乘好 r */
   nir_def *float_r;                     /* 32 位整数，非 0 表示浮点深度 */
};

/* 原三角形的深度偏移，单位是窗口深度：o = m × slope + r × constant，clamp 大于 0 时
 * 不超过它、小于 0 时不低于它（算式见 .c）。 */
nir_def *pan_nir_pm_depth_bias(struct nir_builder *b, nir_def *const pos[3],
                               const struct pan_nir_pm_depth_bias_params *p);

/* 一个顶点的位置 pos 加上深度偏移 o 之后的裁剪坐标。scale_z 是视口缩放的 z，ndc_min
 * 是裁剪体深度下限（clip_halfz / 深度 [0, 1] 时 0，否则 -1）。缩放 z 为 0 时原样搬 z；
 * keep_z_when_o_is_zero 为真时 o 为 0 也原样搬 z（PanVK），为假时 o 为 0 仍按式子算
 * （gallium，只有 o 为非 0 常量时才调用）。 */
nir_def *pan_nir_pm_biased_position(struct nir_builder *b, nir_def *pos, nir_def *o,
                                    nir_def *scale_z, nir_def *ndc_min,
                                    bool keep_z_when_o_is_zero);

#endif /* PAN_NIR_POLY_H */
