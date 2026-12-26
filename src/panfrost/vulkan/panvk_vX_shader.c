/*
 * Copyright © 2025 Arm Ltd.
 * Copyright © 2021 Collabora Ltd.
 *
 * Derived from tu_shader.c which is:
 * Copyright © 2019 Google LLC
 *
 * Also derived from anv_pipeline.c which is
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "genxml/gen_macros.h"

#include "panvk_clip_cull.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_tess_params.h"
#include "panvk_descriptor_set_layout.h"
#include "panvk_device.h"
#include "panvk_instance.h"
#include "panvk_mempool.h"
#include "panvk_nir.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_nir_lower_fs_bary.h"
#include "panvk_nir_lower_mesh.h"
#include "panvk_nir_lower_poly.h"
#include "panvk_nir_lower_shared.h"
#include "panvk_nir_lower_task.h"
#include "panvk_nir_mesh_rast.h"
#include "panvk_passthrough_gs.h"
#include "panvk_physical_device.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_rt_tuning.h"
#include "panvk_sampler.h"
#include "panvk_shader.h"
#include "panvk_shader_compile_env.h"
#include "panvk_spirv_options.h"
#include "panvk_view_index.h"
#include "panvk_viewport_array.h"
#include "panvk_vs_sidefx.h"
/* Windows 没有 strndup，用 mesa 自带的替身（同 radv_debug_nir.c） */
#include "util/strndup.h"

#include "spirv/nir_spirv.h"
#include "util/memstream.h"
#include "util/mesa-blake3.h"
#include "util/mesa-sha1.h"
#include "util/os_misc.h"
#include "util/shader_stats.h"
#include "util/u_atomic.h"
#include "util/u_dynarray.h"
/* 长派发拆分的速率表要按着色器二进制算 64 位散列。xxhash 在 mesa 里只有头文件，
 * 用法照 util/hash_table.c：先定义 XXH_INLINE_ALL，把实现展开在本编译单元里 */
#define XXH_INLINE_ALL
#include "util/xxhash.h"
#include "nir_builder.h"
#include "nir_conversion_builder.h"
#include "nir_deref.h"
#include "nir_xfb_info.h"

#include "shader_enums.h"
#include "vk_graphics_state.h"
#include "vk_nir_convert_ycbcr.h"
#include "vk_shader_module.h"
#include "vk_ycbcr_conversion.h"

#include "compiler/bifrost/bifrost_nir.h"
#include "compiler/pan_compiler.h"
#include "compiler/pan_nir.h"
#include "compiler/pan_nir_poly.h"
#include "pan_shader.h"

#include "util/os_time.h"

#include "vk_log.h"
#include "vk_pipeline.h"
#include "vk_pipeline_layout.h"
#include "vk_shader.h"
#include "vk_util.h"
/* rk3588gpu-win：变体编译（compile_shader_variants_kind 及其助手）在
 * panvk_vX_shader_variants.c；两边共用的入口、去了 static 的函数与垫片的原型在这个
 * 私有头，它必须是最后一条 include（别名宏）。 */
#include "panvk_shader_variants.h"

#define FAU_WORD_COUNT 64

/* 任务段 payload 的字节数上限，与 panvk_nir_lower_task.c 的
 * PANVK_TASK_MAX_PAYLOAD_B 相同：Vulkan 对 maxTaskPayloadSize 的最低要求是 16384
 * 字节，任务段的降低按它拒绝更大的载荷，读回的二进制超过它说明不是本版本写下的。 */
#define PANVK_TASK_PAYLOAD_MAX_B 16384

/* 光线查询的降低。实现与开关的纯函数都在
 * panvk_nir_lower_ray_queries.c；PanVK 的各降低没有集中声明头，原型在使用处
 * 声明。 */
bool
panvk_nir_lower_ray_queries(struct nir_shader *shader, uint32_t max_shared_size);

/* 非对齐派发的降低（panvk_nir_lower_unaligned_dispatch.c）：入口处按
 * sysval 里的调用者个数挡掉最后一个工作组里多出的调用者。原型同样在使用处声明。 */
bool
panvk_nir_lower_unaligned_dispatch(struct nir_shader *shader,
                                   uint32_t sysval_base, uint32_t limit_offset);

/* 视口数组的两个 sysval 在图形 sysval 里的位置。降视口变换时按
 * 这里的偏移取数；偏移由结构体算出，与 set_gfx_sysval 写的是同一处。v6 与 v7 没有
 * 这两个字段（只有一个视口），也不做这一步降低。
 */
#if PAN_ARCH >= 9
static const struct panvk_viewport_array_layout viewport_array_layout = {
   .sysval_base = SYSVALS_PUSH_CONST_BASE,
   .addr_offset =
      (uint32_t)offsetof(struct panvk_graphics_sysvals, viewport_array.addr),
   .count_offset =
      (uint32_t)offsetof(struct panvk_graphics_sysvals, viewport_array.count),
   .entry_stride = PANVK_VIEWPORT_ARRAY_ENTRY_SIZE,
};
#endif

struct panvk_lower_sysvals_context {
   struct panvk_shader_variant *shader;
   const struct vk_graphics_pipeline_state *state;
};

static bool
panvk_lower_sysvals(nir_builder *b, nir_instr *instr, void *data)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;

   const struct panvk_lower_sysvals_context *ctx = data;
   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   unsigned bit_size = intr->def.bit_size;
   nir_def *val = NULL;
   b->cursor = nir_before_instr(instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_base_workgroup_id:
      val = load_sysval(b, compute, bit_size, base);
      break;
   case nir_intrinsic_load_num_workgroups:
      val = load_sysval(b, compute, bit_size, num_work_groups);
      break;
   case nir_intrinsic_load_workgroup_size:
      val = load_sysval(b, compute, bit_size, local_group_size);
      break;
   case nir_intrinsic_load_viewport_scale:
      val = load_sysval(b, graphics, bit_size, viewport.scale);
      break;
   case nir_intrinsic_load_viewport_offset:
      val = load_sysval(b, graphics, bit_size, viewport.offset);
      break;
   case nir_intrinsic_load_first_vertex:
      val = load_sysval(b, graphics, bit_size, vs.first_vertex);
      break;
   case nir_intrinsic_load_base_instance:
      val = load_sysval(b, graphics, bit_size, vs.base_instance);
      break;
   case nir_intrinsic_load_noperspective_varyings_pan:
      /* TODO: use a VS epilog specialized on constant noperspective_varyings
       * with VK_EXT_graphics_pipeline_libraries and VK_EXT_shader_object */
      assert(b->shader->info.stage == MESA_SHADER_VERTEX);
      val = load_sysval(b, graphics, bit_size, vs.noperspective_varyings);
      break;

#if PAN_ARCH < 9
   case nir_intrinsic_load_raw_vertex_offset_pan:
      val = load_sysval(b, graphics, bit_size, vs.raw_vertex_offset);
      break;
   case nir_intrinsic_load_layer_id:
      assert(b->shader->info.stage == MESA_SHADER_FRAGMENT);
      val = load_sysval(b, graphics, bit_size, layer_id);
      break;
   case nir_intrinsic_load_view_index:
      /* 走到这里的只有多视图渲染：非多视图的已经由 panvk_nir_lower_view_index
       * 换成 0。多视图里每个视图画进编号相同的层，视图号取层号。 */
      assert(b->shader->info.stage != MESA_SHADER_COMPUTE);
      val = load_sysval(b, graphics, bit_size, layer_id);
      break;
#endif

   case nir_intrinsic_load_draw_id:
      /* Multidraw is supported on v10. */
      if (PAN_ARCH >= 10)
         return false;

      /* TODO: We only implement single-draw direct and indirect draws, so this
       * is sufficient. We'll revisit this when we get around to implementing
       * multidraw. */
      assert(b->shader->info.stage == MESA_SHADER_VERTEX);
      val = nir_imm_int(b, 0);
      break;

   case nir_intrinsic_load_printf_buffer_address:
      val = load_sysval(b, common, bit_size, printf_buffer_address);
      break;

   case nir_intrinsic_load_blend_descriptor_pan: {
      uint32_t loc = nir_intrinsic_base(intr);
      val = load_sysval(b, graphics, bit_size, fs.blend_descs[loc]);
      break;
   }

   case nir_intrinsic_load_input_attachment_target_pan: {
      const struct vk_input_attachment_location_state *ial =
         ctx->state ? ctx->state->ial : NULL;

      if (ial && nir_src_is_const(intr->src[0])) {
         val = nir_imm_int(b, panvk_input_attachment_static_target(
                                 ial, nir_src_as_uint(intr->src[0])));
      } else {
         nir_def *ia_info =
            load_sysval_entry(b, graphics, bit_size, iam, intr->src[0].ssa);

         val = nir_channel(b, ia_info, 0);
      }
      break;
   }

   case nir_intrinsic_load_input_attachment_conv_pan: {
      nir_def *ia_info =
         load_sysval_entry(b, graphics, bit_size, iam, intr->src[0].ssa);

      val = nir_channel(b, ia_info, 1);
      break;
   }

   case nir_intrinsic_load_ro_sink_address_poly:
      val = nir_imm_int64(b, PAN_SHADER_OOB_ADDRESS);
      break;

   /* poly 各段读的两个参数缓冲地址。值由绘制准备填（直接绘制
    * 由 CPU 填，间接绘制由 libpan 内核填），这里只接到图形 sysval 上。
    *
    * 细分三段共用的参数缓冲同一个来路。补丁控制点数、补丁坐标与外壳
    * 输出缓冲都由 poly 降成对它的读写，所以外壳与域着色器只剩这一条地址要取。
    */
   case nir_intrinsic_load_vertex_param_buffer_poly:
      val = load_sysval(b, graphics, bit_size, poly.vertex_params);
      break;
   case nir_intrinsic_load_geometry_param_buffer_poly:
      val = load_sysval(b, graphics, bit_size, poly.geometry_params);
      break;
   case nir_intrinsic_load_tess_param_buffer_poly:
      val = load_sysval(b, graphics, bit_size, poly.tess_params);
      break;

   /* 两个光栅化动态状态：Vulkan 的 provoking vertex 模式与送光栅化的流号。
    * 绘制准备时按 VkPipelineRasterizationProvokingVertexStateCreateInfoEXT 与
    * VkPipelineRasterizationStateStreamCreateInfoEXT 写进图形 sysval。
    */
   case nir_intrinsic_load_provoking_last:
      val = load_sysval(b, graphics, bit_size, rast.provoking_last);
      break;
   case nir_intrinsic_load_rasterization_stream:
      val = load_sysval(b, graphics, bit_size, rast.rasterization_stream);
      break;

   /* 统计地址按启用的计数器位压缩排列，算式与离线单测共用。几何调用与几何图元
    * 两项另看 api_gs：内部直通几何着色器不算应用 GS。
    */
   case nir_intrinsic_load_stat_query_address_poly: {
      const unsigned query = nir_intrinsic_base(intr);
      nir_def *base = load_sysval(b, graphics, 64, stat_query.base);
      nir_def *flags = load_sysval(b, graphics, 32, stat_query.flags);
      nir_def *api_gs = NULL;

      if (query == PANVK_STAT_QUERY_GS_INVOCATIONS ||
          query == PANVK_STAT_QUERY_GS_PRIMITIVES)
         api_gs = load_sysval(b, graphics, 32, stat_query.api_gs);

      val = panvk_nir_stat_query_address(b, base, flags, query, api_gs);
      break;
   }

   default:
      return false;
   }

   assert(val->num_components == intr->def.num_components);

   b->cursor = nir_after_instr(instr);
   nir_def_rewrite_uses(&intr->def, val);
   return true;
}

static bool
panvk_lower_load_vs_input(nir_builder *b, nir_intrinsic_instr *intrin,
                           UNUSED void *data)
{
   if (intrin->intrinsic != nir_intrinsic_load_input)
      return false;

   b->cursor = nir_before_instr(&intrin->instr);
   nir_def *ld_attr = nir_load_attribute_pan(
      b, intrin->def.num_components, intrin->def.bit_size,
      PAN_ARCH < 9 ?
         nir_load_raw_vertex_id_pan(b) :
         nir_load_vertex_id(b),
      nir_load_instance_id(b),
      nir_get_io_offset_src(intrin)->ssa,
      .base = nir_intrinsic_base(intrin),
      .component = nir_intrinsic_component(intrin),
      .dest_type = nir_intrinsic_dest_type(intrin));
   nir_def_replace(&intrin->def, ld_attr);

   return true;
}

static bool
panvk_lower_load_fs_input(nir_builder *b, nir_intrinsic_instr *intrin,
                          UNUSED void *data)
{
   if (intrin->intrinsic != nir_intrinsic_load_input)
      return false;

   /* Lower PrimitiveID varying loads to the equivalent intrinsic. This only
    * works since v6 and will require additional changes if PrimitiveID is
    * explicitly written to (for example by a geometry shader). */
   if (nir_intrinsic_io_semantics(intrin).location ==
       VARYING_SLOT_PRIMITIVE_ID) {
      b->cursor = nir_before_instr(&intrin->instr);
      nir_def_replace(&intrin->def, nir_load_primitive_id(b));
      return true;
   }

   return false;
}

/* 网格着色器的每图元输入改读同一位置的普通输入。光栅段把每图元输出写成
 * 平直的 varying，一个图元的各个角上的值相同，所以按普通输入读到的值与规范要求的
 * 每图元输入相同。偏移、分量、语义与位置照抄，只换指令；接在这一条之后图元号的
 * 降低仍会把 VARYING_SLOT_PRIMITIVE_ID 换成取硬件图元号。
 *
 * 没有这种指令的片元着色器一条不改：这里只认 load_per_primitive_input。
 */
static bool
panvk_lower_fs_per_primitive_input(nir_builder *b, nir_intrinsic_instr *intr,
                                   UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_per_primitive_input)
      return false;

   const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);

   b->cursor = nir_before_instr(&intr->instr);

   nir_intrinsic_instr *ld =
      nir_intrinsic_instr_create(b->shader, nir_intrinsic_load_input);

   nir_def_init(&ld->instr, &ld->def, intr->def.num_components,
                intr->def.bit_size);
   ld->num_components = intr->num_components;
   ld->src[0] = intr->src[0];
   nir_intrinsic_set_base(ld, nir_intrinsic_base(intr));
   /* 每图元一槽，范围取语义里的槽数；load_input 的这一项只用于数偏移。 */
   nir_intrinsic_set_range(ld, MAX2(sem.num_slots, 1));
   nir_intrinsic_set_component(ld, nir_intrinsic_component(intr));
   nir_intrinsic_set_dest_type(ld, nir_intrinsic_dest_type(intr));
   nir_intrinsic_set_io_semantics(ld, sem);

   nir_builder_instr_insert(b, &ld->instr);

   nir_def_replace(&intr->def, &ld->def);

   return true;
}

#if PAN_ARCH < 9
static bool
lower_gl_pos_layer_writes(nir_builder *b, nir_instr *instr, void *data)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

   if (intr->intrinsic != nir_intrinsic_copy_deref)
      return false;

   nir_variable *dst_var = nir_intrinsic_get_var(intr, 0);
   nir_variable *src_var = nir_intrinsic_get_var(intr, 1);

   if (!dst_var || dst_var->data.mode != nir_var_shader_out || !src_var ||
       src_var->data.mode != nir_var_shader_temp)
      return false;

   if (dst_var->data.location == VARYING_SLOT_LAYER) {
      /* We don't really write the layer, we just make sure primitives are
       * discarded if gl_Layer doesn't match the layer passed to the draw.
       */
      b->cursor = nir_instr_remove(instr);
      return true;
   }

   if (dst_var->data.location == VARYING_SLOT_POS) {
      nir_variable *temp_layer_var = data;
      nir_variable *temp_pos_var = src_var;

      b->cursor = nir_before_instr(instr);
      nir_def *layer = nir_load_var(b, temp_layer_var);
      nir_def *pos = nir_load_var(b, temp_pos_var);
      nir_def *inf_pos = nir_imm_vec4(b, INFINITY, INFINITY, INFINITY, 1.0f);
      nir_def *ref_layer = load_sysval(b, graphics, 32, layer_id);

      nir_store_var(b, temp_pos_var,
                    nir_bcsel(b, nir_ieq(b, layer, ref_layer), pos, inf_pos),
                    0xf);
      return true;
   }

   return false;
}

static bool
lower_layer_writes(nir_shader *nir)
{
   if (nir->info.stage == MESA_SHADER_FRAGMENT)
      return false;

   nir_variable *temp_layer_var = NULL;
   bool has_layer_var = false;

   nir_foreach_variable_with_modes(var, nir,
                                   nir_var_shader_out | nir_var_shader_temp) {
      if (var->data.mode == nir_var_shader_out &&
          var->data.location == VARYING_SLOT_LAYER)
         has_layer_var = true;

      if (var->data.mode == nir_var_shader_temp &&
          var->data.location == VARYING_SLOT_LAYER)
         temp_layer_var = var;
   }

   if (!has_layer_var)
      return false;

   assert(temp_layer_var);

   return nir_shader_instructions_pass(nir, lower_gl_pos_layer_writes,
                                       nir_metadata_control_flow,
                                       temp_layer_var);
}
#endif

static inline nir_address_format
panvk_buffer_ubo_addr_format(VkPipelineRobustnessBufferBehaviorEXT robustness)
{
   switch (robustness) {
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT:
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT:
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT:
      return PAN_ARCH < 9 ? nir_address_format_32bit_index_offset
                           : nir_address_format_vec2_index_32bit_offset;
   default:
      UNREACHABLE("Invalid robust buffer access behavior");
   }
}

static inline nir_address_format
panvk_buffer_ssbo_addr_format(VkPipelineRobustnessBufferBehaviorEXT robustness)
{
   switch (robustness) {
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT:
      return PAN_ARCH < 9 ? nir_address_format_64bit_global_32bit_offset
                           : nir_address_format_vec2_index_32bit_offset;
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_EXT:
   case VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT:
      return PAN_ARCH < 9 ? nir_address_format_64bit_bounded_global
                           : nir_address_format_vec2_index_32bit_offset;
   default:
      UNREACHABLE("Invalid robust buffer access behavior");
   }
}

