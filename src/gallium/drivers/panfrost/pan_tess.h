/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 外壳（TCS，hull）与域（TES，domain）两个阶段在 panfrost 里的
 * 对象与 pipe 钩子。
 *
 * 硬件没有细分单元。两个阶段照几何着色器的路子交给 src/poly 改写：外壳按计算程序运行、
 * 域按读参数缓冲的顶点程序（IDVS）运行。与几何着色器相同，建状态只收下 NIR 与声明，
 * 编译推迟到绘制。
 *
 * 外壳的计算变体从这里出——NIR 一侧的编译函数（本头文件的
 * panfrost_tcs_compile_nir，单测离线调用）与带缓存的编译入口 panfrost_tcs_compile
 *（pan_tess.c，绘制接线派发外壳前调）。
 *
 * 域的硬件变体也从这里出：NIR 一侧是 panfrost_tes_compile_nir，带缓存的入口是
 * pan_tess.c 的 panfrost_tes_compile。poly_nir_lower_tes(nir, true) 把它改写为 IDVS 的顶点程序，
 * 由细分器写出的 u32 索引逐个域点着色；像素着色器读 SV_PrimitiveID 的绘制多编
 * 一份，把补丁号作 flat 输出交给像素着色器（图元编号的落法见
 * rk3588gpu-win/docs/d3d11/tessellation/ds-draw/design.md）。输出与像素着色器输入按寄存器号
 * 对接：域把带系统值的寄存器另写到 GENERIC[r]（前端），硬件变体只留像素着色器
 * 读的那几份（本头文件的 panfrost_nir_strip_register_mirrors，按
 * panfrost_vs_key::mirror_strip）。软件变体（细分接几何着色器与
 * 流输出时用）同处：NIR 一侧是 panfrost_tes_sw_compile_nir，带缓存的入口是
 * pan_tess.c 的 panfrost_tes_compile_sw。
 *
 * 编译产物与缝线的字段都挂在 panfrost_tess_programs 上（输出缓冲的步长、两个阶段
 * 的变体），用途写在各字段旁的注释里。
 *
 * 细分器参数的换算在 pan_tess_params.h（纯逻辑，驱动与单测共用）：由两个阶段建
 * 状态时记下的声明选出细分内核并填 poly_tess_params 的静态字段。本文件把它带进
 * 驱动，绘制路径在派发链里按绑定的外壳与域调它。
 */
// 文档：D11-TESS-CHAIN、D11-TESS-DS

#ifndef PAN_TESS_H
#define PAN_TESS_H

#include <assert.h>
#include <stdint.h>

#include "compiler/shader_enums.h"
#include "pan_compiler.h"
#include "pan_context.h" /* struct panfrost_shader_key（域硬件变体表的键） */
#include "pan_gs.h"
#include "pan_tess_caps.h"
#include "pan_tess_params.h"
#include "pan_tess_plan.h"
#include "util/bitscan.h"
#include "util/u_dynarray.h"

struct nir_shader;
struct panfrost_batch;
struct panfrost_context;
struct panfrost_uncompiled_shader;
struct pipe_context;
struct pipe_screen;
struct pipe_shader_state;

/* 一个外壳状态或一个域状态挂在 panfrost_uncompiled_shader::tess 上（与 GS 的
 * panfrost_uncompiled_shader::gs 同一位置、同一生命周期）。
 *
 * 声明部分在建状态时从 NIR 读一次就丢掉，绘制接线单不再读 NIR——对照 asahi 的
 * agx_create_shader_state（agx_state.c）里 agx_uncompiled_shader::tess 的读法，
 * 两个阶段共用一份。
 *
 * 编译产物按 CSO 的生命周期释放（panfrost_tess_free_programs）。建状态时变体表
 * 是空的，编译入口第一次被调才编。 */
/* 域硬件变体表的一项。键的各项与 panfrost_tes_compile 的取值一一对应：
 *  - key：编译键，与普通顶点着色器同一取法（pan_shader.c 的 panfrost_build_vs_key：
 *    noperspective 输入掩码、多视口、层号副本），整份按字节比较；
 *  - point_mode：外壳声明的输出拓扑是不是点（poly 只在点模式补 gl_PointSize 的写）；
 *  - fs_reads_primid：像素着色器读不读 SV_PrimitiveID（读时多写一条补丁号的 flat 输出）。
 * 寄存器另写份的去留（mirror_strip）在 key 里。
 * 同一份域代码配不同像素着色器或不同视口个数时，以上各项可以不同，因此各存一份。 */
struct panfrost_tes_hw_variant {
   struct panfrost_uncompiled_shader *shader;
   struct panfrost_shader_key key;
   bool point_mode;
   bool fs_reads_primid;
};

struct panfrost_tess_programs {
   /* ---- 建状态时从 NIR 的声明读（两个阶段都有的那几项） ---- */

   /* 域（三角 / 四边形 / 等值线）、划分、点模式与绕向。取自
    * nir->info.tess 的 _primitive_mode / spacing / point_mode / ccw；spacing 在
    * NIR 里是 2 位的 gl_tess_spacing，这里按原值存（细分器内核的换算在
    * pan_tess_params.h 做，不在这里折算）。 */
   enum tess_primitive_mode domain;
   unsigned spacing;
   bool point_mode;
   bool ccw;

   /* 外壳声明的输出控制点数（nir->info.tess.tcs_vertices_out）。域的输入控制点数
    * 不记在这里：它等于绑定的外壳的输出控制点数，绘制时的每补丁控制点数取上下文的
    * patch_vertices（pipe 的 set_patch_vertices）。 */
   uint8_t output_cp_count;

   /* ---- 编译产物 ---- */

   /* 外壳经 poly_nir_lower_tcs 改写、按计算程序编译的变体，按
    *（外壳，输入控制点数）缓存——本结构体挂在哪份外壳 CSO 上是键的前一半，
    * 每补丁控制点数是后一半，直接作下标（1～32，下标 0 不用：非补丁拓扑不派发
    * 外壳）。编译入口 panfrost_tcs_compile 命中复用、未命中现编；绘制接线
    * 派发外壳前按同一对值取变体。编译产物本身不烘每补丁控制点数
    *（poly 的改写把控制点输入的取数落在运行时读 tess 参数缓冲的 input_patch_size，
    * 见 poly_nir_lower_tess.c 的 tcs_load_input），键保留它是让编译与派发两侧的
    * 键同形。 */
   struct panfrost_uncompiled_shader *cs[PAN_TESS_MAX_PATCH_VERTICES + 1];

   /* 域经 poly_nir_lower_tes(nir, true) 改写成 IDVS 顶点程序后的产物。键是编译键、
    *（点模式，像素着色器读图元编号），以及像素读 v0 时把域的位置另写成 VAR0
    * 通用输出的分量数（见 struct panfrost_tes_hw_variant）。点模式来自外壳声明的
    * 输出拓扑：D3D 的域字节码只声明域，不声明输出拓扑，所以 poly 看到的那一份由
    * 编译入口按调用方给的开关置上；poly 只在点模式下补一条 gl_PointSize 的写，
    * 两种点模式是两份不同的程序。像素着色器读 SV_PrimitiveID 时多写一条补丁号的
    * flat 输出（图元编号的落法见 rk3588gpu-win/docs/d3d11/tessellation/ds-draw/design.md）。
    * 输出拓扑与绕向见各缓存项；绕向只影响绘制图元与
    * 绕向，不进这个键。
    *
    * 按编出来的先后追加，一项一份变体：不同像素着色器的通用输入槽表可以不止
    * 一张，固定四份会复用错变体。删除 CSO 时整表遍历释放。 */
   struct util_dynarray vs_hw;

