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
 *
 * 文档：VK-CMD-SPV、VK-GTS-TESS、VK-GTS-MESH、VK-GTS-VSSE、VK-RAST-FILL、VK-RAST-CLIP、VK-RAST-VPORT
 */

/* panvk_vX_shader.c 里的变体编译（W3-9 第二期）：一个阶段的 NIR 降低并编出各变体
 * （compile_shader_variants_kind 与包装 compile_shader_variants）、几何着色器的分段与
 * 多边形模式变体、网格段的剖析与 sysval；多边形模式换法的 sysval 布局
 * （polygon_mode_gs_layout，从 panvk_vX_device.c 搬来）也在这里。上游 static 经
 * panvk_vX_shader.c 末尾的垫片调用。版权块照抄 panvk_vX_shader.c：搬来的
 * compile_shader_variants_kind 里有上游 panvk_compile_shader 的 switch 体。
 *
 * include 照抄 panvk_vX_shader.c（去掉 xxhash 一条，搬来的代码不用），最后一条是
 * panvk_shader_variants.h。 */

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
#include "panvk_shader_variants.h"

/* 上游 static 的垫片：搬来的代码照写原名，由这几个别名换成 panvk_vX_shader.c 末尾的
 * *_shim；上游函数不去 static、不改名。 */
#define panvk_get_nir_options panvk_per_arch(shader_get_nir_options_shim)
#define panvk_lower_nir panvk_per_arch(shader_lower_nir_shim)
#define panvk_lower_nir_io panvk_per_arch(shader_lower_nir_io_shim)
#define panvk_compile_nir panvk_per_arch(shader_compile_nir_shim)
#define panvk_shader_destroy panvk_per_arch(shader_destroy_shim)
#define panvk_shader_ops (*panvk_per_arch(shader_ops_shim)())

/* 片元着色器按视口号丢弃用的两个 sysval 在图形 sysval 里的位置。
 * 与 panvk_vX_shader.c 的视口数组 layout（viewport_array_layout）同一个来路（结构体的
 * offsetof），写的是同一处。
 */
#if PAN_ARCH >= 10
static const struct panvk_fs_viewport_scissor_layout fs_viewport_scissor_layout = {
   .sysval_base = SYSVALS_PUSH_CONST_BASE,
   .addr_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                     fs_viewport_scissor.addr),
   .count_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                      fs_viewport_scissor.count),
   .entry_stride = PANVK_FS_VIEWPORT_SCISSOR_ENTRY_SIZE,
};

/* 片元着色器按视口号判深度用的三个 sysval 在图形 sysval 里的位置。与上面的
 * layout 同一个来路（结构体的 offsetof），绘制准备写的是同一处。
 */
static const struct panvk_fs_viewport_depth_clamp_layout
   fs_viewport_depth_clamp_layout = {
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .addr_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                        fs_viewport_depth_clamp.addr),
      .count_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                         fs_viewport_depth_clamp.count),
      .mode_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                        fs_viewport_depth_clamp.clip_mode),
      .entry_stride = PANVK_FS_VIEWPORT_DEPTH_ENTRY_SIZE,
};

/* 片元着色器判裁剪与剔除距离用的个数 sysval 在图形 sysval 里的
 * 位置。与上面两个 layout 同一个来路（结构体的 offsetof），绘制准备写的是同一处。
 * 补剔除距离的个数。
 */
static const struct panvk_fs_clip_cull_layout fs_clip_cull_layout = {
   .sysval_base = SYSVALS_PUSH_CONST_BASE,
   .clip_count_offset =
      (uint32_t)offsetof(struct panvk_graphics_sysvals, fs_clip_cull.clip_count),
   .cull_count_offset =
      (uint32_t)offsetof(struct panvk_graphics_sysvals, fs_clip_cull.cull_count),
};

/* 片元着色器朝向开关的 sysval 在图形 sysval 里的位置。与上面
 * 三个 layout 同一个来路（结构体的 offsetof），绘制准备写的是同一处。
 */
static const struct panvk_fs_polygon_facing_layout fs_polygon_facing_layout = {
   .sysval_base = SYSVALS_PUSH_CONST_BASE,
   .facing_offset =
      (uint32_t)offsetof(struct panvk_graphics_sysvals, fs_polygon_mode.facing),
};
#endif

/* 网格与任务阶段取的 heap 地址：主段降低（panvk_nir_lower_mesh.h）、光栅段生成
 * （panvk_nir_mesh_rast.h）与任务主段降低（panvk_nir_lower_task.h）各收一个回调，
 * 这里把这一项接到图形 sysval 的 mesh 一组。本次绘制与当前批的其余参数由命令流写进
 * heap 起点的网格控制块，不从 sysval 取（见 panvk_mesh_plan.h）。
 */
static nir_def *
panvk_mesh_load_sysval(nir_builder *b, enum panvk_mesh_sysval sysval,
                       unsigned bit_size, UNUSED void *data)
{
   switch (sysval) {
   case PANVK_MESH_SYSVAL_HEAP_CELL:
      return load_sysval(b, graphics, bit_size, mesh.heap_cell);
   }

   UNREACHABLE("unknown mesh sysval");
   return NULL;
}

/* 网格主段与任务主段都编成计算变体，推常量按图形 sysval 打包（见变体的 is_mesh 与
 * is_task），计算 sysval 里的基础工作组号与工作组大小在图形 sysval 里没有对应字段。
 * 两者的派发固定把基础工作组号写成 0（组号由本批的起始组号加派发的工作组号还原），
 * 工作组大小取应用声明的值，两者都是编译期已知的：这里直接代成常数，两段因此只读
 * 图形 sysval。要在降低之后调：降低会新生成这两条读取。
 */
static bool
panvk_lower_compute_dispatch_sysvals(nir_builder *b, nir_intrinsic_instr *intr,
                                     UNUSED void *data)
{
   const unsigned bit_size = intr->def.bit_size;
   nir_def *val = NULL;

   /* nir_shader_intrinsics_pass 不替回调设插入点：常数要插在这条读取之前，不设时
    * 插入点是上一次留下的或无效的位置，插入即访问违例（读组号的着色器才走到
    * 这里，例如 gl_WorkGroupID 经系统值降低带出的基础工作组号）。 */
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_base_workgroup_id:
      val = nir_imm_zero(b, 3, bit_size);
      break;

   case nir_intrinsic_load_workgroup_size: {
      const uint16_t *wg = b->shader->info.workgroup_size;

      val = nir_imm_uvec3_intN(b, (unsigned)wg[0], (unsigned)wg[1],
                               (unsigned)wg[2], bit_size);
      break;
   }

   default:
      return false;
   }

   assert(val->num_components == intr->def.num_components);

   b->cursor = nir_after_instr(&intr->instr);
   nir_def_rewrite_uses(&intr->def, val);
   return true;
}

/* 没写视口号的网格着色器补写每图元的视口号 0。打开多视口时片元着色器按 varying
 * 缓冲的固定槽取视口号，槽里若是旧值就会取错裁剪框；顶点、域、几何着色器没写视口
 * 号时都补写 0（panvk_nir_init_viewport_index），网格按同一规则补。
 *
 * 网格没有"发射顶点"的指令，一个组会输出哪些图元到末尾才知道，所以在入口为全部可能
 * 的图元写下 0：本地调用号 0 写一遍，所有图元的值相同，末尾的工作组屏障保证可见。
 * 写的是每图元输出，光栅段按图元下标读，片元着色器按固定槽读。
 */
static bool
panvk_nir_init_mesh_viewport_index(nir_shader *nir)
{
   assert(nir->info.stage == MESA_SHADER_MESH);

   if (nir->info.outputs_written & VARYING_BIT_VIEWPORT)
      return false;

   const unsigned max_prims = nir->info.mesh.max_primitives_out;

   if (max_prims == 0)
      return false;

   nir_variable *var = nir_variable_create(
      nir, nir_var_shader_out, glsl_array_type(glsl_int_type(), max_prims, 0),
      "gl_ViewportIndex");
   var->data.location = VARYING_SLOT_VIEWPORT;
   var->data.per_primitive = true;
   var->data.interpolation = INTERP_MODE_FLAT;

   nir->info.outputs_written |= VARYING_BIT_VIEWPORT;
   nir->info.per_primitive_outputs |= VARYING_BIT_VIEWPORT;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);
   b.cursor = nir_before_block(nir_start_block(impl));

   nir_push_if(&b, nir_ball_iequal(&b, nir_load_local_invocation_id(&b),
                                   nir_imm_zero(&b, 3, 32)));
   nir_deref_instr *root = nir_build_deref_var(&b, var);
   for (unsigned p = 0; p < max_prims; p++) {
      nir_deref_instr *elem = nir_build_deref_array_imm(&b, root, p);

      nir_store_deref(&b, elem, nir_imm_int(&b, 0), 0x1);
   }
   nir_pop_if(&b, NULL);

   return true;
}

/* 网格段编译各步的耗时与开始时的 NIR 指令数。两段的编译在本文件的静态函数里完成，
 * 离线单测（panvk_mesh_compile_test）取不到中间结果，要逐步计时只能由这里记下。
 * 单测在编网格着色器之前把 panvk_per_arch(mesh_profile) 置真，编完读两个数组；不置时
 * 每一步只多一次判断，编译步骤、NIR 与二进制都不变。
 *
 * 每项记两个数：耗时（纳秒）与这一步开始时的 NIR 指令数。光栅段生成一步没有输入的
 * NIR，记它生成的条数。 */
enum panvk_mesh_profile_step {
   /* 主段降低：裁剪与剔除距离、描述符与推常量、I/O 与主段本身的降低 */
   PANVK_MESH_PROFILE_LOWER,
   /* 主段后端编译 */
   PANVK_MESH_PROFILE_MAIN_BACKEND,
   /* 光栅段生成 */
   PANVK_MESH_PROFILE_RAST_GEN,
   /* 光栅段预处理 */
   PANVK_MESH_PROFILE_RAST_PREPROCESS,
   /* 光栅段后端编译 */
   PANVK_MESH_PROFILE_RAST_BACKEND,
   PANVK_MESH_PROFILE_STEPS,
};

bool panvk_per_arch(mesh_profile) = false;
uint64_t panvk_per_arch(mesh_profile_ns)[PANVK_MESH_PROFILE_STEPS];
unsigned panvk_per_arch(mesh_profile_instrs)[PANVK_MESH_PROFILE_STEPS];

/* 逐步计时的当前位置：这一步的起点与这一步输入的 NIR 指令数。 */
struct mesh_profile {
   uint64_t start;
   unsigned instrs;
};

/* 一份 NIR 的指令数：各函数实现的各块相加。逐步计时用。 */
static unsigned
mesh_nir_instr_count(nir_shader *nir)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block)
            count++;
      }
   }

   return count;
}

/* 记下这一步，再把计时的起点与输入指令数移到这一步之后（下一步的输入是 next_nir）。
 * 生成类的一步没有输入的 NIR，调用方随后改写该项（见光栅段生成处）。 */
static void
mesh_profile_mark(enum panvk_mesh_profile_step step, struct mesh_profile *p,
                  nir_shader *next_nir)
{
   const uint64_t now = os_time_get_nano();

   panvk_per_arch(mesh_profile_ns)[step] = now - p->start;
   panvk_per_arch(mesh_profile_instrs)[step] = p->instrs;
   p->start = now;
   p->instrs = mesh_nir_instr_count(next_nir);
}

/* 多边形模式的换法读的图形 sysval 偏移，说明见 panvk_device.h。 */
void
panvk_per_arch(polygon_mode_gs_layout)(
   struct panvk_polygon_mode_gs_layout *layout)
{
#if PAN_ARCH >= 10
   /* 生成器读的图形 sysval 偏移：与绘制准备写的是同一处（结构体的 offsetof）。
    * v6/v7 没有这些字段也没有多边形模式选路（能力不报），layout 给全 0 让代码
    * 编得过，走不到这里。 */
   *layout = (struct panvk_polygon_mode_gs_layout){
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .cull_mode_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                             polygon_mode.cull_mode),
      .front_ccw_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                             polygon_mode.front_ccw),
      .viewport_addr_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                                 viewport_array.addr),
      .viewport_count_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                                  viewport_array.count),
      .viewport_scale_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                                  viewport.scale.x),
      .viewport_offset_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                                   viewport.offset.x),
      .viewport_entry_stride = PANVK_VIEWPORT_ARRAY_ENTRY_SIZE,
      .depth_bias_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                              polygon_mode_depth_bias.constant),
      .depth_ndc_min_offset = (uint32_t)offsetof(
         struct panvk_graphics_sysvals, polygon_mode_depth_bias.ndc_min),
      .swapped_flags_offset = (uint32_t)offsetof(
         struct panvk_graphics_sysvals, polygon_mode_restart.swapped_flags),
   };

   /* 生成器按 struct panvk_polygon_mode_depth_bias 的次序、每字 4 字节读这四个
    * 字，sysval 里的四个字段要排成同一次序。 */
   static_assert(offsetof(struct panvk_graphics_sysvals,
                          polygon_mode_depth_bias.slope) ==
                    offsetof(struct panvk_graphics_sysvals,
                             polygon_mode_depth_bias.constant) +
                       offsetof(struct panvk_polygon_mode_depth_bias, slope),
                 "depth bias sysval: slope");
   static_assert(offsetof(struct panvk_graphics_sysvals,
                          polygon_mode_depth_bias.clamp) ==
                    offsetof(struct panvk_graphics_sysvals,
                             polygon_mode_depth_bias.constant) +
                       offsetof(struct panvk_polygon_mode_depth_bias, clamp),
                 "depth bias sysval: clamp");
   static_assert(offsetof(struct panvk_graphics_sysvals,
                          polygon_mode_depth_bias.float_r) ==
                    offsetof(struct panvk_graphics_sysvals,
                             polygon_mode_depth_bias.constant) +
                       offsetof(struct panvk_polygon_mode_depth_bias, float_r),
                 "depth bias sysval: float_r");