static const nir_shader_compiler_options *
panvk_get_nir_options(UNUSED struct vk_physical_device *vk_pdev,
                      UNUSED mesa_shader_stage stage,
                      UNUSED const struct vk_pipeline_robustness_state *rs)
{
   struct panvk_physical_device *phys_dev = to_panvk_physical_device(vk_pdev);
   return pan_get_nir_shader_compiler_options(
      pan_arch(phys_dev->kmod.dev->props.gpu_id));
}

static struct spirv_to_nir_options
panvk_get_spirv_options(struct vk_physical_device *vk_pdev,
                        UNUSED mesa_shader_stage stage,
                        const struct vk_pipeline_robustness_state *rs)
{
   /* 与健壮性无关的部分（含解析失败时不停在断点上）在 panvk_spirv_options.h */
   struct spirv_to_nir_options opts = panvk_spirv_options_base();

   opts.ubo_addr_format = panvk_buffer_ubo_addr_format(rs->uniform_buffers);
   opts.ssbo_addr_format = panvk_buffer_ssbo_addr_format(rs->storage_buffers);

   /* 长向量分量数的上限取物理设备报告的 maxVectorComponents，前端据此拒绝
    * 更长的向量。这项随物理设备变，不放进 panvk_spirv_options_base。 */
   opts.max_vector_components = vk_pdev->properties.maxVectorComponents;

   return opts;
}

static void
panvk_preprocess_nir(struct vk_physical_device *vk_pdev,
                     nir_shader *nir,
                     UNUSED const struct vk_pipeline_robustness_state *rs)
{
   struct panvk_physical_device *pdev = to_panvk_physical_device(vk_pdev);

   /* 光线查询的降低。所有阶段都在这里做，排在一切
    * 变量降低（本回调后面的 nir_lower_global_vars_to_local 与
    * panvk_lower_nir 的各降低）之前，光线查询的变量还保持原形
    * （var->data.ray_query）。Vulkan 各阶段经 vk_device_shader_ops 的
    * preprocess_nir 回调到达这里；D3D12 前端编出的着色器也在
    * panvk_d3d12_shader.c 的转换末尾调同一个回调。照 RADV 的次序
    * （mesa:src/amd/vulkan/radv_shader.c 第 681～695 行）：
    * nir_shader_gather_info、计算着色器共享变量的提前降低、两遍光线查询的
    * 化简、本降低。 */
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   if (nir->info.ray_queries > 0) {
      /* 计算着色器先把共享变量降成显式类型与显式 IO，info.shared_size 才是应用已占
       * 的共享内存大小，光线查询的共享栈放在它后面、判得也准（RADV 的理由同其
       * 注释：防止本降低多占共享内存）。这一步与 panvk_lower_nir 的共享变量降低是
       * 同一个函数，它降完删掉已无引用的共享变量，所以 panvk_lower_nir 再调一次时
       * 没有变量可排，shared_size 不变。 */
      if (nir->info.stage == MESA_SHADER_COMPUTE) {
         NIR_PASS(_, nir, panvk_lower_shared_memory);
      }

      NIR_PASS(_, nir, nir_opt_ray_queries);
      NIR_PASS(_, nir, nir_opt_ray_query_ranges);
      NIR_PASS(_, nir, panvk_nir_lower_ray_queries,
               vk_pdev->properties.maxComputeSharedMemorySize);
   }

   /* Ensure to regroup output variables at the same location */
   if (nir->info.stage == MESA_SHADER_FRAGMENT)
      NIR_PASS(_, nir, nir_opt_vectorize_io_vars, nir_var_shader_out);

   /* 六个光追阶段（光线生成、最近命中、任意命中、未命中、相交、可调用）不是图形
    * 阶段：RayTracing 的六个执行模型与 Kernel 模型都没有 Output 存储类，着色器没有
    * 输出变量与层号，下面两项处理顶点、几何与片元输出的降低不适用。片元专有的两项
    * （向量化输出变量、重心坐标）按阶段判断，光追阶段本来就不进。 */
   if (!mesa_shader_stage_is_rt(nir->info.stage)) {
      NIR_PASS(_, nir, nir_lower_io_vars_to_temporaries,
               nir_shader_get_entrypoint(nir), nir_var_shader_out);

#if PAN_ARCH < 9
      /* This needs to be done just after the io_to_temporaries pass, because
       * we rely on out temporaries to collect the final layer_id value.
       */
      NIR_PASS(_, nir, lower_layer_writes);
#endif
   }

   NIR_PASS(_, nir, nir_lower_global_vars_to_local);
   NIR_PASS(_, nir, nir_split_var_copies);

   NIR_PASS(_, nir, nir_opt_copy_prop_vars);
   NIR_PASS(_, nir, nir_opt_combine_stores, nir_var_all);
   NIR_PASS(_, nir, nir_opt_loop);

   NIR_PASS(_, nir, nir_opt_barrier_modes);
   NIR_PASS(_, nir, nir_opt_acquire_release_barriers, SCOPE_DEVICE);

   /* Do texture lowering here. We need to lower texture stuff
    * now, before we call panvk_per_arch(nir_lower_descriptors)() because some
    * of the texture lowering generates nir_texop_txs which we handle as part
    * of descriptor lowering.
    *
    * TODO: We really should be doing this in common code, not duplicated in
    * panvk. In order to do that, we need to rework the panfrost compile
    * flow to look more like the Intel flow:
    *
    *  1. Compile SPIR-V to NIR and maybe do a tiny bit of lowering that needs
    *     to be done really early.
    *
    *  2. pan_preprocess_nir: Does common lowering and runs the optimization
    *     loop.  Nothing here should be API-specific.
    *
    *  3. Do additional lowering in panvk
    *
    *  4. pan_postprocess_nir: Does final lowering and runs the optimization
    *     loop again.  This can happen as part of the final compile.
    *
    * This would give us a better place to do panvk-specific lowering.
    */
   pan_nir_lower_texture_early(nir, pdev->kmod.dev->props.gpu_id);
   NIR_PASS(_, nir, nir_lower_system_values);

   nir_lower_compute_system_values_options options = {
      .has_base_workgroup_id = true,
      /* 四元组组：NIR 把局部调用号重排成 2x2 块，此后按线性组处理；线性组的
       * 四个连续通道就是硬件 CLPER 取邻居的四元组。 */
      .shuffle_local_ids_for_quad_derivatives = true,
   };

   NIR_PASS(_, nir, nir_lower_compute_system_values, &options);

   if (nir->info.stage == MESA_SHADER_FRAGMENT)
      NIR_PASS(_, nir, nir_lower_wpos_center);

   pan_optimize_nir(nir, pdev->kmod.dev->props.gpu_id);

   NIR_PASS(_, nir, nir_split_var_copies);
   NIR_PASS(_, nir, nir_lower_var_copies);

   /* 内联的最大核号也进编译环境（缓存键与着色器二进制），取法用同一个函数 */
   assert(pdev->kmod.dev->props.shader_present != 0);
   uint64_t core_max_id =
      panvk_shader_core_max_id(pdev->kmod.dev->props.shader_present);
   NIR_PASS(_, nir, nir_inline_sysval, nir_intrinsic_load_core_max_id_arm,
            core_max_id);

   /* 六个光追阶段还要并进整条管线的计算着色器（单体或循环调度）再排暂存区并做
    * 一次完整的预处理（panvk_rt_pipeline_compile_shader）。这里不能调
    * pan_preprocess_nir：它的 nir_lower_vars_to_scratch 会把超过 256 字节的
    * 局部变量数组（例如 rayQueryEXT 的遍历栈或本地数组）提前按 vec4 步长降成
    * load_scratch/store_scratch；随后管线装配重排暂存区时覆盖 scratch_size、
    * 偏移冲突，第二遍 pan_preprocess_nir 又经 nir_lower_scratch_to_var 把已经
    * 扩过一次的暂存区再扩 4 倍，造成 TLS 越界写。只做不影响局部数组的收尾：
    * 降 halt/return、标量临时变量转 SSA、优化与删死变量。 */
   if (mesa_shader_stage_is_rt(nir->info.stage)) {
      NIR_PASS(_, nir, nir_lower_halt_to_return);
      NIR_PASS(_, nir, nir_lower_returns);
      NIR_PASS(_, nir, nir_lower_vars_to_ssa);
      pan_optimize_nir(nir, pdev->kmod.dev->props.gpu_id);
      NIR_PASS(_, nir, nir_lower_vars_to_ssa);
      NIR_PASS(_, nir, nir_remove_dead_variables, nir_var_function_temp, NULL);
   } else {
      pan_preprocess_nir(nir, pdev->kmod.dev->props.gpu_id);
   }
}

/* 把一个光追阶段从 SPIR-V 转成 NIR，随后做本驱动的预处理。
 *
 * 公共运行时建图形、计算与网格管线的路径也是这样转 NIR（vk_pipeline.c 的
 * vk_pipeline_precompile_shader）：先按本驱动的两个选项回调取
 * spirv_to_nir_options 与 nir_shader_compiler_options 调
 * vk_pipeline_shader_stage_to_nir，再调 preprocess_nir。光追管线不走公共运行时的
 * 编译入口（见 panvk_rt_pipeline.h 的说明），所以 panvk_vX_rt_pipeline.c 直接调用
 * 本函数；之后的切分、内联与后端编译也在那个文件里做。
 *
 * pipeline_pNext 是 VkRayTracingPipelineCreateInfoKHR::pNext（健壮性状态在那里），
 * stage_info->pNext 是阶段自己的扩展链。NIR 用 NULL 内存上下文分配，由调用方
 * ralloc_free；不返回错误时 nir_out 一定被写入。
 */
VkResult
panvk_per_arch(rt_stage_to_nir)(struct panvk_device *dev,
                                const VkPipelineShaderStageCreateInfo *stage_info,
                                const void *pipeline_pNext,
                                nir_shader **nir_out)
{
   struct vk_device *device = &dev->vk;
   const struct vk_device_shader_ops *ops = device->shader_ops;
   const mesa_shader_stage stage = vk_to_mesa_shader_stage(stage_info->stage);
   struct vk_pipeline_robustness_state rs;

   vk_pipeline_robustness_state_fill(device, &rs, pipeline_pNext,
                                     stage_info->pNext);

   const struct nir_shader_compiler_options *nir_options =
      ops->get_nir_options(device->physical, stage, &rs);
   const struct spirv_to_nir_options spirv_options =
      ops->get_spirv_options(device->physical, stage, &rs);

   nir_shader *nir;
   VkResult result = vk_pipeline_shader_stage_to_nir(
      device, 0, stage_info, &spirv_options, nir_options, NULL, &nir);
   if (result != VK_SUCCESS)
      return result;

   if (ops->preprocess_nir != NULL)
      ops->preprocess_nir(device->physical, nir, &rs);

   *nir_out = nir;
   return VK_SUCCESS;
}

/*
 * 这台设备在这个进程里的编译环境：已启用特性、最大着色核号、两个调试开关、子组
 * 阶段位与光线追踪的三个调优字节（各项及其影响编译的位置见
 * panvk_shader_compile_env.h 与 panvk_rt_tuning.h）。缓存键、编译时记下的编译环境与
 * 读回二进制时的比对都用这一个函数，三处取值一致。
 *
 * 编译路径读到新的输入（特性、GPU 属性、调试开关或调优旋钮）时，必须把它加进
 * 编译环境；否则编译环境不同的设备或进程共用一份管线缓存或着色器二进制时，会命中
 * 按另一种 varying 布局、另一组变体或另一个核号编出的二进制。
 */
void
panvk_shader_get_compile_env(const struct panvk_physical_device *pdev,
                             const struct vk_features *enabled_features,
                             struct panvk_shader_compile_env *env)
{
   /* 阶段位取编译与绘制选路所读的同一个属性 */
   const struct panvk_rt_tuning *tuning = panvk_rt_tuning_get();

   panvk_shader_compile_env_init_rt(
      env, enabled_features, pdev->kmod.dev->props.shader_present,
      panvk_gs_xfb_trace_enabled(), PANVK_DEBUG(POLYGON_MODE_POSITIONS),
      pdev->vk.properties.subgroupSupportedStages, tuning->stack_pipeline,
      tuning->stack_ray_query, panvk_rt_tuning_swizzle_box16_byte(tuning));
}

static void
panvk_hash_state(struct vk_physical_device *device,
                 const struct vk_graphics_pipeline_state *state,
                 const struct vk_features *enabled_features,
                 VkShaderStageFlags stages, blake3_hash blake3_out)
{
   struct mesa_blake3 blake3_ctx;
   struct panvk_shader_compile_env env;
   _mesa_blake3_init(&blake3_ctx);

   /* 编译环境按 panvk_shader_compile_env_to_bytes 的次序写入：先是各项特性，
    * 每项一个字节，再是最大核号、两个调试开关、子组阶段位与三个光线追踪调优
    * 字节。enabled_features 为 NULL 时特性按全部关闭计算，与
    * compile_shader_variants 对 NULL 的处理相同。计算阶段同样写入：nullDescriptor
    * 与核号影响所有阶段，阶段位取值不分阶段。核号、两个调试开关、阶段位与调优
    * 字节另进 pipelineCacheUUID 与 shaderBinaryUUID，已启用特性只进键，见
    * panvk_shader_compile_env.h。 */
   panvk_shader_get_compile_env(to_panvk_physical_device(device),
                                enabled_features, &env);
   panvk_shader_compile_env_hash(&blake3_ctx, &env);

   if (state != NULL) {
      /* This doesn't impact the shader compile but it does go in the
       * panvk_shader and gets [de]serialized along with the binary so
       * we need to hash it.
       */
      bool sample_shading_enable =
         state->ms && state->ms->sample_shading_enable;
      _mesa_blake3_update(&blake3_ctx, &sample_shading_enable,
                          sizeof(sample_shading_enable));

      _mesa_blake3_update(&blake3_ctx, &state->rp->view_mask,
                          sizeof(state->rp->view_mask));

      if (state->ial)
         _mesa_blake3_update(&blake3_ctx, state->ial, sizeof(*state->ial));
   }

   _mesa_blake3_final(&blake3_ctx, blake3_out);
}

#if PAN_ARCH >= 9
static bool
valhall_pack_buf_idx(nir_builder *b, nir_instr *instr, UNUSED void *data)
{
   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
   unsigned index_src;

   switch (intrin->intrinsic) {
   case nir_intrinsic_load_ubo:
   case nir_intrinsic_load_ssbo:
   case nir_intrinsic_ssbo_atomic:
   case nir_intrinsic_ssbo_atomic_swap:
      index_src = 0;
      break;

   case nir_intrinsic_store_ssbo:
      index_src = 1;
      break;

   default:
      return false;
   }

   nir_def *index = intrin->src[index_src].ssa;

   /* The descriptor lowering pass can add UBO loads, and those already have the
    * right index format. */
   if (index->num_components == 1)
      return false;

   b->cursor = nir_before_instr(&intrin->instr);

   /* The valhall backend expects nir_address_format_32bit_index_offset,
    * but address mode is nir_address_format_vec2_index_32bit_offset to allow
    * us to store the array size, set and index without losing information
    * while walking the descriptor deref chain (needed to do a bound check on
    * the array index when we reach the end of the chain).
    * Turn it back to nir_address_format_32bit_index_offset after IOs
    * have been lowered. */
   nir_def *packed_index =
      nir_iadd(b, nir_channel(b, index, 0), nir_channel(b, index, 1));
   nir_src_rewrite(&intrin->src[index_src], packed_index);
   return true;
}
#endif

static bool
valhall_lower_get_ssbo_size(struct nir_builder *b,
                            nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_get_ssbo_size)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *res_handle = nir_channel(b, intr->src[0].ssa, 0);
   nir_def *table_idx = nir_ushr_imm(b, res_handle, 24);
   nir_def *res_idx = nir_iand_imm(b, res_handle, BITFIELD_MASK(24));
   nir_def *res_table = nir_ior_imm(b, table_idx, pan_res_handle(62, 0));
   nir_def *buf_idx = nir_iadd(b, res_idx, nir_channel(b, intr->src[0].ssa, 1));
   nir_def *desc_offset = nir_imul_imm(b, buf_idx, PANVK_DESCRIPTOR_SIZE);
   nir_def *size = nir_load_ubo(
      b, 1, 32, res_table, nir_iadd_imm(b, desc_offset, 4), .range = ~0u,
      .align_mul = PANVK_DESCRIPTOR_SIZE, .align_offset = 4);

   nir_def_replace(&intr->def, size);
   return true;
}

static bool
collect_push_constant(struct nir_builder *b, nir_intrinsic_instr *intr,
                      void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;

   struct panvk_shader_variant *shader = data;
   uint32_t base = nir_intrinsic_base(intr);
   bool is_sysval = base >= SYSVALS_PUSH_CONST_BASE;
   uint32_t offset, size;

   if (is_sysval)
      base -= SYSVALS_PUSH_CONST_BASE;

   /* If the offset is dynamic, we need to flag [base:base+range] as used, to
    * allow global mem access. */
   if (!nir_src_is_const(intr->src[0])) {
      offset = base;
      size = nir_intrinsic_range(intr);

      /* Flag the push_uniforms sysval as needed if we have an indirect offset.
       */
      shader_use_sysval(shader, common, push_uniforms);
   } else {
      offset = base + nir_src_as_uint(intr->src[0]);
      size = (intr->def.bit_size / 8) * intr->def.num_components;
   }

   if (is_sysval)
      shader_use_sysval_range(shader, offset, size);
   else
      shader_use_push_const_range(shader, offset, size);

   return true;
}

