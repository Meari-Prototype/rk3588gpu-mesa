/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 几何着色器各段与软件顶点着色器的通用 NIR 降低。
 *
 * 这里写的是 src/poly 改写之后、bifrost 编译之前 PanVK 自己的部分：poly 留下的
 * 内部指令、16 位输入输出的放宽、统计地址与软件顶点着色器。与 gallium 相同的几步
 * （越界线程、计算阶段的形态、rast 输出补齐与写守卫）在 src/panfrost/compiler 的
 * pan_nir_poly.c，这里的同名入口只转调。gallium 把 provoking_last 与
 * rasterization_stream 直接内联成 0，Vulkan 这两个值来自动态状态，留给
 * panvk_lower_sysvals 取。本文件不碰描述符、不碰参数缓冲的填法。
 */
// 文档：VK-RAST-FILL

#include "panvk_nir_lower_poly.h"

#include <string.h>

/* mesa 的 nir_builder.h 有一处缩进告警，与本文件无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir_poly.h"
#include "poly/nir/poly_nir.h"

/* ro_to_rw_poly：poly 把只读汇点的地址换成可写地址再写（geometry.cl 的 poly_pre_gs
 * 更新流输出偏移）。panfrost 的只读汇点是 PAN_SHADER_OOB_ADDRESS（最高位置 1）：硬件读得
 * 0、写被丢弃，所以原样返回即可，不需要 Asahi 那样换成 scratch 页。
 */
static bool
lower_ro_to_rw_poly(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_ro_to_rw_poly)
      return false;

   nir_def_replace(&intr->def, intr->src[0].ssa);
   return true;
}

void
panvk_nir_lower_poly_intrinsics(nir_shader *s)
{
   /* load_vs_outputs_poly、load_index_size_poly 改成读顶点参数缓冲 */
   poly_nir_lower_sysvals(s);

   /* 只读汇点：读得 0、写被丢弃。与 panvk_lower_sysvals 里同名的一条取同一个值，
    * 两处都执行也结果相同。 */
   nir_inline_sysval(s, nir_intrinsic_load_ro_sink_address_poly,
                     PAN_SHADER_OOB_ADDRESS);

   nir_shader_intrinsics_pass(s, lower_ro_to_rw_poly,
                              nir_metadata_control_flow, NULL);

   /* 留给 panvk_lower_sysvals 的：load_vertex_param_buffer_poly、
    * load_geometry_param_buffer_poly、load_tess_param_buffer_poly、
    * load_stat_query_address_poly、load_provoking_last、load_rasterization_stream。
    * 前四个是参数与统计缓冲的地址（细分三段共用最后一个），后两个是 Vulkan 的
    * 动态状态。 */
}

/* 越界线程、计算阶段的形态与 rast 输出补齐的实现在 src/panfrost/compiler 的
 * pan_nir_poly.c，与 gallium 共用；这里只把 PanVK 的 16 位槽掩码换成共用的结构。 */
void
panvk_nir_guard_poly_threads(nir_shader *s, bool vertex)
{
   pan_nir_guard_poly_threads(s, vertex);
}

void
panvk_nir_lower_poly_to_compute(struct nir_shader *s, unsigned wg_size)
{
   pan_nir_lower_poly_to_compute(s, wg_size);
}

void
panvk_nir_fixup_rast_outputs(nir_shader *rast, struct panvk_io16_slots io16)
{
   const struct pan_nir_io16_slots slots = {
      .slots = io16.slots,
      .float_slots = io16.float_slots,
   };

   pan_nir_fixup_rast_outputs(rast, &slots);
}

/* 槽号：语义位置加常量偏移。几何着色器的输出偏移在 panvk_nir_lower_gs_io 里已折成
 * 常量（poly 同样要求）；偏移不是常量时按变量占的全部槽算。 */
static void
add_io16_slots(nir_intrinsic_instr *intr, uint64_t *slots)
{
   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   nir_src *offset = nir_get_io_offset_src(intr);

   if (nir_src_is_const(*offset)) {
      *slots |= BITFIELD64_BIT(sem.location + nir_src_as_uint(*offset));
   } else {
      *slots |= BITFIELD64_RANGE(sem.location, MAX2(sem.num_slots, 1));
   }
}

static bool
collect_io16_output(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct panvk_io16_slots *io16 = data;

   if (intr->intrinsic != nir_intrinsic_store_output ||
       nir_src_bit_size(intr->src[0]) != 16)
      return false;

   add_io16_slots(intr, &io16->slots);

   if (nir_alu_type_get_base_type(nir_intrinsic_src_type(intr)) ==
       nir_type_float)
      add_io16_slots(intr, &io16->float_slots);

   return false;
}