#else
   *layout = (struct panvk_polygon_mode_gs_layout){0};
#endif
}

/* 把着色器的流输出信息与各缓冲的 dword 步长存到着色器对象上。没有应用的几何着色器
 * 时，驱动为流输出生成的直通几何着色器按这一份建键（见 csf/panvk_vX_cmd_gs.c）；NIR
 * 在编译框架返回后释放，软件变体还会把自己的 xfb_info 置空，所以要拷一份。
 *
 * 必须在 panvk_nir_lower_clip_cull_distance_to_vec4s 之后调用：那一步把剔除距离从
 * 合并数组搬回 CULL_DIST0/1，并把流输出表里剔除距离的位置一起改掉。在它之前拷，
 * 存下的表仍指向 CLIP_DIST 槽，捕获到的剔除距离是 0。
 *
 * 真正的字节步长在 xfb_info 里；nir->info.xfb_stride 在 panvk_lower_nir_io 之前
 * 还是 0。没有流输出信息时什么都不做。分配失败返回假。 */
static bool
panvk_shader_save_xfb_info(struct panvk_shader *shader, const nir_shader *nir)
{
   const nir_xfb_info *xfb = nir->xfb_info;

   if (xfb == NULL)
      return true;

   const size_t xfb_size = nir_xfb_info_size(xfb->output_count);

   shader->xfb_info = malloc(xfb_size);
   if (shader->xfb_info == NULL)
      return false;

   memcpy(shader->xfb_info, xfb, xfb_size);

   for (unsigned i = 0; i < MAX_XFB_BUFFERS; i++)
      shader->xfb_stride[i] = (uint16_t)(xfb->buffers[i].stride / 4);

   return true;
}

static_assert(ARRAY_SIZE(((struct panvk_shader *)NULL)->polygon_mode_variants) ==
                 PANVK_POLYGON_MODE_APP_GS_VARIANTS,
              "one polygon mode variant slot per enum panvk_polygon_mode_app_gs_variant");

/* 片元段在一般 varying 槽（VAR0～VAR31）读的槽。这就是
 * panvk_bary_assign_slots 的 prev_outputs 与 fs_inputs 两项：几何链的 varying 编号
 * 要求应用给前一个阶段写的槽与片元段读的槽相同，两侧都传这一份，槽分配才逐项
 * 相同。固定槽（视口号、裁剪与剔除距离的槽等）不在范围里；数组输入按它占的全部
 * 槽算。要在 panvk_bary_declare_inputs 之前调：声明会给片元段新增输入变量。 */
static uint64_t
fs_bary_varying_mask(const nir_shader *fs_const)
{
   nir_shader *fs = (nir_shader *)fs_const;
   uint64_t mask = 0;

   nir_foreach_shader_in_variable(var, fs) {
      if (var->data.location < VARYING_SLOT_VAR0 ||
          var->data.location > VARYING_SLOT_VAR31)
         continue;

      mask |= BITFIELD64_RANGE(var->data.location,
                               glsl_count_attribute_slots(var->type, false));
   }

   return mask;
}

/* 按片元段的三项分配 rast 段写槽用的槽表。两项都为缺省时不分配、返回
 * 真，调用方不传选项。槽不够时写一行原因并返回假：建着色器失败，原因写缺几个槽
 * 与应用的 varying 用掉的槽。 */
static bool
bary_slots_assign(const struct panvk_bary_fs_info *fs_info,
                  struct poly_bary_slots *slots, mesa_shader_stage stage,
                  const char *shader_name)
{
   unsigned missing = 0;

   if (!fs_info->reads_barycentric && fs_info->per_vertex_slots == 0)
      return true;

   if (panvk_bary_assign_slots(fs_info->varying_mask, fs_info->varying_mask,
                               fs_info->per_vertex_slots,
                               fs_info->reads_barycentric, slots, &missing))
      return true;

   /* 拒绝要写原因：缺几个槽、应用的 varying 用掉哪些槽（位掩码与个数）。 */
   mesa_loge("panvk: %s shader '%s' rejected: no general varying slot left for "
             "the barycentric inputs (%u slot(s) missing; the application's "
             "varyings use %u slot(s), mask 0x%" PRIx64 ", barycentric %d, "
             "per-vertex slots 0x%" PRIx64 ")",
             _mesa_shader_stage_to_string(stage),
             shader_name ? shader_name : "unnamed", missing,
             util_bitcount64(fs_info->varying_mask), fs_info->varying_mask,
             (int)fs_info->reads_barycentric, fs_info->per_vertex_slots);
   return false;
}

/* 几何着色器拆出的 rast 段的预处理。
 *
 * rast 从拆段前已跑过 pan_preprocess_nir 的几何着色器克隆而来：原着色器里超过
 * 256 字节的局部数组已经按当前架构的暂存区对齐（Valhall 按 vec4）降成
 * load_scratch/store_scratch 并记在 nir->scratch_size 里。poly 在此基础上以
 * 顶点阶段产出光栅化着色器，并新建了局部临时变量与循环。
 *
 * 不能对它再调整遍 pan_preprocess_nir：bifrost_preprocess_nir 里的
 * nir_lower_scratch_to_var 会把已经按 vec4 扩过的暂存区当成紧排字数组重新降回
 * 暂存区，在 Valhall 上再扩 4 倍。这里照 bifrost_preprocess_nir 跑除
 * nir_lower_scratch_to_var 之外的各遍：原有暂存区读写保持原样，poly 新建的
 * 局部变量仍然转 SSA 或追加在原 scratch_size 之后。 */
static void
panvk_preprocess_gs_rast_nir(nir_shader *nir, unsigned gpu_id)
{
   NIR_PASS(_, nir, nir_lower_halt_to_return);
   NIR_PASS(_, nir, nir_lower_returns);
   NIR_PASS(_, nir, nir_lower_vars_to_ssa);

   assert(nir->info.stage == MESA_SHADER_VERTEX);
   pan_nir_lower_vertex_id_zero_base(nir);
   if (pan_arch(gpu_id) <= 7)
      NIR_PASS(_, nir, pan_nir_lower_vertex_id);

   NIR_PASS(_, nir, nir_lower_global_vars_to_local);

   /* rk3588gpu-win：这里克隆的着色器已经排过暂存区，偏移是原着色器那次编译算好的
    * 常量，重排要用同一套口径（vec4），换成自然步长会让整块的大小与偏移对不上。
    * 自然步长只用在没有暂存区的着色器上，见 pan_scratch_layout.h */
   glsl_type_size_align_func vars_to_scratch_size_align_func =
      (pan_arch(gpu_id) >= 9) ? glsl_get_vec4_size_align_bytes
                              : glsl_get_natural_size_align_bytes;
   NIR_PASS(_, nir, nir_lower_vars_to_scratch, 256,
            vars_to_scratch_size_align_func, vars_to_scratch_size_align_func);
   NIR_PASS(_, nir, nir_lower_indirect_derefs_to_if_else_trees,
            nir_var_function_temp, ~0);

   NIR_PASS(_, nir, nir_split_var_copies);
   NIR_PASS(_, nir, nir_lower_var_copies);
   NIR_PASS(_, nir, nir_lower_vars_to_ssa);

   pan_optimize_nir(nir, gpu_id);

   NIR_PASS(_, nir, nir_lower_vars_to_ssa);
   NIR_PASS(_, nir, nir_remove_dead_variables, nir_var_function_temp, NULL);
}

/* 编几何着色器拆出的四段，结果写进 shader 的四个变体。segs 里为 NULL 的段不编
 * （静态数量时没有 count 段）。NIR 由调用方释放。 */
static VkResult
compile_gs_segments(struct panvk_device *dev, struct panvk_shader *shader,
                    const struct panvk_gs_nir *segs,
                    const struct panvk_shader_desc_info *desc_info,
                    const struct vk_shader_compile_info *info,
                    const struct pan_compile_inputs *inputs,
                    const struct vk_graphics_pipeline_state *state,
                    const uint32_t *noperspective_varyings)
{
   const struct {
      enum panvk_gs_variant which;
      nir_shader *nir;
   } segments[] = {
      {PANVK_GS_VARIANT_RAST, segs->rast},
      {PANVK_GS_VARIANT_MAIN, segs->main},
      {PANVK_GS_VARIANT_COUNT, segs->count},
      {PANVK_GS_VARIANT_PRE, segs->pre},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(segments); i++) {
      nir_shader *seg = segments[i].nir;

      if (seg == NULL)
         continue;

      struct panvk_shader_variant *variant =
         &shader->variants[segments[i].which];

      /* rast 是 poly 从已预处理的几何着色器克隆出的硬件 VS 段，编译前按顶点段
       * 补做预处理但不重复拆装已有的暂存区。其余三段沿用拆分前的 NIR。 */
      if (segments[i].which == PANVK_GS_VARIANT_RAST)
         panvk_preprocess_gs_rast_nir(seg, inputs->gpu_id);

      variant->info.stage = seg->info.stage;
      variant->desc_info = *desc_info;
      variant->own_bin = true;

      VkResult result =
         panvk_compile_nir(dev, seg, info->flags, inputs, state,
                           noperspective_varyings, variant, false);
      if (result != VK_SUCCESS)
         return result;
   }

   return VK_SUCCESS;
}

/* 编应用几何着色器 parent 的一份多边形模式变体（做法见 panvk_polygon_mode_gs.h 的
 * "应用几何着色器的多边形模式变体"），编好后挂在 parent->polygon_mode_variants[m]。
 *
 * nir 是 parent 拆段之前的一份克隆（描述符已降低），由调用方释放。变体只编 rast 与
 * 主 GS 两段：count 与 pre-GS 两段数的是换法之前的三角形，与 parent 的那两段相同，
 * 不另编、不另存，绘制时经 panvk_shader_gs_variant 取 parent 的（count 缓冲的布局
 * 因此也取 parent 的）。变体自己拆出的 count 与 pre-GS 丢掉。
 *
 * parent_count_layout 是 parent 拆段时 poly 数出的计数布局（panvk_gs_nir 的
 * count_layout）：带流输出时变体的 rast 按它读 parent 的 count 段写的计数缓冲。
 *
 * 换法并不进去或 poly 拆不开时不挂变体、返回 VK_SUCCESS，各写一行原因：绘制按
 * 填充画并写原因。编译失败时返回错误，parent 随之失败。 */
static VkResult
compile_polygon_mode_gs_variant(struct panvk_device *dev,
                                struct panvk_shader *parent,
                                enum panvk_polygon_mode_app_gs_variant m,
                                nir_shader *nir,
                                const struct panvk_shader_desc_info *desc_info,
                                const struct vk_shader_compile_info *info,
                                const struct pan_compile_inputs *inputs,
                                const struct vk_graphics_pipeline_state *state,
                                const uint32_t *noperspective_varyings,
                                const struct panvk_gs_lower_debug *parent_debug,
                                const struct poly_gs_count_layout *parent_count_layout,
                                const VkAllocationCallbacks *pAllocator)
{
   const size_t size =
      sizeof(struct panvk_shader) +
      sizeof(struct panvk_shader_variant) * PANVK_GS_VARIANTS;
   struct panvk_shader *child = vk_shader_zalloc(
      &dev->vk, &panvk_shader_ops, MESA_SHADER_GEOMETRY, pAllocator, size);

   if (child == NULL)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   child->compile_env = parent->compile_env;
   child->clip_distance_array_size = parent->clip_distance_array_size;
   child->cull_distance_array_size = parent->cull_distance_array_size;
   child->is_polygon_mode = true;
   child->polygon_mode_parent = parent;
   panvk_shader_set_gs_variant_flags(child);

   struct panvk_polygon_mode_gs_layout layout;

   panvk_per_arch(polygon_mode_gs_layout)(&layout);

   /* 线段列表的对照做法只用于不带流输出的几何着色器：带流输出时 poly 按每条线带
    * 的前 3 个顶点认三角形。 */
   const struct panvk_polygon_mode_app_gs_options opts = {
      .point_mode = m == PANVK_POLYGON_MODE_APP_GS_POINT,
      .line_list = m == PANVK_POLYGON_MODE_APP_GS_LINE &&
                   PANVK_DEBUG(POLYGON_MODE_LINE_LIST) && nir->xfb_info == NULL,
      .cull_distance_array_size = parent->cull_distance_array_size,
      .layout = &layout,
   };
   struct panvk_polygon_mode_app_gs_refusal refusal = {0};
   const struct panvk_gs_lower_debug lower_debug = {
      .xfb_trace = parent_debug->xfb_trace,
      .polygon_mode = &opts,
      .polygon_mode_refusal = &refusal,
      .count_layout = parent_count_layout,
   };
   struct panvk_gs_nir child_nir;
   const char *mode_name = opts.point_mode ? "POINT" : "LINE";
   const char *shader_name = nir->info.name ? nir->info.name : "unnamed";

   if (!panvk_nir_lower_gs_debug(nir, &child_nir, &lower_debug)) {
      if (refusal.reason != PANVK_PM_APP_GS_LOWER_OK) {
         mesa_logi("panvk: geometry shader '%s' gets no polygon mode %s "
                   "variant: the polygon mode lowering refused it, %s (output "
                   "slot %u, value %u); draws with polygon mode %s and this "
                   "shader are drawn filled",
                   shader_name, mode_name,
                   panvk_polygon_mode_app_gs_lower_str(refusal.reason),
                   refusal.slot, refusal.value, mode_name);
      } else {
         mesa_logi("panvk: geometry shader '%s' gets no polygon mode %s "
                   "variant: poly_nir_lower_gs failed on the lowered shader "
                   "(%u output vertices per invocation, %u invocations); draws "
                   "with polygon mode %s and this shader are drawn filled",
                   shader_name, mode_name, nir->info.gs.vertices_out,
                   nir->info.gs.invocations, mode_name);
      }
      ralloc_free(child_nir.count);
      ralloc_free(child_nir.rast);
      ralloc_free(child_nir.pre);
      panvk_shader_destroy(&dev->vk, &child->vk, pAllocator);
      return VK_SUCCESS;
   }

   child->gs_info = child_nir.info;
   child->gs_info.count_words = parent->gs_info.count_words;
   child->gs_info.prefix_sum = parent->gs_info.prefix_sum;

   const struct panvk_gs_nir segs = {
      .info = child->gs_info,
      .main = child_nir.main,
      .rast = child_nir.rast,
   };
   VkResult result = compile_gs_segments(dev, child, &segs, desc_info, info,
                                         inputs, state, noperspective_varyings);

   /* 变体自己拆出的 count 与 pre-GS 不用：数的是换出的线或点。 */
   ralloc_free(child_nir.count);
   ralloc_free(child_nir.rast);
   ralloc_free(child_nir.pre);

   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &child->vk, pAllocator);
      return result;
   }

   parent->polygon_mode_variants[m] = child;
   return VK_SUCCESS;
}