static bool
move_push_constant(struct nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_push_constant)
      return false;

   struct panvk_shader_variant *shader = data;
   unsigned base = nir_intrinsic_base(intr);
   bool is_sysval = base >= SYSVALS_PUSH_CONST_BASE;

   if (is_sysval)
      base -= SYSVALS_PUSH_CONST_BASE;

   b->cursor = nir_before_instr(&intr->instr);

   if (nir_src_is_const(intr->src[0])) {
      unsigned offset = base + nir_src_as_uint(intr->src[0]);

      /* We place the sysvals first, and then comes the user push constants.
       * We do that so we always have the blend constants at offset 0 for
       * blend shaders. */
      if (is_sysval)
         offset = shader_remapped_sysval_offset(shader, offset);
      else
         offset = shader_remapped_push_const_offset(shader, offset);

      nir_src_rewrite(&intr->src[0], nir_imm_int(b, offset));

      /* We always set the range/base to zero, to make sure no pass is using it
       * after that point. */
      nir_intrinsic_set_base(intr, 0);
      nir_intrinsic_set_range(intr, 0);
   } else {
      /* We don't use load_sysval() on purpose, because it would set
       * .base=SYSVALS_PUSH_CONST_BASE, and we're supposed to force a base of
       * zero in this pass. */
      unsigned push_const_buf_offset = shader_remapped_sysval_offset(
         shader, sysval_offset(common, push_uniforms));
      nir_def *push_const_buf = nir_load_push_constant(
         b, 1, 64, nir_imm_int(b, push_const_buf_offset));
      unsigned push_const_offset = is_sysval ?
         shader_remapped_sysval_offset(shader, base) :
         shader_remapped_push_const_offset(shader, base);
      nir_def *offset = nir_iadd_imm(b, intr->src[0].ssa, push_const_offset);
      unsigned align = nir_combined_align(nir_intrinsic_align_mul(intr),
                                          nir_intrinsic_align_offset(intr));

      /* We assume an alignment of 64-bit max for packed push-constants. */
      align = MIN2(align, FAU_WORD_SIZE);
      nir_def *value = nir_load_global(
         b, intr->def.num_components, intr->def.bit_size,
         nir_iadd(b, push_const_buf, nir_u2u64(b, offset)), .align_mul = align);

      nir_def_replace(&intr->def, value);
   }

   return true;
}

static void
lower_load_push_consts(nir_shader *nir, struct panvk_shader_variant *shader)
{
   /* Before we lower load_push_constant()s with a dynamic offset to global
    * loads, we want to run a few optimization passes to get rid of offset
    * calculation involving only constant values. */
   bool progress = false;
   do {
      progress = false;
      NIR_PASS(progress, nir, nir_opt_copy_prop);
      NIR_PASS(progress, nir, nir_opt_remove_phis);
      NIR_PASS(progress, nir, nir_opt_dce);
      NIR_PASS(progress, nir, nir_opt_dead_cf);
      NIR_PASS(progress, nir, nir_opt_cse);

      nir_opt_peephole_select_options peephole_select_options = {
         .limit = 64,
         .expensive_alu_ok = true,
      };
      NIR_PASS(progress, nir, nir_opt_peephole_select, &peephole_select_options);
      NIR_PASS(progress, nir, nir_opt_algebraic);
      NIR_PASS(progress, nir, nir_opt_constant_folding);
   } while (progress);

   /* We always reserve the 4 blend constant words for fragment shaders,
    * because we don't know the blend configuration at this point, and
    * we might end up with a blend shader reading those blend constants. */
   if (nir->info.stage == MESA_SHADER_FRAGMENT) {
      /* We rely on blend constants being placed first and covering 4 words. */
      STATIC_ASSERT(
         offsetof(struct panvk_graphics_sysvals, blend.constants) == 0 &&
         sizeof(((struct panvk_graphics_sysvals *)NULL)->blend.constants) ==
            16);

      shader_use_sysval(shader, graphics, blend.constants);
   }

   progress = false;
   NIR_PASS(progress, nir, nir_shader_intrinsics_pass, collect_push_constant,
            nir_metadata_all, shader);

   /* Some load_push_constant instructions might be eliminated after
    * scalarization+dead-code-elimination. Since these pass happen in
    * bifrost_compile(), we can't run the push_constant packing after the
    * optimization took place, so let's just have our own FAU count instead
    * of using info.push.count to make it consistent with the
    * used_{sysvals,push_consts} bitmaps, even if it sometimes implies loading
    * more than we really need. Doing that also takes into account the fact
    * blend constants are never loaded from the fragment shader, but might be
    * needed in the blend shader. */
   shader->fau.sysval_count = BITSET_COUNT(shader->fau.used_sysvals);
   /* 32 FAUs (256 bytes) are reserved for API push constants */
   assert(shader->fau.sysval_count <= FAU_WORD_COUNT - 32 &&
          "too many sysval FAUs");
   shader->fau.total_count =
      shader->fau.sysval_count + BITSET_COUNT(shader->fau.used_push_consts);
   assert(shader->fau.total_count <= FAU_WORD_COUNT &&
          "asking for more FAUs than the hardware has to offer");

   if (!progress)
      return;

   NIR_PASS(_, nir, nir_shader_intrinsics_pass, move_push_constant,
            nir_metadata_control_flow, shader);
}

struct lower_ycbcr_state {
   uint32_t set_layout_count;
   struct vk_descriptor_set_layout *const *set_layouts;
};

static const struct vk_ycbcr_conversion_state *
lookup_ycbcr_conversion(const void *_state, uint32_t set,
                        uint32_t binding, uint32_t array_index)
{
   const struct lower_ycbcr_state *state = _state;
   assert(set < state->set_layout_count);
   assert(state->set_layouts[set] != NULL);
   const struct panvk_descriptor_set_layout *set_layout =
      to_panvk_descriptor_set_layout(state->set_layouts[set]);
   assert(binding < set_layout->binding_count);

   const struct panvk_descriptor_set_binding_layout *bind_layout =
      &set_layout->bindings[binding];

   if (bind_layout->immutable_samplers == NULL)
      return NULL;

   array_index = MIN2(array_index, bind_layout->desc_count - 1);

   const struct panvk_sampler *sampler =
      bind_layout->immutable_samplers[array_index];

   return sampler && sampler->vk.ycbcr_conversion ?
          &sampler->vk.ycbcr_conversion->state : NULL;
}

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

static void
panvk_lower_nir(struct panvk_device *dev, nir_shader *nir,
                uint32_t set_layout_count,
                struct vk_descriptor_set_layout *const *set_layouts,
                const struct vk_pipeline_robustness_state *rs,
                const struct vk_graphics_pipeline_state *state,
                struct panvk_shader_desc_info *desc_info)
{
   mesa_shader_stage stage = nir->info.stage;

   /* 协作矩阵的降低放在描述符与显式 IO 的降低之前：它把 cmat_load/store 换成
    * 对缓冲的普通解引用，后两步才认得；MMUL 从 v11 起才有，v10 上紧接上游的
    * 分块与打包之后把 cmat_muladd_pan 换成洗牌加标量乘加。模拟只在 v9 与 v10
    * 运行：它按子组 16 的 4×4 线程网格摆数，v6/v7 的子组是 4/8，v8 是 8。 */
   bool lowered_cmat = false;
   NIR_PASS(lowered_cmat, nir, panvk_nir_lower_cooperative_matrix,
            pan_subgroup_size(PAN_ARCH));
#if PAN_ARCH >= 9 && PAN_ARCH < 11
   bool lowered_cmat_emul = false;
   NIR_PASS(lowered_cmat_emul, nir, panvk_nir_lower_cmat_emul, PAN_ARCH,
            pan_subgroup_size(PAN_ARCH));
#else
   const bool lowered_cmat_emul = false;
#endif

   /* 板上判据要能分开"协作矩阵真的生效"与"扩展没报出、应用走了自己的内核"：两种情形下
    * 结果行会完全一样，只看结果行判不出哪一档跑的是协作矩阵。这里在真的降低过协作矩阵
    * 着色器时打一行正向标记（一进程一次，免得几十条管线刷屏）：判据一侧按"开着的那档有
    * 这一行、关掉的那档没有"来判。只有应用用了 OpCooperativeMatrix* 才会走到这里，而用得
    * 到的前提是扩展已报出，所以这一行同时说明开关落到了板上。 */
   if (lowered_cmat || lowered_cmat_emul) {
      static unsigned cmat_lowering_logged;

      if (p_atomic_inc_return(&cmat_lowering_logged) == 1)
         mesa_logi("panvk: cmat: cooperative matrix lowering active "
                   "(arch %u, emulated %u)", PAN_ARCH, (unsigned)lowered_cmat_emul);
   }

   const nir_opt_access_options access_options = {
      .is_vulkan = true,
   };
   NIR_PASS(_, nir, nir_opt_access, &access_options);

   const struct lower_ycbcr_state ycbcr_state = {
      .set_layout_count = set_layout_count,
      .set_layouts = set_layouts,
   };
   NIR_PASS(_, nir, nir_vk_lower_ycbcr_tex, lookup_ycbcr_conversion,
            &ycbcr_state);

   panvk_per_arch(nir_lower_descriptors)(nir, dev, rs, set_layout_count,
                                         set_layouts, state, desc_info);

   NIR_PASS(_, nir, nir_split_var_copies);
   NIR_PASS(_, nir, nir_lower_var_copies);

   NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_ubo,
            panvk_buffer_ubo_addr_format(rs->uniform_buffers));
   NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_ssbo,
            panvk_buffer_ssbo_addr_format(rs->storage_buffers));
   NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_push_const,
            nir_address_format_32bit_offset);
   /* nir_var_mem_constant 与全局内存一起按 64 位地址降：光追阶段的着色器记录缓冲
    * （SPIR-V 的 ShaderRecordBufferKHR）由 spirv_to_nir 转成以记录地址为基址的
    * nir_var_mem_constant cast 解引用（mesa:src/compiler/spirv/vtn_variables.c），
    * 不降的话解引用留到后端，bifrost_compile.c 的 bi_emit_instr 断言
    * "should've been lowered"。RADV（radv_shader.c）与 lavapipe（lvp_pipeline.c）
    * 同样把这两种模式放在一遍里按 nir_address_format_64bit_global 降。 */
   NIR_PASS(_, nir, nir_lower_explicit_io,
            nir_var_mem_global | nir_var_mem_constant,
            nir_address_format_64bit_global);

   /* nir_lower_non_uniform_access needs to run after lowering UBO and SSBO
    * IO. This means we run it after nir_lower_descriptors, which reads the
    * array indices, but it's okay because lower_descriptors treats all
    * dynamic indices the same. */
   enum nir_lower_non_uniform_access_type lower_non_uniform_access_types =
      nir_lower_non_uniform_ubo_access |
      nir_lower_non_uniform_ssbo_access |
      nir_lower_non_uniform_texture_access |
      nir_lower_non_uniform_image_access |
      nir_lower_non_uniform_get_ssbo_size;
#if PAN_ARCH < 9
   lower_non_uniform_access_types |=
      nir_lower_non_uniform_texture_offset_access;
#endif

   /* In practice, most shaders do not have non-uniform-qualified accesses
    * thus a cheaper and likely to fail check is run first. */
   if (nir_has_non_uniform_access(nir, lower_non_uniform_access_types)) {
      NIR_PASS(_, nir, nir_opt_non_uniform_access);
      struct nir_lower_non_uniform_access_options opts = {
         .types = lower_non_uniform_access_types,
      };
      NIR_PASS(_, nir, nir_lower_non_uniform_access, &opts);
   }

#if PAN_ARCH >= 9
   NIR_PASS(_, nir, nir_shader_intrinsics_pass, valhall_lower_get_ssbo_size,
            nir_metadata_control_flow, NULL);
   NIR_PASS(_, nir, nir_shader_instructions_pass, valhall_pack_buf_idx,
            nir_metadata_control_flow, NULL);
#endif

   if (mesa_shader_stage_uses_workgroup(stage)) {
      NIR_PASS(_, nir, panvk_lower_shared_memory);
   }

   if (nir->info.zero_initialize_shared_memory && nir->info.shared_size > 0) {
      /* Align everything up to 16 bytes to take advantage of load store
       * vectorization. */
      nir->info.shared_size = align(nir->info.shared_size, 16);
      NIR_PASS(_, nir, nir_zero_initialize_shared_memory, nir->info.shared_size,
               16);

      /* We need to call lower_compute_system_values again because
       * nir_zero_initialize_shared_memory generates load_invocation_id which
       * has to be lowered to load_invocation_index.
       */
      NIR_PASS(_, nir, nir_lower_compute_system_values, NULL);
   }

   /* Needed to turn shader_temp into function_temp since the backend only
    * handles the latter for now.
    */
   NIR_PASS(_, nir, nir_lower_global_vars_to_local);

   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   if (PANVK_DEBUG(NIR)) {
      mesa_logi("translated nir:");
      nir_log_shaderi(nir);
   }
}

static void
panvk_lower_nir_io(nir_shader *nir)
{
   /* 外壳与域着色器的数组 I/O 外层是每顶点维度，交给 poly 按变量顶点号下降，
    * 不展开成按常量下标的 if-else 树（见 panvk_cmd_tess_params.h）。 */
   if (nir->info.stage == MESA_SHADER_TESS_CTRL ||
       nir->info.stage == MESA_SHADER_TESS_EVAL) {
      panvk_tess_lower_nir_io(nir, glsl_type_size);
      return;
   }

   NIR_PASS(_, nir, nir_lower_var_copies);
   NIR_PASS(_, nir, nir_lower_indirect_derefs_to_if_else_trees,
            nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
   NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
            glsl_type_size, nir_lower_io_use_interpolated_input_intrinsics);
}

/* 网格段的输出是数组（gl_MeshVerticesEXT[i]、gl_PrimitiveTriangleIndicesEXT[p] 一类），
 * 应用可以用动态下标写。nir_lower_io 把数组下标放进 store_per_vertex_output 与
 * store_per_primitive_output 的下标源（第 1 个源），主段降低按它算槽内地址，所以网格
 * 段不需要先把间接下标降成按常量下标的分支：
 *
 *   - nir_lower_indirect_derefs_to_if_else_trees 把一个动态写的输出展开成"每个常量
 *     下标一条分支"，指令数按数组长度乘开。声明的上限是 256 个顶点、8 个输出的着色器
 *     写一次输出就从一百多条变成一万多条，后端编译耗时随指令数增长，这一形状的整条
 *     编译链因此多出数秒。
 *   - 其余步骤与 panvk_lower_nir_io 相同：先折叠整份拷贝，再由 nir_lower_io 换成
 *     per-vertex / per-primitive 输出指令。
 */
void
panvk_lower_nir_io_mesh(nir_shader *nir)
{
   NIR_PASS(_, nir, nir_lower_var_copies);
   NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
            glsl_type_size, nir_lower_io_use_interpolated_input_intrinsics);
}

static VkResult
panvk_compile_nir(struct panvk_device *dev, nir_shader *nir,
                  VkShaderCreateFlagsEXT shader_flags,
                  const struct pan_compile_inputs *compile_input,
                  const struct vk_graphics_pipeline_state *state,
                  const uint32_t *noperspective_varyings,
                  struct panvk_shader_variant *shader, bool sw_vs)
{
   const bool dump_asm =
      shader_flags & VK_SHADER_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_MESA;

   /* We're going to modify this so make our own copy to be nicer to callers */
   struct pan_compile_inputs input = *compile_input;

   /* 带 VK_SHADER_CREATE_UNALIGNED_DISPATCH_BIT_MESA 的计算着色器（公共
    * BVH 构建的叶结点、莫顿码与 LBVH 管线）按"调用者个数恰好是派发给出的个数"
    * 写成，硬件按整个工作组派发，最后一组里多出的调用者在入口处按 sysval
    * unaligned_invocations_x 返回。放在后处理之前：入口处的 return 换成结构化
    * 控制流，后处理的优化循环随后清理。比较用的调用者号由这一步降低自己按预处理
    * 的算式加上基工作组号（基工作组号与工作组大小由下面的 panvk_lower_sysvals
    * 换成 sysval 或常数）；这里不再运行 nir_lower_compute_system_values，再运行
    * 一次会给原有的 gl_GlobalInvocationID 重复加一次基工作组号，拆片派发时出错。 */
   if (nir->info.stage == MESA_SHADER_COMPUTE &&
       (shader_flags & VK_SHADER_CREATE_UNALIGNED_DISPATCH_BIT_MESA)) {
      NIR_PASS(_, nir, panvk_nir_lower_unaligned_dispatch,
               SYSVALS_PUSH_CONST_BASE,
               sysval_offset(compute, unaligned_invocations_x));
      NIR_PASS(_, nir, nir_lower_returns);
   }

   /* 软件变体的输出先改写进顶点输出缓冲，再后处理。
    * 后处理对 VERTEX 阶段做视口变换，先后处理的话写进缓冲的 gl_Position 是窗口
    * 坐标，几何段与流输出读到的都不对。 */
   panvk_nir_postprocess(nir, input.gpu_id, sw_vs);