   /* 域经 poly_nir_lower_tes(nir, false) 加 poly_nir_lower_vs_before_gs
    * 改写成的软件形态（细分接几何着色器与流输出时用）：输出写进
    * 顶点输出缓冲、按非 IDVS 的顶点程序编、由计算作业派发，键用
    * panfrost_vs_key::sw_before_gs（与前置 VS 的软件变体同一形态）。按域缓存一份
    *（点模式不进这个变体：poly 只在硬件变体里补点大小写）。
    * 给外壳供控制点的顶点着色器软件变体不在这里：它记在
    * panfrost_uncompiled_shader::vs_sw 上（pan_gs.c 的 panfrost_gs_compile_vs_sw，
    * 键 sw_before_tcs）。 */
   struct panfrost_uncompiled_shader *cs_sw;

   /* 外壳写进 tess 参数缓冲的逐顶点输出掩码
    *（poly 的 poly_tcs_per_vertex_outputs）与 tess 参数缓冲里每个补丁占的步长
    *（字节，poly 的 poly_tcs_output_stride：因子 6 个 float + 补丁常量 +
    * 逐顶点输出）。编译第一个变体时从改写过的 NIR 算出记下（poly 改写后
    * info 的输出掩码还在，pan_nir_lower_poly_to_compute 清 info 之前取），
    * 与变体个数无关，编一次就是这组值；补丁派发计划按它分配 tess 参数缓冲。 */
   uint64_t per_vertex_outputs;
   unsigned output_stride;

   /* 外壳写出的补丁常量槽数（panfrost_tcs_layout::nr_patch_outputs），与上两项同时
    * 记下，填 poly_tess_params::tcs_patch_constants。 */
   unsigned patch_constants;

   /* 每个状态一行日志用的序号，与 panfrost_gs_programs::serial 同用法。 */
   unsigned serial;
};

/* v10 且 RK_GS 不为 0（pan_tess_caps.h）时返回真。屏填能力位与上下文挂钩子都调它，
 * 两边读同一个环境变量、同一个判定，不会出现"报了能力位但钩子是空的"。 */
bool panfrost_tess_enabled(struct pipe_screen *pscreen);

/* 挂六个钩子与 set_patch_vertices；开关关时一个都不挂（与 panfrost_gs_context_init
 * 同一做法，前端判空后对两个阶段的建入口返回 E_OUTOFMEMORY 并写原因）。
 * 由 panfrost_shader_context_init（pan_shader.c）调。 */
void panfrost_tess_context_init(struct pipe_context *pctx);

/* 释放 CSO 上的编译产物：panfrost_tess_programs 里非空的各变体走
 * panfrost_delete_shader_state，结构体本身挂在 CSO 上、随 CSO 释放。 */
void panfrost_tess_free_programs(struct pipe_context *pctx,
                                 struct panfrost_tess_programs *tess);

/* ---- 每笔绘制的计划 ---- */

/* 汇总一次补丁绘制的驱动侧取值，交给 pan_tess_plan.h 的纯函数算各缓冲的字节数
 * 与三段网格。hull 是绑定的外壳状态，取它的输出控制点数与输出缓冲步长（步长在
 * 编外壳的计算变体时由 poly 的布局决定，所以调用方先经 panfrost_tcs_compile 取到
 * 变体、再调本函数）。vertex_outputs 是软件顶点着色器写出的输出掩码，取编译那份
 * 软件变体时记下的 outputs_written（panfrost_uncompiled_shader::vs_sw_outputs）：
 * 软件顶点输出缓冲的字节数按它的置位个数算，传 0 时不为它分配。
 *
 * vertex_count 是每实例的顶点数（带索引绘制时是索引数），instance_count 是实例数。
 * 返回值的 status 为 PAN_TESS_PLAN_OK 时 patch_count 非 0，调用方按各字段分配缓冲
 * 并派发；NO_PATCHES 是合法的空绘制（余数不足一个补丁或实例数为 0），不分配、
 * 不派发、不写日志；其余为拒绝，已写一条限频的原因行（外壳序号、各字段取值与
 * 失败取值）。 */
struct pan_tess_draw_plan
panfrost_tess_plan_draw(struct panfrost_context *ctx,
                        struct panfrost_uncompiled_shader *hull,
                        uint64_t vertex_outputs, uint32_t vertex_count,
                        uint32_t instance_count);

/* ---- 细分 heap ---- */

/* 上下文一块只给 GPU 用的缓冲的字节数。细分内核在 GPU 上从它分每个补丁的域点与
 * u32 索引：三个细分内核与几何着色器一样从 poly_heap 往后切。取 128 MiB，与 Asahi
 * 的 agx_batch_heap 同值；理由与每补丁最坏用量写进
 * rk3588gpu-win/docs/d3d11/tessellation/dispatch-chain/design.md。必须小于 2^31：分配失败时内核在
 * poly_heap::bottom 置最高位，低 31 位的累加不能进位到它。 */
#define PANFROST_TESS_HEAP_SIZE (128u << 20)

/* 内核在 poly_heap::bottom 的第 31 位记溢出，低 31 位的累加不能进位到它，整块大小
 * 因此必须小于 2^31。这里在编译期检查，改大取值时由编译器拦下。 */
static_assert(PANFROST_TESS_HEAP_SIZE < (1u << 31),
              "PANFROST_TESS_HEAP_SIZE must stay below the heap overflow bit");

/* 分配失败时内核在 poly_heap::bottom 置的位，与 libpan 的 PAN_TESS_HEAP_OVERFLOW
 * 同值。诊断开关打开时驱动按这一位判读回的原因。 */
#define PANFROST_TESS_HEAP_OVERFLOW (1u << 31)

/* 本批的细分 heap 描述符：第一次调用时建，返回描述符与缓冲基址的 GPU 地址。
 * desc 填进 poly_tess_params::heap，base 填进 poly_tess_params::patch_coord_buffer
 *（域点按 base + coord_allocs[patch] 取）。
 *
 * 描述符在批内存池里，基址为上下文那块缓冲、bottom 为 0、size 为整块；本批的细分
 * 绘制共用它，GPU 依次往后分。建描述符时同时把这块缓冲按写访问记在批次上：后一个
 * 批次的细分内核开始写之前，前一个批次读它的工作已经完成（依据写在 design.md 的
 * "批次先后"一节）。线程栈不在这里计入：本笔所需的线程栈由绘制接线在第一个作业
 * 派发之前经 pan_csf.c 的 csf_tess_take_stack 一次取块。
 *
 * 缓冲无法创建或批内存池分配失败时返回 false 并写原因，调用方不派发。 */
bool panfrost_tess_batch_heap(struct panfrost_batch *batch, uint64_t *desc,
                              uint64_t *base);

/* 释放上下文持有的细分 heap 与诊断登记（诊断登记里的池 BO 引用），上下文销毁时调。 */
void panfrost_tess_context_cleanup(struct panfrost_context *ctx);

/* 诊断开关打开时，flush 交出批次之后读回各批描述符：先等 GPU 用完这块缓冲，再写
 * 一行用量（批次序号、笔数、补丁数、累计上界与 bottom 的低 31 位），并按
 * PANFROST_TESS_HEAP_OVERFLOW 判溢出，溢出时写一行原因（批次序号、本批细分笔数、
 * heap 大小、bottom）。开关关或没有登记时什么也不做。 */
