/*
 * Copyright (C) 2025 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef __PAN_COMPILER_H__
#define __PAN_COMPILER_H__

#include <stdbool.h>
#include <stdio.h>

#include "compiler/nir/nir_defines.h"
#include "compiler/shader_enums.h"
#include "util/u_dynarray.h"
#include "util/format/u_formats.h"
#include "util/shader_stats.h"

struct pan_shader_info;

bool pan_will_dump_shaders(unsigned arch);

const nir_shader_compiler_options *
pan_get_nir_shader_compiler_options(unsigned arch);

void pan_preprocess_nir(nir_shader *nir, unsigned gpu_id);
void pan_optimize_nir(nir_shader *nir, unsigned gpu_id);
void pan_postprocess_nir(nir_shader *nir, unsigned gpu_id);

#define PAN_PRINTF_BUFFER_SIZE 16384

/* Any address with the top bit set is treated OOB by the hardware when
 * accessed from a shader and any reads will return zero and writes will be
 * discarded.  Using these is sometimes preferable to control-flow in the
 * shader.
 */
#define PAN_SHADER_OOB_ADDRESS (((uint64_t)1) << 63)

/* Indices for named (non-XFB) varyings that are present. These are packed
 * tightly so they correspond to a bitfield present (P) indexed by (1 <<
 * PAN_VARY_*). This has the nice property that you can lookup the buffer index
 * of a given special field given a shift S by:
 *
 *      idx = popcount(P & ((1 << S) - 1))
 *
 * That is... look at all of the varyings that come earlier and count them, the
 * count is the new index since plus one. Likewise, the total number of special
 * buffers required is simply popcount(P)
 */

enum pan_special_varying {
   PAN_VARY_GENERAL = 0,
   PAN_VARY_POSITION = 1,
   PAN_VARY_PSIZ = 2,
   PAN_VARY_PNTCOORD = 3,
   PAN_VARY_FACE = 4,
   PAN_VARY_FRAGCOORD = 5,

   /* Keep last */
   PAN_VARY_MAX,
};

/* Maximum number of attribute descriptors required for varyings. These include
 * up to MAX_VARYING source level varyings plus a descriptor each non-GENERAL
 * special varying */
#define PAN_MAX_VARYINGS (MAX_VARYING + PAN_VARY_MAX - 1)

/* Special attribute slots for vertex builtins. Sort of arbitrary but let's be
 * consistent with the blob so we can compare traces easier. */

enum { PAN_VERTEX_ID = 16, PAN_INSTANCE_ID = 17, PAN_MAX_ATTRIBUTE };

/* Architecturally, Bifrost/Valhall can address 128 FAU slots of 64-bits each.
 * In practice, the maximum number of FAU slots is limited by implementation.
 * All known Bifrost and Valhall devices limit to 64 FAU slots. Therefore the
 * maximum number of 32-bit words is 128, since there are 2 words per FAU slot.
 *
 * Midgard can push at most 92 words, so this bound suffices. The Midgard
 * compiler pushes less than this, as Midgard uses register-mapped uniforms
 * instead of FAU, preventing large numbers of uniforms to be pushed for
 * nontrivial programs.
 */
#define PAN_MAX_PUSH 128

/* Architectural invariants (Midgard and Bifrost): UBO must be <= 2^16 bytes so
 * an offset to a word must be < 2^16. There are less than 2^8 UBOs */

struct pan_ubo_word {
   uint16_t ubo;
   uint16_t offset;
};

struct pan_ubo_push {
   unsigned count;
   struct pan_ubo_word words[PAN_MAX_PUSH];
};

/* Helper for searching the above. Note this is O(N) to the number of pushed
 * constants, do not run in the draw call hot path */

unsigned pan_lookup_pushed_ubo(struct pan_ubo_push *push, unsigned ubo,
                               unsigned offs);