struct panvk_io16_slots
panvk_nir_collect_io16_outputs(nir_shader *s)
{
   struct panvk_io16_slots io16 = {0, 0};

   nir_shader_intrinsics_pass(s, collect_io16_output, nir_metadata_all, &io16);
   return io16;
}

static bool
widen_io16(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct panvk_io16_route *route = data;

   switch (intr->intrinsic) {
   case nir_intrinsic_store_output:
   case nir_intrinsic_store_per_vertex_output:
      if (!route->outputs || nir_src_bit_size(intr->src[0]) != 16)
         return false;

      /* 按位零扩展：低 16 位就是原值，读的一侧取低 16 位还原。 */
      b->cursor = nir_before_instr(&intr->instr);
      nir_src_rewrite(&intr->src[0], nir_u2u32(b, intr->src[0].ssa));
      nir_intrinsic_set_src_type(intr, nir_type_uint32);
      return true;

   case nir_intrinsic_load_input:
   case nir_intrinsic_load_per_vertex_input:
      if (!route->inputs)
         return false;
      break;

   case nir_intrinsic_load_output:
   case nir_intrinsic_load_per_vertex_output:
      if (!route->outputs)
         return false;
      break;

   default:
      return false;
   }

   if (intr->def.bit_size != 16)
      return false;

   intr->def.bit_size = 32;
   nir_intrinsic_set_dest_type(intr, nir_type_uint32);

   b->cursor = nir_after_instr(&intr->instr);
   nir_def_rewrite_uses_after(&intr->def, nir_u2u16(b, &intr->def));
   return true;
}

bool
panvk_nir_widen_io16(nir_shader *s, struct panvk_io16_route route)
{
   if (!route.inputs && !route.outputs)
      return false;

   return nir_shader_intrinsics_pass(s, widen_io16, nir_metadata_control_flow,
                                     &route);
}

struct nir_def *
panvk_nir_stat_query_address(nir_builder *b, nir_def *base, nir_def *flags,
                             unsigned query, nir_def *api_gs)
{
   /* poly 只写 Vulkan 的前 11 个计数器，下标次序与 VkQueryPipelineStatisticFlagBits
    * 的位序一致：第 query 个计数器对应 1 << query。之后的空间留空的计数器。 */
   assert(query < 11);

   const uint32_t bit = 1u << query;

   /* 结果缓冲按启用的计数器压缩排列：比它低的启用位数就是它的槽号。 */
   nir_def *idx = nir_bit_count(b, nir_iand_imm(b, flags, bit - 1));
   nir_def *addr =
      nir_iadd(b, base, nir_amul_imm(b, nir_u2u64(b, idx), sizeof(uint64_t)));

   /* 没启用的计数器不写内存：指只读汇点，读得 0、写被丢弃。 */
   nir_def *present = nir_ine_imm(b, nir_iand_imm(b, flags, bit), 0);

   /* rk3588gpu-win：内部直通几何着色器不算应用 GS，几何调用与几何图元两项
    * 也要指汇点。裁剪两项不受这个条件影响，仍然按应用启用的位写。
    */
   if (api_gs != NULL)
      present = nir_iand(b, present, nir_ine_imm(b, api_gs, 0));

   return nir_bcsel(b, present, addr, nir_imm_int64(b, PAN_SHADER_OOB_ADDRESS));
}

/* rk3588gpu-win：片元调用。每个片元着色器调用加 popcount(sample_mask_in)，
 * 辅助调用不加。统计地址由 poly 的算式给出，没启用这一位时是汇点，也不加。
 * 照 hk/Asahi 的 agx_nir_lower_stats_fs；只在应用打开 pipelineStatisticsQuery
 * 时编进，不打开的程序编出的二进制不变。
 */
void
panvk_nir_lower_fs_stats(nir_shader *s)
{
   assert(s->info.stage == MESA_SHADER_FRAGMENT);

   nir_builder b =
      nir_builder_at(nir_before_impl(nir_shader_get_entrypoint(s)));

   nir_push_if(&b, nir_inot(&b, nir_load_helper_invocation(&b, 1)));

   nir_def *addr = nir_load_stat_query_address_poly(
      &b, .base = PANVK_STAT_QUERY_PS_INVOCATIONS);

   nir_push_if(&b, nir_ine_imm(&b, addr, PAN_SHADER_OOB_ADDRESS));
   nir_def *samples = nir_bit_count(&b, nir_load_sample_mask_in(&b));
   nir_global_atomic(&b, 32, addr, samples, .atomic_op = nir_atomic_op_iadd);
   nir_pop_if(&b, NULL);

   nir_pop_if(&b, NULL);
}