void panfrost_tess_heap_diag_check(struct panfrost_context *ctx);

/* ---- 外壳编成计算程序 ---- */

/* 外壳编译产物的输出布局，编译时从改写过的 NIR 记一份（panfrost_tess_programs
 * 的 per_vertex_outputs / output_stride）。字段与 Vulkan 侧 panvk_tess_layout 的
 * 同名段同义：per_vertex_outputs 是逐顶点输出的位图（poly_tcs_per_vertex_outputs），
 * output_stride 是每个补丁在 tess 参数缓冲里占的字节步长（poly_tcs_output_stride）。 */
struct panfrost_tcs_layout {
   uint64_t per_vertex_outputs;
   unsigned output_stride;

   /* 补丁常量占的槽数：util_last_bit(patch_outputs_written)，与 panvk_tess_layout 的
    * nr_patch_outputs 同一取法，poly 改写之前取 */
   unsigned nr_patch_outputs;
};

/* nir_lower_io 的每属性槽数，与 pan_gs.c 建时预处理、d3d10umd 离线单测的
 * glsl_type_size 同一取法。 */
static inline int
pan_tess_io_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 定义在 pan_nir_lower_sysvals.c（pan_context.h 也声明；这里再声明一份让本头文件
 * 自含——panfrost_tcs_compile_nir 在 poly 改写之后调它）。 */
void panfrost_nir_lower_poly_intrinsics(struct nir_shader *s);

/* 外壳计算程序的 NIR 一侧共用实现，见下面 panfrost_tcs_compile_nir 的说明。外壳里
 * 应用写外部内存的指令原样保留：细分链每笔只派发一遍（细分接几何着色器时几何链按
 * GPU 写的输出绘制参数继续运行，不重新运行外壳），每个补丁的外壳调用只执行一次。 */
static inline nir_shader *
panfrost_tcs_compile_nir_ex(nir_shader *tcs,
                            struct panfrost_tcs_layout *layout)
{
   assert(tcs->info.stage == MESA_SHADER_TESS_CTRL);

   const unsigned output_cp = tcs->info.tess.tcs_vertices_out;

   (void)nir_lower_io(tcs, nir_var_shader_in | nir_var_shader_out,
                      pan_tess_io_size, 0);

   /* 补丁常量槽数在 poly 改写之前取（与 panvk_tess_info_fill 同一时机） */
   const unsigned nr_patch_outputs =
      util_last_bit(tcs->info.patch_outputs_written);

   (void)poly_nir_lower_tcs(tcs);

   if (layout) {
      layout->per_vertex_outputs = poly_tcs_per_vertex_outputs(tcs);
      layout->output_stride = poly_tcs_output_stride(tcs);
      layout->nr_patch_outputs = nr_patch_outputs;
   }

   pan_nir_lower_poly_to_compute(tcs, MAX2(output_cp, 1u));
   panfrost_nir_lower_poly_intrinsics(tcs);
   return tcs;
}

/* 外壳计算程序的 NIR 一侧（编译入口 panfrost_tcs_compile 的前半，单测离线调用）。
 * tcs 被就地改写并原样返回；布局写进 *layout。次序与 d3d10umd 离线单测的整链
 *（ShaderTestHarness.c 的 tess_lower_tcs）一致：
 *   1. nir_lower_io：poly 只认 intrinsic 形式的输入输出；
 *   2. poly_nir_lower_tcs：外壳降低为计算程序（直调，不经 NIR_PASS——直调口径见
 *      pan-stages/design.md 的 D11-TESS-PAN-POLY 与 pan_gs.c）；
 *   3. 布局：poly_tcs_per_vertex_outputs / poly_tcs_output_stride 读 info 的输出
 *      掩码，poly 改写后还在、下一步清 info 之前取；
 *   4. pan_nir_lower_poly_to_compute：stage 换 COMPUTE，工作组宽度 = 外壳声明
 *      的输出控制点数（poly 把调用号落在组内线程号上、补丁号落在工作组编号上，
 *      宽度错了调用号就错位）；
 *   5. panfrost_nir_lower_poly_intrinsics：poly 内部指令的驱动侧降低（与
 *      panfrost_shader_compile 的次序相同：它先于 panfrost_nir_lower_sysvals）。
 * 之后交给 panfrost_compile_one_variant（panfrost_shader_get 一套：计算程序在里面补
 * preprocess / postprocess 与 sysval 降低）。 */
static inline nir_shader *
panfrost_tcs_compile_nir(nir_shader *tcs, struct panfrost_tcs_layout *layout)
{
   return panfrost_tcs_compile_nir_ex(tcs, layout);
}

/* 外壳的计算变体（编译入口）：按（外壳，输入控制点数）缓存，命中复用、未命中
 * 现编（panfrost_tcs_compile_nir + panfrost_compile_one_variant）。绘制接线在派发外壳
 * 前调，每补丁控制点数取上下文的
 * patch_vertices——1～32 之外（0 是"非补丁拓扑"）返回 NULL 并写原因。绘制与建状态
 * 在同一线程，变体表不持锁（与 panfrost_compile_one_variant 建 GS 各程序时同一口径）。 */
struct panfrost_uncompiled_shader *
panfrost_tcs_compile(struct panfrost_context *ctx,
                     struct panfrost_uncompiled_shader *hull,
                     uint8_t input_cp_count);

/* ---- 域的硬件变体 ---- */

/* vary 缓冲的固定槽掩码：与编译器的 pan_get_fixed_varying_mask 同一口径，再扣掉
 * VARYING_SLOT_PRIMITIVE_ID 与 VARYING_SLOT_LAYER。这两项的输出写都落进位置流
 * （bifrost 的 VA_SHADER_OUTPUT_ATTRIB，bi_emit_store_vary 把图元编号写在位置流
 * 属性部分的第 12 字节、层号写在第 2 字节），不写 vary 缓冲，也就不该占 vary
 * 缓冲的槽。位置与点大小 pan_get_fixed_varying_mask 已扣（各有自己的缓冲）。
 *
 * 算进固定槽数时，写这两项的顶点程序（域硬件变体把补丁号交给像素着色器、几何链
 * rast 段透传几何着色器的编号或层号、顶点着色器写 SV_RenderTargetArrayIndex）把
 * 每个普通 varying 写到高一槽的位置。像素着色器只读普通 varying 时用 LD_VAR_BUF
 * （下面的 pan_fs_use_ld_var_buf），偏移按像素着色器自己的输入掩码算，
 * 不经过绘制侧的描述符换算，于是读到低一槽、没有写过的内容。像素着色器读视口号
 * 时（多视口的逐视口裁剪变体）改用描述符，描述符按顶点程序的掩码换算，两边对得上，
 * 所以这个错位只在单视口的绘制上出现。
 *
 * 编译器的输入掩码（panfrost_shader_compile）、绘制侧的 varying 描述符索引
 *（panfrost_emit_varying_descriptors）与每顶点的 vary 缓冲步长
 *（panfrost_vertex_attribute_stride）都从这里取，三处不分叉。PanVK 的固定槽同样
 * 不含层号（panvk_viewport_array.h 的 panvk_fixed_varying_mask 只放视口号）。 */
static inline uint32_t
pan_tess_varying_fixed_mask(uint64_t outputs_written)
{
   return pan_get_fixed_varying_mask(outputs_written) &
          ~(uint32_t)(VARYING_BIT_PRIMITIVE_ID | VARYING_BIT_LAYER);
}