   if (nir->info.stage == MESA_SHADER_VERTEX) {
      NIR_PASS(_, nir, nir_shader_intrinsics_pass, panvk_lower_load_vs_input,
               nir_metadata_control_flow, NULL);

      /* 软件变体。输入已经降成 load_attribute_pan(顶点号,
       * 实例号)，这时才能把两个号换成软件输入装配的取法，并改写输出行号。
       * 顺序不能提前：提前换号时 load_attribute_pan 还没生成。输出在后处理
       * 之前已经改写（见本函数开头）。
       */
      if (sw_vs) {
#if PAN_ARCH >= 10
         /* 实例号加这一次派发的实例基数（实例数超过派发网格一维的上限时软件
          * 变体分几次派发，见 panvk_cmd_gs_params.h 的 panvk_sw_vs_chunk）。 */
         panvk_nir_lower_vs_sw(nir, SYSVALS_PUSH_CONST_BASE,
                               sysval_offset(graphics, vs_sw.instance_base));
#else
         panvk_nir_lower_vs_sw(nir, 0, -1);
#endif

#if PAN_ARCH >= 9
         /* 逐实例属性的顶点号操作数换成实例号，配合软件顶点着色器那一份
          * 驱动集（逐实例属性按顶点号取）。掩码由绘制准备按顶点输入状态填。 */
         (void)panvk_nir_lower_vs_sw_instance_attribs(
            nir, SYSVALS_PUSH_CONST_BASE,
            sysval_offset(graphics, vs.instance_attribs));
#endif

#if PAN_ARCH >= 10
         /* 多视图渲染里软件变体不做按视图的循环：绑了几何着色器的绘制拆成每个
          * 视图一遍，gl_ViewIndex 读 sysval 里这一遍的视图号（见
          * panvk_view_index.h）。非多视图管线不做这一步，剩下的 load_view_index
          * 由下面的 panvk_nir_lower_view_index 换成 0，程序与二进制不变。 */
         if (state != NULL && state->rp != NULL && state->rp->view_mask != 0)
            (void)panvk_nir_lower_sw_view_index(
               nir, SYSVALS_PUSH_CONST_BASE,
               sysval_offset(graphics, vs_sw.view_index));
#endif
      }
   } else if (nir->info.stage == MESA_SHADER_FRAGMENT) {
      /* 网格着色器的每图元输入先换成同一位置的普通输入，再由下一条把
       * 图元号的读换成取硬件图元号。没有每图元输入的片元着色器两条都不改。
       * 不用 NIR_PASS：它的进度参数写成 "_" 时这一档报 -Wunused-but-set-variable
       * （本文件的其它处都用，这里不再多一条）。 */
      (void)nir_shader_intrinsics_pass(nir, panvk_lower_fs_per_primitive_input,
                                       nir_metadata_control_flow, NULL);
      NIR_PASS(_, nir, nir_shader_intrinsics_pass, panvk_lower_load_fs_input,
               nir_metadata_control_flow, NULL);
   }

   /* since valhall, panvk_per_arch(nir_lower_descriptors) separates the
    * driver set and the user sets, and does not need pan_nir_lower_image_index
    */
   if (PAN_ARCH < 9 && nir->info.stage == MESA_SHADER_VERTEX) {
      NIR_PASS(_, nir, pan_nir_lower_image_index, MAX_VS_ATTRIBS);
      NIR_PASS(_, nir, pan_nir_lower_texel_buffer_fetch_index, MAX_VS_ATTRIBS);
   }
   pan_nir_lower_texture_late(nir, input.gpu_id);

   if (noperspective_varyings && nir->info.stage == MESA_SHADER_VERTEX) {
      NIR_PASS(_, nir, nir_inline_sysval,
               nir_intrinsic_load_noperspective_varyings_pan,
               *noperspective_varyings);
   }

   /* 多视口。后处理里的视口变换已经生成 load_viewport_scale
    * 与 load_viewport_offset，并已把视口号的写排在位置的写之前。视口变换之后的两步
    * （pan_nir_lower_noperspective_vs、pan_nir_lower_store_component）会让视口号写的
    * 源变成排在两条读之后的 mov，降低时顺着 mov 取到之前算好的值。这里把写了视口号的
    * 程序的这两条换成按视口号从数组取（编译器的 pan_nir_lower_viewport_index），
    * 剩下的（没写视口号或视口号恒为 0 的程序）由下面的 panvk_lower_sysvals 降成
    * 0 号视口的 sysval。v6 与 v7 只有一个视口，不做这一步。
    */
#if PAN_ARCH >= 9
   /* 结果不用。不用 NIR_PASS：它的进度参数只能写成一个变量，写成
    * "_" 时 clang 报 "variable '_' set but not used"（-Wunused-but-set-variable）。
    */
   /* 第三个实参是设备的"按视图取视口号"一位，说明见 panvk_viewport_array.h。 */
   (void)panvk_nir_lower_viewport_index(nir, &viewport_array_layout,
                                        dev->per_view_viewport_index);
#endif

   /* 非多视图渲染里 gl_ViewIndex 是 0。后端与下面的 sysval 降低都按层号取视图号，
    * 那只在多视图渲染里成立；非多视图的分层渲染里照取会读到 gl_Layer 写的层号
    * （见 panvk_view_index.h）。各架构、各图形阶段的各个变体都经过这里。没有管线
    * 状态的编译是驱动内部的着色器，按非多视图处理。
    */
   (void)panvk_nir_lower_view_index(
      nir, (state != NULL && state->rp != NULL) ? state->rp->view_mask : 0);

   struct panvk_lower_sysvals_context lower_sysvals_ctx = {
      .shader = shader,
      .state = state,
   };

   NIR_PASS(_, nir, nir_shader_instructions_pass, panvk_lower_sysvals,
            nir_metadata_control_flow, &lower_sysvals_ctx);

   lower_load_push_consts(nir, shader);

   /* Allow the remaining FAU space to be filled with constants. */
   input.fau_consts.max_amount =
      2 * (FAU_WORD_COUNT - shader->fau.total_count);
   input.fau_consts.offset = shader->fau.total_count * 2;
   input.fau_consts.values = &shader->info.fau_consts[0];
   assert(input.fau_consts.max_amount <= ARRAY_SIZE(shader->info.fau_consts));

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   pan_shader_compile(nir, &input, &binary, &shader->info);

   /* Propagate potential additional FAU values into the panvk info struct. */
   /* FAU consts are pushed as 32bit values, but total_count is for 64bit
    * ones. */
   shader->fau.total_count += DIV_ROUND_UP(shader->info.fau_consts_count, 2);

   void *bin_ptr = util_dynarray_element(&binary, uint8_t, 0);
   unsigned bin_size = util_dynarray_num_elements(&binary, uint8_t);

   shader->bin_size = 0;
   shader->bin_ptr = NULL;
   shader->bin_hash = 0;

   if (bin_size) {
      void *data = malloc(bin_size);

      if (data == NULL)
         return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

      memcpy(data, bin_ptr, bin_size);
      shader->bin_size = bin_size;
      shader->bin_ptr = data;

      /* 长派发拆分的速率表按二进制散列记。拆分不生效时不算：这条路径上每个着色器
       * 只编一次，省掉一次与功能无关的遍历 */
      if (dev->split.enabled)
         shader->bin_hash = XXH64(data, bin_size, 0);
   }
   util_dynarray_fini(&binary);

   if (dump_asm) {
      shader->nir_str = nir_shader_as_str(nir, NULL);

      char *data = NULL;
      size_t disasm_size = 0;

      if (shader->bin_size) {
         struct u_memstream mem;
         if (u_memstream_open(&mem, &data, &disasm_size)) {
            FILE *const stream = u_memstream_get(&mem);
            pan_disassemble(stream, shader->bin_ptr, shader->bin_size,
                            compile_input->gpu_id, false);
            u_memstream_close(&mem);
         }
      }

      char *asm_str = malloc(disasm_size + 1);
      memcpy(asm_str, data, disasm_size);
      asm_str[disasm_size] = '\0';
      free(data);

      shader->asm_str = asm_str;
   }

   /* We need to update info.push.count because it's used to initialize the
    * RSD in pan_shader_prepare_rsd().
    */
   shader->info.push.count = shader->fau.total_count * 2;

#if PAN_ARCH < 9
   /* Patch the descriptor count */
   shader->info.ubo_count =
      shader->desc_info.others.count[PANVK_BIFROST_DESC_TABLE_UBO] +
      shader->desc_info.dyn_ubos.count;
   shader->info.texture_count =
      shader->desc_info.others.count[PANVK_BIFROST_DESC_TABLE_TEXTURE];
   shader->info.sampler_count =
      shader->desc_info.others.count[PANVK_BIFROST_DESC_TABLE_SAMPLER];

   /* Dummy sampler. */
   if (!shader->info.sampler_count && shader->info.texture_count)
      shader->info.sampler_count++;

   if (nir->info.stage == MESA_SHADER_VERTEX) {
      /* We leave holes in the attribute locations, but pan_shader.c assumes the
       * opposite. Patch attribute_count accordingly, so
       * pan_shader_prepare_rsd() does what we expect.
       */
      uint32_t gen_attribs =
         panvk_vs_attribs_mask(shader->info.attributes_read);

      shader->info.attribute_count = util_last_bit(gen_attribs);

      /* NULL IDVS shaders are not allowed. */
      if (!bin_size)
         shader->info.vs.idvs = false;
   }

   /* Image attributes start at MAX_VS_ATTRIBS in the VS attribute table,
    * and zero in other stages.
    */
   if (shader->desc_info.others.count[PANVK_BIFROST_DESC_TABLE_IMG] > 0)
      shader->info.attribute_count =
         shader->desc_info.others.count[PANVK_BIFROST_DESC_TABLE_IMG] +
         (nir->info.stage == MESA_SHADER_VERTEX ? MAX_VS_ATTRIBS : 0);
#endif

   switch (nir->info.stage) {
   case MESA_SHADER_COMPUTE:
   case MESA_SHADER_KERNEL:
      shader->cs.local_size.x = nir->info.workgroup_size[0];
      shader->cs.local_size.y = nir->info.workgroup_size[1];
      shader->cs.local_size.z = nir->info.workgroup_size[2];
      break;

   case MESA_SHADER_FRAGMENT:
      shader->fs.earlyzs_lut = pan_earlyzs_analyze(&shader->info, PAN_ARCH);
      break;

   default:
      break;
   }

   return VK_SUCCESS;
}

#if PAN_ARCH >= 9
static enum mali_flush_to_zero_mode
shader_ftz_mode(struct panvk_shader_variant *shader)
{
   if (shader->info.ftz_fp32) {
      if (shader->info.ftz_fp16)
         return MALI_FLUSH_TO_ZERO_MODE_ALWAYS;
      else
         return MALI_FLUSH_TO_ZERO_MODE_DX11;
   } else {
      /* We don't have a "flush FP16, preserve FP32" mode, but APIs
       * should not be able to generate that.
       */
      assert(!shader->info.ftz_fp16 && !shader->info.ftz_fp32);
      return MALI_FLUSH_TO_ZERO_MODE_PRESERVE_SUBNORMALS;
   }
}
#endif

static VkResult
panvk_shader_upload(struct panvk_device *dev,
                    struct panvk_shader_variant *shader,
                    const VkAllocationCallbacks *pAllocator)
{
   shader->code_mem = (struct panvk_priv_mem){0};

#if PAN_ARCH < 9
   shader->rsd = (struct panvk_priv_mem){0};
#else
   shader->spd = (struct panvk_priv_mem){0};
#endif

   if (!shader->bin_size)
      return VK_SUCCESS;

   shader->code_mem = panvk_pool_upload_aligned(
      &dev->mempools.exec, shader->bin_ptr, shader->bin_size, 128);
   if (!panvk_priv_mem_check_alloc(shader->code_mem))
      return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

#if PAN_ARCH < 9
   if (shader->info.stage == MESA_SHADER_FRAGMENT)
      return VK_SUCCESS;

   shader->rsd = panvk_pool_alloc_desc(&dev->mempools.rw, RENDERER_STATE);
   if (!panvk_priv_mem_check_alloc(shader->rsd))
      return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

   panvk_priv_mem_write_desc(shader->rsd, 0, RENDERER_STATE, cfg) {
      pan_shader_prepare_rsd(&shader->info,
                             panvk_shader_variant_get_dev_addr(shader), &cfg);
   }
#else
   if (shader->info.stage != MESA_SHADER_VERTEX) {
      shader->spd = panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spd))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spd, 0, SHADER_PROGRAM, cfg) {
         cfg.stage = pan_shader_stage(&shader->info);

         if (cfg.stage == MALI_SHADER_STAGE_FRAGMENT)
            cfg.fragment_coverage_bitmask_type = MALI_COVERAGE_BITMASK_TYPE_GL;
#if PAN_ARCH < 12
         else if (cfg.stage == MALI_SHADER_STAGE_VERTEX)
            cfg.vertex_warp_limit = MALI_WARP_LIMIT_HALF;
#endif

         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader);
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);

         if (cfg.stage == MALI_SHADER_STAGE_FRAGMENT)
            cfg.requires_helper_threads = shader->info.contains_barrier;
      }
   } else {
#if PAN_ARCH >= 12
      shader->spds.all_points =
         panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spds.all_points))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spds.all_points, 0, SHADER_PROGRAM,
                                cfg) {
         cfg.stage = pan_shader_stage(&shader->info);
         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader);
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);
      }

      shader->spds.all_triangles =
         panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spds.all_triangles))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spds.all_triangles, 0, SHADER_PROGRAM,
                                cfg) {
         cfg.stage = pan_shader_stage(&shader->info);
         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader) +
                      shader->info.vs.no_psiz_offset;
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);
      }
#else
      shader->spds.pos_points =
         panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spds.pos_points))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spds.pos_points, 0, SHADER_PROGRAM,
                                cfg) {
         cfg.stage = pan_shader_stage(&shader->info);
         cfg.vertex_warp_limit = MALI_WARP_LIMIT_HALF;
         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader);
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);
      }

      shader->spds.pos_triangles =
         panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
      if (!panvk_priv_mem_check_alloc(shader->spds.pos_triangles))
         return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_desc(shader->spds.pos_triangles, 0, SHADER_PROGRAM,
                                cfg) {
         cfg.stage = pan_shader_stage(&shader->info);
         cfg.vertex_warp_limit = MALI_WARP_LIMIT_HALF;
         cfg.register_allocation =
            pan_register_allocation(shader->info.work_reg_count);
         cfg.binary = panvk_shader_variant_get_dev_addr(shader) +
                      shader->info.vs.no_psiz_offset;
         cfg.preload.r48_r63 = (shader->info.preload >> 48);
         cfg.flush_to_zero_mode = shader_ftz_mode(shader);
      }

      if (shader->info.vs.secondary_enable) {
         shader->spds.var =
            panvk_pool_alloc_desc(&dev->mempools.rw, SHADER_PROGRAM);
         if (!panvk_priv_mem_check_alloc(shader->spds.var))
            return panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);

         panvk_priv_mem_write_desc(shader->spds.var, 0, SHADER_PROGRAM, cfg) {
            unsigned work_count = shader->info.vs.secondary_work_reg_count;

            cfg.stage = pan_shader_stage(&shader->info);
            cfg.vertex_warp_limit = MALI_WARP_LIMIT_FULL;
            cfg.register_allocation = pan_register_allocation(work_count);
            cfg.binary = panvk_shader_variant_get_dev_addr(shader) +
                         shader->info.vs.secondary_offset;
            cfg.preload.r48_r63 = (shader->info.vs.secondary_preload >> 48);
            cfg.flush_to_zero_mode = shader_ftz_mode(shader);
         }
      }
#endif
   }
#endif

   return VK_SUCCESS;
}

static void
panvk_shader_variant_destroy(struct panvk_shader_variant *shader)
{
   free((void *)shader->asm_str);
   ralloc_free((void *)shader->nir_str);

   panvk_pool_free_mem(&shader->code_mem);

#if PAN_ARCH < 9
   panvk_pool_free_mem(&shader->rsd);
   panvk_pool_free_mem(&shader->desc_info.others.map);
#else
   if (shader->info.stage != MESA_SHADER_VERTEX) {
      panvk_pool_free_mem(&shader->spd);
   } else {
#if PAN_ARCH >= 12
      panvk_pool_free_mem(&shader->spds.all_points);
      panvk_pool_free_mem(&shader->spds.all_triangles);
#else
      panvk_pool_free_mem(&shader->spds.var);
      panvk_pool_free_mem(&shader->spds.pos_points);
      panvk_pool_free_mem(&shader->spds.pos_triangles);
#endif
   }
#endif

   if (shader->own_bin)
      free((void *)shader->bin_ptr);
}

static void
panvk_shader_destroy(struct vk_device *vk_dev, struct vk_shader *vk_shader,
                     const VkAllocationCallbacks *pAllocator)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   panvk_shader_foreach_variant(shader, variant) {
      panvk_shader_variant_destroy(variant);
   }

   /* 应用几何着色器的多边形模式变体归它所有，用同一个分配器分配 */
   for (unsigned m = 0; m < ARRAY_SIZE(shader->polygon_mode_variants); m++) {
      if (shader->polygon_mode_variants[m] != NULL) {
         panvk_shader_destroy(vk_dev, &shader->polygon_mode_variants[m]->vk,
                              pAllocator);
      }
   }

   /* 直通几何着色器的键信息 */
   free(shader->xfb_info);

   vk_shader_free(vk_dev, pAllocator, &shader->vk);
}

static const struct vk_shader_ops panvk_shader_ops;

/* 上传一个着色器的各变体，连同挂在它上面的多边形模式变体。 */
static VkResult
upload_shader_variants(struct panvk_device *dev, struct panvk_shader *shader,
                       const VkAllocationCallbacks *pAllocator)
{
   panvk_shader_foreach_variant(shader, variant) {
      VkResult result = panvk_shader_upload(dev, variant, pAllocator);
      if (result != VK_SUCCESS)
         return result;
   }

   for (unsigned m = 0; m < PANVK_POLYGON_MODE_APP_GS_VARIANTS; m++) {
      if (shader->polygon_mode_variants[m] == NULL)
         continue;

      VkResult result = upload_shader_variants(
         dev, shader->polygon_mode_variants[m], pAllocator);
      if (result != VK_SUCCESS)
         return result;
   }

   return VK_SUCCESS;
}

static VkResult
panvk_compile_shader(struct panvk_device *dev,
                     struct vk_shader_compile_info *info,
                     const struct vk_graphics_pipeline_state *state,
                     const uint32_t *noperspective_varyings,
                     const bool *fs_reads_primitive_id,
                     const struct panvk_bary_fs_info *bary_fs,
                     const void *internal_gs_key,
                     const struct vk_features *enabled_features,
                     bool polygon_mode_may_be_non_fill,
                     enum panvk_internal_gs internal_gs,
                     uint64_t mediump_vary16,
                     const VkAllocationCallbacks *pAllocator,
                     struct vk_shader **shader_out)
{
   struct panvk_shader *shader;
   VkResult result = compile_shader_variants_kind(
      dev, info, state, noperspective_varyings, fs_reads_primitive_id, bary_fs,
      internal_gs_key, enabled_features, polygon_mode_may_be_non_fill,
      internal_gs, mediump_vary16, pAllocator, &shader);
   if (result != VK_SUCCESS)
      return result;