/* 把一个阶段的 NIR 降低并编出各变体的二进制，结果留在主机内存里，不上传到设备。
 * 驱动（panvk_compile_shader）与电脑上造着色器转储的工具（panvk_spv_to_pnir）共用
 * 这一个函数：从描述符降低到调用 pan_shader_compile 的每一步、每一步的先后都在
 * 这里，工具不另写一份。函数只读设备的 GPU 参数与已启用的特性，不碰设备内存。
 *
 * polygon_mode_may_be_non_fill 表示这次编出的着色器在绘制时多边形模式可能是
 * LINE 或 POINT。Vulkan 的编译回调与转储工具一律传真：多边形模式可以是动态
 * 状态，编译时不知道。D3D12 的填充模式在管线状态里是静态的，编译之前已经定下，
 * 由 D3D12 入口经 panvk_per_arch(compile_shaders_polygon_mode) 按管线状态传入。
 * 它只决定顶点段与域着色器为多边形模式多编的软件变体；固定槽的朝向 varying 与
 * 片元段的朝向降低仍只看 fillModeNonSolid 能力位，因为绘制时的 varying 布局按
 * 设备的能力位排。
 *
 * fs_reads_primitive_id 只对域着色器有用：同一批编译里已编出的片元段变体的
 * info.fs.reads_primitive_id（绘制时装 tiler 两位用的是同一个值），没有片元段时
 * 传 NULL。域着色器可能直接接片元段（next_stage_mask 含片元段或为 0）、且片元段
 * 读图元号或没有片元段时，硬件变体补一条写补丁号的输出（见 TESS_EVAL 一支）。
 *
 * internal_gs 是驱动内部生成的几何着色器的种类（enum panvk_internal_gs），只有
 * panvk_per_arch(compile_internal_gs) 传 NONE 以外的值；GEOMETRY 一支按它选拆段
 * 选项、决定编不编多边形模式变体。
 *
 * mediump_vary16 是 16 位 mediump varying 的槽掩码（gl_varying_slot 的位），只在
 * compile_shaders 把顶点段与片元段放在同一批里编时不为 0（取法见该函数）：片元段
 * 收到的是候选槽，在其中选出改按 16 位读的槽；顶点段收到的是片元段实际按 16 位读的
 * 槽，硬件与软件变体都改按 16 位写。其余阶段与其余调用方传 0，程序不变。 */
VkResult
compile_shader_variants_kind(
   struct panvk_device *dev, struct vk_shader_compile_info *info,
   const struct vk_graphics_pipeline_state *state,
   const uint32_t *noperspective_varyings,
   const bool *fs_reads_primitive_id,
   const struct panvk_bary_fs_info *bary_fs, const void *internal_gs_key,
   const struct vk_features *enabled_features,
   bool polygon_mode_may_be_non_fill, enum panvk_internal_gs internal_gs,
   uint64_t mediump_vary16, const VkAllocationCallbacks *pAllocator,
   struct panvk_shader **shader_out);

/* 顶点或域着色器用了结果取决于通道组成的子组运算、本阶段却不在
 * subgroupSupportedStages 里时，在计算上执行的路不可用（几何链只在 v10 且几何
 * 开关打开时存在），着色器仍然按硬件顶点着色编，结果没有保证。不拒绝编译：
 * D3D12 的 WaveOps 不能按阶段部分回答，拒绝会让只在顶点着色器里用一次波操作的
 * 应用整体失败。
 *
 * 写一行原因：对象是阶段与源码散列，字段是 subgroupSupportedStages 与架构。每个
 * 阶段只在第一次写全文，之后在第 2、4、8……次各写一行计数。 */
static void
lane_ops_compute_route_unavailable_log(const nir_shader *nir,
                                       VkShaderStageFlags supported_stages)
{
   static unsigned counts[2];
   const bool tes = nir->info.stage == MESA_SHADER_TESS_EVAL;
   const char *stage = tes ? "tess eval" : "vertex";
   const unsigned n = p_atomic_inc_return(&counts[tes ? 1 : 0]);

   if (n == 1) {
      char source_hash[BLAKE3_HEX_LEN];

      _mesa_blake3_format(source_hash, nir->info.source_blake3);
      mesa_logw("panvk: %s shader 0x%s uses subgroup operations whose result "
                "depends on the lane layout; the compute route is unavailable "
                "(subgroupSupportedStages=0x%x on v%u does not include the %s "
                "stage), compiled for the hardware vertex stage",
                stage, source_hash, (unsigned)supported_stages, PAN_ARCH,
                stage);
   } else if ((n & (n - 1)) == 0) {
      mesa_logw("panvk: %s shaders with lane dependent subgroup operations "
                "compiled for the hardware vertex stage again, %u times so far",
                stage, n);
   }
}

/* 编译时判这个顶点或域着色器的子组一项：降低前的 NIR 用了结果取决于通道组成的
 * 子组运算，并且物理设备报告的阶段位含本阶段时为真。阶段位不含时写一行原因、
 * 返回假。绘制时用同一组阶段位（cmd_gs_bind_passthrough），两处的结果一致。 */
static bool
lane_ops_gather(const struct panvk_physical_device *phys_dev, nir_shader *nir,
                VkShaderStageFlagBits stage_bit)
{
   if (!panvk_nir_uses_lane_dependent_subgroup_ops(nir))
      return false;

   const VkShaderStageFlags supported =
      phys_dev->vk.properties.subgroupSupportedStages;
   const bool stage_supported = (supported & stage_bit) != 0;

   if (!stage_supported)
      lane_ops_compute_route_unavailable_log(nir, supported);

   return panvk_vs_lane_ops_sw_variant_needed(stage_supported, true);
}

/* 应用的着色器（不是内部几何着色器），说明见 compile_shader_variants_kind。 */
VkResult
panvk_per_arch(compile_shader_variants)(
   struct panvk_device *dev, struct vk_shader_compile_info *info,
   const struct vk_graphics_pipeline_state *state,
   const uint32_t *noperspective_varyings,
   const bool *fs_reads_primitive_id,
   const struct vk_features *enabled_features,
   bool polygon_mode_may_be_non_fill,
   const VkAllocationCallbacks *pAllocator, struct panvk_shader **shader_out)
{
   /* 单个阶段的编译不知道另一段，mediump varying 保持 32 位。 */
   return compile_shader_variants_kind(
      dev, info, state, noperspective_varyings, fs_reads_primitive_id, NULL,
      NULL, enabled_features, polygon_mode_may_be_non_fill,
      PANVK_INTERNAL_GS_NONE, 0, pAllocator, shader_out);
}

/* compile_shader_variants_kind 的公共上下文：形参与前段里各阶段会用到的局部。 */
struct compile_variants_ctx {
   struct panvk_device *dev;
   struct vk_shader_compile_info *info;
   const struct vk_graphics_pipeline_state *state;
   const uint32_t *noperspective_varyings;
   const bool *fs_reads_primitive_id;
   const struct panvk_bary_fs_info *bary_fs;
   const void *internal_gs_key;
   const struct vk_features *enabled_features;
   bool polygon_mode_may_be_non_fill;
   enum panvk_internal_gs internal_gs;
   uint64_t mediump_vary16;
   const VkAllocationCallbacks *pAllocator;
   struct panvk_shader **shader_out;
   struct panvk_physical_device *phys_dev;
   bool bary_chain;
   struct panvk_shader *shader;
   bool clip_enabled;
   bool cull_enabled;
   uint32_t fixed_varying_mask;
   struct pan_compile_inputs inputs;
};