/* 一个 varying 在 vary 缓冲里的槽号（每槽 16 字节）：固定槽在前、按掩码紧排，普通
 * varying 在后、按从 VAR0 起的编号排。fixed_mask 是顶点程序的固定槽掩码（上面的
 * pan_tess_varying_fixed_mask）。算式与编译器排写偏移的 bi_varying_base_bytes
 *（bifrost_compile.c）相同；绘制侧的 varying 描述符按它取索引。 */
static inline unsigned
pan_varying_buffer_slot(uint32_t fixed_mask, gl_varying_slot location)
{
   if (location >= VARYING_SLOT_VAR0)
      return util_bitcount(fixed_mask) + (unsigned)(location - VARYING_SLOT_VAR0);

   return util_bitcount(fixed_mask & BITFIELD_MASK(location));
}

/* 片段着色器能不能用 LD_VAR_BUF 读 varying：只读位置、点大小与前 16 个普通 varying
 * 时可以，偏移按片段着色器自己的固定槽掩码算（bifrost_compile.c 的
 * bi_varying_base_bytes）；读了别的固定槽时改用 LD_VAR 加描述符，描述符按顶点程序
 * 的固定槽掩码换算（panfrost_emit_varying_descriptors）。inputs_read 是编译时的
 * 输入掩码。驱动（pan_shader.c）与 d3d10umd 的着色器单测都用这一份。 */
static inline bool
pan_fs_use_ld_var_buf(uint64_t inputs_read)
{
   const uint64_t allowed = VARYING_BIT_POS | VARYING_BIT_PSIZ |
                            BITFIELD64_MASK(16) << VARYING_SLOT_VAR0;

   return (inputs_read & ~allowed) == 0;
}

/* 片元键的 vs_fixed_varyings：光栅化前最后一个阶段的输出里有没有占 vary 缓冲固定槽
 * 的项（颜色、背面颜色、雾、TEX0～7、裁剪距离等；位置、点大小、图元编号、层号不占）。
 * outputs_written 是那个阶段的 CSO 的输出掩码。
 *
 * gallium 的着色器按语义链接，顶点一侧的输出集合与片元一侧的输入集合可以不同。
 * vary 缓冲里固定槽排在普通 varying 之前，顶点程序按自己写的固定槽个数排普通
 * varying 的写偏移；LD_VAR_BUF 的读偏移在编片段着色器时定死，只能按片段着色器自己
 * 的输入算，而能用 LD_VAR_BUF 的片段着色器不读固定槽、算出的固定槽个数是 0。于是
 * 顶点程序写了固定槽而片段着色器只读普通 varying 时，两边的偏移差"顶点程序写的固定
 * 槽个数"槽。为真时片段着色器按另一个变体编，经描述符读（下面的
 * pan_fs_use_ld_var_buf_linked），描述符在绘制时按顶点程序的掩码换算，两边对齐。
 *
 * 变体在编译时另加的固定槽（视口号、层号副本、剔除距离插值量）不必算进来：加这些
 * 输出的条件与片段着色器读它们的条件相同，读了固定槽的片段着色器本来就经描述符读。
 * LD_VAR_BUF 只在 v9 起使用，更早的架构按位置链接，恒为假、不多出变体。 */
static inline bool
pan_fs_vs_fixed_varyings(unsigned arch, uint64_t outputs_written)
{
   return arch >= 9 && pan_tess_varying_fixed_mask(outputs_written) != 0;
}

/* 一次绘制里片段着色器能不能用 LD_VAR_BUF：自己的输入允许（pan_fs_use_ld_var_buf），
 * 并且光栅化前最后一个阶段没写占 vary 缓冲固定槽的输出（片元键的
 * vs_fixed_varyings 为假）。 */
static inline bool
pan_fs_use_ld_var_buf_linked(uint64_t inputs_read, bool vs_fixed_varyings)
{
   return !vs_fixed_varyings && pan_fs_use_ld_var_buf(inputs_read);
}

/* 层号原值的副本所在的固定槽。
 *
 * 层号本身写进位置流（见上面的 pan_tess_varying_fixed_mask），硬件按它选层。D3D11 的
 * 规则（D3D11.3 功能规范第 15.15 节）：层号不小于渲染目标视图的层数时画到第 0 层，
 * 片段着色器读 SV_RenderTargetArrayIndex 读到的是前一阶段写的原值，不计这一步夹取。
 * 写层号的顶点程序把位置流里的层号夹到 0（panfrost_nir_clamp_layer_output），片段
 * 着色器读层号时，光栅化前的最后一个阶段另把原值写到这个槽（键的 fs_reads_layer，
 * panfrost_nir_store_layer_copy），片段着色器读这个槽（panfrost_nir_lower_fs_layer_input）。
 * 每层帧缓冲描述符的 frame_argument 给的是夹过的层号，读它对越界的层号不对。
 *
 * 槽号借 VARYING_SLOT_VIEW_INDEX：D3D 没有多视图，d3d10umd 翻出的着色器不用这个槽。
 * bifrost 编译器把它当普通固定槽写进 vary 缓冲（VA_SHADER_OUTPUT_VARY），不进位置流；
 * 它在两侧的固定槽掩码里（pan_tess_varying_fixed_mask、pan_get_fixed_varying_mask），
 * 片段着色器读了固定槽，不用 LD_VAR_BUF，经描述符读 varying，两侧的槽号对齐。 */
#define PAN_LAYER_COPY_SLOT VARYING_SLOT_VIEW_INDEX

/* 正反面改读 PAN_POLYGON_FACING_SLOT（pan_gs.h）的一条 load_front_face */
static inline bool
pan_lower_fs_polygon_facing_instr(nir_builder *b, nir_intrinsic_instr *intr,
                                  UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_front_face)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *face = nir_load_input(b, 1, 32, nir_imm_int(b, 0),
                                  .io_semantics.location = PAN_POLYGON_FACING_SLOT,
                                  .io_semantics.num_slots = 1,
                                  .dest_type = nir_type_uint32);
   nir_def *front = nir_ine_imm(b, face, 0);
   const unsigned bit_size = intr->def.bit_size;

   /* 布尔取 1 位；更宽的布尔按全 1 与 0 表示 */
   nir_def *value =
      bit_size == 1 ? front
                    : nir_bcsel(b, front, nir_imm_intN_t(b, -1, bit_size),
                                nir_imm_intN_t(b, 0, bit_size));

   nir_def_replace(&intr->def, value);
   return true;
}

/* 片段着色器读的正反面改读多边形模式几何着色器写的原三角形朝向
 *（pan_gs.h 的 PAN_POLYGON_FACING_SLOT）。只在片元键的 polygon_facing 为真时调用：那一笔的线
 * 由几何着色器写了这个槽（panfrost_polygon_mode_key 的 facing 按同一个片段着色器
 * 判，两侧同时成立）。改完在 inputs_read 里加上这个槽并重排输入的 base。返回是否
 * 改动。 */
static inline bool
panfrost_nir_lower_fs_polygon_facing(nir_shader *nir)
{
   if (nir->info.stage != MESA_SHADER_FRAGMENT)
      return false;

   const bool progress = nir_shader_intrinsics_pass(
      nir, pan_lower_fs_polygon_facing_instr, nir_metadata_control_flow, NULL);

   if (progress) {
      BITSET_CLEAR(nir->info.system_values_read, SYSTEM_VALUE_FRONT_FACE);
      nir->info.inputs_read |= BITFIELD64_BIT(PAN_POLYGON_FACING_SLOT);
      nir_recompute_io_bases(nir, nir_var_shader_in);
   }
   return progress;
}