/* 写守卫的判据与写法见 pan_nir_poly.h 的 pan_nir_guard_rast_writes（与 gallium
 * 共用一份）。 */
void
panvk_nir_guard_rast_writes(nir_shader *s)
{
   pan_nir_guard_rast_writes(s);
}

/* 软件顶点着色器的行号（顶点输出缓冲的第几行）由 poly 的 lower_vs_before_gs 写成
 * load_vertex_id_zero_base。非 IDVS 编的 VERTEX 程序没有硬件给的顶点号，用派发位置
 * （线程号 x）代替，同 gallium 的 pan_gs.c。
 */
static bool
lower_vs_sw_row(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_vertex_id_zero_base)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_load_raw_vertex_id_pan(b));
   return true;
}

void
panvk_nir_lower_vs_sw_outputs(nir_shader *vs)
{
   assert(vs->info.stage == MESA_SHADER_VERTEX);

   /* 流输出由直通几何着色器负责，这个变体只写顶点输出缓冲 */
   vs->xfb_info = NULL;
   vs->info.has_transform_feedback_varyings = false;

   /* poly 写顶点输出缓冲只收 32 位的值，16 位输出先放宽（见 panvk_io16.h）。 */
   panvk_nir_widen_io16(vs, panvk_io16_route_get(MESA_SHADER_VERTEX, true));

   /* 输出写改成写 poly_vertex_params::output_buffer，输入取数不动。之后没有
    * store_output，后处理的视口变换、点大小与 noperspective 降低都不再改这些值：
    * 它们留给 rast 段（硬件 VS）做一次。 */
   poly_nir_lower_vs_before_gs(vs);
}

/* 按 noperspective 插值读输入（load_interpolated_input 的重心坐标是
 * INTERP_MODE_NOPERSPECTIVE）。 */
static bool
is_noperspective_input_load(nir_intrinsic_instr *intr)
{
   if (intr->intrinsic != nir_intrinsic_load_interpolated_input)
      return false;

   nir_intrinsic_instr *bary = nir_src_as_intrinsic(intr->src[0]);
   return bary != NULL &&
          nir_intrinsic_interp_mode(bary) == INTERP_MODE_NOPERSPECTIVE;
}

static bool
block_has_noperspective_load(nir_block *block)
{
   nir_foreach_instr(instr, block) {
      if (instr->type == nir_instr_type_intrinsic &&
          is_noperspective_input_load(nir_instr_as_intrinsic(instr)))
         return true;
   }

   return false;
}

/* 读到的值乘片元坐标的 w，写法同 pan_nir_lower_noperspective.c 的
 * lower_noperspective_fs：w 用同一个重心坐标取，interpolateAtOffset 与
 * interpolateAtSample 取的是同一点的 w。 */
static bool
lower_fs_noperspective_load(nir_builder *b, nir_intrinsic_instr *intr,
                            UNUSED void *data)
{
   if (!is_noperspective_input_load(intr) ||
       nir_intrinsic_io_semantics(intr).location < VARYING_SLOT_VAR0)
      return false;

   b->cursor = nir_after_instr(&intr->instr);

   nir_def *w = nir_load_frag_coord_zw_pan(b, intr->src[0].ssa, .component = 3);
   if (intr->def.bit_size == 16)
      w = nir_f2f16(b, w);

   nir_def_rewrite_uses_after(&intr->def, nir_fmul(b, &intr->def, w));
   return true;
}

bool
panvk_nir_lower_fs_noperspective(nir_shader *fs)
{
   if (fs->info.stage != MESA_SHADER_FRAGMENT)
      return false;

   /* 入口块里有这类读取时，后端整段处理全部读取，这里不重复乘。 */
   if (block_has_noperspective_load(
          nir_start_block(nir_shader_get_entrypoint(fs))))
      return false;

   return nir_shader_intrinsics_pass(fs, lower_fs_noperspective_load,
                                     nir_metadata_control_flow, NULL);
}

void
panvk_nir_postprocess(nir_shader *s, unsigned gpu_id, bool sw_vs)
{
   if (sw_vs)
      panvk_nir_lower_vs_sw_outputs(s);

   /* 要在 pan_postprocess_nir 之前：后端在那里按入口块决定乘不乘 w。 */
   panvk_nir_lower_fs_noperspective(s);

   pan_postprocess_nir(s, gpu_id);
}