static VkResult
compile_variants_vs(const struct compile_variants_ctx *ctx)
{
   struct panvk_device *dev = ctx->dev;
   struct vk_shader_compile_info *info = ctx->info;
   const struct vk_graphics_pipeline_state *state = ctx->state;
   const uint32_t *noperspective_varyings = ctx->noperspective_varyings;
   const struct vk_features *enabled_features = ctx->enabled_features;
   bool polygon_mode_may_be_non_fill = ctx->polygon_mode_may_be_non_fill;
   uint64_t mediump_vary16 = ctx->mediump_vary16;
   const VkAllocationCallbacks *pAllocator = ctx->pAllocator;
   struct panvk_shader **shader_out = ctx->shader_out;
   struct panvk_physical_device *phys_dev = ctx->phys_dev;
   bool bary_chain = ctx->bary_chain;
   struct panvk_shader *shader = ctx->shader;
   uint32_t fixed_varying_mask = ctx->fixed_varying_mask;
   struct pan_compile_inputs inputs = ctx->inputs;
   VkResult result;

   /* vk_nir 已经把 clip/cull merge 到 CLIP_DIST 区域。
    * PanVK 先本地恢复 cull 的 CULL_DIST0 位置，再分别换成 vec4 槽：CLIP_DIST0/1
    * 装裁剪距离，CULL_DIST0/1 装剔除距离。不能直接再调上游 lowering，否则
    * cull-only 会被当成 clip。后面 varying 缓冲的固定槽布局与片元着色器的读法
    * （panvk_nir_lower_fs_clip_distances）都按这两组槽算。只声明了距离的
    * 程序才被改，其余程序一条指令不变。软件变体与硬件变体共用这一份 NIR。
    */
   NIR_PASS(_, info->nir, panvk_nir_lower_clip_cull_distance_to_vec4s);

   /* 流输出信息在两种距离换到各自的槽之后存：直通几何着色器按这一份去读
    * 顶点输出缓冲，表里剔除距离的位置要与软件变体写的槽相同。 */
   if (!panvk_shader_save_xfb_info(shader, info->nir)) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   /* 剔除距离已经在独立的 CULL_DIST0/1 vec4 槽里，原值照写；这一步
    * 另把"距离 ≥ 0 ? 1 : 0"的插值量写进两个单独的槽（PANVK_CULL_INSIDE_SLOT0/1）。
    * 没有剔除距离的程序一条指令不变。剔除距离的丢弃在片元端做（见下面
    * FRAGMENT 一支的说明）。 */
   NIR_PASS(_, info->nir, panvk_nir_lower_vs_cull_distances);

   /* 顶点阶段写内存（存储缓冲、原子、图像写）时要多编一份软件
    * 变体。v10 的硬件顶点着色会为无效索引投机执行，副作用因此会多跑；绘制时改
    * 绑一个不带流输出的直通几何着色器，派发链的第一步就是这个软件变体（见
    * csf/panvk_vX_cmd_gs.c 的 cmd_gs_bind_passthrough）。
    *
    * 只看能力位与 writes_memory，不看别的阶段的标志：能力没报时应用打不开它，
    * 这条路径整段不生效，变体个数、硬件变体的二进制与命令流都与加这套机制之前
    * 相同。
    *
    * 多编软件变体的条件是下面的 vs_compute；vs_sidefx 只留给 v10 及以上多视图
    * 降低前的断言（写内存的着色器不满足 nir_can_lower_multiview），v6、v7 不读。
    */
   UNUSED const bool vs_sidefx = panvk_vs_sidefx_sw_variant_needed(
      enabled_features != NULL &&
         enabled_features->vertexPipelineStoresAndAtomics,
      shader->writes_memory);

   /* 用了结果取决于通道组成的子组运算时同样多编软件变体，绘制时走同一条路
    * （panvk_vs_sidefx.h）。没有这类运算的着色器 uses_lane_ops 为假，这一项
    * 与 vs_sidefx 相同，变体个数与二进制不变。 */
   const bool vs_compute = panvk_vs_compute_route_needed(
      enabled_features != NULL &&
         enabled_features->vertexPipelineStoresAndAtomics,
      shader->writes_memory,
      (phys_dev->vk.properties.subgroupSupportedStages &
       VK_SHADER_STAGE_VERTEX_BIT) != 0,
      shader->uses_lane_ops);

   const enum panvk_vs_variant last_variant = PANVK_VS_VARIANT_SW;
   for (enum panvk_vs_variant v = 0; v <= last_variant; v++) {
      /* 只有下一阶段含几何着色器，或顶点着色器自己带流
       * 输出信息（要走直通几何着色器）时才编软件变体。硬件变体总是要编，
       * 没有片段着色器时也用它。
       *
       * 下一阶段是外壳着色器时也编：外壳着色的输入是软件
       * 顶点着色器写进顶点输出缓冲的控制点。
       *
       * 应用打开 fillModeNonSolid 时也编。多边形模式是
       * 动态状态，绘制时才把多边形模式几何着色器绑上，绑上后派发链第一步
       * 就是软件顶点着色器；管线编译时不知道应用会不会把 polygonMode 设成
       * LINE/POINT，只按能力位编。不打开能力时不编，变体个数与改前相同
       * （这个变体的二进制不进任何绘制，硬件变体与命令流都不变）。调用方
       * 确知多边形模式恒为 FILL 时（D3D12 的实心管线状态，
       * polygon_mode_may_be_non_fill 为假）同样不编。
       *
       * 顶点着色器写内存时也编，理由见上面 vs_sidefx；用了
       * 结果取决于通道组成的子组运算时也编，理由见 panvk_vs_sidefx.h。
       *
       * 应用打开 geometryShader 时也编：邻接拓扑的绘制绑内部直通几何着色器，
       * 派发链第一步是软件顶点着色器；拓扑是动态状态，管线编译时不知道，只按
       * 能力位编（邻接拓扑只在打开这项能力时可用）。
       *
       * 判据是公共头里的纯函数 panvk_vs_sw_variant_needed，与绘制时绑不绑
       * 直通几何着色器的判据同一个算式（panvk_tess.h），离线单测按各标志的
       * 全组合核对。
       */
      if (v == PANVK_VS_VARIANT_SW &&
          !panvk_vs_sw_variant_needed(
             info->next_stage_mask, info->nir->xfb_info != NULL,
             enabled_features && enabled_features->fillModeNonSolid &&
                polygon_mode_may_be_non_fill,
             vs_compute,
             enabled_features && enabled_features->geometryShader) &&
          !bary_chain)
         continue;

      struct panvk_shader_variant *variant = &shader->variants[v];
      const bool sw_vs = v == PANVK_VS_VARIANT_SW;

      /* 每个变体各用一份 NIR：最后一个是软件变体时直接用原始 NIR；
       * 它被跳过时，前面的变体都克隆原始 NIR，原始 NIR 不再使用。
       */
      const bool clone_nir = (v != last_variant);
      nir_shader *nir =
         clone_nir ? nir_shader_clone(NULL, info->nir) : info->nir;

      variant->info.stage = info->stage;

#if PAN_ARCH >= 10
      /* 只有硬件变体做按视图的循环。软件变体只在几何链里执行，多视图渲染里的
       * 几何链每个视图发一遍（见 panvk_view_index.h），它的函数体保持一份：
       * 每个视图、每个顶点各执行一次，输出照单视图的布局写进顶点输出缓冲。 */
      if (panvk_vs_variant_loops_views(inputs.view_mask, sw_vs)) {
         nir_lower_multiview_options options = {
            .view_mask = inputs.view_mask,
            .allowed_per_view_outputs = ~0
         };

         /* The only case where this should fail is with memory/image
          * writes, which we don't support in vertex shaders
          *
          * 应用打开 vertexPipelineStoresAndAtomics 之后，写内存的顶点着色器是
          * 多视图渲染通道里合法的一组。上游的这条断言对它不成立
          * （nir_can_lower_multiview 对写内存的着色器返回假）。这种着色器的
          * 绘制走软件变体，硬件变体不被执行，只用它的输出位与 varying 表；
          * 多视图降低照做，两种渲染里取到的是同一组信息。其余情形保持上游
          * 断言。
          */
         if (!vs_sidefx)
            assert(nir_can_lower_multiview(nir, options));
         /* 先降 return。函数的末块以 return 结尾时，多视图降低把函数体插回按
          * 视图的循环里会触发 nir_control_flow.c 的 stitch_blocks 断言（调试
          * 构建），发布构建里静默删掉循环的增量与回边，按视图的重复因此丢失。
          * nir_lower_returns 删掉末块的 return，循环因此完整保留。返回值不用：
          * 只关心降低后的形状，下一步的 NIR_PASS 仍会校验。 */
         (void)nir_lower_returns(nir);
         NIR_PASS(_, nir, nir_lower_multiview, options);

         /* Pull output writes out of the loop and give them constant
          * offsets for pan_lower_store_components
          */
         NIR_PASS(_, nir, nir_lower_io_vars_to_temporaries,
                  nir_shader_get_entrypoint(nir), nir_var_shader_out);
      }
#endif

      panvk_lower_nir(dev, nir, info->set_layout_count,
                      info->set_layouts, info->robustness,
                      state, &variant->desc_info);

      /* We need the driver_location to match the vertex attribute
       * location, so we can use the attribute layout described by
       * vk_vertex_input_state where there are holes in the attribute
       * locations.
       */
      nir_foreach_shader_in_variable(var, nir) {
         /* 位置按设备报的 maxVertexInputAttributes（MAX_VS_ATTRIBS）判，
          * 不按 OpenGL 的 VERT_ATTRIB_GENERIC15：换算见 panvk_shader.h 的
          * panvk_vs_input_attrib。 */
         assert(panvk_vs_input_location_valid(var->data.location));
         var->data.driver_location =
            panvk_vs_input_attrib(var->data.location);
      }

      /* 视口号占 varying 缓冲的固定槽 0（见
       * panvk_viewport_array.h）。没写视口号的顶点着色器等于是"所有图元都在视口
       * 0"，要在槽里真写 0：片元着色器按这个槽里的号取裁剪框，槽里是缓冲里的旧值
       * 时就会取错视口。不打开 multiViewport 时掩码是 0，这里不写，程序的输出与
       * 二进制都与改前相同。
       *
       * 要排在下面分配驱动位置与降 I/O 之前：这条输出要分到驱动位置，才算进
       * varyings.output 与 varying 缓冲的槽数。
       */
      if (fixed_varying_mask & VARYING_BIT_VIEWPORT)
         (void)panvk_nir_init_viewport_index(nir);

      nir_assign_io_var_locations(nir, nir_var_shader_out);
      panvk_lower_nir_io(nir);

      /* 片元段按 16 位读的 mediump varying 槽，两个变体都改按 16 位写。软件变体
       * 也降：它与硬件变体共用一个 varying 布局，直通与多边形模式几何着色器按
       * 硬件变体的输出表（panvk_io16_slots_from_varyings）把这些槽当 16 位搬，
       * 软件变体写进顶点输出缓冲的必须是同一组 16 位值（写之前按位放宽，见
       * panvk_io16.h）。上游只降硬件变体（"TODO: mediump IO with SW VS and
       * libpoly"），因为上游的直通路径不按 16 位槽搬。 */
      if (mediump_vary16 != 0)
         (void)pan_nir_lower_mediump_vary16_vs(nir, mediump_vary16);

      variant->own_bin = true;

      /* 软件变体按 VERTEX 阶段、非 IDVS 编，由 RUN_COMPUTE 派发 */
      inputs.no_idvs = sw_vs;

      result = panvk_compile_nir(dev, nir, info->flags, &inputs, state,
                                 noperspective_varyings, variant, sw_vs);

      /* If we cloned, it's our job to clean up */
      if (clone_nir)
         ralloc_free(nir);

      if (result != VK_SUCCESS) {
         panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
         return result;
      }
   }

   *shader_out = shader;
   return result;
}

/* 外壳着色器。poly 把它改成计算程序：逐顶点输出写进外壳
 * 输出缓冲（之后由细分器读），补丁常量与细分级别另写。派发时每个工作组处理一个
 * 补丁，工作组宽度就是输出补丁顶点数：poly 用工作组内的线程号当调用号
 * （poly_nir_lower_tcs 的 load_invocation_id），宽度不等于输出补丁顶点数时调用号
 * 就错位。
 */
static VkResult
compile_variants_tcs(const struct compile_variants_ctx *ctx)
{
   struct panvk_device *dev = ctx->dev;
   struct vk_shader_compile_info *info = ctx->info;
   const struct vk_graphics_pipeline_state *state = ctx->state;
   const uint32_t *noperspective_varyings = ctx->noperspective_varyings;
   const VkAllocationCallbacks *pAllocator = ctx->pAllocator;
   struct panvk_shader **shader_out = ctx->shader_out;
   struct panvk_shader *shader = ctx->shader;
   struct pan_compile_inputs inputs = ctx->inputs;
   VkResult result;

   struct panvk_shader_variant *variant =
      (struct panvk_shader_variant *)panvk_shader_only_variant(shader);

   nir_shader *nir = info->nir;

   /* 裁剪与剔除距离与顶点、几何阶段同一处降低：先把紧凑的
    * 标量数组换成 CLIP_DIST0/1 与 CULL_DIST0/1 的 vec4 槽。不降时 poly 把阶段
    * 改成计算之后，nir_is_arrayed_io 不再认计算阶段，nir_validate 的 compact
    * 检查（数组元素必须是标量）失败，进程中止。外壳的剔除距离只经外壳输出缓冲
    * 传给域着色器，插值量由域着色器写（见域着色器一支）。
    */
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(nir);

   /* 描述符与推常量在 poly 降低之前降一次（与几何着色器同一处次序）。I/O 降低
    * 也要在 poly 之前：poly 认的是 load_per_vertex_input 与
    * store_per_vertex_output 这类 I/O intrinsic。
    */
   panvk_lower_nir(dev, nir, info->set_layout_count, info->set_layouts,
                   info->robustness, state, &variant->desc_info);

   /* 静态信息与输出布局在 poly 降低之前存：poly 把逐顶点输出改成全局写之后，
    * 这几个值只剩着色器上这一份，绘制时填 poly_tess_params 用。
    * 要排在 panvk_lower_nir 之后：它末尾的 nir_shader_gather_info 才把
    * outputs_written 与 patch_outputs_written 算出来。
    */
   panvk_tess_info_fill(&shader->tess_info, &shader->tess_layout, nir);

   nir_assign_io_var_locations(nir, nir_var_shader_in);
   nir_assign_io_var_locations(nir, nir_var_shader_out);
   panvk_lower_nir_io(nir);

   /* 输入输出都在 poly 的缓冲里，poly 只按 32 位处理：16 位的先放宽（见
    * panvk_io16.h）。 */
   (void)panvk_nir_widen_io16(
      nir, panvk_io16_route_get(MESA_SHADER_TESS_CTRL, false));

   (void)poly_nir_lower_tcs(nir);

   /* 实例数超过派发网格的上限时网格折成 y、z 两维（见 src/poly/geometry.h 的
    * poly_wg_fold_y），最后一层多出来的工作组在这里挡掉。补丁号与写外壳输出
    * 缓冲用同一个算式，越界的补丁不写缓冲。 */
   poly_nir_guard_tcs_patches(nir);

   /* 改成计算程序。实例数不超过 65535 时派发网格按补丁数算工作组数，工作组宽度
    * 就是输出补丁顶点数，没有多出来的线程；超过时网格折成 y、z 两维，多出来的
    * 工作组已由上面那一步挡掉。workgroup_size 要在清 info 之前取，它与 info.tess
    * 在同一个联合体里。
    */
   panvk_nir_lower_poly_to_compute(
      nir, MAX2(1u, (unsigned)nir->info.tess.tcs_vertices_out));
   panvk_nir_lower_poly_intrinsics(nir);

   variant->own_bin = true;

   result = panvk_compile_nir(dev, nir, info->flags, &inputs, state,
                              noperspective_varyings, variant, false);
   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return result;
   }

   *shader_out = shader;
   return result;
}

/* 域着色器。两个变体：
 * - 硬件变体：poly_nir_lower_tes(nir, true) 把阶段改成 VERTEX，作 IDVS 的顶点
 *   着色器画细分器给的点。
 * - 软件变体：poly_nir_lower_tes(nir, false) 留在域阶段，再由
 *   poly_nir_lower_vs_before_gs 把输出写改成写顶点输出缓冲，最后改成 VERTEX 阶段
 *   按软件顶点着色器编（非 IDVS，由 RUN_COMPUTE 派发）。下一阶段有几何着色器、
 *   域着色器自己带流输出信息、或域着色器写内存时才编。
 */