   result = upload_shader_variants(dev, shader, pAllocator);
   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return result;
   }

   *shader_out = &shader->vk;

   return result;
}

VkResult
panvk_per_arch(create_shader_from_binary)(struct panvk_device *dev,
                                          const struct pan_shader_info *info,
                                          struct pan_compute_dim local_size,
                                          const void *bin_ptr, size_t bin_size,
                                          struct panvk_shader **shader_out)
{
   struct panvk_shader *shader;
   VkResult result;

   size_t size =
      sizeof(struct panvk_shader) + sizeof(struct panvk_shader_variant) *
                                       panvk_shader_num_variants(info->stage);
   shader = vk_shader_zalloc(&dev->vk, &panvk_shader_ops, info->stage,
                             &dev->vk.alloc, size);
   if (shader == NULL)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   assert(panvk_shader_num_variants(info->stage) == 1);

   struct panvk_shader_variant *variant = &shader->variants[0];
   variant->info = *info;
   variant->cs.local_size = local_size;
   variant->bin_ptr = bin_ptr;
   variant->bin_size = bin_size;
   variant->own_bin = false;
   variant->bin_hash = 0;
   variant->nir_str = NULL;
   variant->asm_str = NULL;

   /* 内部着色器（直通几何着色器、多边形模式几何着色器）也按二进制散列记速率：
   * 与应用的着色器走同一张表，命中率因此不受来源影响 */
   if (bin_size && dev->split.enabled)
      variant->bin_hash = XXH64(bin_ptr, bin_size, 0);

   result = panvk_shader_upload(dev, variant, &dev->vk.alloc);

   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, &dev->vk.alloc);
      return result;
   }

   *shader_out = shader;

   return result;
}

/* 16 位 mediump varying 的候选槽（gl_varying_slot 的位）。
 *
 * 只在这一批恰好是顶点段加片元段时不为 0：片元段读的就是这个顶点段的硬件变体（或
 * 经直通、多边形模式几何着色器搬运的软件变体）写的值，两段能约定同一组 16 位槽。
 * 批里有外壳、域或几何段时，片元段读的是域段或几何着色器 rast 段写的值，这两段
 * 按 32 位写 mediump 输出，所以不降。着色器对象与图形管线库分段编译时批里只有一段，
 * 也不降：另一段编译时不知道这一段按什么位宽读写。
 *
 * 候选取自顶点段的输出变量（pan_nir_mediump_vary16_vs_candidates）：片元段先编，
 * 编片元段时顶点段的 I/O 还没有降低。只在第 10 代起降（设计与 shaderFloat16 相同，
 * PAN_ARCH >= 10）。 */
static uint64_t
mediump_vary16_candidates(const struct vk_shader_compile_info *infos,
                          uint32_t shader_count)
{
#if PAN_ARCH >= 10
   const nir_shader *vs = NULL;
   bool has_fs = false;

   for (uint32_t s = 0; s < shader_count; s++) {
      switch (infos[s].stage) {
      case MESA_SHADER_VERTEX:
         vs = infos[s].nir;
         break;
      case MESA_SHADER_FRAGMENT:
         has_fs = true;
         break;
      default:
         return 0;
      }
   }

   if (vs == NULL || !has_fs)
      return 0;

   return pan_nir_mediump_vary16_vs_candidates(vs);
#else
   (void)infos;
   (void)shader_count;
   return 0;
#endif
}

static VkResult
compile_shaders(struct vk_device *vk_dev, uint32_t shader_count,
                struct vk_shader_compile_info *infos,
                const struct vk_graphics_pipeline_state *state,
                const struct vk_features *enabled_features,
                bool polygon_mode_may_be_non_fill,
                enum panvk_internal_gs internal_gs, const void *internal_gs_key,
                const VkAllocationCallbacks *pAllocator,
                struct vk_shader **shaders_out)
{
   struct panvk_device *dev = to_panvk_device(vk_dev);
   bool use_static_noperspective = false;
   uint32_t noperspective_varyings = 0;
   VkResult result;
   int32_t i;

   /* 域、间隔、绕向与点模式可以只在外壳着色器里声明（HLSL 的写法：执行模式写在
    * hull 着色器上）。编译期 poly 的降低按域着色器自己的 NIR 取这几项，取不到就按
    * "未指定"处理：gl_TessCoord 的 z 按非三角形算成 0，点模式不补 gl_PointSize。
    * 因此编译之前把外壳着色器的一份并进域着色器的 NIR：两个阶段、编译期与绘制期
    * 用同一份合并值（panvk_tess_merge_nir_info）。
    */
   struct nir_shader *tcs_nir = NULL, *tes_nir = NULL;
   for (uint32_t s = 0; s < shader_count; s++) {
      if (infos[s].stage == MESA_SHADER_TESS_CTRL)
         tcs_nir = infos[s].nir;
      else if (infos[s].stage == MESA_SHADER_TESS_EVAL)
         tes_nir = infos[s].nir;
   }

   if (tcs_nir != NULL && tes_nir != NULL)
      panvk_tess_merge_nir_info(tcs_nir, tes_nir);

   /* 细分之后的图元号：几何段在前一段是域段时读域段写的补丁号（poly_nir_lower_gs
    * 读 nir_shader_info::prev_stage）。Vulkan 运行时只给
    * vk_shader_compile_info::next_stage_mask，NIR 的这个字段保持 NONE，这里按
    * 同一批编译里的阶段补上；着色器对象与图形管线库把各段分开编时同一批里没有
    * 域段，字段保持 NONE，poly 不改写，生成的 NIR 与不接细分的编译相同。域段一侧
    * 的 info.next_stage 只取决于域段自己的 next_stage_mask，在
    * compile_shader_variants 的 TESS_EVAL 一支里置。
    */
   for (uint32_t s = 0; s < shader_count; s++) {
      if (infos[s].stage == MESA_SHADER_GEOMETRY) {
         for (uint32_t j = 0; j < shader_count; j++) {
            if (infos[j].stage == MESA_SHADER_TESS_EVAL) {
               infos[s].nir->info.prev_stage = MESA_SHADER_TESS_EVAL;
               break;
            }
         }
      }
   }

   /* 片元段读不读图元号（域段要不要写补丁号，见 compile_shader_variants 的
    * TESS_EVAL 一支）取编出的片元段变体的 info.fs.reads_primitive_id，与绘制时
    * 装 tiler 两位用的是同一个值。不能读编译之前的 NIR：spirv_to_nir 与 Vulkan
    * 运行时都不收集 info.inputs_read 与 info.system_values_read，panvk_lower_nir
    * 末尾才收集，这时读到的总是 0。片元段先编（下面倒序编译），编完之前与同一批
    * 里没有片元段时传 NULL。 */
   bool fs_reads_primitive_id = false;

   /* 16 位 mediump varying：片元段从候选槽里选出按 16 位读的槽，顶点段按片元段
    * 实际按 16 位读的槽写（取片元段编出的 info.varyings.input，与链接、绘制与
    * D3D12 着色器缓存的配对核对读的是同一张表）。候选槽不是显式 16 位的槽，所以
    * 表里 16 位的项与候选取交集，就是片元段这一次改成 16 位读的槽。 */
   const uint64_t vary16_candidates =
      mediump_vary16_candidates(infos, shader_count);
   uint64_t fs_vary16 = 0;

   /* 片元段读重心坐标与按顶点输入的槽（见 panvk_bary_route.h）。同一个
    * 理由：取编出的片元着色器上存的那一份，编完之前与同一批里没有片元段时用全
    * 缺省的一份（后面的阶段因此按没有这两项编）。 */
   struct panvk_bary_fs_info bary_fs = {0};

   /* Vulkan runtime passes us shaders in stage order, so the FS will always
    * be last if it exists. Iterate shaders in reverse order to ensure FS is
    * processed before VS. */
   for (i = shader_count - 1; i >= 0; i--) {
      uint32_t *noperspective_varyings_ptr =
         use_static_noperspective ? &noperspective_varyings : NULL;
      const bool *fs_reads_primitive_id_ptr =
         use_static_noperspective ? &fs_reads_primitive_id : NULL;
      const uint64_t mediump_vary16 =
         infos[i].stage == MESA_SHADER_FRAGMENT ? vary16_candidates
         : infos[i].stage == MESA_SHADER_VERTEX ? fs_vary16
                                                : 0;
      result = panvk_compile_shader(
         dev, &infos[i], state, noperspective_varyings_ptr,
         fs_reads_primitive_id_ptr,
         use_static_noperspective ? &bary_fs : NULL, internal_gs_key,
         enabled_features, polygon_mode_may_be_non_fill, internal_gs,
         mediump_vary16,
         pAllocator, &shaders_out[i]);

      if (result != VK_SUCCESS)
         goto err_cleanup;

      /* If we are linking VS and FS, we can use the static interpolation
       * qualifiers from the FS in the VS. */
      if (infos[i].nir->info.stage == MESA_SHADER_FRAGMENT) {
         struct panvk_shader *shader =
            container_of(shaders_out[i], struct panvk_shader, vk);
         const struct panvk_shader_variant *variant =
            panvk_shader_only_variant(shader);

         use_static_noperspective = true;
         noperspective_varyings = variant->info.varyings.noperspective;
         fs_reads_primitive_id = variant->info.fs.reads_primitive_id;

         if (vary16_candidates != 0) {
            fs_vary16 = panvk_io16_slots_from_varyings(
                           variant->info.varyings.input, PAN_MAX_VARYINGS)
                           .slots &
                        vary16_candidates;
         }

         /* 后面的阶段（几何、域、顶点）按同一份走几何链。 */
         bary_fs.reads_barycentric = shader->reads_barycentric;
         bary_fs.per_vertex_slots = shader->bary_per_vertex_slots;
         bary_fs.varying_mask = shader->bary_varying_mask;
      }

      /* Clean up NIR for the current shader */
      ralloc_free(infos[i].nir);
   }

   /* TODO: If we get multiple shaders here, we can perform part of the link
    * logic at compile time. */

   return VK_SUCCESS;

err_cleanup:
   /* Clean up all the shaders before this point */
   for (int32_t j = shader_count - 1; j > i; j--)
      panvk_shader_destroy(&dev->vk, shaders_out[j], pAllocator);

   /* Clean up all the NIR from this point */
   for (int32_t j = i; j >= 0; j--)
      ralloc_free(infos[j].nir);

   /* Memset the output array */
   memset(shaders_out, 0, shader_count * sizeof(*shaders_out));

   return result;
}

static simple_mtx_t compiler_mutex = SIMPLE_MTX_INITIALIZER;

void
panvk_per_arch(compiler_lock)(void)
{
   if (pan_will_dump_shaders(PAN_ARCH) || PANVK_DEBUG(NIR))
      simple_mtx_lock(&compiler_mutex);
}

void
panvk_per_arch(compiler_unlock)(void)
{
   if (pan_will_dump_shaders(PAN_ARCH) || PANVK_DEBUG(NIR))
      simple_mtx_unlock(&compiler_mutex);
}

static VkResult
panvk_compile_shaders(struct vk_device *vk_dev, uint32_t shader_count,
                      struct vk_shader_compile_info *infos,
                      const struct vk_graphics_pipeline_state *state,
                      const struct vk_features *enabled_features,
                      const VkAllocationCallbacks *pAllocator,
                      struct vk_shader **shaders_out)
{
   panvk_per_arch(compiler_lock)();

   /* 多边形模式可以是动态状态，编译时不知道，按可能非 FILL 编。 */
   VkResult result = compile_shaders(vk_dev, shader_count, infos, state,
                                     enabled_features, true,
                                     PANVK_INTERNAL_GS_NONE, NULL, pAllocator,
                                     shaders_out);

   panvk_per_arch(compiler_unlock)();

   return result;
}

/* 与 vk_device_shader_ops 的 compile 回调（panvk_compile_shaders）相同，另收
 * polygon_mode_may_be_non_fill（含义见 compile_shader_variants）。供多边形模式在
 * 编译之前已经定下的调用方使用：D3D12 的图形管线状态
 * （panvk_d3d12_gfx_shader.c）。 */
VkResult
panvk_per_arch(compile_shaders_polygon_mode)(
   struct vk_device *vk_dev, uint32_t shader_count,
   struct vk_shader_compile_info *infos,
   const struct vk_graphics_pipeline_state *state,
   const struct vk_features *enabled_features,
   bool polygon_mode_may_be_non_fill, const VkAllocationCallbacks *pAllocator,
   struct vk_shader **shaders_out)
{
   panvk_per_arch(compiler_lock)();

   VkResult result = compile_shaders(vk_dev, shader_count, infos, state,
                                     enabled_features,
                                     polygon_mode_may_be_non_fill,
                                     PANVK_INTERNAL_GS_NONE, NULL, pAllocator,
                                     shaders_out);

   panvk_per_arch(compiler_unlock)();

   return result;
}

/* 编译驱动内部生成的几何着色器（直通与多边形模式几何着色器，生成与缓存在
 * panvk_vX_internal_gs.c）。种类经 kind 传给编译入口，不按着色器的名字认：名字只用于
 * 调试输出，应用的着色器可以起同样的名字。其余与 compile 回调相同：按设备已启用的
 * 特性编，多边形模式按可能非 FILL。key 是设备级缓存的键（直通几何着色器来自
 * panvk_passthrough_gs.h，多边形模式为 NULL）：直通几何着色器按键里的重心坐标两项
 * 与片元段的输入掩码编出写重心坐标与副本的 rast 段。 */
VkResult
panvk_per_arch(compile_internal_gs)(
   struct panvk_device *dev, struct vk_shader_compile_info *info,
   const struct vk_graphics_pipeline_state *state, enum panvk_internal_gs kind,
   const void *key, struct vk_shader **shader_out)
{
   assert(info->stage == MESA_SHADER_GEOMETRY && kind != PANVK_INTERNAL_GS_NONE);

   panvk_per_arch(compiler_lock)();

   VkResult result = compile_shaders(&dev->vk, 1, info, state,
                                     &dev->vk.enabled_features, true, kind, key,
                                     &dev->vk.alloc, shader_out);

   panvk_per_arch(compiler_unlock)();

   return result;
}

/* 编译驱动生成的、已经预处理过的计算着色器 NIR（光追管线的单体着色器，见
 * panvk_vX_rt_pipeline.c）。
 *
 * 与 compile_shaders_polygon_mode 的写法相同：取编译器的锁，走同一个 compile_shaders
 * 入口，按设备已启用的特性编，多边形模式按可能非 FILL（对计算着色器不起作用）。
 * 三处不同：只有一个阶段、NIR 已经是计算阶段（不按 info->stage 取错）；没有图形
 * 管线状态，state 传 NULL；不经过 vk_pipeline_shader_stage_to_nir，NIR 由调用方
 * 生成并预处理。成功或失败都由 compile_shaders 释放 info->nir。 */
VkResult
panvk_per_arch(compile_generated_compute)(
   struct panvk_device *dev, struct vk_shader_compile_info *info,
   const VkAllocationCallbacks *pAllocator, struct vk_shader **shader_out)
{
   panvk_per_arch(compiler_lock)();

   VkResult result = compile_shaders(&dev->vk, 1, info, NULL,
                                     &dev->vk.enabled_features, true,
                                     PANVK_INTERNAL_GS_NONE, NULL, pAllocator,
                                     shader_out);

   panvk_per_arch(compiler_unlock)();

   return result;
}

static VkResult
shader_desc_info_deserialize(struct panvk_device *dev,
                             struct blob_reader *blob,
                             struct panvk_shader_variant *shader)
{
   shader->desc_info.used_set_mask = blob_read_uint32(blob);

#if PAN_ARCH < 9
   shader->desc_info.dyn_ubos.count = blob_read_uint32(blob);
   blob_copy_bytes(blob, shader->desc_info.dyn_ubos.map,
                   sizeof(*shader->desc_info.dyn_ubos.map) *
                      shader->desc_info.dyn_ubos.count);
   shader->desc_info.dyn_ssbos.count = blob_read_uint32(blob);
   blob_copy_bytes(blob, shader->desc_info.dyn_ssbos.map,
                   sizeof(*shader->desc_info.dyn_ssbos.map) *
                      shader->desc_info.dyn_ssbos.count);

   uint32_t others_count = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(shader->desc_info.others.count); i++) {
      shader->desc_info.others.count[i] = blob_read_uint32(blob);
      others_count += shader->desc_info.others.count[i];
   }

   if (others_count) {
      struct panvk_pool_alloc_info alloc_info = {
         .size = others_count * sizeof(uint32_t),
         .alignment = sizeof(uint32_t),
      };
      shader->desc_info.others.map =
         panvk_pool_alloc_mem(&dev->mempools.rw, alloc_info);
      if (!panvk_priv_mem_check_alloc(shader->desc_info.others.map))
         return panvk_error(shader, VK_ERROR_OUT_OF_DEVICE_MEMORY);

      panvk_priv_mem_write_array(shader->desc_info.others.map, 0, uint32_t,
                                 others_count, copy_table) {
         blob_copy_bytes(blob, copy_table, others_count * sizeof(*copy_table));
      }
   }
#else
   shader->desc_info.dyn_bufs.count = blob_read_uint32(blob);
   blob_copy_bytes(blob, shader->desc_info.dyn_bufs.map,
                   sizeof(*shader->desc_info.dyn_bufs.map) *
                      shader->desc_info.dyn_bufs.count);
   shader->desc_info.fs_varying_attr_desc_count = blob_read_uint32(blob);
#endif

   return VK_SUCCESS;
}

static VkResult
panvk_deserialize_shader_variant(struct vk_device *vk_dev,
                                 struct blob_reader *blob,
                                 const VkAllocationCallbacks *pAllocator,
                                 struct panvk_shader_variant *shader)
{
   struct panvk_device *device = to_panvk_device(vk_dev);
   struct pan_shader_info info;
   VkResult result;