/*
 * 寄存器溢出的细分统计（Bifrost 与 Valhall 的编译器填写，Midgard 全为 0）。
 * 字段都是 uint32_t，写成一张表：结构体、statsfull 的那一行、重放工具的 CSV 列
 * 与单测的逐项比较都从这张表生成，加一项只改这里。
 *
 * 寄存器不够时编译器把值存进线程栈（存）、用到时再读回（取）。存与取有两个来源：
 * 分配之前在 SSA 形式上做的预溢出，与分配失败后一轮溢出一个值的逐次溢出。
 * "循环深度"是存或取所在的块被几层循环包着。
 *
 *   demand              预溢出之前估出的寄存器需求；关掉预溢出时不估，为 0
 *   ssa_spills、ssa_fills    预溢出插入、留在生成的代码里的存、取
 *   remats              预溢出里不取回、改为到场重算的次数（不访问线程栈）
 *   lcra_spills、lcra_fills  逐次溢出插入的存、取
 *   lcra_rounds         逐次溢出的轮数，每轮溢出一个值
 *   ra32_ok             只用 32 个寄存器的那次试分配是否成功（1 或 0）
 *   spills_d0、_d1、_d2  存按循环深度 0、1、2 及以上分三档
 *   fills_d0、_d1、_d2   取按同样三档
 *   dead_fills          预溢出插入的取里，取回的值没有人用、出 SSA 之后被当作
 *                       死代码删掉的条数；它们计入编译统计的填充次数，但不在
 *                       生成的代码里，也不计入溢出代价
 *   phi_stores、phi_loads   预溢出把 phi 放进线程栈后，为 phi 插入的存、取；
 *                       它们不计入编译统计的溢出与填充次数，但计入溢出代价
 *   cost_ssa、cost_lcra、cost_phi  溢出代价里上述三类各占多少
 *   cost_tls            溢出代价里着色器自身的线程栈访存（不是溢出）占多少
 *   lcra_refills        逐次溢出的取里，同一个块中前面已经取过同一个值、其间
 *                       没有再写它的次数（这些取可以复用前一次取回的值）
 *   loop_entry_spilled  预溢出在循环头入口处，循环里用到却没能留在寄存器里的
 *                       值的个数，各循环相加
 *   passes              调度与寄存器分配按几种做法编了几遍：缺省一遍没有走进
 *                       逐次溢出时为 1，走进了时是做法的种数（含中途放弃的）
 *   chosen_config       留下的是第几种做法，0 是缺省，下标见 bifrost_compile.c
 *                       bi_alloc_configs
 *   default_cost        按缺省的做法编的那一遍的溢出代价。留下的就是这一遍时
 *                       等于溢出代价；留下别的一遍时，那一遍线程数更多，或线程
 *                       数相同（都是 1）而溢出代价不高于 default_cost。代价超过
 *                       UINT32_MAX 时记 UINT32_MAX
 *
 * 恒等式：
 *   ssa_spills + lcra_spills = spills_d0 + spills_d1 + spills_d2 = 编译统计的
 *   溢出次数；
 *   ssa_fills + lcra_fills + dead_fills = fills_d0 + fills_d1 + fills_d2 +
 *   dead_fills = 编译统计的填充次数；
 *   cost_ssa + cost_lcra + cost_phi + cost_tls = 溢出代价。
 */
#define PAN_SPILL_STATS_FIELDS(X)                                              \
   X(demand) X(ssa_spills) X(ssa_fills) X(remats) X(lcra_spills)               \
   X(lcra_fills) X(lcra_rounds) X(ra32_ok) X(spills_d0) X(spills_d1)           \
   X(spills_d2) X(fills_d0) X(fills_d1) X(fills_d2) X(dead_fills)              \
   X(phi_stores) X(phi_loads) X(cost_ssa) X(cost_lcra) X(cost_phi)             \
   X(cost_tls) X(lcra_refills) X(loop_entry_spilled) X(passes)                 \
   X(chosen_config) X(default_cost)

struct pan_spill_stats {
#define X(field) uint32_t field;
   PAN_SPILL_STATS_FIELDS(X)
#undef X
};

struct pan_compile_inputs {
   unsigned gpu_id;
   uint32_t gpu_variant;
   bool is_blend, is_blit;
   bool no_idvs;
   uint32_t view_mask;

   /* rk3588gpu-win：强制采样数大于 1 且绑了颜色渲染目标。为真时
    * pan_nir_lower_fs_outputs 在算出写渲染目标用的覆盖掩码之后、ATEST 之前，
    * 把它改成"非零则全 1"：帧缓冲描述符这时 sample_count 为 1、sample_pattern
    * 为 N 采样图样，单采样目标只在覆盖掩码的第 0 号采样位被置上时写入（由开发板
    * 实测推断）。着色器自己写覆盖（oMask）时不做，保留客户端的语义。 */
   bool widen_fs_coverage;

   nir_variable_mode robust2_modes;
   /* Whether or not descriptor accesses should add additional robustness
    * checks. */
   bool robust_descriptors;

   /* Mask of UBOs that may be moved to push constants */
   uint32_t pushable_ubos;