static VkResult
compile_variants_tes(const struct compile_variants_ctx *ctx)
{
   struct panvk_device *dev = ctx->dev;
   struct vk_shader_compile_info *info = ctx->info;
   const struct vk_graphics_pipeline_state *state = ctx->state;
   const uint32_t *noperspective_varyings = ctx->noperspective_varyings;
   const bool *fs_reads_primitive_id = ctx->fs_reads_primitive_id;
   const struct vk_features *enabled_features = ctx->enabled_features;
   bool polygon_mode_may_be_non_fill = ctx->polygon_mode_may_be_non_fill;
   const VkAllocationCallbacks *pAllocator = ctx->pAllocator;
   struct panvk_shader **shader_out = ctx->shader_out;
   struct panvk_physical_device *phys_dev = ctx->phys_dev;
   bool bary_chain = ctx->bary_chain;
   struct panvk_shader *shader = ctx->shader;
   uint32_t fixed_varying_mask = ctx->fixed_varying_mask;
   struct pan_compile_inputs inputs = ctx->inputs;
   VkResult result;

   struct panvk_shader_desc_info desc_info = {0};
   nir_shader *nir = info->nir;

   /* 裁剪与剔除距离个数与顶点着色器一样先存一份，直通几何
    * 着色器按它建键（见 csf/panvk_vX_cmd_gs.c）。不存时键里恒为 0，域着色器写
    * gl_ClipDistance/gl_CullDistance 时裁剪会被静默跳过。 */
   shader->clip_distance_array_size = nir->info.clip_distance_array_size;
   shader->cull_distance_array_size = nir->info.cull_distance_array_size;

   /* 域着色器写内存时要改走计算路径，绘制时按这一位选路，做法与顶点着色器
    * 相同（见上面 VERTEX 一支的说明）：在 poly 降低之前收集一次，只在应用打开
    * vertexPipelineStoresAndAtomics 时保存。能力没报时这一位保持假，变体个数
    * 与编译路径与改前相同。
    */
   if (enabled_features != NULL &&
       enabled_features->vertexPipelineStoresAndAtomics) {
      nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
      shader->writes_memory = nir->info.writes_memory;
   }

   /* 子组运算的判断与顶点着色器相同，同样在 poly 降低之前。 */
   shader->uses_lane_ops = lane_ops_gather(
      phys_dev, nir, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT);

   /* 裁剪与剔除距离与顶点、几何阶段同一处降低：先把紧凑的
    * 标量数组换成 CLIP_DIST0/1 与 CULL_DIST0/1 的 vec4 槽。不降时 poly 把阶段
    * 改成顶点（硬件变体）或计算（软件变体）之后，nir_is_arrayed_io 不再认这两个
    * 阶段，nir_validate 的 compact 检查（数组元素必须是标量）失败，进程中止。
    *
    * 域着色器是细分管线里最后一个写 varying 的阶段，剔除距离的插值量由它写：
    * 片元着色器读 PANVK_CULL_INSIDE_SLOT0/1 判剔除。外壳着色器不写这一份，它
    * 的剔除距离只经外壳输出缓冲传给域着色器。
    */
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(nir);

   /* 域着色器带流输出时也存一份流输出信息与步长，做法与
    * 顶点着色器相同（见上面 VERTEX 一支），同样排在两种距离换到各自的槽之后。
    * 少这一份时 cmd_gs_bind_passthrough 把它当成没有流输出，直通几何着色器绑
    * 不上：绘制走纯细分的硬件路径，流输出缓冲与流输出查询什么都不写（板上
    * tess-xfb 的现象）。软件变体的 NIR 仍会在这里之后的编译里清掉自己的
    * xfb_info，捕获由直通几何着色器负责，两份不冲突。 */
   if (!panvk_shader_save_xfb_info(shader, nir)) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   (void)panvk_nir_lower_vs_cull_distances(nir);

   /* 描述符与推常量两个变体共用，在 poly 降低之前降一次。I/O 降低同样在 poly
    * 之前，理由同外壳着色器。 */
   panvk_lower_nir(dev, nir, info->set_layout_count, info->set_layouts,
                   info->robustness, state, &desc_info);

   /* 静态信息在 poly 降低之前存（poly_nir_lower_tes 会清 info.tess），排在
    * panvk_lower_nir 之后理由同外壳着色器。 */
   panvk_tess_info_fill(&shader->tess_info, &shader->tess_layout, nir);

   /* 没写视口号的域着色器在视口号的固定槽里补写 0，理由与顶点着色器相同（见
    * 上面 VERTEX 一支）：细分管线没有几何着色器时，写 varying 的是域着色器的
    * 硬件变体，顶点着色器补的 0 到不了 varying 缓冲。两个变体共用这一份 NIR，
    * 软件变体的输出经内部几何着色器原样移动。要排在分配驱动位置、降 I/O 与
    * poly 降低之前。 */
   if (fixed_varying_mask & VARYING_BIT_VIEWPORT)
      (void)panvk_nir_init_viewport_index(nir);

   nir_assign_io_var_locations(nir, nir_var_shader_in);
   nir_assign_io_var_locations(nir, nir_var_shader_out);
   panvk_lower_nir_io(nir);

   /* 细分之后、没有几何段时，片元段读到的图元号由 tiler 按
    * primitive_index_override（csf/panvk_vX_cmd_draw.c：顶点着色器槽里的
    * 那份写 PRIMITIVE_ID 且片元段读它）从硬件变体写的图元号装入。域段可能
    * 直接接片元段（下一阶段含片元段，或着色器对象的 nextStage 为 0）、且片元
    * 段读图元号时补一条写补丁号的输出；同一批里没有片元段（着色器对象、图形
    * 管线库的前光栅化段、静态打开光栅化丢弃的管线）时不知道片元段读不读，按读
    * 处理：代价是每个域点多写一个 32 位输出。
    *
    * 下一阶段可能是几何段时（nextStage 含 GEOMETRY）编软件变体，poly 给它写
    * 补丁号交给几何段（下面按 next_stage_mask 置 info.next_stage），这里不再给
    * 软件变体补；着色器对象的 nextStage 可以同时含 GEOMETRY 与 FRAGMENT，
    * 绘制时不绑几何段就用硬件变体直接接片元段，补丁号只补进硬件变体（见下面
    * 的变体循环）。不接几何段时两个变体都补：软件变体（接内部几何着色器的
    * 那一路）的输出由内部几何着色器按 outputs_written 搬到 rast 段。
    *
    * 要在 I/O 降低之后：驱动位置取已有 store_output 占用的位置之后，降低之前
    * 数不到它们，取 0 会与 gl_Position 同槽，后端把两条并成一条四分量写，在
    * PRIMITIVE_ID 输出写的断言上中止。 */
   const bool tes_next_gs =
      (info->next_stage_mask & VK_SHADER_STAGE_GEOMETRY_BIT) != 0;

   /* 下一阶段可能是几何段时，poly 让软件变体在入口末尾写补丁号交给几何段
    * （poly_nir_lower_tes 读 info.next_stage，只在软件变体一支）。Vulkan 运行时
    * 只给 next_stage_mask，这里按它补上。 */
   if (tes_next_gs)
      nir->info.next_stage = MESA_SHADER_GEOMETRY;
   const bool tes_writes_primitive_id =
      ((info->next_stage_mask & VK_SHADER_STAGE_FRAGMENT_BIT) ||
       info->next_stage_mask == 0) &&
      (fs_reads_primitive_id == NULL || *fs_reads_primitive_id);
   if (tes_writes_primitive_id && !tes_next_gs)
      pan_nir_add_primitive_id_output(nir);

   /* 与顶点着色器同一判据：能力位与 writes_memory 都成立时为副作用多编一份
    * 软件变体；用了结果取决于通道组成的子组运算、且阶段位含域阶段时同样
    * 多编（panvk_vs_sidefx.h）。 */
   const bool tes_compute = panvk_vs_compute_route_needed(
      enabled_features != NULL &&
         enabled_features->vertexPipelineStoresAndAtomics,
      shader->writes_memory,
      (phys_dev->vk.properties.subgroupSupportedStages &
       VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT) != 0,
      shader->uses_lane_ops);

   for (enum panvk_vs_variant v = 0; v <= PANVK_TES_VARIANT_SW; v++) {
      /* 硬件变体总是要编；软件变体只在下一阶段有几何着色器、自己带流输出、
       * 应用打开 fillModeNonSolid 且调用方没有排除非 FILL 的多边形模式
       * （多边形模式沿细分接几何链跑），或写内存（有
       * 副作用的域着色器）时编。判据是公共头里的纯函数
       * panvk_tes_sw_variant_needed。
       *
       * 片元段读重心坐标或按顶点输入时也编（bary_chain）：绘制时
       * 细分链之后绑内部直通几何着色器，派发链第一步就是这个软件变体。 */
      if (v == PANVK_TES_VARIANT_SW &&
          !panvk_tes_sw_variant_needed(info->next_stage_mask,
                                       nir->xfb_info != NULL,
                                       enabled_features != NULL &&
                                          enabled_features->fillModeNonSolid &&
                                          polygon_mode_may_be_non_fill,
                                       tes_compute) &&
          !bary_chain)
         continue;

      struct panvk_shader_variant *variant = &shader->variants[v];
      const bool sw_tes = v == PANVK_TES_VARIANT_SW;

      /* 最后一个变体直接用原始 NIR；它被跳过时前面的变体都克隆。 */
      const bool clone_nir = (v != PANVK_TES_VARIANT_SW);
      nir_shader *seg = clone_nir ? nir_shader_clone(NULL, nir) : nir;

      /* 两个变体都从外壳输出缓冲读，软件变体还写顶点输出缓冲；poly 只按
       * 32 位处理这两处，16 位的先放宽。硬件变体的输出是硬件 varying，保持
       * 16 位（见 panvk_io16.h）。 */
      (void)panvk_nir_widen_io16(
         seg, panvk_io16_route_get(MESA_SHADER_TESS_EVAL, sw_tes));

      /* 可能接几何段也可能直接接片元段时，补丁号只补进硬件变体（理由见上面
       * 补丁号一段）。硬件变体是克隆出来的一份，不影响软件变体。 */
      if (!sw_tes && tes_writes_primitive_id && tes_next_gs)
         pan_nir_add_primitive_id_output(seg);

      (void)poly_nir_lower_tes(seg, !sw_tes);

      if (sw_tes) {
         /* 域阶段的每实例顶点数取 0，输出行号就是派发位置（全局调用号 x，即线程
          * x），所以要在阶段还是域着色器时降：poly 按 info.stage 选"顶点号当
          * 行号"还是"派发位置当行号"。
          */
         (void)poly_nir_lower_vs_before_gs(seg);
         seg->info.stage = MESA_SHADER_VERTEX;
         memset(&seg->info.vs, 0, sizeof(seg->info.vs));
      } else {
         /* 硬件变体是 poly 新建的 VERTEX 程序：补点大小写的类型，把剩下的
          * *_poly 内部指令降掉。软件变体的这一份由 panvk_compile_nir 里的
          * 软件顶点着色器路径降。
          */
         pan_nir_move_point_size_after_outputs(seg);
         panvk_nir_lower_poly_intrinsics(seg);
      }

      variant->desc_info = desc_info;
      variant->own_bin = true;

      /* 软件变体按 VERTEX 阶段、非 IDVS 编，由 RUN_COMPUTE 派发 */
      inputs.no_idvs = sw_tes;

      result = panvk_compile_nir(dev, seg, info->flags, &inputs, state,
                                 noperspective_varyings, variant, sw_tes);
      if (clone_nir)
         ralloc_free(seg);

      if (result != VK_SUCCESS) {
         panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
         return result;
      }
   }

   *shader_out = shader;
   return result;
}