   blob_copy_bytes(blob, &info, sizeof(info));
   if (blob->overrun)
      return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);

   shader->info = info;
   blob_copy_bytes(blob, &shader->fau, sizeof(shader->fau));

   switch (shader->info.stage) {
   case MESA_SHADER_COMPUTE:
   case MESA_SHADER_KERNEL:
      blob_copy_bytes(blob, &shader->cs.local_size,
                      sizeof(shader->cs.local_size));
      break;

   case MESA_SHADER_FRAGMENT:
      shader->fs.earlyzs_lut = pan_earlyzs_analyze(&shader->info, PAN_ARCH);
      blob_copy_bytes(blob, &shader->fs.input_attachment_read,
                      sizeof(shader->fs.input_attachment_read));
      blob_copy_bytes(blob, &shader->fs.flat_inputs,
                      sizeof(shader->fs.flat_inputs));
      break;

   default:
      break;
   }

   shader->bin_size = blob_read_uint32(blob);

   if (blob->overrun)
      return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);

   /* 空变体（没编的软件 VS、静态数量的 count）没有二进制 */
   shader->bin_ptr = NULL;
   if (shader->bin_size > 0) {
      shader->bin_ptr = malloc(shader->bin_size);
      if (shader->bin_ptr == NULL)
         return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   shader->own_bin = true;
   blob_copy_bytes(blob, (void *)shader->bin_ptr, shader->bin_size);

   /* 管线缓存命中时也要有二进制散列，否则读回同一着色器的速率表项对不上
    * 编译时记的那一项，同一个二进制会被当成两个 */
   shader->bin_hash = 0;
   if (shader->bin_size > 0 && device->split.enabled)
      shader->bin_hash = XXH64(shader->bin_ptr, shader->bin_size, 0);

   result = shader_desc_info_deserialize(device, blob, shader);

   if (result != VK_SUCCESS)
      return panvk_error(device, result);

   uint32_t nir_str_size = blob_read_uint32(blob);
   uint32_t asm_str_size = blob_read_uint32(blob);
   const char *nir_str = blob_read_bytes(blob, nir_str_size);
   const char *asm_str = blob_read_bytes(blob, asm_str_size);

   if (blob->overrun)
      return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);

   if (nir_str_size > 0) {
      shader->nir_str = ralloc_strndup(NULL, nir_str, nir_str_size);
      if (shader->nir_str == NULL)
         return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   if (asm_str_size > 0) {
      shader->asm_str = strndup(asm_str, asm_str_size);
      if (shader->asm_str == NULL)
         return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   result = panvk_shader_upload(device, shader, pAllocator);

   if (result != VK_SUCCESS)
      return result;

   return result;
}

/* 读回的二进制的编译环境与这台设备不同：写一行原因（对象是设备与阶段，字段是
 * 第一个不同的那一项与两边的取值）。每一项只在第一次写全文，之后在第 2、4、8……
 * 次各写一行计数。 */
static void
compile_env_reject_log(struct panvk_device *device, mesa_shader_stage stage,
                       int which, uint8_t bin_val, uint8_t dev_val)
{
   static unsigned counts[PANVK_SHADER_COMPILE_ENV_SIZE];
   const unsigned slot = (unsigned)which < ARRAY_SIZE(counts) ? (unsigned)which : 0;
   const unsigned n = p_atomic_inc_return(&counts[slot]);

   if (n == 1) {
      /* 阶段写编号：读回的阶段号未经校验，不能交给按名字查表的函数 */
      mesa_logw("panvk: shader binary rejected with "
                "VK_INCOMPATIBLE_SHADER_BINARY_EXT on device %p: stage %u, "
                "compile input %s is %u in the binary and %u on this device "
                "(the binary was compiled with other enabled features, another "
                "shader core configuration, another debug switch or other "
                "subgroupSupportedStages)",
                (void *)device, (unsigned)stage,
                panvk_shader_compile_env_byte_name(slot), bin_val, dev_val);
   } else if ((n & (n - 1)) == 0) {
      mesa_logw("panvk: shader binary rejected again for compile input %s, "
                "%u times so far",
                panvk_shader_compile_env_byte_name(slot), n);
   }
}

/* 读回应用几何着色器 parent 的一份多边形模式变体（格式见 panvk_shader_serialize）：
 * poly_gs_info 与 rast、主 GS 两段；其余字段照 compile_polygon_mode_gs_variant 从
 * parent 取，count 与 pre-GS 两段留空，绘制时取 parent 的。 */
static VkResult
deserialize_polygon_mode_variant(struct vk_device *vk_dev,
                                 struct blob_reader *blob,
                                 struct panvk_shader *parent,
                                 const VkAllocationCallbacks *pAllocator,
                                 struct panvk_shader **child_out)
{
   struct panvk_device *device = to_panvk_device(vk_dev);
   const size_t size =
      sizeof(struct panvk_shader) +
      sizeof(struct panvk_shader_variant) * PANVK_GS_VARIANTS;
   struct panvk_shader *child = vk_shader_zalloc(
      vk_dev, &panvk_shader_ops, MESA_SHADER_GEOMETRY, pAllocator, size);

   if (child == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   child->compile_env = parent->compile_env;
   child->clip_distance_array_size = parent->clip_distance_array_size;
   child->cull_distance_array_size = parent->cull_distance_array_size;
   child->is_polygon_mode = true;
   child->polygon_mode_parent = parent;
   panvk_shader_set_gs_variant_flags(child);

   blob_copy_bytes(blob, &child->gs_info, sizeof(child->gs_info));
   if (blob->overrun) {
      panvk_shader_destroy(vk_dev, &child->vk, pAllocator);
      return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
   }

   static const enum panvk_gs_variant own[] = {
      PANVK_GS_VARIANT_RAST,
      PANVK_GS_VARIANT_MAIN,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(own); i++) {
      VkResult result = panvk_deserialize_shader_variant(
         vk_dev, blob, pAllocator, &child->variants[own[i]]);

      if (result != VK_SUCCESS) {
         panvk_shader_destroy(vk_dev, &child->vk, pAllocator);
         return result;
      }
   }

   *child_out = child;
   return VK_SUCCESS;
}

static VkResult
panvk_deserialize_shader(struct vk_device *vk_dev, struct blob_reader *blob,
                         uint32_t binary_version,
                         const VkAllocationCallbacks *pAllocator,
                         struct vk_shader **shader_out)
{
   struct panvk_device *device = to_panvk_device(vk_dev);
   struct panvk_shader *shader;
   struct panvk_shader_compile_env bin_env, dev_env;
   uint8_t bin_val = 0, dev_val = 0;

   mesa_shader_stage stage = blob_read_uint8(blob);
   panvk_shader_compile_env_read(blob, &bin_env);
   if (blob->overrun)
      return vk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);

   /* 编译环境与这台设备不同的二进制不能用：varying 布局、变体个数、插入的
    * 指令或内联的核号都可能不同。按规范返回 VK_INCOMPATIBLE_SHADER_BINARY_EXT
    * （应用随后改用 SPIR-V 重新编译），不往下读 */
   panvk_shader_get_compile_env(to_panvk_physical_device(vk_dev->physical),
                                &vk_dev->enabled_features, &dev_env);
   const int diff =
      panvk_shader_compile_env_first_diff(&bin_env, &dev_env, &bin_val,
                                          &dev_val);
   if (diff >= 0) {
      compile_env_reject_log(device, stage, diff, bin_val, dev_val);
      return VK_INCOMPATIBLE_SHADER_BINARY_EXT;
   }

   size_t size =
      sizeof(struct panvk_shader) +
      sizeof(struct panvk_shader_variant) * panvk_shader_num_variants(stage);
   shader =
      vk_shader_zalloc(vk_dev, &panvk_shader_ops, stage, pAllocator, size);
   if (shader == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   /* 再次序列化时写回同一份编译环境 */
   shader->compile_env = bin_env;

   /* 网格着色器的输出槽布局（写法的说明见 panvk_shader_serialize）：
    * 写在阶段号与编译环境之后、各变体之前。槽大小为 0 的布局不是网格着色器写下的，
    * 这段二进制要么被截断，要么不是本驱动产出的，按不兼容拒绝。 */
   if (stage == MESA_SHADER_MESH) {
      panvk_mesh_layout_deserialize(blob, &shader->mesh_layout);

      /* 布局之后是裁剪与剔除距离个数，与几何着色器一支同序。 */
      shader->clip_distance_array_size = blob_read_uint8(blob);
      shader->cull_distance_array_size = blob_read_uint8(blob);

      /* 再之后是有无任务段一个字节（写法见 panvk_shader_serialize）。
       * 取值只许 0 与 1，其它取值说明这段二进制不是本驱动写下的。 */
      const uint8_t mesh_has_task = blob_read_uint8(blob);

      if (blob->overrun) {
         vk_shader_free(vk_dev, pAllocator, &shader->vk);
         return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }

      if (mesh_has_task > 1) {
         mesa_loge("panvk: mesh shader binary rejected with "
                   "VK_INCOMPATIBLE_SHADER_BINARY_EXT on device %p: stage %u, "
                   "the has-task flag is %u, only 0 and 1 are written",
                   (void *)device, (unsigned)stage, (unsigned)mesh_has_task);
         vk_shader_free(vk_dev, pAllocator, &shader->vk);
         return VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT;
      }

      shader->mesh_has_task = mesh_has_task != 0;

      if (shader->mesh_layout.slot_B == 0) {
         mesa_loge("panvk: mesh shader binary rejected with "
                   "VK_INCOMPATIBLE_SHADER_BINARY_EXT on device %p: stage %u, "
                   "the mesh output slot size is 0", (void *)device,
                   (unsigned)stage);
         vk_shader_free(vk_dev, pAllocator, &shader->vk);
         return VK_INCOMPATIBLE_SHADER_BINARY_EXT;
      }
   }

   /* 任务着色器的 payload 字节数，写在阶段号与编译环境之后。降低时已按
    * 上限拒绝更大的载荷，读回的值超过上限说明这段二进制被改过，或不是本驱动的
    * 版本写下的。 */
   if (stage == MESA_SHADER_TASK) {
      shader->task_payload_B = blob_read_uint32(blob);

      if (blob->overrun) {
         vk_shader_free(vk_dev, pAllocator, &shader->vk);
         return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }

      if (shader->task_payload_B > PANVK_TASK_PAYLOAD_MAX_B) {
         mesa_loge("panvk: task shader binary rejected with "
                   "VK_INCOMPATIBLE_SHADER_BINARY_EXT on device %p: stage %u, "
                   "the task payload is %u bytes, the limit is %u",
                   (void *)device, (unsigned)stage, shader->task_payload_B,
                   (unsigned)PANVK_TASK_PAYLOAD_MAX_B);
         vk_shader_free(vk_dev, pAllocator, &shader->vk);
         return VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT;
      }
   }

   /* 变体之前的 poly 拆段信息。随后是裁剪与剔除距离个数：
    * 片元着色器判距离的个数取自几何着色器，读回时不填就是 0，管线缓存命中后
    * 距离判断被整段跳过。 */
   if (stage == MESA_SHADER_GEOMETRY) {
      blob_copy_bytes(blob, &shader->gs_info, sizeof(shader->gs_info));
      shader->clip_distance_array_size = blob_read_uint8(blob);
      shader->cull_distance_array_size = blob_read_uint8(blob);
      if (blob->overrun) {
         vk_shader_free(vk_dev, pAllocator, &shader->vk);
         return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }
   }

   /* 顶点着色器的直通几何着色器键信息 */
   if (stage == MESA_SHADER_VERTEX) {
      blob_copy_bytes(blob, shader->xfb_stride, sizeof(shader->xfb_stride));
      shader->clip_distance_array_size = blob_read_uint8(blob);
      shader->cull_distance_array_size = blob_read_uint8(blob);
      shader->writes_memory = blob_read_uint8(blob) != 0;
      shader->uses_lane_ops = blob_read_uint8(blob) != 0;

      uint16_t xfb_output_count = blob_read_uint16(blob);

      if (blob->overrun) {
         panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
         return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }

      if (xfb_output_count) {
         size_t size = nir_xfb_info_size(xfb_output_count);

         shader->xfb_info = malloc(size);
         if (shader->xfb_info == NULL) {
            panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
            return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
         }

         blob_copy_bytes(blob, shader->xfb_info, size);
         if (blob->overrun) {
            panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
            return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
         }
      }
   }

   /* 细分的静态信息与外壳着色器的输出布局。域着色器另带裁剪与剔除距离
    * 个数、"写内存"一位与子组一位：读回的域着色器也要能建直通几何着色器的键、
    * 按副作用与子组运算选路，否则管道缓存命中后静默回退硬件路径。
    * 流输出信息与步长与顶点着色器同一读法。 */
   if (stage == MESA_SHADER_TESS_CTRL || stage == MESA_SHADER_TESS_EVAL) {
      panvk_tess_deserialize(blob, &shader->tess_info,
                             &shader->tess_layout);

      if (stage == MESA_SHADER_TESS_EVAL) {
         shader->clip_distance_array_size = blob_read_uint8(blob);
         shader->cull_distance_array_size = blob_read_uint8(blob);
         shader->writes_memory = blob_read_uint8(blob) != 0;
         shader->uses_lane_ops = blob_read_uint8(blob) != 0;

         blob_copy_bytes(blob, shader->xfb_stride, sizeof(shader->xfb_stride));

         uint16_t xfb_output_count = blob_read_uint16(blob);

         if (!blob->overrun && xfb_output_count) {
            size_t size = nir_xfb_info_size(xfb_output_count);

            shader->xfb_info = malloc(size);
            if (shader->xfb_info == NULL) {
               panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
               return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
            }

            blob_copy_bytes(blob, shader->xfb_info, size);
         }
      }

      if (blob->overrun) {
         panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
         return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }
   }

   /* 片元段读重心坐标与按顶点输入的槽，与序列化处的次序相同。 */
   if (stage == MESA_SHADER_FRAGMENT) {
      shader->reads_barycentric = blob_read_uint8(blob) != 0;
      shader->bary_per_vertex_slots = blob_read_uint64(blob);
      shader->bary_varying_mask = blob_read_uint64(blob);

      if (blob->overrun) {
         panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
         return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }
   }

   /* 读回的几何着色器同样要能打包四段的推常量 */
   panvk_shader_set_gs_variant_flags(shader);

   /* 读回的细分着色器同样要能打包两阶段的推常量 */
   panvk_shader_set_tess_variant_flags(shader);

   /* 读回的网格着色器两段同样要按图形 sysval 打包推常量 */
   panvk_shader_set_ms_variant_flags(shader);

   /* 读回的任务着色器同样要按图形 sysval 打包推常量 */
   panvk_shader_set_task_variant_flags(shader);

   panvk_shader_foreach_variant(shader, variant) {
      VkResult result =
         panvk_deserialize_shader_variant(vk_dev, blob, pAllocator, variant);

      if (result != VK_SUCCESS) {
         panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
         return result;
      }
   }

   /* 应用几何着色器的多边形模式变体：一个字节的有无掩码（第 m 位是
    * enum panvk_polygon_mode_app_gs_variant 的第 m 份），随后按位序各是一份变体：
    * 它的 poly_gs_info 与 rast、主 GS 两段（格式见 panvk_shader_serialize）。阶段号、
    * 编译环境、距离个数与 count、pre-GS 两段都是本着色器的，不重复存。 */
   if (stage == MESA_SHADER_GEOMETRY) {
      const uint8_t mask = blob_read_uint8(blob);

      if (blob->overrun ||
          (mask >> PANVK_POLYGON_MODE_APP_GS_VARIANTS) != 0) {
         panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
         return panvk_error(device, VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT);
      }

      u_foreach_bit(m, mask) {
         struct panvk_shader *child = NULL;
         VkResult result =
            deserialize_polygon_mode_variant(vk_dev, blob, shader, pAllocator,
                                             &child);

         if (result != VK_SUCCESS) {
            panvk_shader_destroy(vk_dev, &shader->vk, pAllocator);
            return result;
         }

         shader->polygon_mode_variants[m] = child;
      }
   }

   *shader_out = &shader->vk;

   return VK_SUCCESS;
}

static void
shader_desc_info_serialize(struct blob *blob,
                           const struct panvk_shader_variant *shader)
{
   blob_write_uint32(blob, shader->desc_info.used_set_mask);

#if PAN_ARCH < 9
   blob_write_uint32(blob, shader->desc_info.dyn_ubos.count);
   blob_write_bytes(blob, shader->desc_info.dyn_ubos.map,
                    sizeof(*shader->desc_info.dyn_ubos.map) *
                       shader->desc_info.dyn_ubos.count);
   blob_write_uint32(blob, shader->desc_info.dyn_ssbos.count);
   blob_write_bytes(blob, shader->desc_info.dyn_ssbos.map,
                    sizeof(*shader->desc_info.dyn_ssbos.map) *
                       shader->desc_info.dyn_ssbos.count);

   unsigned others_count = 0;
   for (unsigned i = 0; i < ARRAY_SIZE(shader->desc_info.others.count); i++) {
      blob_write_uint32(blob, shader->desc_info.others.count[i]);
      others_count += shader->desc_info.others.count[i];
   }

   /* No need to wrap this one in panvk_priv_mem_readback(), because the
    * GPU is not supposed to touch it. */
   blob_write_bytes(blob,
                    panvk_priv_mem_host_addr(shader->desc_info.others.map),
                    sizeof(uint32_t) * others_count);
#else
   blob_write_uint32(blob, shader->desc_info.dyn_bufs.count);
   blob_write_bytes(blob, shader->desc_info.dyn_bufs.map,
                    sizeof(*shader->desc_info.dyn_bufs.map) *
                       shader->desc_info.dyn_bufs.count);
   blob_write_uint32(blob, shader->desc_info.fs_varying_attr_desc_count);
#endif
}

static bool
panvk_shader_serialize_variant(struct vk_device *vk_dev,
                               const struct panvk_shader_variant *shader,
                               struct blob *blob)
{
   blob_write_bytes(blob, &shader->info, sizeof(shader->info));
   blob_write_bytes(blob, &shader->fau, sizeof(shader->fau));

   switch (shader->info.stage) {
   case MESA_SHADER_COMPUTE:
   case MESA_SHADER_KERNEL:
      blob_write_bytes(blob, &shader->cs.local_size,
                       sizeof(shader->cs.local_size));
      break;

   case MESA_SHADER_FRAGMENT:
      blob_write_bytes(blob, &shader->fs.input_attachment_read,
                       sizeof(shader->fs.input_attachment_read));
      blob_write_bytes(blob, &shader->fs.flat_inputs,
                       sizeof(shader->fs.flat_inputs));
      break;

   default:
      break;
   }

   blob_write_uint32(blob, shader->bin_size);
   blob_write_bytes(blob, shader->bin_ptr, shader->bin_size);
   shader_desc_info_serialize(blob, shader);

   /* Include the terminating NULL in the serialization */
   uint32_t nir_str_size = shader->nir_str ? strlen(shader->nir_str) + 1 : 0;
   uint32_t asm_str_size = shader->asm_str ? strlen(shader->asm_str) + 1 : 0;
   blob_write_uint32(blob, nir_str_size);
   blob_write_uint32(blob, asm_str_size);
   blob_write_bytes(blob, shader->nir_str, nir_str_size);
   blob_write_bytes(blob, shader->asm_str, asm_str_size);

   return !blob->out_of_memory;
}

static bool
panvk_shader_serialize(struct vk_device *vk_dev,
                       const struct vk_shader *vk_shader, struct blob *blob)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   blob_write_uint8(blob, vk_shader->stage);

   /* 编译环境紧跟阶段号：读回时先比对它，不同就不往下读。运行时只按
    * shaderBinaryUUID 判格式；已启用特性不在 UUID 里，靠这里的比对拒绝 */
   panvk_shader_compile_env_write(blob, &shader->compile_env);

   /* 网格着色器的输出槽布局，主段、光栅段与命令录制共用一份。读回的着色器
    * 也要按同一份布局取值，否则管线缓存命中后光栅段按全 0 的布局读槽。 */
   if (vk_shader->stage == MESA_SHADER_MESH) {
      panvk_mesh_layout_serialize(blob, &shader->mesh_layout);

      /* 裁剪与剔除距离个数，次序与几何着色器一支相同。片元着色器判距离的
       * 个数取自这里，读回后不填就是 0，管线缓存命中后距离判断被整段跳过。 */
      blob_write_uint8(blob, shader->clip_distance_array_size);
      blob_write_uint8(blob, shader->cull_distance_array_size);

      /* 有无任务段决定这一份网格着色器按哪种形状编（见
       * panvk_shader 的 mesh_has_task）。读回后按同一形状绑任务段与光栅段。 */
      blob_write_uint8(blob, shader->mesh_has_task);
   }

   /* 任务着色器的 payload 字节数，命令录制按它算任务记录的步长。读回后
    * 不填就是 0，管线缓存命中后任务记录的步长按错误的载荷算。 */
   if (vk_shader->stage == MESA_SHADER_TASK)
      blob_write_uint32(blob, shader->task_payload_B);

   /* poly 拆段的信息跟着着色器走，四段共用一份。随后写裁剪与
    * 剔除距离个数，读回的几何着色器才能给片元着色器填判距离的个数。 */
   if (vk_shader->stage == MESA_SHADER_GEOMETRY) {
      blob_write_bytes(blob, &shader->gs_info, sizeof(shader->gs_info));
      blob_write_uint8(blob, shader->clip_distance_array_size);
      blob_write_uint8(blob, shader->cull_distance_array_size);
   }

   /* 顶点着色器的直通几何着色器键信息。读回的顶点着色器也要
    * 能触发内部直通几何着色器，否则管道缓存命中后流输出不生效。 */
   if (vk_shader->stage == MESA_SHADER_VERTEX) {
      blob_write_bytes(blob, shader->xfb_stride, sizeof(shader->xfb_stride));
      blob_write_uint8(blob, shader->clip_distance_array_size);
      blob_write_uint8(blob, shader->cull_distance_array_size);
      /* 读回的顶点着色器也要能按"写内存"选路 */
      blob_write_uint8(blob, shader->writes_memory);
      /* 读回的顶点着色器也要能按子组运算选路 */
      blob_write_uint8(blob, shader->uses_lane_ops);

      uint16_t xfb_output_count =
         shader->xfb_info != NULL ? shader->xfb_info->output_count : 0;

      blob_write_uint16(blob, xfb_output_count);

      if (xfb_output_count) {
         blob_write_bytes(blob, shader->xfb_info,
                          nir_xfb_info_size(xfb_output_count));
      }
   }

   /* 细分的静态信息与外壳着色器的输出布局。读回的着色器也要
    * 能按域、间隔、绕向、点模式与输出补丁布局填 poly_tess_params，所以一起序列化。
    * 域着色器另写裁剪与剔除距离个数、"写内存"一位与子组一位，读回后同样要能建
    * 直通几何着色器的键、按副作用与子组运算选路。域着色器带
    * 流输出时也写流输出信息与步长（与顶点着色器同一写法），读回的域着色器才能绑直通几何着色器
    * 写流输出——少写时管道缓存命中后静默回退硬件路径，缓冲与查询什么都不写。
    */
   if (vk_shader->stage == MESA_SHADER_TESS_CTRL ||
       vk_shader->stage == MESA_SHADER_TESS_EVAL) {
      panvk_tess_serialize(blob, &shader->tess_info, &shader->tess_layout);

      if (vk_shader->stage == MESA_SHADER_TESS_EVAL) {
         blob_write_uint8(blob, shader->clip_distance_array_size);
         blob_write_uint8(blob, shader->cull_distance_array_size);
         blob_write_uint8(blob, shader->writes_memory);
         blob_write_uint8(blob, shader->uses_lane_ops);

         blob_write_bytes(blob, shader->xfb_stride, sizeof(shader->xfb_stride));

         uint16_t xfb_output_count =
            shader->xfb_info != NULL ? shader->xfb_info->output_count : 0;

         blob_write_uint16(blob, xfb_output_count);

         if (xfb_output_count) {
            blob_write_bytes(blob, shader->xfb_info,
                             nir_xfb_info_size(xfb_output_count));
         }
      }
   }

   /* 片元段读重心坐标与按顶点输入的槽。绘制时按它们选路（见
    * panvk_bary_route.h），管线缓存命中后不填就会退化成硬件顶点路径，
    * BaryCoordKHR 读到没有生产者写过的槽。放在各变体之前，与其它阶段的一段
    * 同处。 */
   if (vk_shader->stage == MESA_SHADER_FRAGMENT) {
      blob_write_uint8(blob, shader->reads_barycentric);
      blob_write_uint64(blob, shader->bary_per_vertex_slots);
      blob_write_uint64(blob, shader->bary_varying_mask);
   }

   panvk_shader_foreach_variant(shader, variant) {
      panvk_shader_serialize_variant(vk_dev, variant, blob);
   }

   /* 应用几何着色器的多边形模式变体：有无掩码，随后每份只写自己的 poly_gs_info
    * 与 rast、主 GS 两段；count 与 pre-GS 两段与本着色器的相同，不重复写（读法见
    * deserialize_polygon_mode_variant）。 */
   if (vk_shader->stage == MESA_SHADER_GEOMETRY) {
      uint8_t mask = 0;

      for (unsigned m = 0; m < PANVK_POLYGON_MODE_APP_GS_VARIANTS; m++) {
         if (shader->polygon_mode_variants[m] != NULL)
            mask |= BITFIELD_BIT(m);
      }

      blob_write_uint8(blob, mask);

      u_foreach_bit(m, mask) {
         const struct panvk_shader *child = shader->polygon_mode_variants[m];

         blob_write_bytes(blob, &child->gs_info, sizeof(child->gs_info));
         panvk_shader_serialize_variant(
            vk_dev, &child->variants[PANVK_GS_VARIANT_RAST], blob);
         panvk_shader_serialize_variant(
            vk_dev, &child->variants[PANVK_GS_VARIANT_MAIN], blob);
      }
   }

   return !blob->out_of_memory;
}

static VkResult
panvk_shader_get_executable_properties(
   UNUSED struct vk_device *device, const struct vk_shader *vk_shader,
   uint32_t *executable_count, VkPipelineExecutablePropertiesKHR *properties)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   VK_OUTARRAY_MAKE_TYPED(VkPipelineExecutablePropertiesKHR, out, properties,
                          executable_count);

   panvk_shader_foreach_variant(shader, variant) {
      /* Ignore absent variants but always add vertex on IDVS */
      if (variant->bin_size == 0 &&
          (variant->info.stage != MESA_SHADER_VERTEX || !variant->info.vs.idvs))
         continue;

      const char *variant_name = panvk_shader_variant_name(shader, variant);
      const char *stage_name = _mesa_shader_stage_to_string(shader->vk.stage);

      vk_outarray_append_typed(VkPipelineExecutablePropertiesKHR, &out, props)
      {
         props->stages = mesa_to_vk_shader_stage(shader->vk.stage);
         props->subgroupSize = pan_subgroup_size(PAN_ARCH);

         if (variant_name != NULL) {
            VK_PRINT_STR(props->name, "%s %s", variant_name, stage_name);
            VK_PRINT_STR(props->description, "%s %s shader", variant_name,
                         stage_name);
         } else {
            VK_COPY_STR(props->name, stage_name);
            VK_PRINT_STR(props->description, "%s shader", stage_name);
         }
      }

      if (shader->vk.stage == MESA_SHADER_VERTEX &&
          variant->info.stage == MESA_SHADER_VERTEX && variant->info.vs.idvs) {
         vk_outarray_append_typed(VkPipelineExecutablePropertiesKHR, &out,
                                  props)
         {
            props->stages = mesa_to_vk_shader_stage(shader->vk.stage);
            props->subgroupSize = pan_subgroup_size(PAN_ARCH);
            VK_COPY_STR(props->name, "varying");
            VK_COPY_STR(props->description, "varying shader");
         }
      }
   }

   return vk_outarray_status(&out);
}