   /* Used on Valhall.
    *
    * Bit mask of special desktop-only varyings (e.g VARYING_SLOT_TEX0)
    * written by the previous stage (fragment shader) or written by this
    * stage (vertex shader). Bits are slots from gl_varying_slot.
    *
    * For modern APIs (GLES or VK), this should be 0.
    */
   uint32_t fixed_varying_mask;

   /* Settings to move constants into the FAU. */
   struct {
      uint32_t *values;
      /* In multiples of 32bit. */
      uint32_t max_amount;
      /* In multiples of 32bit. */
      uint32_t offset;
   } fau_consts;

   union {
      struct {
         /* Use LD_VAR_BUF[_IMM] instead of LD_VAR[_IMM] to load varyings. */
         bool use_ld_var_buf;
      } valhall;
   };

   /* 溢出细分统计的输出缓冲，可以为 NULL（驱动不取）。不为 NULL 时指向两项：
    * [0] 与 pan_shader_info 的 stats 对应，[1] 与 stats_idvs_varying 对应；
    * pan_shader_compile 先把两项清零再填。
    *
    * 不放进 pan_shader_info：预编译内核按 pan_shader_info 当时的布局整块写在
    * 产物文件里（bifrost_compile.h 的 struct bifrost_precompiled_kernel_info），
    * 构建可以用预先生成、随仓库存放的一份产物；pan_shader_info 的大小一变，驱动
    * 就从错位处读工作组大小与二进制字节数。 */
   struct pan_spill_stats *spill_stats;
};

struct pan_shader_varying {
   gl_varying_slot location;
   enum pipe_format format;
};

static inline unsigned
pan_get_fixed_varying_mask(unsigned varyings_used)
{
   return (varyings_used & BITFIELD_MASK(VARYING_SLOT_VAR0)) &
      ~VARYING_BIT_POS & ~VARYING_BIT_PSIZ;
}

struct bifrost_shader_blend_info {
   nir_alu_type type;
   uint32_t return_offset;
};

/*
 * Unpacked form of a v7 message preload descriptor, produced by the compiler's
 * message preload optimization. By splitting out this struct, the compiler does
 * not need to know about data structure packing, avoiding a dependency on
 * GenXML.
 */
struct bifrost_message_preload {
   /* Whether to preload this message */
   bool enabled;

   /* Varying to load from */
   unsigned varying_index;

   /* Register type, FP32 otherwise */
   bool fp16;

   /* Number of components, ignored if texturing */
   unsigned num_components;

   /* If texture is set, performs a texture instruction according to
    * texture_index, skip, and zero_lod. If texture is unset, only the
    * varying load is performed.
    */
   bool texture, skip, zero_lod;
   unsigned texture_index;
};

struct bifrost_shader_info {
   struct bifrost_shader_blend_info blend[8];
   nir_alu_type blend_src1_type;
   bool wait_6, wait_7;
   struct bifrost_message_preload messages[2];

   /* Whether any flat varyings are loaded. This may disable optimizations
    * that change the provoking vertex, since that would load incorrect
    * values for flat varyings.
    */
   bool uses_flat_shading;
};

struct midgard_shader_info {
   unsigned first_tag;
   union {
      struct {
         bool reads_raw_vertex_id;
      } vs;
   };
};

/*
 * 预编译内核的产物文件按本结构体的布局整块存放它（见 bifrost_compile.h 的
 * struct bifrost_precompiled_kernel_info），构建可以用预先生成、随仓库存放的一份
 * 产物（-Dpan-precomp-dir）。增删字段、改字段的类型或次序之后要重新生成那份产物，
 * 否则驱动读预编译内核时越界；单测 panvk_precomp_info 核对两者一致。只给工具与
 * 单测看的编译信息放在 pan_compile_inputs 的输出缓冲里，不放在这里。
 */
struct pan_shader_info {
   mesa_shader_stage stage;
   unsigned work_reg_count;
   unsigned tls_size;
   unsigned wls_size;

   struct pan_stats stats, stats_idvs_varying;

   /* Bit mask of preloaded registers */
   uint64_t preload;

   uint32_t fau_consts_count;
   uint32_t fau_consts[128];

   union {
      struct {
         bool reads_frag_coord;
         bool reads_point_coord;
         bool reads_primitive_id;
         bool reads_face;
         bool can_discard;
         bool writes_depth;
         bool writes_stencil;
         bool writes_coverage;
         bool sidefx;
         bool sample_shading;
         bool early_fragment_tests;
         bool can_early_z, can_fpk;
         bool untyped_color_outputs;
         uint32_t outputs_read;
      } fs;

      struct {
         bool writes_point_size;