static VkResult
compile_variants_fs(const struct compile_variants_ctx *ctx)
{
   struct panvk_device *dev = ctx->dev;
   struct vk_shader_compile_info *info = ctx->info;
   const struct vk_graphics_pipeline_state *state = ctx->state;
   const uint32_t *noperspective_varyings = ctx->noperspective_varyings;
   const struct vk_features *enabled_features = ctx->enabled_features;
   uint64_t mediump_vary16 = ctx->mediump_vary16;
   const VkAllocationCallbacks *pAllocator = ctx->pAllocator;
   struct panvk_shader **shader_out = ctx->shader_out;
   struct panvk_shader *shader = ctx->shader;
#if PAN_ARCH >= 10
   bool clip_enabled = ctx->clip_enabled;
   bool cull_enabled = ctx->cull_enabled;
#endif
   struct pan_compile_inputs inputs = ctx->inputs;
   VkResult result;

   struct panvk_shader_variant *variant =
      (struct panvk_shader_variant *)panvk_shader_only_variant(shader);

   nir_shader *nir = info->nir;

   if (state && state->ms && state->ms->sample_shading_enable)
      nir->info.fs.uses_sample_shading = true;

   /* We need to lower input attachments before we lower descriptors */
   NIR_PASS(_, nir, panvk_per_arch(nir_lower_input_attachment_loads),
            state, &variant->fs.input_attachment_read);

   /* 多视口。硬件裁剪框是所有活动视口的并集，各视口自己的框
    * 在片元着色器里判：按视口号取该视口的框，框外丢弃。只在应用打开 multiViewport
    * 时编进，运行时由 sysval 里的活动视口个数控制。片元着色器可能与顶点着色器分开
    * 编（EXT_graphics_pipeline_library），所以这里只按能力位判断，不问顶点着色器写
    * 了什么。
    *
    * 要排在下面的 nir_assign_io_var_locations 与 panvk_lower_nir_io 之前：前者给新
    * 加的视口号输入分配驱动位置，后者把它的读降成 load_input，之后的
    * fs_varying_attr_desc_count 也要把这条算进去。
    */
#if PAN_ARCH >= 10
   if (enabled_features && enabled_features->multiViewport)
      (void)panvk_nir_lower_fs_viewport_scissor(nir,
                                                &fs_viewport_scissor_layout);

   /* 多视口按视口号判深度。硬件写的是所有活动视口深度范围的并集，各视口范围不同
    * 时两个方向都与规范不同：开深度夹取时要按片元所属视口的 minDepth/maxDepth
    * 夹，开深度裁剪时要按同一个范围把范围外的片元丢弃。片元着色器因此按视口号
    * 再判一次，夹还是丢由命令流里的模式字定。与上面那段同一个开关：只在应用打开
    * multiViewport 时编进，运行时由 sysval 里的活动视口个数控制，范围相同或只有
    * 一个视口的绘制整段跳过。程序没写深度时补一条"深度 = 插值深度"，代价见
    * design.md。
    *
    * 排在 nir_assign_io_var_locations 与 panvk_lower_nir_io 之前：新加的深度输出与
    * 视口号输入都要先分配驱动位置。
    */
   if (enabled_features && enabled_features->multiViewport)
      (void)panvk_nir_lower_fs_viewport_depth_clamp(
         nir, &fs_viewport_depth_clamp_layout);

   /* 应用自己读取 clip/cull 时，也要撤销 vk_nir 的 merge
    * 并换成两组独立 vec4 输入。FS 不做"距离 ≥ 0"转换，应用读到的是生产者写进
    * CULL_DIST0/1 的原值。动态下标由上游 vec4 lowering 改写。这一步只改应用的
    * I/O 形状，下面的驱动注入另行按元素读取并加丢弃。
    */
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(nir);

   /* 裁剪距离。硬件没有裁剪平面，"小于 0 就丢弃"的判断在这里
    * 插进片元着色器：按 sysval 给的个数逐个读插值后的裁剪距离。个数运行时才知道，
    * 只按能力位判断编不编进，其余程序一条指令不加，二进制与起点相同。
    *
    * 剔除距离。顶点端在单独的两个槽里写"在内侧"插值量（见
    * panvk_nir_lower_vs_cull_distances），这里读那两个槽，按"像素内三个点上
    * 的插值量都为 0"丢弃，两组各由自己的个数 sysval 开关。与上面的视口号降低排在
    * 同一处：要在 nir_assign_io_var_locations 之前，新加的输入要分配驱动位置。
    */
   /* 驱动内部建的片元着色器（vk_meta、预载）不加：它们配的顶点着色器不写这
    * 两种距离，判断不会执行；它们也不能有辅助线程（见
    * panvk_fs_wants_clip_cull_checks）。
    */
   if (panvk_fs_wants_clip_cull_checks(nir, clip_enabled, cull_enabled))
      (void)panvk_nir_lower_fs_clip_distances(nir, &fs_clip_cull_layout,
                                              clip_enabled, cull_enabled);

   /* 多边形模式的朝向开关。线与点上硬件算出的朝向没有
    * 意义，绑了多边形模式几何着色器的绘制上 gl_FrontFacing 改读朝向槽
    * （VARYING_SLOT_FACE），运行时由 sysval 开关。只按能力位判断编不编进；
    * 没用 gl_FrontFacing 的程序一条指令不加（见
    * panvk_nir_lower_fs_polygon_facing），二进制与起点相同。与上面的视口号、
    * 裁剪与剔除距离降低排在同一处：要在 nir_assign_io_var_locations 之前，
    * 新加的朝向槽输入要分配驱动位置。
    */
   if (enabled_features && enabled_features->fillModeNonSolid)
      (void)panvk_nir_lower_fs_polygon_facing(nir,
                                              &fs_polygon_facing_layout);
#endif

   /* 重心坐标与按顶点读的输入。片元段读这两类输入时，绘制要经 rast
    * 段（选路见 panvk_bary_route.h），槽表由 panvk_bary_assign_slots 从 VAR31
    * 往下分配，rast 段与片元段用同一份（rast 段在别一次编译里按同一份入参重建，
    * 入参见 struct panvk_bary_fs_info）。
    *
    * 次序照 panvk_nir_lower_fs_bary.h：先取两项与掩码，再分配槽表，再声明输入
    * 变量（要在 nir_assign_io_var_locations 之前：varying 的描述符序号按变量份数
    * 与槽号编号），降低在 panvk_lower_nir_io 之后（按顶点读的 intrinsic 由
    * nir_lower_io 生成）。
    *
    * 掩码要在声明之前取：声明会给片元段新增重心坐标与副本槽的输入变量。 */
   struct poly_bary_slots bary_slots;
   struct panvk_bary_fs_info bary_fs = {
      .reads_barycentric = panvk_nir_fs_reads_bary(nir),
      .per_vertex_slots = panvk_nir_fs_per_vertex_slots(nir),
      .varying_mask = fs_bary_varying_mask(nir),
   };
   const char *bary_shader_name =
      nir->info.name ? nir->info.name : "unnamed";

   if (!bary_slots_assign(&bary_fs, &bary_slots, nir->info.stage,
                          bary_shader_name)) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return panvk_error(dev, VK_ERROR_UNKNOWN);
   }

   if (bary_fs.reads_barycentric || bary_fs.per_vertex_slots != 0)
      panvk_bary_declare_inputs(nir, &bary_slots);

   shader->reads_barycentric = bary_fs.reads_barycentric;
   shader->bary_per_vertex_slots = bary_fs.per_vertex_slots;
   shader->bary_varying_mask = bary_fs.varying_mask;

   /* Lower input intrinsics for fragment shaders early to get the max
    * number of varying loads, as this number is required during descriptor
    * lowering for v9+.
    */
   nir_assign_io_var_locations(nir, nir_var_shader_in);

   /* 平直插值的输入槽：绘制时交给几何链（poly_geometry_params::flat_outputs），
    * 多边形模式的换法让这些槽在换出的每条边、每个点上取原三角形 provoking 顶点
    * 的值（panvk_polygon_mode_flat_corner）。要在输入变量降成 load_input 之前取。 */
   variant->fs.flat_inputs = panvk_fs_flat_input_slots(nir);

#if PAN_ARCH >= 9
   /* LD_VAR_BUF_IMM 的字节偏移只有 8 位。一般 varying 按 location 稀疏排在
    * 固定槽之后，按读到的最高槽判断放不放得下，不按输入个数（算式与理由见
    * panvk_viewport_array.h 的 panvk_fs_ld_var_buf_imm_fits）。数组输入按它
    * 占的全部槽算。
    */
   uint64_t fs_general_inputs = 0;
   nir_foreach_shader_in_variable(var, nir) {
      if (var->data.location < VARYING_SLOT_VAR0)
         continue;

      fs_general_inputs |= BITFIELD64_RANGE(
         var->data.location - VARYING_SLOT_VAR0,
         glsl_count_attribute_slots(var->type, false));
   }

   inputs.valhall.use_ld_var_buf = panvk_fs_ld_var_buf_imm_fits(
      inputs.fixed_varying_mask, fs_general_inputs);
   variant->desc_info.fs_varying_attr_desc_count =
      inputs.valhall.use_ld_var_buf ? 0 : nir->num_inputs;
#endif

   panvk_lower_nir(dev, nir, info->set_layout_count, info->set_layouts,
                   info->robustness, state, &variant->desc_info);

   nir_assign_io_var_locations(nir, nir_var_shader_out);
   panvk_lower_nir_io(nir);

   /* 把读重心坐标与按顶点读的 intrinsic 换成 varying 读（插值方式与
    * 位置照原 intrinsic）。要排在 panvk_lower_nir_io 之后：按顶点读的那条只有
    * nir_lower_io 才会由 data.per_vertex 的输入变量生成。片元段不读两类输入时
    * 返回假、NIR 不变。 */
   const bool fs_bary_chain =
      bary_fs.reads_barycentric || bary_fs.per_vertex_slots != 0;
   if (fs_bary_chain)
      (void)panvk_nir_lower_fs_bary(nir, &bary_slots);

   /* 同一批里的顶点段在这些槽上只写 mediump 浮点时，按 16 位读其中可降的槽（规则
    * 见 pan_nir.h）。之后顶点段按 info.varyings.input 里的 16 位槽写，见
    * compile_shaders。片元段读重心坐标或按顶点输入时不降：这笔绘制经几何链按
    * 图元展开（rast 段按 32 位复制每个角的输出并写按顶点副本），16 位槽的约定
    * 只对顶点段直接接片元段的路径成立。不降时片元段的 info.varyings.input 没有
    * 16 位槽，顶点段随之按 32 位写。 */
   if (mediump_vary16 != 0 && !fs_bary_chain)
      (void)pan_nir_lower_mediump_vary16_fs(nir, mediump_vary16);

   /* 片元调用计数只在应用打开 pipelineStatisticsQuery 时编进。
    * 不打开时不加任何语句，编出的二进制与没有这项统计时相同。
    */
   if (enabled_features && enabled_features->pipelineStatisticsQuery)
      panvk_nir_lower_fs_stats(nir);

   /* Lower FS outputs now so that we can lower load_blend_descriptor_pan
    * to a driver-provided FAU instead of using the blend descriptors
    * uploaded by the hardware.  See panvk_vX_blend.c for details.
    *
    * 强制采样数大于 1 且有颜色渲染目标时，这一次降低把写渲染目标用
    * 的默认覆盖掩码改成"非零则全 1"（pan_compile_inputs::widen_fs_coverage）。
    * 输出必须在这里降低一次，下面的描述符降低要按降低后的程序取混合描述符；
    * 后端编译时的同名降低看到这里的 pan 指令直接返回，加宽因此只在这一处
    * 生效。着色器自己写覆盖时 lowering 走客户端覆盖那一支，不加宽。 */
   NIR_PASS(_, nir, nir_opt_constant_folding);
   NIR_PASS(_, nir, pan_nir_lower_fs_outputs_widen, false,
            inputs.widen_fs_coverage);

   variant->own_bin = true;

   result = panvk_compile_nir(dev, nir, info->flags, &inputs, state,
                              noperspective_varyings, variant, false);
   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return result;
   }

   *shader_out = shader;
   return result;
}

static VkResult
compile_variants_cs(const struct compile_variants_ctx *ctx)
{
   struct panvk_device *dev = ctx->dev;
   struct vk_shader_compile_info *info = ctx->info;
   const struct vk_graphics_pipeline_state *state = ctx->state;
   const uint32_t *noperspective_varyings = ctx->noperspective_varyings;
   const VkAllocationCallbacks *pAllocator = ctx->pAllocator;
   struct panvk_shader **shader_out = ctx->shader_out;
   struct panvk_shader *shader = ctx->shader;
   struct pan_compile_inputs inputs = ctx->inputs;
   VkResult result;

   struct panvk_shader_variant *variant =
      (struct panvk_shader_variant *)panvk_shader_only_variant(shader);

   nir_shader *nir = info->nir;

   panvk_lower_nir(dev, nir, info->set_layout_count, info->set_layouts,
                   info->robustness, state, &variant->desc_info);

   variant->own_bin = true;

   result = panvk_compile_nir(dev, nir, info->flags, &inputs, state,
                              noperspective_varyings, variant, false);
   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return result;
   }

   *shader_out = shader;
   return result;
}