static const struct panvk_shader_variant *
get_variant_from_executable_index(struct panvk_shader *shader,
                                  uint32_t executable_index)
{
   uint32_t i = 0;

   panvk_shader_foreach_variant(shader, variant) {
      /* Ignore absent variants but always add vertex on IDVS */
      if (variant->bin_size == 0 &&
          (variant->info.stage != MESA_SHADER_VERTEX || !variant->info.vs.idvs))
         continue;

      if (i == executable_index)
         return variant;

      i++;
   }

   return NULL;
}

static VkResult
panvk_shader_get_executable_statistics(
   UNUSED struct vk_device *device, const struct vk_shader *vk_shader,
   uint32_t executable_index, uint32_t *statistic_count,
   VkPipelineExecutableStatisticKHR *statistics)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   bool needs_vary = false;
   if (shader->vk.stage == MESA_SHADER_VERTEX) {
      /* 变体数加上 IDVS 硬件变体的 varying 段。 */
      assert(executable_index <
             panvk_shader_num_variants(shader->vk.stage) + 1);

      needs_vary = executable_index == 1;

      /* Readjust index to skip embedded varying variant */
      if (executable_index >= 1)
         executable_index--;
   }

   assert(executable_index < panvk_shader_num_variants(shader->vk.stage));
   const struct panvk_shader_variant *variant =
      get_variant_from_executable_index(shader, executable_index);
   assert(variant != NULL);

   VK_OUTARRAY_MAKE_TYPED(VkPipelineExecutableStatisticKHR, out, statistics,
                          statistic_count);

   const struct pan_stats *stats =
      needs_vary ? &variant->info.stats_idvs_varying : &variant->info.stats;

   vk_add_pan_stats(out, stats);
   return vk_outarray_status(&out);
}

static bool
write_ir_text(VkPipelineExecutableInternalRepresentationKHR *ir,
              const char *data)
{
   ir->isText = VK_TRUE;

   size_t data_len = strlen(data) + 1;

   if (ir->pData == NULL) {
      ir->dataSize = data_len;
      return true;
   }

   strncpy(ir->pData, data, ir->dataSize);
   if (ir->dataSize < data_len)
      return false;

   ir->dataSize = data_len;
   return true;
}

static VkResult
panvk_shader_get_executable_internal_representations(
   UNUSED struct vk_device *device, const struct vk_shader *vk_shader,
   uint32_t executable_index, uint32_t *internal_representation_count,
   VkPipelineExecutableInternalRepresentationKHR *internal_representations)
{
   struct panvk_shader *shader =
      container_of(vk_shader, struct panvk_shader, vk);

   VK_OUTARRAY_MAKE_TYPED(VkPipelineExecutableInternalRepresentationKHR, out,
                          internal_representations,
                          internal_representation_count);

   bool needs_vary = false;
   if (shader->vk.stage == MESA_SHADER_VERTEX) {
      /* 变体数加上 IDVS 硬件变体的 varying 段。 */
      assert(executable_index <
             panvk_shader_num_variants(shader->vk.stage) + 1);

      needs_vary = executable_index == 1;

      /* Readjust index to skip embedded varying variant */
      if (executable_index >= 1)
         executable_index--;
   }

   /* XXX: Varying shader assembly */
   if (needs_vary)
      return vk_outarray_status(&out);

   assert(executable_index < panvk_shader_num_variants(shader->vk.stage));
   const struct panvk_shader_variant *variant =
      get_variant_from_executable_index(shader, executable_index);
   assert(variant != NULL);

   bool incomplete_text = false;

   if (variant->nir_str != NULL) {
      vk_outarray_append_typed(VkPipelineExecutableInternalRepresentationKHR,
                               &out, ir)
      {
         VK_COPY_STR(ir->name, "NIR shader");
         VK_COPY_STR(ir->description,
                     "NIR shader before sending to the back-end compiler");
         if (!write_ir_text(ir, variant->nir_str))
            incomplete_text = true;
      }
   }

   if (variant->asm_str != NULL) {
      vk_outarray_append_typed(VkPipelineExecutableInternalRepresentationKHR,
                               &out, ir)
      {
         VK_COPY_STR(ir->name, "Assembly");
         VK_COPY_STR(ir->description, "Final Assembly");
         if (!write_ir_text(ir, variant->asm_str))
            incomplete_text = true;
      }
   }

   return incomplete_text ? VK_INCOMPLETE : vk_outarray_status(&out);
}

#if PAN_ARCH < 9
static mali_pixel_format
get_varying_format(mesa_shader_stage stage, gl_varying_slot loc,
                   enum pipe_format pfmt)
{
   switch (loc) {
   case VARYING_SLOT_PNTC:
   case VARYING_SLOT_PSIZ:
#if PAN_ARCH <= 6
      return (MALI_R16F << 12) | pan_get_default_swizzle(1);
#else
      return (MALI_R16F << 12) | MALI_RGB_COMPONENT_ORDER_R000;
#endif
   case VARYING_SLOT_POS:
#if PAN_ARCH <= 6
      return (MALI_SNAP_4 << 12) | pan_get_default_swizzle(4);
#else
      return (MALI_SNAP_4 << 12) | MALI_RGB_COMPONENT_ORDER_RGBA;
#endif
   default:
      assert(pfmt != PIPE_FORMAT_NONE);
      return GENX(pan_format_from_pipe_format)(pfmt)->hw;
   }
}

struct varyings_info {
   enum pipe_format fmts[VARYING_SLOT_MAX];
   BITSET_DECLARE(active, VARYING_SLOT_MAX);
};

static void
collect_varyings_info(const struct pan_shader_varying *varyings,
                      unsigned varying_count, struct varyings_info *info)
{
   for (unsigned i = 0; i < varying_count; i++) {
      gl_varying_slot loc = varyings[i].location;

      if (varyings[i].format == PIPE_FORMAT_NONE)
         continue;

      info->fmts[loc] = varyings[i].format;
      BITSET_SET(info->active, loc);
   }
}

static inline enum panvk_varying_buf_id
varying_buf_id(gl_varying_slot loc)
{
   switch (loc) {
   case VARYING_SLOT_POS:
      return PANVK_VARY_BUF_POSITION;
   case VARYING_SLOT_PSIZ:
      return PANVK_VARY_BUF_PSIZ;
   default:
      return PANVK_VARY_BUF_GENERAL;
   }
}

static mali_pixel_format
varying_format(gl_varying_slot loc, enum pipe_format pfmt)
{
   switch (loc) {
   case VARYING_SLOT_PNTC:
   case VARYING_SLOT_PSIZ:
#if PAN_ARCH <= 6
      return (MALI_R16F << 12) | pan_get_default_swizzle(1);
#else
      return (MALI_R16F << 12) | MALI_RGB_COMPONENT_ORDER_R000;
#endif
   case VARYING_SLOT_POS:
#if PAN_ARCH <= 6
      return (MALI_SNAP_4 << 12) | pan_get_default_swizzle(4);
#else
      return (MALI_SNAP_4 << 12) | MALI_RGB_COMPONENT_ORDER_RGBA;
#endif
   default:
      return GENX(pan_format_from_pipe_format)(pfmt)->hw;
   }
}

static VkResult
emit_varying_attrs(struct panvk_pool *desc_pool,
                   const struct pan_shader_varying *varyings,
                   unsigned varying_count, const struct varyings_info *info,
                   unsigned *buf_offsets, struct panvk_priv_mem *mem)
{
   if (!varying_count) {
      *mem = (struct panvk_priv_mem){0};
      return VK_SUCCESS;
   }

   *mem = panvk_pool_alloc_desc_array(desc_pool, varying_count, ATTRIBUTE);
   if (!panvk_priv_mem_check_alloc(*mem))
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   panvk_priv_mem_write_array(*mem, 0, struct mali_attribute_packed,
                              varying_count, attrs) {
      unsigned attr_idx = 0;

      for (unsigned i = 0; i < varying_count; i++) {
         pan_pack(&attrs[attr_idx++], ATTRIBUTE, cfg) {
            gl_varying_slot loc = varyings[i].location;
            enum pipe_format pfmt = varyings[i].format != PIPE_FORMAT_NONE
                                       ? info->fmts[loc]
                                       : PIPE_FORMAT_NONE;

            if (pfmt == PIPE_FORMAT_NONE) {
#if PAN_ARCH >= 7
               cfg.format =
                  (MALI_CONSTANT << 12) | MALI_RGB_COMPONENT_ORDER_0000;
#else
               cfg.format = (MALI_CONSTANT << 12) | PAN_V6_SWIZZLE(0, 0, 0, 0);
#endif
            } else {
               cfg.buffer_index = varying_buf_id(loc);
               cfg.offset = buf_offsets[loc];
               cfg.format = varying_format(loc, info->fmts[loc]);
            }
            cfg.offset_enable = false;
         }
      }
   }

   return VK_SUCCESS;
}