static inline bool
pan_lower_fs_layer_input_instr(nir_builder *b, nir_intrinsic_instr *intr,
                               UNUSED void *data)
{
   if ((intr->intrinsic != nir_intrinsic_load_input &&
        intr->intrinsic != nir_intrinsic_load_interpolated_input) ||
       nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_LAYER)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   /* 层号是标量，在第 0 个分量；别的分量没有阶段写，读成 0。副本是整数，按平面读
    *（load_input），与 D3D 要求的常量插值相同。 */
   const unsigned bit_size = intr->def.bit_size;
   const unsigned first = nir_intrinsic_component(intr);
   nir_def *copy = nir_load_input(b, 1, 32, nir_imm_int(b, 0),
                                  .io_semantics.location = PAN_LAYER_COPY_SLOT,
                                  .io_semantics.num_slots = 1,
                                  .dest_type = nir_type_uint32);
   nir_def *layer = nir_u2uN(b, copy, bit_size);
   nir_def *comps[NIR_MAX_VEC_COMPONENTS];

   for (unsigned c = 0; c < intr->def.num_components; c++)
      comps[c] = first + c == 0 ? layer : nir_imm_intN_t(b, 0, bit_size);

   nir_def_replace(&intr->def, nir_vec(b, comps, intr->def.num_components));
   return true;
}

/* 片段着色器读层号（SV_RenderTargetArrayIndex）改为读层号原值的副本
 *（PAN_LAYER_COPY_SLOT）。
 *
 * 前一阶段的层号写进位置流，不写 vary 缓冲；片段着色器把层号当 varying 读时，描述符
 * 按顶点程序的掩码换算出的是别的槽。副本由光栅化前的最后一个阶段在键的
 * fs_reads_layer 为真时写（panfrost_fs_reads_layer 按同一个 inputs_read 判断，两侧
 * 同时成立）。
 *
 * 改完从 inputs_read 里去掉层号、加上副本的槽并重排输入的 base。只用于 v9 及以后，
 * 与写副本的一侧同一条件（pan_shader.c）。返回是否改动。 */
static inline bool
panfrost_nir_lower_fs_layer_input(nir_shader *nir)
{
   if (nir->info.stage != MESA_SHADER_FRAGMENT ||
       !(nir->info.inputs_read & VARYING_BIT_LAYER))
      return false;

   const bool progress = nir_shader_intrinsics_pass(
      nir, pan_lower_fs_layer_input_instr, nir_metadata_control_flow, NULL);

   nir->info.inputs_read &= ~VARYING_BIT_LAYER;
   if (progress)
      nir->info.inputs_read |= BITFIELD64_BIT(PAN_LAYER_COPY_SLOT);
   nir_recompute_io_bases(nir, nir_var_shader_in);
   return progress;
}

static inline bool
pan_store_layer_copy_instr(nir_builder *b, nir_intrinsic_instr *intr,
                           UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_store_output ||
       nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_LAYER)
      return false;

   /* 每条层号写之后跟一条副本写，取同一个值：分支里的写各自跟着，副本与层号同路 */
   b->cursor = nir_after_instr(&intr->instr);
   nir_store_output(b, nir_channel(b, intr->src[0].ssa, 0), nir_imm_int(b, 0),
                    .write_mask = 0x1,
                    .io_semantics.location = PAN_LAYER_COPY_SLOT,
                    .io_semantics.num_slots = 1, .src_type = nir_type_uint32);
   return true;
}

/* 寄存器另写份（panfrost_uncompiled_shader::register_mirrors）的删除：光栅化变体
 * （顶点着色器、域的硬件变体、几何链的 rast 程序）只留片段着色器读的那几份，mask
 * 取 panfrost_vs_key::mirror_strip。另写份是前端加的 VARYING_SLOT_VAR0 + r 的输出
 * 写；寄存器另有普通分量时另写份与它们合成同一个 GENERIC[r]，前端不把这种寄存器
 * 放进 register_mirrors，所以 mask 里的槽上只有另写份。删完清掉 outputs_written
 * 的对应位，之后数固定槽与排 varying 都按删后的输出。 */
static inline bool
panfrost_strip_register_mirror(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const uint32_t mask = *(const uint32_t *)data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   const unsigned loc = nir_intrinsic_io_semantics(intr).location;
   if (loc < VARYING_SLOT_VAR0 || loc >= VARYING_SLOT_VAR0 + 32 ||
       !(mask & BITFIELD_BIT(loc - VARYING_SLOT_VAR0)))
      return false;

   nir_instr_remove(&intr->instr);
   return true;
}

static inline bool
panfrost_nir_strip_register_mirrors(nir_shader *nir, uint32_t mask)
{
   if (!mask)
      return false;

   const bool progress = nir_shader_intrinsics_pass(
      nir, panfrost_strip_register_mirror, nir_metadata_control_flow, &mask);

   nir->info.outputs_written &= ~((uint64_t)mask << VARYING_SLOT_VAR0);
   return progress;
}

/* 片段着色器读层号时，光栅化前的最后一个阶段把层号原值另写到 PAN_LAYER_COPY_SLOT
 *（键的 fs_reads_layer）。没写层号的程序写常量 0：D3D 的规则是没有阶段写层号时层号为 0。
 * 加完按语义重排输出的 base，副本的槽在普通 varying 之前（槽号小于 VAR0），与编译器
 * 排的槽号一致。在算固定槽掩码之前调用。 */
static inline void
panfrost_nir_store_layer_copy(nir_shader *nir)
{
   bool wrote = false;

   if (nir->info.outputs_written & VARYING_BIT_LAYER)
      wrote = nir_shader_intrinsics_pass(nir, pan_store_layer_copy_instr,
                                         nir_metadata_control_flow, NULL);

   if (!wrote) {
      nir_function_impl *impl = nir_shader_get_entrypoint(nir);
      nir_builder b = nir_builder_at(
         nir_after_block_before_jump(nir_impl_last_block(impl)));

      nir_store_output(&b, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
                       .write_mask = 0x1,
                       .io_semantics.location = PAN_LAYER_COPY_SLOT,
                       .io_semantics.num_slots = 1, .src_type = nir_type_uint32);
   }

   nir->info.outputs_written |= BITFIELD64_BIT(PAN_LAYER_COPY_SLOT);
   nir_recompute_io_bases(nir, nir_var_shader_out);
}

struct pan_layer_clamp_ctx {
   unsigned ubo;
   unsigned offset;
};

static inline bool
pan_clamp_layer_instr(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct pan_layer_clamp_ctx *ctx = data;

   if (intr->intrinsic != nir_intrinsic_store_output ||
       nir_intrinsic_io_semantics(intr).location != VARYING_SLOT_LAYER)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *layer = nir_channel(b, intr->src[0].ssa, 0);
   nir_def *count = nir_load_ubo(b, 1, 32, nir_imm_int(b, ctx->ubo),
                                 nir_imm_int(b, ctx->offset), .align_mul = 4,
                                 .align_offset = 0, .range_base = ctx->offset,
                                 .range = 4);
   nir_def *clamped =
      nir_bcsel(b, nir_ult(b, layer, count), layer, nir_imm_int(b, 0));

   nir_src_rewrite(&intr->src[0], clamped);
   return true;
}

