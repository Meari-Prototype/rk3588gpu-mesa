/*
 * Copyright (C) 2025 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef __PAN_NIR_H__
#define __PAN_NIR_H__

#include "nir.h"
#include "nir_builder.h"
#include "pan_compiler.h"

struct util_format_description;

static inline nir_def *
pan_nir_tile_rt_sample(nir_builder *b, nir_def *rt, nir_def *sample)
{
   /* y = 255 means "current pixel" */
   return nir_pack_32_4x8_split(b, nir_u2u8(b, sample),
                                   nir_u2u8(b, rt),
                                   nir_imm_intN_t(b, 0, 8),
                                   nir_imm_intN_t(b, 255, 8));
}

static inline nir_def *
pan_nir_tile_location_sample(nir_builder *b, gl_frag_result location,
                             nir_def *sample)
{
   uint8_t rt;
   if (location == FRAG_RESULT_DEPTH) {
      rt = 255;
   } else if (location == FRAG_RESULT_STENCIL) {
      rt = 254;
   } else {
      assert(location >= FRAG_RESULT_DATA0);
      rt = location - FRAG_RESULT_DATA0;
   }

   return pan_nir_tile_rt_sample(b, nir_imm_int(b, rt), sample);
}

static inline nir_def *
pan_nir_tile_default_coverage(nir_builder *b)
{
   return nir_iand_imm(b, nir_load_cumulative_coverage_pan(b), 0x1f);
}

static inline nir_def *
pan_nir_res_handle(nir_builder *b, uint32_t table,
                   uint32_t index, nir_def *offset)
{
   if (offset) {
      return nir_ior_imm(b, nir_iadd_imm(b, offset, index),
                            pan_res_handle(table, 0));
   } else {
      return nir_imm_int(b, pan_res_handle(table, index));
   }
}

bool pan_nir_lower_store_component(nir_shader *shader);

bool pan_nir_lower_vertex_id(nir_shader *shader);
bool pan_nir_lower_vertex_id_zero_base(nir_shader *shader);

bool pan_nir_lower_image_ms(nir_shader *shader);
bool pan_nir_lower_image_64bit(nir_shader *shader);

bool pan_nir_lower_frag_coord_zw(nir_shader *shader);
bool pan_nir_lower_noperspective_vs(nir_shader *shader);
bool pan_nir_lower_noperspective_fs(nir_shader *shader);

bool pan_nir_lower_helper_invocation(nir_shader *shader);
bool pan_nir_lower_sample_pos(nir_shader *shader);
bool pan_nir_lower_xfb(nir_shader *nir);

/* 多视口（pan_nir_lower_viewport_index.c）。
 *
 * 视口数组一个视口一条记录，32 字节：前 16 字节是 scale 的 x、y、z 与一个空分量，后
 * 16 字节是 offset 的 x、y、z 与一个空分量，都是 32 位浮点。数组按 16 字节对齐分配。
 * 逐视口裁剪框数组一个视口一条记录，16 字节：min_x、min_y、max_x、max_y 四个 32 位
 * 整数，闭区间；空的框写成 min 为 1、max 为 0。逐视口深度范围数组一个视口一条记录，
 * 8 字节：所属视口深度范围的低端与高端两个 32 位浮点。三张数组由驱动写进内存。
 */
#define PAN_NIR_VIEWPORT_RECORD_SIZE         32
#define PAN_NIR_VIEWPORT_RECORD_SCALE        0
#define PAN_NIR_VIEWPORT_RECORD_OFFSET       16
#define PAN_NIR_VIEWPORT_SCISSOR_RECORD_SIZE 16
#define PAN_NIR_VIEWPORT_DEPTH_RECORD_SIZE   8

/* 驱动给出的两项读取：数组的设备地址（64 位）与活动条数（32 位）。回调在 b 的游标处
 * 生成读取并返回结果，data 原样传回。条数为 0 表示这次绘制不按视口号取数。 */