static VkResult
compile_variants_gs(const struct compile_variants_ctx *ctx)
{
   struct panvk_device *dev = ctx->dev;
   struct vk_shader_compile_info *info = ctx->info;
   const struct vk_graphics_pipeline_state *state = ctx->state;
   const uint32_t *noperspective_varyings = ctx->noperspective_varyings;
   const struct panvk_bary_fs_info *bary_fs = ctx->bary_fs;
   const void *internal_gs_key = ctx->internal_gs_key;
   const struct vk_features *enabled_features = ctx->enabled_features;
   bool polygon_mode_may_be_non_fill = ctx->polygon_mode_may_be_non_fill;
   enum panvk_internal_gs internal_gs = ctx->internal_gs;
   const VkAllocationCallbacks *pAllocator = ctx->pAllocator;
   struct panvk_shader **shader_out = ctx->shader_out;
   struct panvk_shader *shader = ctx->shader;
   uint32_t fixed_varying_mask = ctx->fixed_varying_mask;
   struct pan_compile_inputs inputs = ctx->inputs;
   VkResult result;

   struct panvk_shader_desc_info desc_info = {0};
   struct panvk_gs_nir gs_nir;

   /* 先给四个变体打上"来自 GS"的标记，推常量打包按它选
    * 图形状态与四段各自的槽；空段（静态数量的 count）也有标记。
    */
   panvk_shader_set_gs_variant_flags(shader);

   /* GS 的输入与输出都在 vk_nir merge 过。poly 拆段前恢复并
    * 分别降低两组距离：输入成为合法的二维 vec4 数组，输出分到独立的 CULL 槽；
    * 输出另写一份剔除插值量（与顶点段相同）。否则紧凑标量输入会被 poly 克隆进
    * 改成 VERTEX 的 rast 程序并触发 NIR 校验，GS/FS 也读不到 VS 已分离的 cull 槽。
    */
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(info->nir);
   (void)panvk_nir_lower_vs_cull_distances(info->nir);

   /* 描述符与推常量的显式 I/O 在 poly 拆段之前降一次，
    * 四段共用同一张资源表与同一份推常量。
    */
   panvk_lower_nir(dev, info->nir, info->set_layout_count, info->set_layouts,
                   info->robustness, state, &desc_info);

   /* 没写视口号的几何着色器在每个发射的顶点上补写视口号 0，理由与顶点着色器
    * 相同（见上面 VERTEX 一支）：有几何着色器时写 varying 的是它的 rast 段，
    * 前面阶段补的 0 到不了 varying 缓冲。要排在 poly 拆段之前，rast 段按
    * outputs_written 输出这个槽。 */
   if (fixed_varying_mask & VARYING_BIT_VIEWPORT)
      (void)panvk_nir_init_viewport_index(info->nir);

   /* 内部多边形模式几何着色器由调用方经 internal_gs 标明：位置记录的开关打开时
    * 只给它的光栅化段加记录写（见 panvk_polygon_mode_gs.h 的"位置记录"）；它带
    * 流输出、流输出写记录也打开时不加，两种记录共用几何参数的同两个字段。它带
    * 流输出时 poly 按三角形记账与写（panvk_gs_lower_debug 的 polygon_mode_gs）。 */
   const bool polygon_mode_gs = internal_gs == PANVK_INTERNAL_GS_POLYGON_MODE;

   /* 重心坐标与按顶点读的输入。应用的几何着色器在图形管线里与片元段
    * 同批编译，片元段的三项经 bary_fs 传下来；内部直通几何着色器由设备级缓存
    * 按建，键（internal_gs_key，panvk_passthrough_gs.h）里带同一组三项，两侧
    * 调 panvk_bary_assign_slots 的入参因此逐项相同。两项都为缺省时不传选项，
    * 拆出的四段与改前逐字相同。 */
   struct poly_bary_slots bary_slots;
   struct panvk_bary_fs_info bary_info = {0};

   if (internal_gs == PANVK_INTERNAL_GS_PASSTHROUGH && internal_gs_key != NULL) {
      const struct panvk_passthrough_gs_key *key = internal_gs_key;

      bary_info.reads_barycentric =
         (key->bary_flags & PANVK_BARY_FLAG_READS) != 0;

      if (key->bary_flags & PANVK_BARY_FLAG_TAIL) {
         const struct panvk_passthrough_gs_key_bary *tail =
            panvk_passthrough_gs_key_tail(key);

         bary_info.per_vertex_slots = tail->per_vertex_slots;
         bary_info.varying_mask = tail->varying_mask;
      }
   } else if (bary_fs != NULL && !polygon_mode_gs) {
      bary_info = *bary_fs;
   }

   if (!bary_slots_assign(&bary_info, &bary_slots, info->stage,
                          info->nir->info.name ? info->nir->info.name
                                               : "unnamed")) {
      /* 这一步在克隆多边形模式变体之前：没有要释放的 NIR。 */
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return panvk_error(dev, VK_ERROR_UNKNOWN);
   }

   const bool bary =
      bary_info.reads_barycentric || bary_info.per_vertex_slots != 0;

   const struct panvk_gs_lower_debug lower_debug = {
      .xfb_trace = panvk_gs_xfb_trace_enabled(),
      .rast_positions = PANVK_DEBUG(POLYGON_MODE_POSITIONS) && polygon_mode_gs &&
                        !(info->nir->xfb_info != NULL &&
                          panvk_gs_xfb_trace_enabled()),
      .polygon_mode_gs = polygon_mode_gs,
      .barycentric = bary && bary_info.reads_barycentric,
      .per_vertex_slots = bary ? bary_info.per_vertex_slots : 0,
      .bary_slots = bary ? &bary_slots : NULL,
   };

   /* 应用几何着色器的多边形模式变体（panvk_polygon_mode_gs.h）：要编时在拆段
    * 之前各克隆一份，拆段会改写传进来的 NIR。panvk_lower_nir 末尾收集过一次
    * 信息，这里读的写过的流是准的。内部几何着色器不编。 */
   const bool pm_variants = panvk_polygon_mode_app_gs_variants_needed(
      internal_gs != PANVK_INTERNAL_GS_NONE,
      enabled_features != NULL && enabled_features->fillModeNonSolid,
      polygon_mode_may_be_non_fill, info->nir->info.gs.output_primitive,
      info->nir->info.gs.active_stream_mask);
   nir_shader *pm_nir[PANVK_POLYGON_MODE_APP_GS_VARIANTS] = {NULL};

   if (pm_variants) {
      for (unsigned m = 0; m < PANVK_POLYGON_MODE_APP_GS_VARIANTS; m++)
         pm_nir[m] = nir_shader_clone(NULL, info->nir);
   }

   if (!panvk_nir_lower_gs_debug(info->nir, &gs_nir, &lower_debug)) {
      mesa_loge("panvk: %s shader '%s': panvk_nir_lower_gs "
                "(poly_nir_lower_gs) failed",
                _mesa_shader_stage_to_string(info->stage),
                info->nir->info.name ? info->nir->info.name : "unnamed");
      for (unsigned m = 0; m < PANVK_POLYGON_MODE_APP_GS_VARIANTS; m++)
         ralloc_free(pm_nir[m]);
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return panvk_error(dev, VK_ERROR_UNKNOWN);
   }

   shader->gs_info = gs_nir.info;

   result = compile_gs_segments(dev, shader, &gs_nir, &desc_info, info,
                                &inputs, state, noperspective_varyings);

   /* 主 GS 就是调用者传进来的 NIR，由编译框架释放；其余三段在这里释放 */
   ralloc_free(gs_nir.count);
   ralloc_free(gs_nir.rast);
   ralloc_free(gs_nir.pre);

   for (unsigned m = 0; m < PANVK_POLYGON_MODE_APP_GS_VARIANTS; m++) {
      if (pm_nir[m] == NULL)
         continue;

      if (result == VK_SUCCESS) {
         result = compile_polygon_mode_gs_variant(
            dev, shader, m, pm_nir[m], &desc_info, info, &inputs, state,
            noperspective_varyings, &lower_debug, &gs_nir.count_layout,
            pAllocator);
      }

      ralloc_free(pm_nir[m]);
   }

   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return result;
   }

   *shader_out = shader;
   return result;
}

/* 任务阶段（VK_EXT_mesh_shader 的任务段）。应用的任务着色器降成一个
 * 计算变体：payload 的读写与原子操作换成 heap 上任务记录的全局内存访问，组号与
 * gl_NumWorkGroups 从控制块取，EmitMeshTasksEXT 写记录头并累加派生的组数。payload
 * 的字节数记在着色器上，命令录制按它算记录的步长。
 *
 * 次序：描述符与推常量先降一次（任务段的驱动描述符集与网格、几何、细分同一组
 * 排法，见 panvk_vX_nir_lower_descriptors.c），再降任务段。失败时写一行原因
 * （着色器名、原因）后拒绝。
 */
static VkResult
compile_variants_task(const struct compile_variants_ctx *ctx)
{
   struct panvk_device *dev = ctx->dev;
   struct vk_shader_compile_info *info = ctx->info;
   const struct vk_graphics_pipeline_state *state = ctx->state;
   const VkAllocationCallbacks *pAllocator = ctx->pAllocator;
   struct panvk_shader **shader_out = ctx->shader_out;
   struct panvk_shader *shader = ctx->shader;
   struct pan_compile_inputs inputs = ctx->inputs;
   VkResult result;

   struct panvk_shader_desc_info desc_info = {0};
   nir_shader *nir = info->nir;
   struct panvk_shader_variant *variant =
      &shader->variants[PANVK_TS_VARIANT_MAIN];
   const struct panvk_mesh_sysval_loader mesh_loader = {
      .load = panvk_mesh_load_sysval,
   };
   const char *reject_reason = NULL;

   panvk_lower_nir(dev, nir, info->set_layout_count, info->set_layouts,
                   info->robustness, state, &desc_info);

   if (!panvk_nir_lower_task_main(nir, &mesh_loader, &shader->task_payload_B,
                                  &reject_reason)) {
      mesa_loge("panvk: %s shader '%s' rejected with VK_ERROR_UNKNOWN: %s",
                _mesa_shader_stage_to_string(info->stage),
                nir->info.name ? nir->info.name : "unnamed", reject_reason);
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return panvk_error(dev, VK_ERROR_UNKNOWN);
   }

   /* 降低之后是计算着色器，但推常量按图形 sysval 打包 */
   panvk_shader_set_task_variant_flags(shader);

   /* 降低会新生成基础工作组号与工作组大小两条读取，编之前把它们代成常数，
    * 任务主段因此只读图形 sysval（见 panvk_lower_compute_dispatch_sysvals）。 */
   (void)nir_shader_intrinsics_pass(nir, panvk_lower_compute_dispatch_sysvals,
                                    nir_metadata_control_flow, NULL);

   variant->info.stage = nir->info.stage;
   variant->desc_info = desc_info;
   variant->own_bin = true;

   result = panvk_compile_nir(dev, nir, info->flags, &inputs, state, NULL,
                              variant, false);
   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return result;
   }

   *shader_out = shader;
   return result;
}

/* 网格着色器（VK_EXT_mesh_shader 的计算模拟）。两段：
 * - 主段（PANVK_MS_VARIANT_MAIN）：应用的网格着色器降成计算着色器，每个工作组的
 *   输出按 panvk_mesh_layout.h 的布局写进本队列 poly heap 上的输出槽。
 * - 光栅段（PANVK_MS_VARIANT_RAST）：驱动按布局生成的硬件顶点着色器，按顶点号
 *   从输出槽取值写 varying，经 IDVS 画。
 * 次序照几何着色器：描述符与推常量在两段之前降一次，两段共用一份 desc_info；
 * 光栅段编译前与几何着色器的 rast 段一样再预处理一次。
 *
 * 有没有任务段是编译期的一条：管线没有任务段时运行时给网格段加
 * VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT（着色器对象由应用给这一位）。两种编成
 * 不同的二进制，随序列化保存。
 */
static VkResult
compile_variants_mesh(const struct compile_variants_ctx *ctx)
{
   struct panvk_device *dev = ctx->dev;
   struct vk_shader_compile_info *info = ctx->info;
   const struct vk_graphics_pipeline_state *state = ctx->state;
   const uint32_t *noperspective_varyings = ctx->noperspective_varyings;
   const VkAllocationCallbacks *pAllocator = ctx->pAllocator;
   struct panvk_shader **shader_out = ctx->shader_out;
   struct panvk_shader *shader = ctx->shader;
   uint32_t fixed_varying_mask = ctx->fixed_varying_mask;
   struct pan_compile_inputs inputs = ctx->inputs;
   VkResult result;

   struct panvk_shader_desc_info desc_info = {0};
   nir_shader *nir = info->nir;
   const bool profile = panvk_per_arch(mesh_profile);
   struct mesh_profile prof = {0};
   const bool has_task =
      !(info->flags & VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT);

   shader->mesh_has_task = has_task;

   if (profile) {
      prof.start = os_time_get_nano();
      prof.instrs = mesh_nir_instr_count(nir);
   }

   /* 裁剪与剔除距离与顶点、几何阶段同一处降低：先把紧凑的标量数组换成
    * CLIP_DIST0/1 与 CULL_DIST0/1 的 vec4 槽。要与顶点着色器同序排，光栅段才按
    * 同一组槽写 varying。 */
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(nir);

   /* 剔除距离另写一份"在内侧"的插值量到 PANVK_CULL_INSIDE_SLOT0/1，片元端按它判
    * 剔除，与顶点、几何、域阶段同一处。网格的输出是逐顶点的数组，那一步按外层
    * 顶点号写同一层。要排在 I/O 降低之前：这两个槽也要进布局、由光栅段写出。 */
   (void)panvk_nir_lower_vs_cull_distances(nir);

   /* 两个距离的个数存一份，绘制准备填片元着色器判距离的个数时取它（与几何、
    * 域阶段同一处，理由见 TESS_EVAL 一支）。 */
   shader->clip_distance_array_size = nir->info.clip_distance_array_size;
   shader->cull_distance_array_size = nir->info.cull_distance_array_size;

   /* 描述符与推常量的显式 I/O 在主段降低之前降一次。网格阶段用工作组内存，
    * 这一步也把共享变量降成 32 位显式偏移（与计算阶段同一条路）。 */
   panvk_lower_nir(dev, nir, info->set_layout_count, info->set_layouts,
                   info->robustness, state, &desc_info);

   /* 应用没写视口号而固定槽要求时补写 0（规则与顶点一支相同，写成每图元
    * 输出）。要在 I/O 降低之前：新加的这条输出要进入布局。 */
   if (fixed_varying_mask & VARYING_BIT_VIEWPORT)
      (void)panvk_nir_init_mesh_viewport_index(nir);

   /* 输出写在 I/O 降低之后才是 store_per_vertex_output /
    * store_per_primitive_output 的形状，主段降低按这个形状改写。输出不重排
    * location：布局的槽号就是 gl_varying_slot 的号。网格段用不展开间接下标的
    * 那一份（见 panvk_lower_nir_io_mesh）。 */
   panvk_lower_nir_io_mesh(nir);

   const struct panvk_mesh_sysval_loader mesh_loader = {
      .load = panvk_mesh_load_sysval,
   };
   const char *reject_reason = NULL;

   if (!panvk_nir_lower_mesh_main(nir, &mesh_loader, has_task,
                                  &shader->mesh_layout, &reject_reason)) {
      mesa_loge("panvk: %s shader '%s' rejected with VK_ERROR_UNKNOWN: %s",
                _mesa_shader_stage_to_string(info->stage),
                nir->info.name ? nir->info.name : "unnamed", reject_reason);
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return panvk_error(dev, VK_ERROR_UNKNOWN);
   }

   /* 降低会新生成基础工作组号与工作组大小两条读取，编之前把它们代成常数，
    * 主段因此只读图形 sysval（见 panvk_lower_compute_dispatch_sysvals）。 */
   (void)nir_shader_intrinsics_pass(nir, panvk_lower_compute_dispatch_sysvals,
                                    nir_metadata_control_flow, NULL);

   if (profile)
      mesh_profile_mark(PANVK_MESH_PROFILE_LOWER, &prof, nir);

   /* 主段：降低之后是计算着色器，按计算程序编 */
   struct panvk_shader_variant *main_variant =
      &shader->variants[PANVK_MS_VARIANT_MAIN];

   main_variant->info.stage = nir->info.stage;
   main_variant->desc_info = desc_info;
   main_variant->own_bin = true;

   result = panvk_compile_nir(dev, nir, info->flags, &inputs, state, NULL,
                              main_variant, false);
   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return result;
   }

   if (profile)
      mesh_profile_mark(PANVK_MESH_PROFILE_MAIN_BACKEND, &prof, nir);

   /* 光栅段：生成之后先跑一遍 panfrost 的预处理（与几何着色器的 rast 段相同），
    * 再按 IDVS 的硬件顶点着色器编 */
   nir_shader *rast = panvk_nir_build_mesh_rast(
      &shader->mesh_layout,
      panvk_get_nir_options(dev->vk.physical, MESA_SHADER_VERTEX,
                            info->robustness),
      &mesh_loader, inputs.view_mask, "mesh-rast");

   if (rast == NULL) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   if (profile) {
      mesh_profile_mark(PANVK_MESH_PROFILE_RAST_GEN, &prof, rast);
      /* 生成一步没有输入的 NIR，改记它生成的条数（记录后的指令数就是它）。 */
      panvk_per_arch(mesh_profile_instrs)[PANVK_MESH_PROFILE_RAST_GEN] =
         prof.instrs;
   }

   pan_preprocess_nir(rast, inputs.gpu_id);

   if (profile)
      mesh_profile_mark(PANVK_MESH_PROFILE_RAST_PREPROCESS, &prof, rast);

   struct panvk_shader_variant *rast_variant =
      &shader->variants[PANVK_MS_VARIANT_RAST];

   rast_variant->info.stage = rast->info.stage;
   rast_variant->desc_info = desc_info;
   rast_variant->own_bin = true;

   result = panvk_compile_nir(dev, rast, info->flags, &inputs, state,
                              noperspective_varyings, rast_variant, false);

   if (profile)
      mesh_profile_mark(PANVK_MESH_PROFILE_RAST_BACKEND, &prof, rast);

   ralloc_free(rast);

   if (result != VK_SUCCESS) {
      panvk_shader_destroy(&dev->vk, &shader->vk, pAllocator);
      return result;
   }

   *shader_out = shader;
   return result;
}