/* 写层号的顶点程序（光栅化前的最后一个阶段）把位置流里的层号按 D3D 的规则夹取：
 * 不小于本批帧缓冲层数的层号（按 32 位无符号数比较）换成 0。不夹时硬件只取低 8 位，
 * 257 落到第 1 层，不小于层数的层号不落到任何一层。层数由调用方登记的系统值给出
 *（ubo 与 offset 是它在系统值常量缓冲里的位置，pan_context.h 的
 * PAN_SYSVAL_LAYER_COUNT）。在系统值降低之后调用：新加的读直接是 load_ubo。
 * 层号原值的副本（panfrost_nir_store_layer_copy）在这之前已取原值，不受影响。
 * 返回是否改动。 */
static inline bool
panfrost_nir_clamp_layer_output(nir_shader *nir, unsigned ubo, unsigned offset)
{
   if (nir->info.stage != MESA_SHADER_VERTEX ||
       !(nir->info.outputs_written & VARYING_BIT_LAYER))
      return false;

   struct pan_layer_clamp_ctx ctx = {.ubo = ubo, .offset = offset};

   return nir_shader_intrinsics_pass(nir, pan_clamp_layer_instr,
                                     nir_metadata_control_flow, &ctx);
}

/* ---- 剔除距离（SV_CullDistance） ----
 *
 * D3D11 的规则（D3D11.3 功能规范第 15.4.2、15.4.3 节）：某个剔除距离在图元的全部顶点上
 * 都小于 0 时整个图元丢掉；有一个顶点不小于 0 就照画，不按插值裁。NaN 按"在外"算。
 * Mali 没有按剔除距离剔除图元的硬件，片段着色器里也读不到别的顶点的值。做法照
 * src/asahi/compiler/agx_nir_lower_cull_distance.c（MIT）与 PanVK 的 panvk_clip_cull.c：
 * 光栅化的程序另写每个剔除距离的"在内"插值量（不小于 0 为 1.0，否则 0.0）；插值量在
 * 图元内处处为 0 等价于"全部顶点都在外"，片段着色器按"插值量为 0 且屏幕空间两个方向
 * 的导数都为 0"丢弃片元。有正有负的图元插值量不是常数：值为 0 的点只在图元的边上，
 * 那里的导数不为 0，片元照画。
 *
 * 剔除距离的原值仍然留在 CLIP_DIST0/1（gallium 的合并编号，裁剪距离在前、剔除距离接在
 * 后），片段着色器读 SV_CullDistance 读到的仍是原值。 */

/* 插值量所在的两个固定槽：第 i 个剔除距离在第 i / 4 个槽的第 i % 4 个分量。槽号借
 * VARYING_SLOT_CULL_PRIMITIVE（= BOUNDING_BOX0，28）与下一槽（29），与 PanVK 的
 * PANVK_CULL_INSIDE_SLOT0/1、asahi 放插值量的槽相同。两个槽只出现在外壳的输出（细分的
 * 包围盒）与网格着色器里，光栅化的程序与片段着色器不用。bifrost 编译器把它们当普通
 * 固定槽写进 vary 缓冲；它们在两侧的固定槽掩码里，片段着色器读了固定槽，不用
 * LD_VAR_BUF，经描述符读普通 varying，两侧的槽号对齐。 */
#define PAN_CULL_INSIDE_SLOT0 VARYING_SLOT_CULL_PRIMITIVE
#define PAN_CULL_INSIDE_SLOTS 2

/* count 个剔除距离的插值量占的固定槽位 */
static inline uint64_t
pan_cull_inside_bits(unsigned count)
{
   return BITFIELD64_RANGE(PAN_CULL_INSIDE_SLOT0, DIV_ROUND_UP(count, 4));
}

struct pan_cull_inside_ctx {
   unsigned clip;                                 /* 合并编号里剔除距离的起点 */
   unsigned count;                                /* 剔除距离的个数 */
   nir_variable *inside[PAN_CULL_INSIDE_SLOTS];   /* 每槽一个 vec4 临时变量 */
};

static inline bool
pan_store_cull_inside_instr(nir_builder *b, nir_intrinsic_instr *intr,
                            void *data)
{
   const struct pan_cull_inside_ctx *ctx = data;

   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);

   if ((sem.location != VARYING_SLOT_CLIP_DIST0 &&
        sem.location != VARYING_SLOT_CLIP_DIST1) ||
       !nir_src_is_const(intr->src[1]))
      return false;

   const unsigned first =
      (sem.location - VARYING_SLOT_CLIP_DIST0 + nir_src_as_uint(intr->src[1])) *
         4 +
      nir_intrinsic_component(intr);
   nir_def *value = intr->src[0].ssa;
   bool progress = false;

   b->cursor = nir_after_instr(&intr->instr);

   u_foreach_bit(c, nir_intrinsic_write_mask(intr)) {
      const unsigned d = first + c;

      if (d < ctx->clip || d >= ctx->clip + ctx->count)
         continue;

      /* 不小于 0 为 1.0；NaN 的比较为假，按在外算 */
      const unsigned i = d - ctx->clip;
      nir_def *inside =
         nir_b2f32(b, nir_fge(b, nir_channel(b, value, c),
                              nir_imm_floatN_t(b, 0.0, value->bit_size)));

      nir_store_var(b, ctx->inside[i / 4], nir_replicate(b, inside, 4),
                    BITFIELD_BIT(i % 4));
      progress = true;
   }

   return progress;
}

/* 光栅化的程序（顶点着色器、几何链的 rast 段、域的硬件变体）写剔除距离的插值量：每条
 * 写 CLIP_DIST0/1 的输出旁边，把落在剔除距离那一段的分量换算成插值量记进临时变量，
 * 程序出口处每个插值量槽写一次（bifrost 按槽的起点写，一个槽只能有一条分量从 0 起的
 * 写）。临时变量开头清成 0：某个剔除距离没有写时按在外算。clip 是合并编号里剔除距离
 * 的起点（裁剪距离的个数），count 是要写的剔除距离个数（pan_context.h 的
 * pan_cull_inside_count，与片元键同一个取法）；count 为 0 时一步不多走。在算固定槽
 * 掩码之前调用（pan_shader.c 的 panfrost_shader_compile）。返回是否改动。 */
static inline bool
panfrost_nir_store_cull_inside(nir_shader *nir, unsigned clip, unsigned count)
{
   count = MIN2(count, 4 * PAN_CULL_INSIDE_SLOTS);

   if (nir->info.stage != MESA_SHADER_VERTEX || count == 0)
      return false;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   struct pan_cull_inside_ctx ctx = {
      .clip = clip,
      .count = count,
   };
   const unsigned slots = DIV_ROUND_UP(count, 4);

   for (unsigned k = 0; k < slots; k++) {
      ctx.inside[k] =
         nir_local_variable_create(impl, glsl_vec4_type(), "cull_inside");
      nir_store_var(&b, ctx.inside[k], nir_imm_vec4(&b, 0.0, 0.0, 0.0, 0.0),
                    0xf);
   }

   nir_shader_intrinsics_pass(nir, pan_store_cull_inside_instr,
                              nir_metadata_control_flow, &ctx);

   b.cursor = nir_after_block_before_jump(nir_impl_last_block(impl));
   for (unsigned k = 0; k < slots; k++) {
      nir_store_output(&b, nir_load_var(&b, ctx.inside[k]), nir_imm_int(&b, 0),
                       .write_mask = BITFIELD_MASK(MIN2(count - 4 * k, 4)),
                       .io_semantics.location = PAN_CULL_INSIDE_SLOT0 + k,
                       .io_semantics.num_slots = 1,
                       .src_type = nir_type_float32);
   }

   /* 临时变量化成 SSA 值并删掉：bifrost 的后端不认 deref 指令。直接调入口而不经
    * NIR_PASS：NIR_PASS 的展开带一个只赋值不读的进度变量，本档 clang-cl 对它报
    * "set but not used"。 */
   nir_lower_vars_to_ssa(nir);
   nir_remove_dead_variables(nir, nir_var_function_temp, NULL);

   nir->info.outputs_written |= pan_cull_inside_bits(count);
   nir_recompute_io_bases(nir, nir_var_shader_out);
   return true;
}