struct pan_nir_viewport_array {
   nir_def *(*load_addr)(nir_builder *b, const void *data);
   nir_def *(*load_count)(nir_builder *b, const void *data);
   const void *data;

   /* 多视图渲染里按视图取视口号：nir_lower_multiview 之后每个视图各写一份位置的顶点
    * 程序，每条位置的写按同一个视图写下的视口号取记录。为假时全部位置写按全程序的
    * 那一个视口号取，按视图写的视口号不认（各视图都按 0 号视口变换位置）。指定初始
    * 化时缺省为假。编译结果随它不同，驱动按设备决定。 */
   bool per_view;
};

/* 片元阶段另要读本片元的视口号（一个 32 位整数，平面插值的 varying）。回调要自己
 * 建输入（变量或 load_input）。 */
struct pan_nir_viewport_scissor {
   nir_def *(*load_index)(nir_builder *b, const void *data);
   nir_def *(*load_addr)(nir_builder *b, const void *data);
   nir_def *(*load_count)(nir_builder *b, const void *data);
   const void *data;
};

/* 按视口号取记录时的下标：index 按无符号数小于 count 时是 index，否则是 0。D3D11 与
 * Vulkan 都把越界的视口号留给实现，这里取 0 号视口。 */
nir_def *pan_nir_viewport_array_index(nir_builder *b, nir_def *index,
                                      nir_def *count);

/* 写了视口号的顶点程序：位置与视口号改成"临时变量 + 程序末尾一次写"，视口号的写在
 * 前、位置的写在后。由 bifrost_postprocess_nir 在 nir_lower_viewport_transform 之前
 * 调用，驱动不调。没写视口号或视口号恒为 0 的程序不改。 */
bool pan_nir_order_position_after_viewport_index(nir_shader *nir);

/* 写了视口号的顶点程序：把视口变换的 load_viewport_scale/offset 换成按视口号从视口
 * 数组取。驱动在 pan_postprocess_nir 之后、把这两条降成系统值之前调用；没写视口号或
 * 视口号恒为 0 的程序不改，返回 false，剩下的两条仍按 0 号视口的系统值降。 */
bool pan_nir_lower_viewport_index(nir_shader *nir,
                                  const struct pan_nir_viewport_array *array);

/* 片元程序开头加"按视口号取该视口的裁剪框，框外丢弃"。只在驱动要按视口判框的变体上
 * 调用；运行时条数为 0 时整段跳过。 */
bool pan_nir_lower_fs_viewport_scissor(
   nir_shader *nir, const struct pan_nir_viewport_scissor *scissor);

/* 片元阶段按本片元的视口号判深度值用的四项：视口号、逐视口深度范围数组的地址、
 * 活动视口个数与模式字（0 夹进所属视口的范围，非 0 把范围外的片元丢弃）。回调要自己
 * 建输入、读推常量或系统值。 */
struct pan_nir_viewport_depth_clamp {
   nir_def *(*load_index)(nir_builder *b, const void *data);
   nir_def *(*load_addr)(nir_builder *b, const void *data);
   nir_def *(*load_count)(nir_builder *b, const void *data);
   nir_def *(*load_mode)(nir_builder *b, const void *data);
   const void *data;
};

/* 片元程序末尾加"按视口号取该视口的深度范围，按模式字夹进去或丢弃范围外的片元"。
 * 规范要求这两个方向都用片元所属视口的 minDepth/maxDepth（"Primitive Clipping" 与
 * "Depth Clamping and Range Adjustment" 两节），硬件只有一组寄存器、写的是全部视口
 * 范围的并集，各视口范围不同时在片元阶段判。
 *
 * 程序自己写深度的每条写都写进一个临时变量，末尾判一次再写输出；没写深度的程序
 * 补一条"深度 = 插值深度（gl_FragCoord.z）"，代价是这条输出让 writes_depth 置上
 * （提前深度测试与 FPK 都关掉），所以只在需要逐视口判深度的绘制上由运行时条数打开。
 * 条数为 0 时整段跳过，深度值原样写回；模式字为 0 时夹，非 0 时丢弃范围外的片元。
 *
 * 只在驱动要按视口判深度的变体上调用；驱动的 sysval 条数决定运行时走不走。 */