         /* True if this shader needs the extended FIFO format for
          * more than just point size.
          */
         bool needs_extended_fifo;

         /* If the primary shader writes point size, the Valhall
          * driver may need a variant that does not write point
          * size. Offset to such a shader in the program binary.
          *
          * Zero if no such variant is required.
          *
          * Only used with IDVS on Valhall.
          */
         unsigned no_psiz_offset;

         /* Set if Index-Driven Vertex Shading is in use */
         bool idvs;

         /* If IDVS is used, whether a varying shader is used */
         bool secondary_enable;

         /* If a varying shader is used, the varying shader's
          * offset in the program binary
          */
         unsigned secondary_offset;

         /* If IDVS is in use, number of work registers used by
          * the varying shader
          */
         unsigned secondary_work_reg_count;

         /* If IDVS is in use, bit mask of preloaded registers
          * used by the varying shader
          */
         uint64_t secondary_preload;
      } vs;

      struct {
         /* Is it legal to merge workgroups? This is true if the
          * shader uses neither barriers nor shared memory. This
          * requires caution: if the API allows specifying shared
          * memory at launch time (instead of compile time), that
          * memory will not be accounted for by the compiler.
          *
          * Used by the Valhall hardware.
          */
         bool allow_merging_workgroups;
      } cs;
   };

   /* Does the shader contains a barrier? or (for fragment shaders) does it
    * require helper invocations, which demand the same ordering guarantees
    * of the hardware? These notions are unified in the hardware, so we
    * unify them here as well.
    */
   bool contains_barrier;
   bool separable;
   bool writes_global;
   uint64_t outputs_written;

   /* Floating point controls that the driver should try to honour */
   bool ftz_fp16, ftz_fp32;

   /* True if the shader contains a shader_clock instruction. */
   bool has_shader_clk_instr;

   unsigned sampler_count;
   unsigned texture_count;
   unsigned ubo_count;
   unsigned attributes_read_count;
   unsigned attribute_count;
   unsigned attributes_read;
   uint64_t images_used;

   struct {
      unsigned input_count;
      struct pan_shader_varying input[PAN_MAX_VARYINGS];
      unsigned output_count;
      struct pan_shader_varying output[PAN_MAX_VARYINGS];

      /* Bitfield of noperspective varyings, starting at VARYING_SLOT_VAR0 */
      uint32_t noperspective;

      /* Bitfield of special varyings. */
      uint32_t fixed_varyings;
   } varyings;

   /* UBOs to push to Register Mapped Uniforms (Midgard) or Fast Access
    * Uniforms (Bifrost) */
   struct pan_ubo_push push;

   uint32_t ubo_mask;

   /* Quirk for GPUs that does not support auto32 types. */
   bool quirk_no_auto32;

   union {
      struct bifrost_shader_info bifrost;
      struct midgard_shader_info midgard;
   };
};

void pan_shader_update_info(struct pan_shader_info *info, nir_shader *s,
                            const struct pan_compile_inputs *inputs);

void pan_shader_compile(nir_shader *nir, struct pan_compile_inputs *inputs,
                        struct util_dynarray *binary,
                        struct pan_shader_info *info);

uint16_t pan_to_bytemask(unsigned bytes, unsigned mask);

/* NIR passes to do some backend-specific lowering */

/*
 * Helper returning the subgroup size. Generally, this is equal to the number of
 * threads in a warp. For Midgard (including warping models), this returns 1, as
 * subgroups are not supported.
 */
static inline unsigned
pan_subgroup_size(unsigned arch)
{
   if (arch >= 9)
      return 16;
   else if (arch >= 7)
      return 8;
   else if (arch >= 6)
      return 4;
   else
      return 1;
}

/*
 * Helper extracting the table from a given handle of Valhall descriptor model.
 */
static inline unsigned
pan_res_handle_get_table(unsigned handle)
{
   unsigned table = handle >> 24;

   assert(table < 64);
   return table;
}

/*
 * Helper returning the index from a given handle of Valhall descriptor model.
 */
static inline unsigned
pan_res_handle_get_index(unsigned handle)
{
   return handle & BITFIELD_MASK(24);
}

/*
 * Helper creating an handle for Valhall descriptor model.
 */
static inline unsigned
pan_res_handle(unsigned table, unsigned index)
{
   assert(table < 64);
   assert(index < (1u << 24));

   return (table << 24) | index;
}

void pan_disassemble(FILE *fp, const void *code, size_t size,
                     unsigned gpu_id, bool verbose);

#endif /* __PAN_COMPILER_H__ */