/* 片段着色器按剔除距离丢弃整个图元的片元（片元键的 cull_distance_count 为 count）：读
 * 插值量的固定槽，任一个剔除距离的插值量为 0 且屏幕空间两个方向的导数都为 0 时丢弃。
 * 插值量按透视插值：全部顶点都是 0 时处处精确为 0，有正有负时只在图元的边上为 0、导数
 * 不为 0。这一段排在程序最前面：导数要在任何丢弃之前算，四个像素的四方块都还在。
 * 在算固定槽掩码之前调用（pan_shader.c 的 panfrost_shader_compile）。返回是否改动。 */
static inline bool
panfrost_nir_lower_fs_cull(nir_shader *nir, unsigned count)
{
   count = MIN2(count, 4 * PAN_CULL_INSIDE_SLOTS);

   if (nir->info.stage != MESA_SHADER_FRAGMENT || count == 0)
      return false;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_def *bary =
      nir_load_barycentric_pixel(&b, 32, .interp_mode = INTERP_MODE_SMOOTH);
   nir_def *zero = nir_imm_float(&b, 0.0f);
   nir_def *culled = nir_imm_false(&b);

   for (unsigned k = 0; k < DIV_ROUND_UP(count, 4); k++) {
      nir_def *q = nir_load_interpolated_input(
         &b, 4, 32, bary, nir_imm_int(&b, 0),
         .io_semantics.location = PAN_CULL_INSIDE_SLOT0 + k,
         .io_semantics.num_slots = 1, .dest_type = nir_type_float32);

      for (unsigned c = 0; c < 4 && 4 * k + c < count; c++) {
         nir_def *v = nir_channel(&b, q, c);
         nir_def *flat = nir_iand(&b, nir_feq(&b, nir_ddx(&b, v), zero),
                                  nir_feq(&b, nir_ddy(&b, v), zero));

         culled = nir_ior(&b, culled, nir_iand(&b, nir_feq(&b, v, zero), flat));
      }
   }

   nir_discard_if(&b, culled);

   /* 后端按这一位决定是否走"片元可能被丢弃"的那条路，驱动插进来的丢弃要自己置上 */
   nir->info.fs.uses_discard = true;
   nir->info.inputs_read |= pan_cull_inside_bits(count);
   nir_recompute_io_bases(nir, nir_var_shader_in);
   return true;
}

/* 域硬件变体的 NIR 一侧（编译入口 panfrost_tes_compile 的前半，单测离线调用）。
 * 次序与 d3d10umd 离线单测的整链（ShaderTestHarness.c 的 tess_lower_tes）一致，
 * 那一段单测改不了驱动函数、靠同一份静态函数对齐：
 *   1. 点模式：D3D 的域字节码只声明域、不声明输出拓扑，点模式由调用方给（外壳
 *      声明的点输出）；NIR 自己声明了也保留；
 *   2. nir_lower_io：poly 只认 intrinsic 形式的输入输出；
 *   3. 补丁号输出：像素着色器读 SV_PrimitiveID 时补一条（pan_nir_poly.h 的
 *      pan_nir_add_primitive_id_output，与 PanVK 共用），在 poly 改写之前插，让
 *      poly 把它落成补丁号。像素着色器那一路的 SV_PrimitiveID 是 TGSI 系统值
 *     （nir_load_primitive_id），bifrost 落成 57 号预载寄存器，tiler 按 Primitive
 *      Index Override 位把这条写的值装进去（csf_emit_draw_state 的
 *      PRIMITIVE_FLAGS）；
 *   4. poly_nir_lower_tes(tes, true)：直调，不经 NIR_PASS（口径同
 *      panfrost_tcs_compile_nir）。阶段换成 VERTEX、置 info.vs.tes_poly，域坐标、
 *      控制点、补丁常量与因子降低为读 tess 参数缓冲，补丁号由顶点编号算，输出保持
 *      store_output，走 IDVS 的顶点输出；
 *   5. 点大小写挪到其它输出之后（pan_nir_poly.h 的
 *      pan_nir_move_point_size_after_outputs，与 PanVK 共用）；
 *   6. panfrost_nir_lower_poly_intrinsics：poly 内部指令的驱动侧降低。
 * 之后由带缓存的入口补 preprocess / 早期纹理降低 / postprocess——panfrost_shader_compile
 * 只对计算程序做这几步，图形阶段在 CSO 建时做；这里的 NIR 是绘制时现改的，要自己
 * 补——再按顶点程序编（IDVS）。 */
/* 域硬件变体的 NIR 一侧：nir_lower_io 之后、poly 改写之前按需补补丁号输出，
 * 再按上面的次序改写成 IDVS 的顶点程序。单测可离线直接调本函数。 */
static inline nir_shader *
panfrost_tes_compile_nir(nir_shader *tes, bool point_mode, bool fs_reads_primid)
{
   assert(tes->info.stage == MESA_SHADER_TESS_EVAL);

   if (point_mode)
      tes->info.tess.point_mode = true;

   (void)nir_lower_io(tes, nir_var_shader_in | nir_var_shader_out,
                      pan_tess_io_size, 0);
   if (fs_reads_primid)
      pan_nir_add_primitive_id_output(tes);
   (void)poly_nir_lower_tes(tes, true);
   pan_nir_move_point_size_after_outputs(tes);
   panfrost_nir_lower_poly_intrinsics(tes);
   return tes;
}

/* 域的硬件变体（编译入口）：按（编译键，点模式，像素着色器读图元编号）缓存，编译键
 * 里含寄存器另写份的去留（panfrost_vs_key::mirror_strip），命中复用、未命中现编
 *（panfrost_tes_compile_nir + 按顶点程序编译，另写份在编译时按键删）。绘制接线在画
 * 补丁前调，点模式取绑定的外壳声明的输出拓扑，fs_reads_primid 取像素着色器编译
 * 产物的 info.fs.reads_primitive_id（pan_cmdstream.c 的调用点取，与 csf_emit_draw_state
 * 装 tiler 那两位同一判据）；像素着色器读哪些通用输入取绑定的片段着色器 CSO 的
 * generic_inputs_read。编译入口只到
 * 这一步；rast 段的计数、索引与资源表由 csf_launch_tess_rast 发。绘制与
 * 建状态在同一线程，变体表不持锁（与 panfrost_compile_one_variant 建 GS 各程序时
 * 同一口径）。 */
struct panfrost_uncompiled_shader *
panfrost_tes_compile(struct panfrost_context *ctx,
                     struct panfrost_uncompiled_shader *domain,
                     bool point_mode, bool fs_reads_primid);

/* ---- 域的软件变体 ---- */