bool pan_nir_lower_fs_viewport_depth_clamp(
   nir_shader *nir, const struct pan_nir_viewport_depth_clamp *clamp);

bool pan_nir_lower_image_index(nir_shader *shader,
                               unsigned vs_img_attrib_offset);
bool pan_nir_lower_texel_buffer_fetch_index(nir_shader *shader,
                                            unsigned attrib_offset);

void pan_nir_lower_texture_early(nir_shader *nir, unsigned gpu_id);
void pan_nir_lower_texture_late(nir_shader *nir, unsigned gpu_id);

nir_alu_type
pan_unpacked_type_for_format(const struct util_format_description *desc);

bool pan_nir_lower_framebuffer(nir_shader *shader,
                               const enum pipe_format *rt_fmts,
                               uint8_t raw_fmt_mask,
                               unsigned blend_shader_nr_samples,
                               bool broken_ld_special);

bool pan_nir_lower_fs_outputs(nir_shader *shader, bool skip_atest);

/* rk3588gpu-win：widen_coverage 为真时，在算出写渲染目标用的覆盖掩码
 * 之后、ATEST 之前把它改成"非零则全 1"；着色器自己写覆盖（oMask）时不做。
 * pan_nir_lower_fs_outputs 是 widen_coverage 为假的包装，给 PanVK 与单测用。 */
bool pan_nir_lower_fs_outputs_widen(nir_shader *shader, bool skip_atest,
                                    bool widen_coverage);

uint32_t pan_nir_collect_noperspective_varyings_fs(nir_shader *s);

/* Specify the mediump lowering behavior for pan_nir_collect_varyings */
enum pan_mediump_vary {
   /* Always assign a 32-bit format to mediump varyings */
   PAN_MEDIUMP_VARY_32BIT,
   /* Assign a 16-bit format to varyings with smooth interpolation, and a
    * 32-bit format to varyings with flat interpolation */
   PAN_MEDIUMP_VARY_SMOOTH_16BIT,
};

void pan_nir_collect_varyings(nir_shader *s, struct pan_shader_info *info,
                              enum pan_mediump_vary mediump);

/* 顶点段与片元段链接编译时把 mediump 浮点 varying 降成 16 位读写（bifrost 后端，
 * 实现与规则说明在 bifrost_compile.c；PanVK 在第 10 代起调用）。掩码按 gl_varying_slot 记位，
 * 只含 VARYING_SLOT_VAR0～VAR31。次序：
 * 1. pan_nir_mediump_vary16_vs_candidates：降低之前从顶点段的输出变量取候选槽
 *    （输出变量全是 mediump 的 32 位浮点；带流输出时为 0）。
 * 2. pan_nir_lower_mediump_vary16_fs：I/O 降低之后对片元段执行，在候选槽里再去掉
 *    平直插值、noperspective 插值、当纹理坐标用与有非 mediump 读的槽，把余下的槽
 *    改成 16 位读，返回这组槽。
 * 3. pan_nir_lower_mediump_vary16_vs：I/O 降低之后对顶点段执行（硬件与软件变体
 *    同一组槽），把第 2 步返回的槽改成 16 位写。
 * 两段必须用同一组槽：片元段按 F16 读的槽，顶点段必须按 F16 写，反之亦然。 */
uint64_t pan_nir_mediump_vary16_vs_candidates(const nir_shader *vs);
uint64_t pan_nir_lower_mediump_vary16_fs(nir_shader *fs, uint64_t candidates);
bool pan_nir_lower_mediump_vary16_vs(nir_shader *vs, uint64_t mask);

#endif /* __PAN_NIR_H__ */