VkResult
panvk_per_arch(link_shaders)(struct panvk_pool *desc_pool,
                             const struct panvk_shader_variant *vs,
                             const struct panvk_shader_variant *fs,
                             struct panvk_shader_link *link)
{
   BITSET_DECLARE(active_attrs, VARYING_SLOT_MAX) = {0};
   unsigned buf_strides[PANVK_VARY_BUF_MAX] = {0};
   unsigned buf_offsets[VARYING_SLOT_MAX] = {0};
   struct varyings_info out_vars = {0};
   struct varyings_info in_vars = {0};
   unsigned loc;

   assert(vs);
   assert(vs->info.stage == MESA_SHADER_VERTEX);

   collect_varyings_info(vs->info.varyings.output,
                         vs->info.varyings.output_count, &out_vars);

   if (fs) {
      assert(fs->info.stage == MESA_SHADER_FRAGMENT);
      collect_varyings_info(fs->info.varyings.input,
                            fs->info.varyings.input_count, &in_vars);
   }

   BITSET_OR(active_attrs, in_vars.active, out_vars.active);

   /* Handle the position and point size buffers explicitly, as they are
    * passed through separate buffer pointers to the tiler job.
    */
   if (BITSET_TEST(out_vars.active, VARYING_SLOT_POS)) {
      buf_strides[PANVK_VARY_BUF_POSITION] = sizeof(float) * 4;
      BITSET_CLEAR(active_attrs, VARYING_SLOT_POS);
   }

   if (BITSET_TEST(out_vars.active, VARYING_SLOT_PSIZ)) {
      buf_strides[PANVK_VARY_BUF_PSIZ] = sizeof(uint16_t);
      BITSET_CLEAR(active_attrs, VARYING_SLOT_PSIZ);
   }

   /* varying 缓冲的固定槽。编译器把特殊槽排在一般槽之前，每个 16
    * 字节，槽号由 fixed_varying_mask 定（算式见 panvk_viewport_array.h）。这里按同一个
    * 槽号占位：固定槽各占 16 字节，一般 varying 从其后开始。
    *
    * 掩码按"两个阶段任一边有这个特殊槽"取，不按各阶段分别推导：片元着色器读了视口号
    * 而顶点着色器没写时，这个槽仍要占位，属性描述符按汇点发（读回 0，即 0 号视口），
    * 偏移不能因为单侧缺失就不排。
    *
    * PanVK 只把视口号放进固定槽（panvk_fixed_varying_mask），所以这里也只给视口号占位：
    * 其它特殊 varying（点坐标等）照旧排进一般 varying，槽号与改前相同。Bifrost 不报
    * multiViewport，两个阶段都不带视口号时这里的掩码是 0，整段不占位。
    */
   uint32_t fixed_mask = vs->info.varyings.fixed_varyings & VARYING_BIT_VIEWPORT;

   if (fs)
      fixed_mask |= fs->info.varyings.fixed_varyings & VARYING_BIT_VIEWPORT;

   unsigned fixed_bytes = 0;

   for (unsigned fixed_loc = 0; fixed_loc < VARYING_SLOT_VAR0; fixed_loc++) {
      if (!(fixed_mask & BITFIELD_BIT(fixed_loc)))
         continue;

      buf_offsets[fixed_loc] = fixed_bytes;
      fixed_bytes += PANVK_VARYING_SLOT_BYTES;
   }

   buf_strides[PANVK_VARY_BUF_GENERAL] = fixed_bytes;

   BITSET_FOREACH_SET(loc, active_attrs, VARYING_SLOT_MAX) {
      /* We expect the VS to write to all inputs read by the FS, and the
       * FS to read all inputs written by the VS. If that's not the
       * case, we keep PIPE_FORMAT_NONE to reflect the fact we should use a
       * sink attribute (writes are discarded, reads return zeros).
       */
      if (in_vars.fmts[loc] == PIPE_FORMAT_NONE ||
          out_vars.fmts[loc] == PIPE_FORMAT_NONE) {
         in_vars.fmts[loc] = PIPE_FORMAT_NONE;
         out_vars.fmts[loc] = PIPE_FORMAT_NONE;
         continue;
      }

      unsigned out_size = util_format_get_blocksize(out_vars.fmts[loc]);
      unsigned buf_idx = varying_buf_id(loc);

      /* Always trust the VS input format, so we can:
       * - discard components that are never read
       * - use float types for interpolated fragment shader inputs
       * - use fp16 for floats with mediump
       * - make sure components that are not written by the FS are set to zero
       */
      out_vars.fmts[loc] = in_vars.fmts[loc];

      /* Special buffers are handled explicitly before this loop, everything
       * else should be laid out in the general varying buffer.
       */
      assert(buf_idx == PANVK_VARY_BUF_GENERAL);

      /* 固定槽（视口号）的偏移已经在上面占好，不再往后排；
       * 一般 varying 接在固定槽之后。掩码为 0 时这里不会命中，排法与改前相同。
       */
      if (fixed_mask & BITFIELD_BIT(loc))
         continue;

      /* Keep things aligned a 32-bit component. */
      buf_offsets[loc] = buf_strides[buf_idx];
      buf_strides[buf_idx] += ALIGN_POT(out_size, 4);
   }

   VkResult result = emit_varying_attrs(
      desc_pool, vs->info.varyings.output, vs->info.varyings.output_count,
      &out_vars, buf_offsets, &link->vs.attribs);
   if (result != VK_SUCCESS)
      return result;

   if (fs) {
      result = emit_varying_attrs(desc_pool, fs->info.varyings.input,
                                  fs->info.varyings.input_count, &in_vars,
                                  buf_offsets, &link->fs.attribs);
      if (result != VK_SUCCESS)
         return result;
   }

   memcpy(link->buf_strides, buf_strides, sizeof(link->buf_strides));
   return VK_SUCCESS;
}
#endif

static const struct vk_shader_ops panvk_shader_ops = {
   .destroy = panvk_shader_destroy,
   .serialize = panvk_shader_serialize,
   .get_executable_properties = panvk_shader_get_executable_properties,
   .get_executable_statistics = panvk_shader_get_executable_statistics,
   .get_executable_internal_representations =
      panvk_shader_get_executable_internal_representations,
};

static void
panvk_cmd_bind_shader(struct panvk_cmd_buffer *cmd, const mesa_shader_stage stage,
                      struct panvk_shader *shader)
{
   switch (stage) {
   case MESA_SHADER_COMPUTE:
      if (cmd->state.compute.shader != shader) {
         cmd->state.compute.shader = shader;
         compute_state_set_dirty(cmd, CS);
         compute_state_set_dirty(cmd, PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_VERTEX:
      if (cmd->state.gfx.vs.shader != shader) {
         cmd->state.gfx.vs.shader = shader;
         gfx_state_set_dirty(cmd, VS);
         gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_FRAGMENT:
      if (cmd->state.gfx.fs.shader != shader) {
         cmd->state.gfx.fs.shader = shader;
         gfx_state_set_dirty(cmd, FS);
         gfx_state_set_dirty(cmd, FS_PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_GEOMETRY:
      /* 有几何着色器时，硬件顶点阶段跑 rast 段：VERTEX_SRT
       * 用 GS 那张共用资源表，SPD、FAU 取 rast 变体。所以顶点侧的脏位一起置。
       *
       * 元操作内部的图形管线没有几何阶段，运行时会按 NULL 绑定。本工作流报出
       * 几何能力之前，几何阶段根本不会传给绑定，这段是死路径。元操作期间不改
       * 应用的绑定，元操作的绘制按没有几何着色器走（见 cmd_draw 的 get_gs）。
       */
      if (cmd->state.gfx.vk_meta)
         break;

      if (cmd->state.gfx.gs.shader != shader) {
         cmd->state.gfx.gs.shader = shader;
         gfx_state_set_dirty(cmd, GS);
         gfx_state_set_dirty(cmd, VS);
         gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_TESS_CTRL:
      /* 外壳着色器编成计算程序，但它读图形 sysval（参数缓冲、统计、
       * 动态状态），资源表与推常量按自己一份存。它还是软件顶点着色器的下一阶段，
       * 换绑时顶点侧的驱动集、SPD 与推常量一起置脏，重新按新的下一阶段选路。
       *
       * 元操作内部的图形管线没有细分阶段，与几何阶段一样跳过。
       */
      if (cmd->state.gfx.vk_meta)
         break;

      if (cmd->state.gfx.tcs.shader != shader) {
         cmd->state.gfx.tcs.shader = shader;
         gfx_state_set_dirty(cmd, TCS);
         gfx_state_set_dirty(cmd, VS);
         gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_TESS_EVAL:
      /* 域着色器的硬件变体是 IDVS 的顶点着色器，软件变体走计算路径。
       * 两个变体的资源表共用一张，推常量各一份。换绑时同样把顶点侧置脏。
       */
      if (cmd->state.gfx.vk_meta)
         break;

      if (cmd->state.gfx.tes.shader != shader) {
         cmd->state.gfx.tes.shader = shader;
         gfx_state_set_dirty(cmd, TES);
         gfx_state_set_dirty(cmd, VS);
         gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
      }
      break;
   case MESA_SHADER_MESH:
      /* 网格着色器的硬件顶点阶段是驱动生成的光栅段，主段是计算作业。
       * 绑定时两段共用的资源表、主段的推常量与顶点侧寄存器都要重建，所以连同
       * 顶点与描述符状态的脏位一起置。
       *
       * 规范不允许网格与顶点、外壳、域、几何同时使用。绑定网格时这四段视为未绑：
       * 清掉指针，绘制准备不会取到旧的四段。
       *
       * 元操作内部的图形管线没有网格阶段，与几何、细分阶段一样跳过。
       */
      if (cmd->state.gfx.vk_meta)
         break;

      if (cmd->state.gfx.ms.shader != shader) {
         cmd->state.gfx.ms.shader = shader;

         /* 绑定了非空的网格着色器才清四段：运行时的管线绑定对每个未绑的受支持阶段
          * 都调一次本函数（顶点阶段与网格阶段同在一次调用里，顶点在前），解绑网格
          * 的那一次不能把同一次调用里刚绑好的顶点着色器清掉。网格与四段同时绑定
          * 是规范不允许的用法。
          */
         if (shader != NULL) {
            cmd->state.gfx.vs.shader = NULL;
            cmd->state.gfx.tcs.shader = NULL;
            cmd->state.gfx.tes.shader = NULL;
            cmd->state.gfx.gs.shader = NULL;
            gfx_state_set_dirty(cmd, VS);
            gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
            gfx_state_set_dirty(cmd, TCS);
            gfx_state_set_dirty(cmd, TES);
            gfx_state_set_dirty(cmd, GS);
         }

         gfx_state_set_dirty(cmd, MS);
         gfx_state_set_dirty(cmd, DESC_STATE);
      }
      break;
   case MESA_SHADER_TASK:
      /* 任务段编成一个计算变体，与网格段共用同一块 heap 与同一份图形
       * sysval。绑定时把指针存进网格那一组（绘制准备按两个指针决定走不走任务
       * 段），网格那一组的状态（资源表、推常量与顶点侧的寄存器）都要重建，所以
       * 置网格的脏位与描述符状态。
       *
       * 与网格阶段相反，这里不清网格着色器的指针：运行时的管线绑定按 vk_pipeline.c
       * 的 all_gfx_stages 逐段调用本函数，任务段排在网格段之前，这一次调用里清掉的
       * 只会是上一管线的网格指针；网格段那一支随后按新管线重设或清掉它，所以这里
       * 不需要清。管线没有任务段时运行时同样按 NULL 调一次本函数，那时存下 NULL。
       *
       * 元操作内部的图形管线没有任务阶段，与几何、细分、网格阶段一样跳过。
       */
      if (cmd->state.gfx.vk_meta)
         break;

      if (cmd->state.gfx.ms.task_shader != shader) {
         cmd->state.gfx.ms.task_shader = shader;
         gfx_state_set_dirty(cmd, MS);
         gfx_state_set_dirty(cmd, DESC_STATE);
         gfx_state_set_dirty(cmd, VS);
         gfx_state_set_dirty(cmd, VS_PUSH_UNIFORMS);
      }
      break;
   default:
      assert(!"Unsupported stage");
      break;
   }
}

static void
panvk_cmd_bind_shaders(struct vk_command_buffer *vk_cmd, uint32_t stage_count,
                       const mesa_shader_stage *stages,
                       struct vk_shader **const shaders)
{
   struct panvk_cmd_buffer *cmd =
      container_of(vk_cmd, struct panvk_cmd_buffer, vk);

   for (uint32_t i = 0; i < stage_count; i++) {
      struct panvk_shader *shader =
         container_of(shaders[i], struct panvk_shader, vk);

      panvk_cmd_bind_shader(cmd, stages[i], shader);
   }
}

const struct vk_device_shader_ops panvk_per_arch(device_shader_ops) = {
   .get_nir_options = panvk_get_nir_options,
   .get_spirv_options = panvk_get_spirv_options,
   .preprocess_nir = panvk_preprocess_nir,
   .hash_state = panvk_hash_state,
   .compile = panvk_compile_shaders,
   .deserialize = panvk_deserialize_shader,
   .cmd_set_dynamic_graphics_state = vk_cmd_set_dynamic_graphics_state,
   .cmd_bind_shaders = panvk_cmd_bind_shaders,
};

static void
panvk_internal_shader_destroy(struct vk_device *vk_dev,
                              struct vk_shader *vk_shader,
                              const VkAllocationCallbacks *pAllocator)
{
   struct panvk_device *dev = to_panvk_device(vk_dev);
   struct panvk_internal_shader *shader =
      container_of(vk_shader, struct panvk_internal_shader, vk);

   panvk_pool_free_mem(&shader->code_mem);

#if PAN_ARCH < 9
   panvk_pool_free_mem(&shader->rsd);
#else
   panvk_pool_free_mem(&shader->spd);
#endif

   vk_shader_free(&dev->vk, pAllocator, &shader->vk);
}

static const struct vk_shader_ops panvk_internal_shader_ops = {
   .destroy = panvk_internal_shader_destroy,
};

VkResult
panvk_per_arch(create_internal_shader)(
   struct panvk_device *dev, nir_shader *nir,
   struct pan_compile_inputs *compiler_inputs,
   struct panvk_internal_shader **shader_out)
{
   struct panvk_internal_shader *shader =
      vk_shader_zalloc(&dev->vk, &panvk_internal_shader_ops, nir->info.stage,
                       NULL, sizeof(*shader));
   if (shader == NULL)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result;
   struct util_dynarray binary;

   panvk_per_arch(compiler_lock)();

   util_dynarray_init(&binary, nir);
   pan_shader_compile(nir, compiler_inputs, &binary, &shader->info);

   panvk_per_arch(compiler_unlock)();

   unsigned bin_size = util_dynarray_num_elements(&binary, uint8_t);
   if (bin_size) {
      shader->code_mem = panvk_pool_upload_aligned(&dev->mempools.exec,
                                                   binary.data, bin_size, 128);
      if (!panvk_priv_mem_check_alloc(shader->code_mem)) {
         result = panvk_error(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY);
         goto err_free_shader;
      }
   }

   *shader_out = shader;
   return VK_SUCCESS;

err_free_shader:
   vk_shader_free(&dev->vk, NULL, &shader->vk);
   return result;
}

/* rk3588gpu-win：给 panvk_vX_shader_variants.c 用的上游 static 垫片（上游函数不去 static、
 * 不改名）。每个只转调同名上游函数；那边由别名宏把原名换成这里的 *_shim。 */
const nir_shader_compiler_options *
panvk_per_arch(shader_get_nir_options_shim)(
   struct vk_physical_device *vk_pdev, mesa_shader_stage stage,
   const struct vk_pipeline_robustness_state *rs)
{
   return panvk_get_nir_options(vk_pdev, stage, rs);
}

void
panvk_per_arch(shader_lower_nir_shim)(
   struct panvk_device *dev, nir_shader *nir, uint32_t set_layout_count,
   struct vk_descriptor_set_layout *const *set_layouts,
   const struct vk_pipeline_robustness_state *rs,
   const struct vk_graphics_pipeline_state *state,
   struct panvk_shader_desc_info *desc_info)
{
   panvk_lower_nir(dev, nir, set_layout_count, set_layouts, rs, state,
                   desc_info);
}

void
panvk_per_arch(shader_lower_nir_io_shim)(nir_shader *nir)
{
   panvk_lower_nir_io(nir);
}

VkResult
panvk_per_arch(shader_compile_nir_shim)(
   struct panvk_device *dev, nir_shader *nir,
   VkShaderCreateFlagsEXT shader_flags,
   const struct pan_compile_inputs *compile_input,
   const struct vk_graphics_pipeline_state *state,
   const uint32_t *noperspective_varyings,
   struct panvk_shader_variant *shader, bool sw_vs)
{
   return panvk_compile_nir(dev, nir, shader_flags, compile_input, state,
                            noperspective_varyings, shader, sw_vs);
}

void
panvk_per_arch(shader_destroy_shim)(struct vk_device *vk_dev,
                                    struct vk_shader *vk_shader,
                                    const VkAllocationCallbacks *pAllocator)
{
   panvk_shader_destroy(vk_dev, vk_shader, pAllocator);
}

const struct vk_shader_ops *
panvk_per_arch(shader_ops_shim)(void)
{
   return &panvk_shader_ops;
}