/* 域软件变体的 NIR 一侧（编译入口 panfrost_tes_compile_sw 的前半，单测离线调用）。
 * 细分接几何着色器与流输出时用：域的输出先按域点写进顶点输出缓冲，几何链再按
 * 细分器写出的 u32 索引把它们当顶点输入读。次序与 Vulkan 侧一致
 *（panvk_vX_shader.c 的 TESS_EVAL 一支）：
 *   1. nir_lower_io：poly 只认 intrinsic 形式的输入输出；
 *   2. poly_nir_lower_tes(tes, false)：留在域阶段——域坐标、控制点、补丁常量与因子
 *      降低为读 tess 参数缓冲，顶点编号降低为按全局调用号读细分器的 u32 索引
 *      （lower_tes_indexing）。点模式不在这一份里补：poly 只在降低为硬件顶点程序
 *      （to_hw_vs）时补 gl_PointSize 的写，软件变体的输出由几何链的光栅化处理；
 *   3. poly_nir_lower_vs_before_gs：必须在阶段还是域时调——poly 按 info.stage 选
 *      输出行号：阶段是顶点时用顶点号与实例号（每实例顶点数取网格），其余用全局
 *      调用号、每实例顶点数取 0，行号就是派发位置。软件变体一个索引一个线程，
 *      取的是后者；
 *   4. 阶段换 VERTEX 并清 info.vs：这一步清掉的是域留下的 info.tess（同联合体），
 *      poly 已经把它读走；按非 IDVS 的顶点程序编，由计算作业派发；
 *   5. pan_nir_guard_poly_threads：多出来的线程（panfrost 按整个工作组派发）丢掉，
 *      网格取自顶点参数缓冲（派发侧填）；
 *   6. panfrost_nir_lower_poly_intrinsics：poly 内部指令的驱动侧降低（直调口径同
 *      panfrost_tes_compile_nir）。
 * 之后由带缓存的入口补 preprocess / 早期纹理降低 / postprocess——图形阶段在 CSO
 * 建时做的那几步，域的这一份是绘制时现改出来的——再按顶点程序编。 */
static inline nir_shader *
panfrost_tes_sw_compile_nir(nir_shader *tes)
{
   assert(tes->info.stage == MESA_SHADER_TESS_EVAL);

   (void)nir_lower_io(tes, nir_var_shader_in | nir_var_shader_out,
                      pan_tess_io_size, 0);
   (void)poly_nir_lower_tes(tes, false);
   (void)poly_nir_lower_vs_before_gs(tes);

   tes->info.stage = MESA_SHADER_VERTEX;
   memset(&tes->info.vs, 0, sizeof(tes->info.vs));

   pan_nir_guard_poly_threads(tes, true);
   panfrost_nir_lower_poly_intrinsics(tes);
   return tes;
}

/* 域的软件变体（编译入口）：按域缓存一份（panfrost_tess_programs::cs_sw），命中
 * 复用、未命中现编（panfrost_tes_sw_compile_nir + 按非 IDVS 的顶点程序编）。细分接
 * 几何着色器与流输出时由派发链调。绘制与
 * 建状态在同一线程，变体表不持锁（与 panfrost_tes_compile 同一口径）。 */
struct panfrost_uncompiled_shader *
panfrost_tes_compile_sw(struct panfrost_context *ctx,
                        struct panfrost_uncompiled_shader *domain);

/* ---- 细分器内核的派发（实现在 pan_csf.c，按架构编译） ---- */

/* 细分器内核的工作组宽度。三个域的内核在 libpan 里用这一个常量
 *（`src/panfrost/libpan/tessellation.cl` 的 `PAN_TESS_PATCH_WG_SIZE`），预编译程序
 * 里编死的组内线程数也是它；派发只给工作组数，所以这里必须与内核原值一致。 */
#define PAN_TESS_KERNEL_WG_SIZE 64

#if defined(PAN_ARCH) && PAN_ARCH >= 10

/* 两个派发包装的实现在 pan_csf.c 而不是 pan_tess.c：本头文件与 pan_tess.c 都是
 * 中性的（meson 的 files_panfrost 不带 -DPAN_ARCH），#if PAN_ARCH >= 10 的段放进
 * 中性库会被整段排除，产物里没有符号；按架构编译的 pan_csf.c 已 include
 * pan_precomp.h（panlib_tess_* 的派发宏随产物给出），声明留在这里。包装名经 GENX
 * 展开成带架构后缀的符号——pan_csf.c 按 v10 / v12 / v13 编三份，普通名字会在最终
 * 链接时撞成重复符号。细分三段（计数 → 前缀和 → 写域点）的派发次序与段间等待在
 * pan_csf.c 的 GENX(csf_launch_tess_tessellator)。 */

/* 派发一次细分器内核。三个域各一个预编译程序，选哪一个由参数换算给出
 *（`pan_tess_fill_static_params` 的 `enum pan_tess_kernel`）。
 *
 * `mode` 选择只数每个补丁的索引数（`POLY_TESS_MODE_COUNT`），或按前缀和写下的位置
 * 生成域点与索引（`POLY_TESS_MODE_WITH_COUNTS`）。参数结构与派发宏取自
 * `mesa/pregen/libpan_shaders_v10.h`，本头文件与实现不另写一份布局。
 *
 * `params` 是 `poly_tess_params` 的 GPU 地址：内核按固定偏移整份读取，静态字段由
 * 参数换算填，每笔绘制才定的地址与数量由派发链填。`nr_patches` 是展开实例后的补丁
 * 总数，网格按每补丁一个线程算（工作组宽度 `PAN_TESS_KERNEL_WG_SIZE`），最后一个
 * 工作组多出来的线程由内核按 `p->nr_patches` 挡掉。
 *
 * 线程栈由 `panfrost_launch_precomp` 的 `emit_tls` 按程序自己的 `tls_size` 从本批次
 * 取。本笔第一个作业派发之前，`GENX(csf_tess_take_stack)` 已按同一个 `tls_size`（读的是
 * 同一份预编译程序信息）计入 `stack_size` 并取好块，这里取到的就是那一块。段间等待也
 * 不在本函数：下一段读这次写出的缓冲之前由派发链补屏障。
 *
 * `params` 为 0（没有可用的参数缓冲）时不派发并写原因。0 个补丁没有可细分的输入，
 * 不派发；pan_csf.c 的三段入口（csf_launch_tess_tessellator）也挡一次 0 补丁，
 * 调用方不必先判。
 *
 * `grid_addr` 非 0 时这是间接补丁绘制：补丁数只在 GPU 上，工作组数取 setup 内核
 * 写在这个地址的 `VkDispatchIndirectCommand`，`nr_patches` 不读。 */
void GENX(panfrost_tess_launch_kernel)(struct panfrost_batch *batch,
                                       enum pan_tess_kernel kernel,
                                       enum poly_tess_mode mode,
                                       unsigned nr_patches, uint64_t params,
                                       uint64_t grid_addr);

/* 派发细分器的前缀和。把 `p->counts` 里每个补丁的索引数就地替换为包含式前缀和，由
 * 0 号线程按总数从 heap 分 u32 索引缓冲并写输出绘制参数（`p->out_draws` 的前三个字
 * 有效）。一次一个工作组：内核自己按 `p->nr_patches` 扫完，网格与补丁数无关。
 *
 * `c_prims` 与 `c_invs` 是裁剪统计的两个地址（后面没有几何着色器时由它累加）；
 * `increment_stats` 为 0 时不累加，避免与几何链的 pre-GS 重复计数。
 *
 * 线程栈与段间等待同 `GENX(panfrost_tess_launch_kernel)`。`params` 为 0 时不派发并
 * 写原因。 */
void GENX(panfrost_tess_launch_prefix_sum)(struct panfrost_batch *batch,
                                           uint64_t params, uint64_t c_prims,
                                           uint64_t c_invs,
                                           uint32_t increment_stats);

#endif /* defined(PAN_ARCH) && PAN_ARCH >= 10 */

#endif /* PAN_TESS_H */