VkResult
compile_shader_variants_kind(
   struct panvk_device *dev, struct vk_shader_compile_info *info,
   const struct vk_graphics_pipeline_state *state,
   const uint32_t *noperspective_varyings,
   const bool *fs_reads_primitive_id,
   const struct panvk_bary_fs_info *bary_fs, const void *internal_gs_key,
   const struct vk_features *enabled_features,
   bool polygon_mode_may_be_non_fill, enum panvk_internal_gs internal_gs,
   uint64_t mediump_vary16, const VkAllocationCallbacks *pAllocator,
   struct panvk_shader **shader_out)
{
   /* 与 MESA_SPIRV_DUMP_PATH 的 0x<hash> 文件名对齐。必须在任何本地 NIR
    * 修改之前打印，每个 compile_shader 只打一次。 */
   const char *spirv_dump_path = os_get_option_secure("MESA_SPIRV_DUMP_PATH");
   if (spirv_dump_path != NULL && spirv_dump_path[0] != '\0') {
      char source_hash[BLAKE3_HEX_LEN];
      _mesa_blake3_format(source_hash, info->nir->info.source_blake3);
      mesa_logi("panvk: compiling shader (stage=%s, name=%s, "
                "source_blake3=0x%s)",
                _mesa_shader_stage_to_string(info->stage),
                info->nir->info.name ? info->nir->info.name : "unnamed",
                source_hash);
   }

   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);

   /* 片元段读重心坐标或按顶点输入时，这一笔绘制要经几何链（选路见
    * panvk_bary_route.h）：管线的最后一个 pre-raster 阶段要编软件变体，供直通
    * 几何着色器与 rast 段读它的输出；应用的几何着色器要按重心坐标两项编 rast。
    * 只在应用打开 fragmentShaderBarycentric 时算，其余管线各变体的编法与改前
    * 相同。片元段先编（同一批编译的次序见 panvk_compile_shaders），三项由
    * bary_fs 传下来。 */
   const bool bary_chain =
      bary_fs != NULL &&
      (bary_fs->reads_barycentric || bary_fs->per_vertex_slots != 0) &&
      enabled_features != NULL && enabled_features->fragmentShaderBarycentric;

   struct panvk_shader *shader;
   VkResult result;

   size_t size =
      sizeof(struct panvk_shader) + sizeof(struct panvk_shader_variant) *
                                       panvk_shader_num_variants(info->stage);
   shader = vk_shader_zalloc(&dev->vk, &panvk_shader_ops, info->stage,
                             pAllocator, size);
   if (shader == NULL)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   /* 记下这次编译的编译环境，序列化时写进二进制，读回时据此判兼容 */
   panvk_shader_get_compile_env(phys_dev, enabled_features,
                                &shader->compile_env);

   /* 没有应用的几何着色器时，驱动要为流输出或邻接拓扑生成一个
    * 直通几何着色器，键要顶点着色器的这几项。NIR 在编译框架返回后释放，所以先取
    * 一份。流输出信息在下面 VERTEX 一支降低两种距离之后才存（见
    * panvk_shader_save_xfb_info）。 */
   if (info->stage == MESA_SHADER_VERTEX) {
      shader->clip_distance_array_size = info->nir->info.clip_distance_array_size;
      shader->cull_distance_array_size = info->nir->info.cull_distance_array_size;

      /* 顶点阶段写内存时要改走计算路径，绘制时按这一位选路。
       * NIR 在编译框架返回后释放，这里先存一份。
       *
       * 这一位只有 nir_shader_gather_info 之后才有效：spirv_to_nir 不收集它，
       * panvk_lower_nir 末尾才收集，而多编软件变体的判断在它之前。所以这里先收集
       * 一次，按降低前的 NIR 判"写内存"（存储缓冲写、原子、图像写都在这一步就
       * 认得出）。只在能力打开时收集：能力没报时这一位保持假，编译路径与改前
       * 逐条相同。
       */
      if (enabled_features != NULL &&
          enabled_features->vertexPipelineStoresAndAtomics) {
         nir_shader_gather_info(info->nir, nir_shader_get_entrypoint(info->nir));
         shader->writes_memory = info->nir->info.writes_memory;
      }

      /* 子组运算的判断与 writes_memory 同一时机：降低前的 NIR 才认得出子组运算。
       * 阶段位不含顶点阶段时这一位保持假（见 panvk_shader.h 的 uses_lane_ops）。 */
      shader->uses_lane_ops =
         lane_ops_gather(phys_dev, info->nir, VK_SHADER_STAGE_VERTEX_BIT);
   }

   /* 几何着色器的两个距离个数也存一份，绘制时填片元着色器读的
    * 个数 sysval 用：有几何着色器时 rast 段重跑的就是它的程序，判的个数是它声明的。
    * 内部直通几何着色器的 NIR 自带这两个数（panvk_passthrough_gs.c 从键里填），
    * 应用的几何着色器从 SPIR-V 取。 */
   if (info->stage == MESA_SHADER_GEOMETRY) {
      shader->clip_distance_array_size = info->nir->info.clip_distance_array_size;
      shader->cull_distance_array_size = info->nir->info.cull_distance_array_size;
   }

   nir_variable_mode robust2_modes = 0;
   if (info->robustness->uniform_buffers == VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT)
      robust2_modes |= nir_var_mem_ubo;
   if (info->robustness->storage_buffers == VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT)
      robust2_modes |= nir_var_mem_ssbo;

   /* 多视口时视口号占 varying 缓冲的固定槽 0，一般 varying 从 16
    * 字节起（算式与理由见 panvk_viewport_array.h）。顶点与片元两个阶段用同一个掩码：
    * 片元着色器可能与顶点着色器分开编（EXT_graphics_pipeline_library），按各阶段写了
    * 什么推导会让两边排出不同的布局。不打开 multiViewport 时掩码是 0，程序的槽号与
    * 改前相同，二进制与命令流都不变。
    *
    * 打开 shaderClipDistance 时，裁剪距离的两个 vec4 槽
    * （CLIP_DIST0/1）排进固定槽。打开 shaderCullDistance 时，剔除
    * 距离的两个槽（CULL_DIST0/1）与剔除插值量的两个槽（PANVK_CULL_INSIDE_SLOT0/1）
    * 也排进固定槽，不然它们与 VAR0 同偏移（见 panvk_clip_cull.h）。判断同样只看能力位。
    * 两个能力的打开与否都只由 enabled_features 决定，所有阶段排出同一个布局。
    */
   const bool clip_enabled = enabled_features != NULL &&
                             enabled_features->shaderClipDistance;
   const bool cull_enabled = enabled_features != NULL &&
                             enabled_features->shaderCullDistance;

   const uint32_t fixed_varying_mask =
      panvk_fixed_varying_mask(enabled_features != NULL &&
                               enabled_features->multiViewport) |
      panvk_clip_cull_fixed_varying_mask(clip_enabled, cull_enabled) |
      /* 应用打开 fillModeNonSolid 时，多边形模式几何着色器的
       * 朝向输出占固定槽 VARYING_SLOT_FACE（槽号 24，选槽的理由见
       * panvk_polygon_mode_gs.h）。能力没打开时不加位，槽号与改前相同。 */
      panvk_polygon_mode_fixed_varying_mask(enabled_features != NULL &&
                                            enabled_features->fillModeNonSolid);

   struct pan_compile_inputs inputs = {
      .gpu_id = phys_dev->kmod.dev->props.gpu_id,
      .gpu_variant = phys_dev->kmod.dev->props.gpu_variant,
      .view_mask = (state && state->rp) ? state->rp->view_mask : 0,
      /* 强制采样数大于 1 且有颜色渲染目标时加宽覆盖掩码。两个值都由
       * D3D12 的图形编译入口填进交给本函数的管线状态（panvk_d3d12_gfx_shader.c）：
       * rasterization_samples 是强制采样数（0 与 1 都填 1），
       * color_attachment_count 是非空颜色渲染目标格式的个数。attachments 那一项
       * 是该入口的判别位：它把附件信息标成无效（MESA_VK_RP_ATTACHMENT_INFO_
       * INVALID，原生 Vulkan 管线由运行时填成有效值，不会是这一取值），加宽因此
       * 只在 D3D12 的编译入口上生效，原生 Vulkan 的多重采样管线不受影响。取值
       * 0 与 1 时为假，编出的程序与没有这一项时逐条相同。加宽在片元段降低输出
       * 时做，着色器自己写覆盖（SV_Coverage）时 lowering 不加宽。 */
      .widen_fs_coverage =
         state != NULL && state->ms != NULL && state->rp != NULL &&
         state->ms->rasterization_samples > 1 &&
         state->rp->color_attachment_count > 0 &&
         state->rp->attachments == MESA_VK_RP_ATTACHMENT_INFO_INVALID,
      .robust2_modes = robust2_modes,
      .robust_descriptors = dev->vk.enabled_features.nullDescriptor,
      .fixed_varying_mask = fixed_varying_mask,
   };

   /* 细分两个阶段的变体标记。推常量打包按它选图形状态与两阶段各自的
    * 槽；标记从阶段与变体序号推出，与编译结果无关。
    */
   panvk_shader_set_tess_variant_flags(shader);

   /* 网格着色器两段的标记。推常量打包按它选图形 sysval，与编译结果无关 */
   panvk_shader_set_ms_variant_flags(shader);

   const struct compile_variants_ctx ctx = {
      .dev = dev,
      .info = info,
      .state = state,
      .noperspective_varyings = noperspective_varyings,
      .fs_reads_primitive_id = fs_reads_primitive_id,
      .bary_fs = bary_fs,
      .internal_gs_key = internal_gs_key,
      .enabled_features = enabled_features,
      .polygon_mode_may_be_non_fill = polygon_mode_may_be_non_fill,
      .internal_gs = internal_gs,
      .mediump_vary16 = mediump_vary16,
      .pAllocator = pAllocator,
      .shader_out = shader_out,
      .phys_dev = phys_dev,
      .bary_chain = bary_chain,
      .shader = shader,
      .clip_enabled = clip_enabled,
      .cull_enabled = cull_enabled,
      .fixed_varying_mask = fixed_varying_mask,
      .inputs = inputs,
   };

   switch (info->stage) {
   case MESA_SHADER_VERTEX:
      result = compile_variants_vs(&ctx);
      break;
   case MESA_SHADER_TESS_CTRL:
      result = compile_variants_tcs(&ctx);
      break;
   case MESA_SHADER_TESS_EVAL:
      result = compile_variants_tes(&ctx);
      break;
   case MESA_SHADER_FRAGMENT:
      result = compile_variants_fs(&ctx);
      break;
   case MESA_SHADER_COMPUTE:
      result = compile_variants_cs(&ctx);
      break;
   case MESA_SHADER_GEOMETRY:
      result = compile_variants_gs(&ctx);
      break;
   case MESA_SHADER_TASK:
      result = compile_variants_task(&ctx);
      break;
   case MESA_SHADER_MESH:
      result = compile_variants_mesh(&ctx);
      break;
   default:
      UNREACHABLE("Unknown shader stage");
   }

   return result;
}