struct vs_sw_instance_base_ctx {
   unsigned sysval_base;
   unsigned offset;
};

/* 实例号加上这一次派发的实例基数。在 poly_nir_lower_sw_vs 之前做：它随后把这里
 * 留下的 load_instance_id 换成线程 y，结果是"线程 y + 基数"。 */
static bool
add_vs_sw_instance_base(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct vs_sw_instance_base_ctx *ctx = data;

   if (intr->intrinsic != nir_intrinsic_load_instance_id)
      return false;

   b->cursor = nir_after_instr(&intr->instr);

   nir_def *base = nir_load_push_constant(b, 1, 32,
                                          nir_imm_int(b, ctx->offset),
                                          .base = ctx->sysval_base);

   nir_def_rewrite_uses_after(&intr->def, nir_iadd(b, &intr->def, base));
   return true;
}

void
panvk_nir_lower_vs_sw(nir_shader *vs, unsigned sysval_base,
                      int instance_base_offset)
{
   assert(vs->info.stage == MESA_SHADER_VERTEX);

   /* 实例数超过派发网格一维的上限时，驱动把软件变体按实例分成几次派发，每次给
    * 一个实例基数。不把实例数折进派发网格的 z 维：这个程序按 VERTEX 阶段编，由
    * RUN_COMPUTE 执行，能取到的只有线程号的 x、y（硬件的顶点号与实例号寄存器）；
    * 工作组号的寄存器在这个阶段的程序里不是工作组号，读出来的 z 不是 0，按它
    * 拼出的实例号越界。 */
   if (instance_base_offset >= 0) {
      struct vs_sw_instance_base_ctx ctx = {
         .sysval_base = sysval_base,
         .offset = (unsigned)instance_base_offset,
      };

      nir_shader_intrinsics_pass(vs, add_vs_sw_instance_base,
                                 nir_metadata_control_flow, &ctx);
   }

   /* 顶点号 = 索引缓冲第 x 项 + 起始顶点，实例号 = 线程 y（poly 的软件输入装配约定）。
    * 驱动的属性取数已是 load_attribute_pan(顶点号, 实例号, …)，两个操作数就是这里替换的
    * load_vertex_id / load_instance_id，所以不用另写取表。 */
   poly_nir_lower_sw_vs(vs);

   nir_shader_intrinsics_pass(vs, lower_vs_sw_row, nir_metadata_none, NULL);

   panvk_nir_guard_poly_threads(vs, true);
   panvk_nir_lower_poly_intrinsics(vs);
}

struct vs_sw_instance_attribs_ctx {
   unsigned sysval_base;
   unsigned mask_offset;
};

static bool
lower_vs_sw_instance_attrib(nir_builder *b, nir_intrinsic_instr *intr,
                            void *data)
{
   const struct vs_sw_instance_attribs_ctx *ctx = data;

   if (intr->intrinsic != nir_intrinsic_load_attribute_pan)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   /* 属性号 = 资源句柄里的下标 + 偏移源。驱动集在 0 号表，句柄就是属性号；
    * 偏移源一般是常数 0，折叠后整条选择只剩一个移位与与。 */
   nir_def *attrib =
      nir_iadd_imm(b, nir_get_io_offset_src(intr)->ssa,
                   pan_res_handle_get_index(nir_intrinsic_base(intr)));
   nir_def *mask = nir_load_push_constant(b, 1, 32,
                                          nir_imm_int(b, ctx->mask_offset),
                                          .base = ctx->sysval_base);
   nir_def *per_instance =
      nir_i2b(b, nir_iand_imm(b, nir_ushr(b, mask, attrib), 1));

   /* 源 0 是顶点号，源 1 是实例号（bi_emit_load_attr 的取法） */
   nir_def *vertex = nir_bcsel(b, per_instance, intr->src[1].ssa,
                               intr->src[0].ssa);

   nir_src_rewrite(&intr->src[0], vertex);
   return true;
}

bool
panvk_nir_lower_vs_sw_instance_attribs(nir_shader *vs, unsigned sysval_base,
                                       unsigned mask_offset)
{
   assert(vs->info.stage == MESA_SHADER_VERTEX);

   struct vs_sw_instance_attribs_ctx ctx = {
      .sysval_base = sysval_base,
      .mask_offset = mask_offset,
   };

   return nir_shader_intrinsics_pass(vs, lower_vs_sw_instance_attrib,
                                     nir_metadata_control_flow, &ctx);
}
