/*
 * Copyright (C) 2025 Arm Ltd.
 * Copyright (c) 2022 Amazon.com, Inc. or its affiliates.
 * Copyright (C) 2019-2022 Collabora, Ltd.
 * Copyright (C) 2019 Red Hat Inc.
 * Copyright (C) 2018 Alyssa Rosenzweig
 * SPDX-License-Identifier: MIT
 */

#include "pan_shader.h"
#include "nir/tgsi_to_nir.h"
#include "util/u_dual_blend.h"
#include "util/u_memory.h"
#include "util/u_prim.h"
#include "util/perf/cpu_trace.h"
#include "nir_builder.h"
#include "nir_serialize.h"
#include "nir_xfb_info.h"
#include "pan_bo.h"
#include "pan_context.h"
#include "pan_compiler.h"
#include "pan_fs_coverage.h"
#include "pan_gs.h"
#include "pan_nir.h"
#include "pan_nir_lower_num_subgroups.h"
#include "pan_tess.h" /* 外壳与域两个阶段的钩子 */
#include "shader_enums.h"

/* pan_gs.c 与本文件共用声明；tgsi_to_nir 直接读裁剪与剔除距离的个数，
 * 不再改写 TGSI。其余建状态入口也直接调用同一个转换器。 */
nir_shader *
panfrost_tgsi_to_nir(const struct tgsi_token *tokens, struct pipe_screen *screen)
{
   return tgsi_to_nir(tokens, screen, false);
}

/* 着色器里有没有写外部内存的指令：遍历每个函数的每条指令，按 NIR 的判据
 * （nir_intrinsic_writes_external_memory）算。图像与着色器缓冲的存储、原子、
 * 追加与消耗计数器算写，局部与共享内存不算。
 *
 * 不能用 nir_shader_info::writes_memory：带流输出的着色器它也为真（panfrost 把
 * 流输出的输出变量记成 has_transform_feedback_varyings，gather_info 据此给非
 * 像素阶段置这一位），而流输出的写是 panfrost 自己加的，不算应用的写。
 */
static bool
panfrost_nir_writes_external_memory(const nir_shader *nir)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            if (nir_intrinsic_writes_external_memory(
                   nir_instr_as_intrinsic(instr)))
               return true;
         }
      }
   }

   return false;
}

struct panfrost_uncompiled_shader *
panfrost_alloc_shader(const nir_shader *nir)
{
   struct panfrost_uncompiled_shader *so =
      rzalloc(NULL, struct panfrost_uncompiled_shader);

   simple_mtx_init(&so->lock, mtx_plain);
   util_dynarray_init(&so->variants, so);

   so->nir = nir;
   /* rk3588gpu-win：在预处理之前算，这时指令还是应用写的样子；见
    * panfrost_uncompiled_shader::writes_external_memory */
   so->writes_external_memory = panfrost_nir_writes_external_memory(nir);

   /* Serialize the NIR to a binary blob that we can hash for the disk
    * cache. Drop unnecessary information (like variable names) so the
    * serialized NIR is smaller, and also to let us detect more isomorphic
    * shaders when hashing, increasing cache hits.
    */
   struct blob blob;
   blob_init(&blob);
   nir_serialize(&blob, nir, true);
   _mesa_sha1_compute(blob.data, blob.size, so->nir_sha1);
   blob_finish(&blob);

   return so;
}

static struct panfrost_compiled_shader *
panfrost_alloc_variant(struct panfrost_uncompiled_shader *so)
{
   return util_dynarray_grow(&so->variants, struct panfrost_compiled_shader, 1);
}

static bool
lower_load_poly_line_smooth_enabled(nir_builder *b, nir_intrinsic_instr *intrin,
                                    void *data)
{
   if (intrin->intrinsic != nir_intrinsic_load_poly_line_smooth_enabled)
      return false;

   b->cursor = nir_before_instr(&intrin->instr);
   nir_def_replace(&intrin->def, nir_imm_true(b));
   return true;
}

/* From the OpenGL 4.6 spec 14.3.1:
 *
 *    If MULTISAMPLE is disabled, multisample rasterization of all primitives
 *    is equivalent to single-sample (fragment-center) rasterization, except
 *    that the fragment coverage value is set to full coverage.
 *
 * So always use the original sample mask when multisample is disabled */
static bool
lower_sample_mask_writes(nir_builder *b, nir_intrinsic_instr *intrin,
                         void *data)
{
   if (intrin->intrinsic != nir_intrinsic_store_output)
      return false;

   if (nir_intrinsic_io_semantics(intrin).location != FRAG_RESULT_SAMPLE_MASK)
      return false;

   b->cursor = nir_before_instr(&intrin->instr);

   nir_def *orig = nir_load_sample_mask(b);
   nir_def *new = nir_b32csel(b, nir_load_multisampled_pan(b),
                               intrin->src[0].ssa, orig);
   nir_src_rewrite(&intrin->src[0], new);

   return true;
}

static bool
panfrost_use_ld_var_buf(const nir_shader *ir)
{
   return pan_fs_use_ld_var_buf(ir->info.inputs_read);
}

/* 多视口：视口变换按视口号取参数、片元阶段按视口号判裁剪框。做法（记录格式、越界
 * 规则、取数的写法、视口号的写排在位置的写之前）在编译器的
 * pan_nir_lower_viewport_index.c，Vulkan 驱动与本驱动共用一份。这里只给出本驱动读
 * 数组地址与条数的方式：两项都是系统值 UBO 里的一格（PAN_SYSVAL_VIEWPORT_ARRAY_* 与
 * PAN_SYSVAL_FS_VIEWPORT_SCISSOR_*，值由 pan_cmdstream.c 随绘制上传），第一次读时在
 * 系统值表里占格。数组由 pan_cmdstream.c 写进批次内存，记录格式见
 * pan_viewport_array.h。 */

/* 记录格式只有编译器里的一份，驱动写数组时用的常量与它相同 */
static_assert(PAN_VIEWPORT_ARRAY_ENTRY_SIZE == PAN_NIR_VIEWPORT_RECORD_SIZE,
              "viewport record size");
static_assert(PAN_VIEWPORT_ARRAY_SCALE_OFFSET == PAN_NIR_VIEWPORT_RECORD_SCALE,
              "scale half first");
static_assert(PAN_VIEWPORT_ARRAY_OFFSET_OFFSET == PAN_NIR_VIEWPORT_RECORD_OFFSET,
              "offset half second");
static_assert(PAN_FS_VIEWPORT_SCISSOR_ENTRY_SIZE ==
                 PAN_NIR_VIEWPORT_SCISSOR_RECORD_SIZE,
              "one scissor record per array entry");

/* 回调的数据：系统值表与两项的系统值类型 */
struct panfrost_viewport_sysvals {
   struct panfrost_sysvals *sysvals;
   unsigned addr_sysval;
   unsigned count_sysval;
};

/* 系统值 UBO 里一格的读。调用方事先确认表里有空格（两项都能占到格） */
static nir_def *
panfrost_viewport_sysval_load(nir_builder *b, struct panfrost_sysvals *sysvals,
                              unsigned sysval, unsigned bit_size)
{
   const unsigned slot = panfrost_sysval_slot(sysvals, sysval);
   assert(slot != UINT_MAX);

   const unsigned offset = slot * PAN_SYSVAL_UBO_STRIDE;
   const struct pan_viewport_ubo_range range =
      pan_viewport_ubo_load_range(offset, bit_size / 8);

   return nir_load_ubo(b, 1, bit_size, nir_imm_int(b, PAN_UBO_SYSVALS),
                       nir_imm_int(b, offset), .align_mul = bit_size / 8,
                       .align_offset = 0, .range_base = range.base,
                       .range = range.size);
}

static nir_def *
panfrost_viewport_load_addr(nir_builder *b, const void *data)
{
   const struct panfrost_viewport_sysvals *vs = data;

   return panfrost_viewport_sysval_load(b, vs->sysvals, vs->addr_sysval, 64);
}

static nir_def *
panfrost_viewport_load_count(nir_builder *b, const void *data)
{
   const struct panfrost_viewport_sysvals *vs = data;

   return panfrost_viewport_sysval_load(b, vs->sysvals, vs->count_sysval, 32);
}

/* 表里还能不能放下 need 个新系统值；放不下时写一行原因（同一进程限次） */
static bool
panfrost_viewport_sysvals_fit(const struct panfrost_sysvals *sysvals,
                              unsigned need, const char *what,
                              const char *effect)
{
   if (sysvals->sysval_count + need <= MAX_SYSVAL_COUNT)
      return true;

   static unsigned log_cnt;
   const unsigned n = ++log_cnt;

   if (n <= 8 || (n % 64) == 0)
      mesa_loge("panfrost: %s needs %u free sysval slots, have %u of %u (#%u); "
                "%s",
                what, need, MAX_SYSVAL_COUNT - sysvals->sysval_count,
                MAX_SYSVAL_COUNT, n, effect);
   return false;
}

/* 写视口号的光栅化顶点程序的系统值降低（声明见 pan_context.h）：先降除视口变换两条
 * 读以外的系统值，再把这两条读换成按视口号从数组取（编译器的
 * pan_nir_lower_viewport_index），剩下的（视口号恒为 0、没写视口号）最后降成 0 号视口
 * 的系统值。表里要能放下数组的两项与 0 号视口的两项；放不下时整组按 0 号视口降。 */
bool
panfrost_nir_lower_vs_viewport_sysvals(nir_shader *nir, unsigned arch,
                                       struct panfrost_sysvals *sysvals)
{
   bool by_index = false;

   panfrost_nir_lower_sysvals_keep_viewport(nir, arch, sysvals);

   if (panfrost_viewport_sysvals_fit(sysvals, 4, "viewport array",
                                     "all primitives use viewport 0")) {
      const struct panfrost_viewport_sysvals data = {
         .sysvals = sysvals,
         .addr_sysval = PAN_SYSVAL_VIEWPORT_ARRAY_ADDR,
         .count_sysval = PAN_SYSVAL_VIEWPORT_ARRAY_COUNT,
      };
      const struct pan_nir_viewport_array array = {
         .load_addr = panfrost_viewport_load_addr,
         .load_count = panfrost_viewport_load_count,
         .data = &data,
      };

      by_index = pan_nir_lower_viewport_index(nir, &array);
   }

   panfrost_nir_lower_sysvals_late(nir, arch, sysvals);
   return by_index;
}

/* 片元阶段按视口号取自己的裁剪框，框外丢弃（编译器的 pan_nir_lower_fs_viewport_scissor）。
 * 硬件裁剪框是所有活动视口"视口 ∩ 裁剪框"的并集（pan_cmdstream.c 的
 * panfrost_viewport_hw_union），图元落在别的视口的框里时硬件不裁。
 *
 * 视口号是顶点或几何阶段写下的一条 varying，占 vary 缓冲的固定槽（见
 * panfrost_shader_compile 的顶点分支与 pan_gs.c 的 rast）。D3D 的片段着色器读不到
 * 这个系统值，这里新建一条输入：一次读四个 32 位分量、取 .x，与生产者写的 16 字节
 * 槽对齐。新输入按 nir_recompute_io_bases 重新编号：片段阶段的视口号是逐图元输入，
 * 排在普通 varying 之后，与 pan_nir_collect_varyings 排表用的是同一套 base。
 *
 * 排在 panfrost_nir_lower_sysvals 之后：两项的读直接按系统值格写成 load_ubo；又要
 * 排在 panfrost_nir_lower_res_indices 之前：UBO 的编号此时还是常数。 */
static nir_def *
panfrost_fs_viewport_load_index(nir_builder *b, const void *data)
{
   nir_def *index = nir_load_input(b, 4, 32, nir_imm_int(b, 0),
                                   .io_semantics.location = VARYING_SLOT_VIEWPORT,
                                   .io_semantics.num_slots = 1,
                                   .dest_type = nir_type_int32);

   b->shader->info.inputs_read |= VARYING_BIT_VIEWPORT;
   nir_recompute_io_bases(b->shader, nir_var_shader_in);
   return nir_channel(b, index, 0);
}

static void
panfrost_lower_fs_viewport_scissor(nir_shader *nir,
                                   struct panfrost_sysvals *sysvals)
{
   if (!panfrost_viewport_sysvals_fit(sysvals, 2, "per-viewport scissor",
                                      "fragments are not clipped per viewport"))
      return;

   const struct panfrost_viewport_sysvals data = {
      .sysvals = sysvals,
      .addr_sysval = PAN_SYSVAL_FS_VIEWPORT_SCISSOR_ADDR,
      .count_sysval = PAN_SYSVAL_FS_VIEWPORT_SCISSOR_COUNT,
   };
   const struct pan_nir_viewport_scissor scissor = {
      .load_index = panfrost_fs_viewport_load_index,
      .load_addr = panfrost_viewport_load_addr,
      .load_count = panfrost_viewport_load_count,
      .data = &data,
   };

   pan_nir_lower_fs_viewport_scissor(nir, &scissor);
}

/* 多视口时视口号占 vary 缓冲的固定槽。应用没写 SV_ViewportArrayIndex 时补一条
 * 常量 0 的输出，槽里一定有值，片元阶段的逐视口裁剪按 0 号槽判；不补的话槽里是
 * 缓冲里的旧值，取到的是别人的框。
 *
 * 这条输出排在普通 varying 之前（槽号 23 小于 VAR0），加完按语义重新编号输出，
 * 与编译器排的槽号一致。单视口的绘制不调这里，NIR 与二进制都保持不变。
 */
static void
panfrost_nir_init_viewport_index(nir_shader *nir)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);

   /* 写在出口块的最后：每个顶点执行一次，不受前面的分支影响 */
   b.cursor = nir_after_block_before_jump(nir_impl_last_block(impl));
   nir_store_output(&b, nir_imm_int(&b, 0), nir_imm_int(&b, 0),
                    .write_mask = 0x1,
                    .io_semantics.location = VARYING_SLOT_VIEWPORT,
                    .io_semantics.num_slots = 1,
                    .src_type = nir_type_uint32);

   nir->info.outputs_written |= VARYING_BIT_VIEWPORT;

   nir_recompute_io_bases(nir, nir_var_shader_out);
}

/* 写层号的光栅化程序（顶点着色器、几何链的 rast 段、域的硬件变体）把越界的层号换成 0
 *（pan_tess.h 的 panfrost_nir_clamp_layer_output），比较的上界是本批帧缓冲的层数，占
 * 一格系统值（PAN_SYSVAL_LAYER_COUNT）。不写层号的程序一步不多走，系统值表与二进制
 * 都不变。排在 panfrost_nir_lower_sysvals 之后：新加的读直接按系统值编号写成
 * load_ubo。 */
static void
panfrost_lower_layer_clamp(nir_shader *nir, struct panfrost_sysvals *sysvals)
{
   if (nir->info.stage != MESA_SHADER_VERTEX ||
       !(nir->info.outputs_written & VARYING_BIT_LAYER))
      return;

   if (sysvals->sysval_count + 1 > MAX_SYSVAL_COUNT) {
      static unsigned log_cnt;

      unsigned n = ++log_cnt;
      if (n <= 8 || (n % 64) == 0)
         mesa_loge("panfrost: layer clamp needs one free sysval slot, have 0 of"
                   " %u (#%u); an out-of-range SV_RenderTargetArrayIndex is not"
                   " moved to layer 0",
                   MAX_SYSVAL_COUNT, n);
      return;
   }

   const unsigned slot = sysvals->sysval_count;

   if (panfrost_nir_clamp_layer_output(nir, PAN_UBO_SYSVALS,
                                       slot * PAN_SYSVAL_UBO_STRIDE)) {
      sysvals->sysvals[slot] = PAN_SYSVAL_LAYER_COUNT;
      sysvals->sysval_count++;
   }
}

static void
panfrost_shader_compile(struct panfrost_screen *screen, const nir_shader *ir,
                        struct util_debug_callback *dbg,
                        struct panfrost_shader_key *key, unsigned req_local_mem,
                        struct panfrost_shader_binary *out)
{
   MESA_TRACE_FUNC();

   struct panfrost_device *dev = pan_device(&screen->base);

   nir_shader *s = nir_shader_clone(NULL, ir);

   /* While graphics shaders are preprocessed at CSO create time, compute
    * kernels are not preprocessed until they're cloned since the driver does
    * not get ownership of the NIR from compute CSOs. Do this preprocessing now.
    * Compute CSOs call this function during create time, so preprocessing
    * happens at CSO create time regardless.
    */
   if (mesa_shader_stage_is_compute(s->info.stage)) {
      /* 子组数在进编译器之前换成算式：编译器的降级只认编译时已知的工作组大小，
       * OpenCL 内核不带 reqd_work_group_size 时工作组大小可变，会在那里断言中止。
       * 见 pan_nir_lower_num_subgroups.h。 */
      pan_nir_lower_num_subgroups(s, pan_subgroup_size(dev->arch));

      pan_preprocess_nir(s, panfrost_device_gpu_id(dev));
      pan_nir_lower_texture_early(s, panfrost_device_gpu_id(dev));
      pan_postprocess_nir(s, panfrost_device_gpu_id(dev));
   }

   struct pan_compile_inputs inputs = {
      .gpu_id = panfrost_device_gpu_id(dev),
      .gpu_variant = dev->kmod.dev->props.gpu_variant,
   };

   /* 强制采样数大于 1 且绑了颜色渲染目标时，让片元输出
    * 的 lowering 把写渲染目标用的默认覆盖掩码加宽到全部采样。着色器自己写覆盖
    * （oMask）时 lowering 不加宽，保留客户端的语义。 */
   if (s->info.stage == MESA_SHADER_FRAGMENT)
      inputs.widen_fs_coverage = key->fs.force_any_sample_coverage;

   /* Lower this early so the backends don't have to worry about it */
   if (s->info.stage == MESA_SHADER_FRAGMENT) {
      /* 读层号的片段着色器改读层号原值的副本（pan_tess.h 的
       * panfrost_nir_lower_fs_layer_input）：层号不在 vary 缓冲里，副本在，要在算
       * 固定槽掩码之前换掉输入。不读层号的片段着色器一步不多走。 */
      if (dev->arch >= 9)
         (void)panfrost_nir_lower_fs_layer_input(s);
      /* 线框画的线按原三角形的朝向给正反面（pan_tess.h 的
       * panfrost_nir_lower_fs_polygon_facing），同样要在算固定槽掩码之前换输入 */
      if (key->fs.polygon_facing)
         (void)panfrost_nir_lower_fs_polygon_facing(s);

      inputs.fixed_varying_mask =
         pan_get_fixed_varying_mask(s->info.inputs_read);
   } else if (s->info.stage == MESA_SHADER_VERTEX) {
      /* 内部 XFB 的着色器不走 IDVS：几何着色器之前按计算程序运行的顶点软件变体、
       * 外壳之前的顶点软件变体、域的软件变体，三者都不用 IDVS */
      inputs.no_idvs = s->info.has_transform_feedback_varyings ||
                       key->vs.sw_before_gs || key->vs.sw_before_tcs;

      /* 寄存器另写份：光栅化变体只留片段着色器读的（panfrost_build_vs_key）。
       * 要在下面数固定槽与补输出之前删，outputs_written 随之更新。 */
      if (!inputs.no_idvs)
         (void)panfrost_nir_strip_register_mirrors(s, key->vs.mirror_strip);
      /* 固定槽掩码扣掉 PRIMITIVE_ID 与 LAYER（pan_tess.h 的
       * pan_tess_varying_fixed_mask）：两项的输出写都落进位置流（bifrost 的
       * VA_SHADER_OUTPUT_ATTRIB），不占 vary 缓冲的槽；算进固定槽数的话，写补丁号
       * 或层号的顶点程序——域硬件变体把补丁号交给像素着色器、几何链 rast 段透传
       * 几何着色器的编号或层号、顶点着色器写 SV_RenderTargetArrayIndex——的普通
       * varying 写偏移会比片段着色器读的槽号多一槽（片段着色器读
       * SV_PrimitiveID 走系统值，不是 varying；只读普通 varying 的片段着色器用
       * LD_VAR_BUF，按自己的输入掩码算偏移）。 */
      /* 多视口时视口号占固定槽：应用没写 SV_ViewportArrayIndex 时补一条常量 0 的
       * 输出（见上面的 panfrost_nir_init_viewport_index），片元阶段的逐视口裁剪
       * 按 0 号槽判。单视口的绘制不加，NIR 与二进制都保持不变。应用写了视口号
       * 的程序在任何绘制里都占这个槽，所以只设一个视口时整次绘制也按多视口的变体
       * 编（pan_context.h 的 panfrost_multi_viewport），片元一侧按含视口号的布局读。
       *
       * 不走 IDVS 的变体（流输出、几何着色器之前的软件变体、外壳之前的软件变体）
       * 不写 vary 缓冲，加了会落到别的写路径上，这些变体也不光栅化，不加。 */
      const bool writes_viewport =
         s->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_VIEWPORT);

      if (!writes_viewport &&
          pan_vs_variant_writes_viewport(false, key->vs.multi_viewport,
                                         !inputs.no_idvs))
         panfrost_nir_init_viewport_index(s);

      /* 片段着色器读层号时写层号原值的副本（pan_tess.h 的 PAN_LAYER_COPY_SLOT），
       * 与片元一侧改读副本（panfrost_nir_lower_fs_layer_input）同为 v9 起。不光栅化的
       * 变体不加，理由同上面的视口号。 */
      if (key->vs.fs_reads_layer && !inputs.no_idvs && dev->arch >= 9)
         panfrost_nir_store_layer_copy(s);

      /* 写剔除距离（SV_CullDistance）的光栅化程序另写每个剔除距离的插值量（pan_tess.h
       * 的 panfrost_nir_store_cull_inside），片段着色器按它丢弃整个图元的片元。个数的
       * 取法与片元键的 cull_distance_count 相同，两侧同时有这几个固定槽。不光栅化的
       * 变体不加，理由同上面的视口号。 */
      if (!inputs.no_idvs)
         panfrost_nir_store_cull_inside(
            s, s->info.clip_distance_array_size,
            pan_cull_inside_count(s->info.clip_distance_array_size,
                                  s->info.cull_distance_array_size));

      inputs.fixed_varying_mask =
         pan_tess_varying_fixed_mask(s->info.outputs_written);

      if (s->info.has_transform_feedback_varyings) {
         NIR_PASS(_, s, nir_opt_constant_folding);
         NIR_PASS(_, s, nir_io_add_intrinsic_xfb_info);
         NIR_PASS(_, s, pan_nir_lower_xfb);
      }
   }

   out->binary = UTIL_DYNARRAY_INIT;

   if (s->info.stage == MESA_SHADER_FRAGMENT) {
      if (key->fs.nr_cbufs_for_fragcolor) {
         NIR_PASS(_, s, panfrost_nir_remove_fragcolor_stores,
                  key->fs.nr_cbufs_for_fragcolor);
      }

      /* key 为假时不做额外处理，生成的二进制与不启用双源混合时相同 */
      if (key->fs.dual_src_blend)
         NIR_PASS(_, s, panfrost_nir_lower_tgsi_dual_src);

      if (key->fs.sprite_coord_enable) {
         NIR_PASS(_, s, nir_lower_texcoord_replace_late,
                  key->fs.sprite_coord_enable,
                  true /* point coord is sysval */);
      }

      if (key->fs.clip_plane_enable) {
         /* nir_lower_io 已把输入读降低为 intrinsic，但它的 deref 留在程序里，
          * 不先 DCE 的话死变量清理仍认为 CLIPDIST 输入被引用。TGSI 留下的
          * CLIPDIST 变量不是 nir_lower_clip_fs 接受的 compact 数组，删掉再让
          * 它按本驱动的 vec4 形状重建；原有输入读与新增裁剪读随后一起按语义
          * 重编号。 */
         NIR_PASS(_, s, nir_opt_dce);
         NIR_PASS(_, s, nir_remove_dead_variables, nir_var_shader_in, NULL);
         NIR_PASS(_, s, nir_lower_clip_fs, key->fs.clip_plane_enable,
                  false, true);
         /* 新加的裁剪距离输入的 base 取自 num_inputs；与层号副本、视口号的改写一样
          * 按语义重排，base 与描述符表的编号不会撞上已有的输入 */
         nir_recompute_io_bases(s, nir_var_shader_in);
         inputs.fixed_varying_mask =
            pan_get_fixed_varying_mask(s->info.inputs_read);
      }

      if (key->fs.line_smooth) {
         NIR_PASS(_, s, nir_lower_poly_line_smooth, 16);
         NIR_PASS(_, s, nir_shader_intrinsics_pass,
                  lower_load_poly_line_smooth_enabled,
                  nir_metadata_control_flow, key);
         NIR_PASS(_, s, nir_lower_alu);
      }

      NIR_PASS(_, s, nir_shader_intrinsics_pass,
               lower_sample_mask_writes, nir_metadata_control_flow, NULL);

      /* 只在强制采样数大于 1、绑了颜色渲染目标，且片元
       * 着色器没有自己写覆盖（oMask）时打这一行；加宽本身在
       * pan_nir_lower_fs_outputs 里按 inputs.widen_fs_coverage 做，着色器写 oMask
       * 时走 out.coverage 那一支、不加宽，其余变体不受影响。 */
      if (key->fs.force_any_sample_coverage &&
          !(s->info.outputs_written &
            BITFIELD64_BIT(FRAG_RESULT_SAMPLE_MASK))) {
         static unsigned log_cnt;

         if (++log_cnt == 1) {
            mesa_logi("panfrost: ForcedSampleCount>1 with a render target: "
                      "fragment coverage widened to all samples (logged once "
                      "per process)");
         }
      }

      if (s->info.fs.accesses_pixel_local_storage)
         NIR_PASS(_, s, panfrost_nir_lower_pls, screen);
   }

   if (dev->arch <= 5 && s->info.stage == MESA_SHADER_FRAGMENT) {
      NIR_PASS(_, s, pan_nir_lower_framebuffer, key->fs.rt_formats,
               pan_raw_format_mask_midgard(key->fs.rt_formats), 0,
               panfrost_device_gpu_prod_id(dev) < 0x700);
   }

   if (s->info.stage == MESA_SHADER_VERTEX) {
      NIR_PASS(_, s, nir_inline_sysval,
               nir_intrinsic_load_noperspective_varyings_pan,
               key->vs.noperspective_varyings);
   }

   /* 视口变换按号取值（见上面的 panfrost_nir_lower_vs_viewport_sysvals）：只在写视口号的
    * 光栅化顶点程序上走，其余程序的系统值与二进制都不变。不走 IDVS 的变体（流输出、
    * 几何着色器或外壳之前的软件变体）不光栅化，输出写进缓冲、没有视口变换，视口号由
    * 后面的阶段处理。 */
   const bool vs_viewport_array =
      !inputs.no_idvs && s->info.stage == MESA_SHADER_VERTEX &&
      (s->info.outputs_written & VARYING_BIT_VIEWPORT);

   /* 直调、不经 NIR_PASS：两支各展开一次 NIR_PASS 时本档 clang-cl 对展开里只赋值
    * 不读的进度变量多报一条告警 */
   if (vs_viewport_array) {
      panfrost_nir_lower_vs_viewport_sysvals(s, dev->arch, &out->sysvals);
   } else {
      panfrost_nir_lower_sysvals(s, dev->arch, &out->sysvals);
   }

   if (!inputs.no_idvs)
      panfrost_lower_layer_clamp(s, &out->sysvals);

   /* 片元阶段逐视口裁剪（见上面的 panfrost_lower_fs_viewport_scissor）：只在多视口的
    * 绘制上走，单视口的着色器与二进制都不变。新加的视口号输入要重新算固定槽掩码。 */
   if (s->info.stage == MESA_SHADER_FRAGMENT && key->fs.multi_viewport) {
      panfrost_lower_fs_viewport_scissor(s, &out->sysvals);
      inputs.fixed_varying_mask =
         pan_get_fixed_varying_mask(s->info.inputs_read);
   }

   /* 按剔除距离丢弃整个图元的片元（pan_tess.h 的 panfrost_nir_lower_fs_cull）。排在
    * 上面几段之后编、插在程序最前面：判据要屏幕空间导数，导数在裁剪距离、逐视口裁剪
    * 等任何丢弃之前算。新加的插值量输入要重新算固定槽掩码。 */
   if (s->info.stage == MESA_SHADER_FRAGMENT && key->fs.cull_distance_count) {
      panfrost_nir_lower_fs_cull(s, key->fs.cull_distance_count);
      inputs.fixed_varying_mask =
         pan_get_fixed_varying_mask(s->info.inputs_read);
   }

   /* For now, we only allow pushing the default UBO 0, and the sysval UBO (if
    * present). Both of these are mapped on the CPU, but other UBOs are not.
    * When we switch to pushing UBOs with a compute kernel (or CSF instructions)
    * we can relax this. */
   assert(s->info.first_ubo_is_default_ubo);
   inputs.pushable_ubos = BITFIELD_BIT(0);

   if (out->sysvals.sysval_count != 0) {
      inputs.pushable_ubos |= BITFIELD_BIT(PAN_UBO_SYSVALS);
   }

   /* Lower resource indices */
   NIR_PASS(_, s, panfrost_nir_lower_res_indices, &inputs);
   pan_nir_lower_texture_late(s, inputs.gpu_id);

   if (dev->arch >= 9) {
      /* 键是按阶段的联合体，vs_fixed_varyings 只在片元阶段有意义；别的阶段没有
       * varying 读，这一项不起作用。 */
      inputs.valhall.use_ld_var_buf =
         s->info.stage == MESA_SHADER_FRAGMENT
            ? pan_fs_use_ld_var_buf_linked(s->info.inputs_read,
                                           key->fs.vs_fixed_varyings)
            : panfrost_use_ld_var_buf(s);
      /* Always enable this for GL, it avoids crashes when using unbound
       * resources. */
      inputs.robust_descriptors = true;
   }

   screen->vtbl.compile_shader(s, &inputs, &out->binary, &out->info);

   /* 常量数据接在程序后面（建状态时降成了 PAN_UBO_CONSTANT_DATA 上的读） */
   panfrost_place_constant_data(s, out->sysvals.sysval_count != 0, &out->info,
                                &out->binary, &out->constant_data);

   /* 变体改写了写渲染目标用的覆盖掩码，按"着色器改写
    * 覆盖"处理：绘制描述符的 shader_modifies_coverage、早期深度与前向像素淘汰
    * 的判定都按这一位走。着色器二进制不变。 */
   if (key->fs.force_any_sample_coverage)
      out->info.fs.writes_coverage = true;

   /* Report stats only if we really got the shader compiled */
   if (out->binary.size > 0) {
      if (s->info.stage == MESA_SHADER_VERTEX &&
          out->info.vs.secondary_offset) {
         pan_stats_util_debug(dbg, "MESA_SHADER_POSITION",
                              &out->info.stats);
         pan_stats_util_debug(dbg, "MESA_SHADER_VERTEX",
                              &out->info.stats_idvs_varying);
      } else {
         pan_stats_util_debug(dbg, mesa_shader_stage_name(s->info.stage),
                              &out->info.stats);
      }
   }

   assert(req_local_mem >= out->info.wls_size);
   out->info.wls_size = req_local_mem;

   /* In both clone and tgsi_to_nir paths, the shader is ralloc'd against
    * a NULL context
    */
   ralloc_free(s);
}

void
panfrost_shader_get(struct pipe_screen *pscreen,
                    struct panfrost_pool *shader_pool,
                    struct panfrost_pool *desc_pool,
                    struct panfrost_uncompiled_shader *uncompiled,
                    struct util_debug_callback *dbg,
                    struct panfrost_compiled_shader *state,
                    unsigned req_local_mem)
{
   struct panfrost_screen *screen = pan_screen(pscreen);
   struct panfrost_device *dev = pan_device(pscreen);

   struct panfrost_shader_binary res = {0};

   /* 先从着色器缓存取变体；取不到时编译一个新变体，存进缓存供以后复用。
    * 前端设了运行时缓存的钩子时走运行时缓存，否则走盘上缓存（本构建没有
    * 打开盘上缓存，等于不缓存）。
    */
   if (!panfrost_shader_cache_retrieve(pscreen, uncompiled, &state->key, &res)) {
      panfrost_shader_compile(screen, uncompiled->nir, dbg, &state->key,
                              req_local_mem, &res);

      panfrost_shader_cache_store(pscreen, uncompiled, &state->key, &res);
   }

   state->info = res.info;
   state->sysvals = res.sysvals;
   state->constant_data = res.constant_data;

   if (res.binary.size) {
      state->bin = panfrost_pool_take_ref(
         shader_pool,
         pan_pool_upload_aligned(&shader_pool->base, res.binary.data,
                                 res.binary.size, 128));
   }

   util_dynarray_fini(&res.binary);

   /* Don't upload RSD for fragment shaders since they need draw-time
    * merging for e.g. depth/stencil/alpha. RSDs are replaced by simpler
    * shader program descriptors on Valhall, which can be preuploaded even
    * for fragment shaders. */
   bool upload =
      !(uncompiled->nir->info.stage == MESA_SHADER_FRAGMENT && dev->arch <= 7);
   screen->vtbl.prepare_shader(state, desc_pool, upload);

   panfrost_analyze_sysvals(state);
}

void
panfrost_shader_set_register_mirrors(struct panfrost_uncompiled_shader *so,
                                     uint32_t mask)
{
   if (!so)
      return;
   so->register_mirrors = mask;
   /* 几何着色器的输出由拆出的 rast 程序交给光栅化，另写份在 rast 的输出里，按
    * 同一张表去留（pan_gs.c 的 pan_gs_rast_variant）。 */
   if (so->gs && so->gs->rast)
      so->gs->rast->register_mirrors = mask;
}

void
panfrost_build_vs_key(struct panfrost_context *ctx,
                      struct panfrost_vs_key *key,
                      struct panfrost_uncompiled_shader *uncompiled)
{
   struct panfrost_uncompiled_shader *fs = ctx->uncompiled[MESA_SHADER_FRAGMENT];

   assert(fs != NULL && "too early");

   /* 多视口与单视口是两个变体：前者补视口号的常量 0 输出（固定槽），后者一条
    * 指令都不加。视口或裁剪框的个数跨过 1、或光栅化前最后一个阶段换成写（或
    * 不写）视口号的着色器时，由绘制路径重选变体。片段着色器读层号时写层号的
    * 副本；换绑片段着色器时 panfrost_bind_fs_state 重选顶点着色器的变体。 */
   panfrost_vs_key_link(key, fs->noperspective_varyings,
                        panfrost_multi_viewport(ctx),
                        panfrost_fs_reads_layer(fs));
   /* 阶段之间按寄存器号对接：片段着色器读的寄存器另写份留下，其余删去（见
    * panfrost_vs_key::mirror_strip）。换绑片段着色器时随上面三项一起重选变体。 */
   key->mirror_strip = panfrost_vs_key_mirror_strip(uncompiled, fs);
}

static void
panfrost_build_fs_key(struct panfrost_context *ctx,
                      struct panfrost_fs_key *key,
                      struct panfrost_uncompiled_shader *uncompiled)
{
   const nir_shader *nir = uncompiled->nir;

   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct pipe_framebuffer_state *fb = &ctx->pipe_framebuffer;
   struct pipe_rasterizer_state *rast = (void *)ctx->rasterizer;

   /* gl_FragColor lowering needs the number of colour buffers */
   if (uncompiled->fragcolor_lowered) {
      key->nr_cbufs_for_fragcolor = fb->nr_cbufs;
   }

   /* Point sprite lowering needed on Bifrost and newer */
   if (dev->arch >= 6 && rast && ctx->active_prim == MESA_PRIM_POINTS) {
      key->sprite_coord_enable = rast->sprite_coord_enable;
   }

   /* 光栅化前最后一个阶段写的剔除距离（pan_context.h 的
    * panfrost_fs_cull_distance_count），与光栅状态无关。那个阶段换了由绘制路径按缓存的
    * 键重选（pan_cmdstream.c 的 panfrost_update_active_prim）。 */
   key->cull_distance_count = panfrost_fs_cull_distance_count(ctx);

   /* User clip plane lowering needed everywhere */
   if (rast) {
      /* 光栅状态没打开任何位时，光栅化前最后一个阶段写的裁剪距离全部生效
       *（D3D10 起的规则，见 pan_context.h 的 pan_fs_clip_plane_enable）。那个阶段换了
       * 由绘制路径按缓存的键重选（pan_cmdstream.c 的 panfrost_update_active_prim）。 */
      key->clip_plane_enable = panfrost_fs_clip_plane_enable(ctx);

      if (u_reduced_prim(ctx->active_prim) == MESA_PRIM_LINES)
         key->line_smooth = rast->line_smooth;
   }

   /* 双源混合。混合态换了由 panfrost_bind_blend_state 重选变体 */
   if (uncompiled->tgsi_color1 && ctx->blend &&
       panfrost_blend_reads_src1(&ctx->blend->base))
      key->dual_src_blend = true;

   /* 强制采样数大于 1 且绑了颜色渲染目标时加宽覆盖掩码。
    * 光栅状态与帧缓冲换了由 panfrost_bind_rasterizer_state /
    * panfrost_set_framebuffer_state 重选变体。 */
   key->force_any_sample_coverage =
      pan_fs_force_any_sample_coverage(ctx->rasterizer_force_samples,
                                       ctx->fb_rt_mask != 0);

   /* 多视口与单视口是两个变体：前者编进逐视口裁剪（pan_shader.c 的
    * panfrost_lower_fs_viewport_scissor），后者一段都不编。视口或裁剪框的
    * 个数跨过 1、或光栅化前最后一个阶段换成写（或不写）视口号的着色器时，由
    * 绘制路径重选变体。 */
   key->multi_viewport = panfrost_multi_viewport(ctx);

   /* 光栅化前最后一个阶段写了占 vary 缓冲固定槽的输出时，片段着色器经描述符读
    * varying（pan_tess.h 的 pan_fs_vs_fixed_varyings）。那个阶段换了由绘制路径按缓存
    * 的键重选（pan_cmdstream.c 的 panfrost_update_active_prim）。 */
   key->vs_fixed_varyings = pan_fs_vs_fixed_varyings(
      dev->arch, panfrost_last_vertex_stage_outputs(ctx));

   /* 经多边形模式几何着色器画线框的那一笔，正反面改读原三角形的朝向（pan_tess.h 的
    * panfrost_nir_lower_fs_polygon_facing）。只在 v9 起：几何着色器模拟从 v10 起 */
   key->polygon_facing =
      dev->arch >= 9 && panfrost_fs_polygon_facing(ctx, uncompiled);

   if (dev->arch <= 5) {
      u_foreach_bit(i, (nir->info.outputs_read >> FRAG_RESULT_DATA0)) {
         enum pipe_format fmt = PIPE_FORMAT_R8G8B8A8_UNORM;

         if ((fb->nr_cbufs > i) && fb->cbufs[i].texture)
            fmt = fb->cbufs[i].format;

         if (pan_blendable_formats_v6[fmt].internal)
            fmt = PIPE_FORMAT_NONE;

         key->rt_formats[i] = fmt;
      }
   }
}

static void
panfrost_build_key(struct panfrost_context *ctx,
                   struct panfrost_shader_key *key,
                   struct panfrost_uncompiled_shader *uncompiled)
{
   const nir_shader *nir = uncompiled->nir;

   switch (nir->info.stage) {
   case MESA_SHADER_VERTEX:
      panfrost_build_vs_key(ctx, &key->vs, uncompiled);
      break;
   case MESA_SHADER_FRAGMENT:
      panfrost_build_fs_key(ctx, &key->fs, uncompiled);
      break;
   default:
      break;
   }
}

struct panfrost_compiled_shader *
panfrost_new_variant_locked(struct panfrost_context *ctx,
                            struct panfrost_uncompiled_shader *uncompiled,
                            struct panfrost_shader_key *key)
{
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   struct panfrost_compiled_shader *prog = panfrost_alloc_variant(uncompiled);

   *prog = (struct panfrost_compiled_shader){
      .key = *key,
      .stream_output = uncompiled->stream_output,
   };

   panfrost_shader_get(ctx->base.screen, &ctx->shaders, &ctx->descs, uncompiled,
                       &ctx->base.debug, prog, 0);

   prog->earlyzs = pan_earlyzs_analyze(&prog->info, dev->arch);

   return prog;
}

static void
panfrost_bind_shader_state(struct pipe_context *pctx, void *hwcso,
                           mesa_shader_stage type)
{
   struct panfrost_context *ctx = pan_context(pctx);
   ctx->uncompiled[type] = hwcso;
   ctx->prog[type] = NULL;

   ctx->dirty |= PAN_DIRTY_TLS_SIZE;
   ctx->dirty_shader[type] |= PAN_DIRTY_STAGE_SHADER;

   if (hwcso)
      panfrost_update_shader_variant(ctx, type);
}

void
panfrost_update_shader_variant(struct panfrost_context *ctx,
                               mesa_shader_stage type)
{
   /* No shader variants for compute */
   if (type == MESA_SHADER_COMPUTE)
      return;

   /* We need linking information, defer this */
   if ((type == MESA_SHADER_FRAGMENT && !ctx->uncompiled[MESA_SHADER_VERTEX]) ||
       (type == MESA_SHADER_VERTEX && !ctx->uncompiled[MESA_SHADER_FRAGMENT]))
      return;

   /* Also defer, happens with GALLIUM_HUD */
   if (!ctx->uncompiled[type])
      return;

   /* Match the appropriate variant */
   struct panfrost_uncompiled_shader *uncompiled = ctx->uncompiled[type];
   struct panfrost_compiled_shader *compiled = NULL;

   simple_mtx_lock(&uncompiled->lock);

   struct panfrost_shader_key key = {0};
   panfrost_build_key(ctx, &key, uncompiled);

   util_dynarray_foreach(&uncompiled->variants, struct panfrost_compiled_shader,
                         so) {
      if (memcmp(&key, &so->key, sizeof(key)) == 0) {
         compiled = so;
         break;
      }
   }

   if (compiled == NULL)
      compiled = panfrost_new_variant_locked(ctx, uncompiled, &key);

   ctx->prog[type] = compiled;

   simple_mtx_unlock(&uncompiled->lock);
}

static void
panfrost_bind_vs_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_bind_shader_state(pctx, hwcso, MESA_SHADER_VERTEX);

   /* Fragment shaders are linked with vertex shaders */
   struct panfrost_context *ctx = pan_context(pctx);
   panfrost_update_shader_variant(ctx, MESA_SHADER_FRAGMENT);

   /* 片元阶段的状态随顶点着色器变：片元键取自光栅化前的最后一个阶段的几项（裁剪与
    * 剔除距离、是否写占 vary 缓冲固定槽的输出）会让上面一行换成另一个变体；v9 起
    * 的 varying 描述符按顶点程序的固定槽掩码与输出个数算索引和步长
    *（panfrost_emit_varying_descriptors），只在片元阶段的着色器标脏时重发。 */
   ctx->dirty_shader[MESA_SHADER_FRAGMENT] |= PAN_DIRTY_STAGE_SHADER;
}

static void
panfrost_bind_fs_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_bind_shader_state(pctx, hwcso, MESA_SHADER_FRAGMENT);

   /* Vertex shaders are linked with fragment shaders */
   struct panfrost_context *ctx = pan_context(pctx);
   panfrost_update_shader_variant(ctx, MESA_SHADER_VERTEX);
}

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* TGSI 没有输入类型，tgsi_to_nir 把 VS 输入一律声明成 float vec4，
 * load_input 的 dest_type = float32，bifrost 据此发 LD_ATTR.f32——硬件按属性描述符的
 * 格式把整数顶点格式（*_SINT / *_UINT）转换成浮点。gallium 的约定是纯整数顶点格式
 * 交给着色器的是整数位型（softpipe / llvmpipe 都这样），D3D 着色器（D2D 画字的 VS：
 * R16G16_SINT / R32_SINT 实例数据，I2F / ISHR / 原样转给 flat 变量）读到的就全错了。
 * 因此把类型设为 uint32：LD_ATTR 用 .auto（Valhall ISA："32-bit type based on descriptor
 * format"），浮点 / 归一化格式照旧得浮点，整数格式得原样整数。只动 TGSI 来的 VS
 *（d3d10umd 等），GLSL / SPIR-V 的类型信息完整，不受影响；PanVK 不走这里。 */
static bool
retype_tgsi_vs_input(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   /* 软件顶点变体的属性读取已换成 load_attribute_pan（pan_gs.c 的
    * panfrost_gs_vs_sw_nir），一样改 */
   if ((intr->intrinsic != nir_intrinsic_load_input &&
        intr->intrinsic != nir_intrinsic_load_attribute_pan) ||
       nir_intrinsic_dest_type(intr) != nir_type_float32)
      return false;

   nir_intrinsic_set_dest_type(intr, nir_type_uint32);
   return true;
}

bool
panfrost_nir_retype_tgsi_vs_inputs(nir_shader *nir)
{
   if (nir->info.stage != MESA_SHADER_VERTEX)
      return false;

   return nir_shader_intrinsics_pass(nir, retype_tgsi_vs_input,
                                     nir_metadata_all, NULL);
}

/* 双源混合。D3D 的 PS 把 src1 写在 o1，d3d10umd 译成 TGSI 的
 * COLOR[1]；TGSI 不带"这是双源"的信息，tgsi_to_nir 只能落成普通的
 * FRAG_RESULT_DATA1（tgsi_to_nir.c 的 dual_src_blend 写死 false）。gallium 的
 * 约定是混合态 rt0 读 SRC1 因子时第二个颜色输出就是 src1（softpipe
 * sp_quad_blend.c 取 output.color[cbuf + 1]；llvmpipe 把混合态放进 FS 变体
 * key）。panfrost 只有见到 DATA0 + dual_source_blend_index = 1 才发 blend2_pan
 * 把 src1 交给混合着色器（pan_nir_lower_fs_outputs.c、pan_blend.c 的
 * load_blend_input_pan index 1 = r4-r7），否则混合着色器读到的 src1 是空的
 *（开发板 probe d2d_dualsrc 全 0）。这里在 dual_src_blend 变体上把 DATA1 改过去。 */
static bool
lower_tgsi_dual_src_store(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_store_output)
      return false;

   nir_io_semantics sem = nir_intrinsic_io_semantics(intr);
   if (sem.location != FRAG_RESULT_DATA1)
      return false;

   sem.location = FRAG_RESULT_DATA0;
   sem.dual_source_blend_index = 1;
   nir_intrinsic_set_io_semantics(intr, sem);
   return true;
}

bool
panfrost_nir_lower_tgsi_dual_src(nir_shader *nir)
{
   if (nir->info.stage != MESA_SHADER_FRAGMENT ||
       !(nir->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_DATA1)))
      return false;

   bool progress = nir_shader_intrinsics_pass(nir, lower_tgsi_dual_src_store,
                                              nir_metadata_all, NULL);

   /* rt1 不再有输出：DCD 的 render_target_mask 只留 rt0（pan_csf.c），
    * BLEND 也不必为多个 RT 多拷一次寄存器（bifrost_compile.c 的 DATA1 判断） */
   nir->info.outputs_written &= ~BITFIELD64_BIT(FRAG_RESULT_DATA1);
   return progress;
}

/* rt0 开着混合且四个因子里有 SRC1_* / INV_SRC1_*（logicop 开时
 * 不混合，不算）。收 pipe_blend_state（panfrost_blend_state 的 base），单测可直接调 */
bool
panfrost_blend_reads_src1(const struct pipe_blend_state *b)
{
   return b && !b->logicop_enable && b->rt[0].blend_enable &&
          util_blend_state_is_dual(b, 0);
}

/* TGSI 顶点着色器（d3d10umd）的流输出声明只在 pipe_stream_output_info 里，tgsi_to_nir
 * 不生成 nir->xfb_info。转换与几何链同一份（pan_gs.h 的 panfrost_xfb_from_decl），
 * 几何着色器模拟开着（内部直通几何着色器写）与关着（硬件 XFB 程序写）步长上限相同。
 * d3d10umd 的离线单测调本入口。 */
bool
panfrost_nir_xfb_from_stream_output(nir_shader *nir,
                                    const struct pipe_stream_output_info *so)
{
   return panfrost_xfb_from_decl(nir, so);
}

/* 硬件 XFB 程序（顶点着色器当计算着色器写流输出缓冲，只在几何着色器模拟关着时编）
 * 从 I/O lowering 之后、pan_postprocess_nir 之前的 NIR 另克隆一份，先把 store_output
 * 全换成 store_global：postprocess 里的 nir_lower_viewport_transform 把位置输出改写成
 * 屏幕坐标，D3D / GL 要的是顶点着色器写出的裁剪空间原值。克隆上已经没有
 * store_output，postprocess 无从改写；panfrost_shader_compile 再运行一遍这两步时什么也
 * 不做。arch 不影响结果（各架构同一做法），留着是 d3d10umd 离线单测用的签名。 */
nir_shader *
panfrost_nir_clone_for_xfb(const nir_shader *nir, void *mem_ctx,
                           UNUSED unsigned arch)
{
   nir_shader *x = nir_shader_clone(mem_ctx, nir);

   NIR_PASS(_, x, nir_opt_constant_folding);
   NIR_PASS(_, x, nir_io_add_intrinsic_xfb_info);
   NIR_PASS(_, x, pan_nir_lower_xfb);
   return x;
}

/* 建图形着色器的 CSO 并预编一个变体。register_mirrors 是前端的寄存器另写份掩码
 *（panfrost_uncompiled_shader::register_mirrors，只有顶点着色器在这里用），在预编之前
 * 记上：预编的键照绘制时的 panfrost_build_vs_key 取另写份的去留，像素着色器未知时按
 * 一份都不读（panfrost_vs_key_mirror_strip 的 fs 为 NULL）。前端只给系统值所在的寄存器
 * 另写，像素着色器通常按系统值读它们，所以这正是绘制时的键，同一个顶点着色器不会
 * 因为另写份再编一次。gallium 的建状态入口传 0（全部留下）。 */
static void *
pan_create_shader_state(struct pipe_context *pctx,
                        const struct pipe_shader_state *cso,
                        uint32_t register_mirrors)
{
   MESA_TRACE_FUNC();
   const uint64_t timing_cso = pan_batch_timing_begin();

   nir_shader *nir = (cso->type == PIPE_SHADER_IR_TGSI)
                        ? tgsi_to_nir(cso->tokens, pctx->screen, false)
                        : cso->ir.nir;

   /* tgsi_to_nir() 对无法翻译的 TGSI 返回 NULL；把失败报给前端
    *（create_*_state 返回 NULL 即失败）。 */
   if (!nir)
      return NULL;

   /* TGSI VS 的流输出声明 → xfb_info（在算 NIR 摘要之前，带不带流输出是两份着色器）。
    * 不带流输出时一步不多走 */
   const bool gs_enabled = pan_screen(pctx->screen)->gs_enabled;

   if (cso->type == PIPE_SHADER_IR_TGSI && cso->stream_output.num_outputs &&
       nir->info.stage == MESA_SHADER_VERTEX &&
       !panfrost_xfb_from_decl(nir, &cso->stream_output)) {
      ralloc_free(nir);
      return NULL;
   }

   struct panfrost_uncompiled_shader *so = panfrost_alloc_shader(nir);

   /* The driver gets ownership of the nir_shader for graphics. The NIR is
    * ralloc'd. Free the NIR when we free the uncompiled shader.
    */
   ralloc_steal(so, nir);

   so->stream_output = cso->stream_output;
   so->nir = nir;
   if (nir->info.stage == MESA_SHADER_VERTEX)
      so->register_mirrors = register_mirrors;

   /* VS 软件变体接外壳的那一份在绘制时另编
    *（panfrost_gs_compile_vs_sw），输入类型的改型只对 TGSI 来的 VS 做，建时的
    * 取值记下来（panfrost_uncompiled_shader::from_tgsi） */
   so->from_tgsi = cso->type == PIPE_SHADER_IR_TGSI;

   /* 见 panfrost_nir_lower_tgsi_dual_src */
   so->tgsi_color1 = cso->type == PIPE_SHADER_IR_TGSI &&
                     nir->info.stage == MESA_SHADER_FRAGMENT &&
                     (nir->info.outputs_written &
                      BITFIELD64_BIT(FRAG_RESULT_DATA1));

   /* PLS lowering is not taken care of by glsl_to_nir(), so do it here. */
   if (nir->info.stage == MESA_SHADER_FRAGMENT &&
       nir->info.fs.accesses_pixel_local_storage) {
      /* Try to optimize the case where inout PLS vars are never
       * read/written to. Needs to be called before
       * nir_lower_io_vars_to_temporaries() because the copy_derefs
       * inserted there prevent us from detecting PLS usage.
       */
      NIR_PASS(_, nir, nir_downgrade_pls_vars);

      /* Lower PLS vars to temporaries before we lower IOs. */
      NIR_PASS(_, nir, nir_lower_io_vars_to_temporaries,
               nir_shader_get_entrypoint(nir), nir_var_any_pixel_local);

      /* We need to lower all the copy_deref's introduced by lower_io_to-
       * _temporaries before calling nir_lower_io.
       */
      NIR_PASS(_, nir, nir_split_var_copies);
      NIR_PASS(_, nir, nir_lower_var_copies);
      NIR_PASS(_, nir, nir_lower_global_vars_to_local);

      /* Lower all PLS IOs. */
      NIR_PASS(_, nir, nir_lower_io, nir_var_any_pixel_local, glsl_type_size,
               0);

      /* Lower and remove dead derefs and variables to clean up the IR. */
      NIR_PASS(_, nir, nir_lower_vars_to_ssa);
      NIR_PASS(_, nir, nir_opt_dce);
      NIR_PASS(_, nir, nir_remove_dead_variables, nir_var_function_temp, NULL);

      /* Re-run gather_info() to get the latest accesses_pixel_local_storage
       * state.
       */
      nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   }

   /* gl_FragColor needs to be lowered before lowering I/O, do that now */
   if (nir->info.stage == MESA_SHADER_FRAGMENT &&
       nir->info.outputs_written & BITFIELD_BIT(FRAG_RESULT_COLOR)) {

      NIR_PASS(_, nir, nir_lower_fragcolor,
               nir->info.fs.color_is_dual_source ? 1 : 8);
      so->fragcolor_lowered = true;
   }

   /* 按动态下标读的大常量表挪进着色器常量数据，不进线程栈
    * （pan_nir_lower_constant_data.c）。挪表要在 pan_preprocess_nir 之前，那里的
    * nir_lower_vars_to_scratch 会把它们放进栈；改读要在它之后，常量下标的读先由那里
    * 的常量折叠折回立即数。 */
   panfrost_nir_move_large_constants(nir);

   /* Then run the suite of lowering and optimization, including I/O lowering */
   struct panfrost_device *dev = pan_device(pctx->screen);
   pan_preprocess_nir(nir, panfrost_device_gpu_id(dev));
   pan_nir_lower_texture_early(nir, panfrost_device_gpu_id(dev));
   panfrost_nir_lower_load_constant(nir);

   NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
            glsl_type_size, nir_lower_io_use_interpolated_input_intrinsics);

   /* 硬件 XFB 程序只在几何着色器模拟关着时编（开着时顶点着色器的流输出由内部直通
    * 几何着色器写，生成器从 nir->xfb_info 取声明）。它在 postprocess 之前克隆（见
    * panfrost_nir_clone_for_xfb），之后各步与主程序一样走一遍。不编时 xfb_nir 为
    * NULL，下面多出的分支都不进 */
   nir_shader *xfb_nir = nir->xfb_info && !gs_enabled
                            ? panfrost_nir_clone_for_xfb(nir, NULL, dev->arch)
                            : NULL;

   /* 软件变体的源 NIR（GS 默认打开时，v10+；RK_GS=0 时不留）：在 postprocess 之前
    * 克隆并做软件变体自己的降低，挂在 CSO 下。两份软件变体（接几何链、接外壳）都从
    * 这一份克隆编，位置因此是裁剪空间原值（postprocess 的视口变换只属于硬件变体）。
    * 输出掩码在这里取：poly_nir_lower_vs_before_gs 按此刻的 outputs_written 排顶点
    * 输出缓冲，之后的 postprocess 可能重收 shader_info。 */
   if (nir->info.stage == MESA_SHADER_VERTEX &&
       pan_screen(pctx->screen)->gs_enabled) {
      so->vs_sw_nir = panfrost_gs_vs_sw_nir(nir, so);
      so->vs_sw_outputs = so->vs_sw_nir->info.outputs_written;
   }

   pan_postprocess_nir(nir, panfrost_device_gpu_id(dev));
   if (xfb_nir)
      pan_postprocess_nir(xfb_nir, panfrost_device_gpu_id(dev));

   /* 见 panfrost_nir_retype_tgsi_vs_inputs。.auto 只在 Bifrost 起有 */
   if (cso->type == PIPE_SHADER_IR_TGSI && dev->arch >= 6) {
      NIR_PASS(_, nir, panfrost_nir_retype_tgsi_vs_inputs);
      if (xfb_nir)
         NIR_PASS(_, xfb_nir, panfrost_nir_retype_tgsi_vs_inputs);
   }

   if (nir->info.stage == MESA_SHADER_FRAGMENT) {
      so->noperspective_varyings =
         pan_nir_collect_noperspective_varyings_fs(nir);
      /* 读的通用输入 v0..v31（VARYING_SLOT_VAR0 起），上一阶段的寄存器另写份按它
       * 去留（panfrost_vs_key_mirror_strip）。 */
      so->generic_inputs_read =
         (uint32_t)(nir->info.inputs_read >> VARYING_SLOT_VAR0);
   }

   unsigned attrib_offset = 0;
   if (nir->info.stage == MESA_SHADER_VERTEX && dev->arch <= 7) {
      /* Vertex shaders get passed images through the vertex attribute
       * descriptor array. We need to add an offset to all image intrinsics so
       * they point to the right attribute.
       */
      attrib_offset += util_bitcount64(nir->info.inputs_read);
      NIR_PASS(_, nir, pan_nir_lower_image_index, attrib_offset);
      if (xfb_nir)
         NIR_PASS(_, xfb_nir, pan_nir_lower_image_index, attrib_offset);
   }
   if (dev->arch >= 6 && dev->arch <= 7) {
      /* Bifrost needs to use attributes to access texel buffers. We place these
       * after images, which are also accessed using attributes. */
      attrib_offset += BITSET_LAST_BIT(nir->info.images_used);
      NIR_PASS(_, nir, pan_nir_lower_texel_buffer_fetch_index, attrib_offset);
      if (xfb_nir)
         NIR_PASS(_, xfb_nir, pan_nir_lower_texel_buffer_fetch_index,
                  attrib_offset);
   }

   /* If this shader uses transform feedback, compile the transform
    * feedback program. This is a special shader variant.
    */
   struct panfrost_context *ctx = pan_context(pctx);

   if (xfb_nir) {
      so->xfb = calloc(1, sizeof(struct panfrost_compiled_shader));
      so->xfb->key.vs.is_xfb = true;

      /* 用 postprocess 之前降好的克隆编 XFB 程序（编完换回主 NIR） */
      so->nir = xfb_nir;
      panfrost_shader_get(ctx->base.screen, &ctx->shaders, &ctx->descs, so,
                          &ctx->base.debug, so->xfb, 0);
      so->nir = nir;
      ralloc_free(xfb_nir);
      xfb_nir = NULL;

      /* Since transform feedback is handled via the transform
       * feedback program, the original program no longer uses XFB
       */
      nir->info.has_transform_feedback_varyings = false;
   } else if (nir->xfb_info) {
      /* 几何着色器模拟开着：流输出由内部直通几何着色器写，硬件顶点程序本身不写 */
      nir->info.has_transform_feedback_varyings = false;
   }

   /* 接几何链的软件变体在这里预编（槽 vs_sw）；接外壳的那一份在第一次细分绘制时
    * 从同一份源 NIR 编进另一个槽（vs_sw_tcs，pan_cmdstream.c 的细分路径取）。 */
   if (so->vs_sw_nir)
      panfrost_gs_compile_vs_sw(ctx, so, MESA_SHADER_GEOMETRY);

   /* Compile the program. We don't use vertex shader keys, so there will
    * be no further vertex shader variants. We do have fragment shader
    * keys, but we can still compile with a default key that will work most
    * of the time.
    */
   struct panfrost_shader_key key = {0};

   /* gl_FragColor lowering needs the number of colour buffers on desktop
    * GL, where it acts as an implicit broadcast to all colour buffers.
    *
    * However, gl_FragColor is a legacy feature, so assume that if
    * gl_FragColor is used, there is only a single render target. The
    * implicit broadcast is neither especially useful nor required by GLES.
    */
   if (so->fragcolor_lowered)
      key.fs.nr_cbufs_for_fragcolor = 1;

   if (nir->info.stage == MESA_SHADER_VERTEX)
      key.vs.mirror_strip = panfrost_vs_key_mirror_strip(so, NULL);

   /* Creating a CSO is single-threaded, so it's ok to use the
    * locked function without explicitly taking the lock. Creating a
    * default variant acts as a precompile.
    */
   panfrost_new_variant_locked(ctx, so, &key);

   /* 分类计时：建 CSO（含编译）的时间与个数，个数按阶段分开（顶点与像素）。
    * 这一段落在 D3D9 前端两次绑定之间，所以记在设备上，由下一次建批取走。 */
   if (timing_cso) {
      pan_batch_timing_add(&dev->timing.cso_ns, timing_cso);
      if (nir->info.stage == MESA_SHADER_VERTEX)
         dev->timing.cso_vs_new++;
      else if (nir->info.stage == MESA_SHADER_FRAGMENT)
         dev->timing.cso_fs_new++;
   }

   return so;
}

static void *
panfrost_create_shader_state(struct pipe_context *pctx,
                             const struct pipe_shader_state *cso)
{
   return pan_create_shader_state(pctx, cso, 0);
}

void *
panfrost_create_shader_state_mirrored(struct pipe_context *pctx,
                                      mesa_shader_stage stage,
                                      const struct pipe_shader_state *cso,
                                      uint32_t register_mirrors)
{
   switch (stage) {
   case MESA_SHADER_VERTEX:
      return pan_create_shader_state(pctx, cso, register_mirrors);
   case MESA_SHADER_GEOMETRY:
      return panfrost_gs_create_state_mirrored(pctx, cso, register_mirrors);
   case MESA_SHADER_TESS_EVAL: {
      /* 域着色器的两种变体都在绘制时按键编，没有预编：建完再记 */
      void *so =
         pctx->create_tes_state ? pctx->create_tes_state(pctx, cso) : NULL;

      panfrost_shader_set_register_mirrors(so, register_mirrors);
      return so;
   }
   default:
      mesa_loge("panfrost: shader state with register mirrors 0x%x NOT created:"
                " stage %s has no register mirrors (only vertex, geometry and"
                " domain shaders do)",
                register_mirrors, mesa_shader_stage_name(stage));
      return NULL;
   }
}

void
panfrost_delete_shader_state(struct pipe_context *pctx, void *so)
{
   struct panfrost_uncompiled_shader *cso =
      (struct panfrost_uncompiled_shader *)so;

   /* 前端删 CSO 前应当先解绑，但绘制失败路径与效果框架的
    * 释放次序不能保证。删掉还绑着的 CSO 会把 ctx->uncompiled[] / ctx->prog[]
    * 留成悬空指针：下一次绘制按 ctx->prog[st]->info 发描述符或取纹理数，
    * 读的是已释放的变体（开发板 Instancing / SkinnedMesh 的 c0000005 就落在
    * panfrost_update_shader_state 与 panfrost_emit_texture_descriptors 的
    * info 读取上）。这里按 CSO 与变体数组归属把各阶段清空，与
    * panfrost_delete_gs_state 对 GEOMETRY 的处理同一口径。 */
   if (pctx) {
      struct panfrost_context *ctx = pan_context(pctx);
      const void *variants_data = util_dynarray_begin(&cso->variants);
      const size_t variants_bytes =
         util_dynarray_num_elements(&cso->variants,
                                    struct panfrost_compiled_shader) *
         sizeof(struct panfrost_compiled_shader);

      for (unsigned st = 0; st < MESA_SHADER_STAGES; ++st) {
         if (!panfrost_shader_slot_bound_to(ctx->uncompiled[st], ctx->prog[st],
                                            cso, variants_data,
                                            variants_bytes))
            continue;

         static unsigned logged;
         if (p_atomic_inc_return(&logged) <= 4) {
            mesa_logw("panfrost: deleting shader %p still bound to stage %u "
                      "(uncompiled %p, prog %p): unbinding it",
                      (void *)cso, st, (void *)ctx->uncompiled[st],
                      (void *)ctx->prog[st]);
         }
         ctx->uncompiled[st] = NULL;
         ctx->prog[st] = NULL;
      }
   }

   util_dynarray_foreach(&cso->variants, struct panfrost_compiled_shader, so) {
      panfrost_bo_unreference(so->bin.bo);
      panfrost_bo_unreference(so->state.bo);
      panfrost_bo_unreference(so->linkage.bo);
   }

   if (cso->xfb) {
      panfrost_bo_unreference(cso->xfb->bin.bo);
      panfrost_bo_unreference(cso->xfb->state.bo);
      panfrost_bo_unreference(cso->xfb->linkage.bo);
      free(cso->xfb);
   }

   /* 顶点着色器的两份软件变体；源 NIR（vs_sw_nir）挂在 CSO 下，随下面的 ralloc_free 释放 */
   struct panfrost_compiled_shader *sw_variants[] = {cso->vs_sw, cso->vs_sw_tcs};

   for (unsigned i = 0; i < ARRAY_SIZE(sw_variants); i++) {
      if (!sw_variants[i])
         continue;

      panfrost_bo_unreference(sw_variants[i]->bin.bo);
      panfrost_bo_unreference(sw_variants[i]->state.bo);
      panfrost_bo_unreference(sw_variants[i]->linkage.bo);
      free(sw_variants[i]);
   }

   simple_mtx_destroy(&cso->lock);

   ralloc_free(so);
}

/*
 * Create a compute CSO. As compute kernels do not require variants, they are
 * precompiled, creating both the uncompiled and compiled shaders now.
 */
static void *
panfrost_create_compute_state(struct pipe_context *pctx,
                              const struct pipe_compute_state *cso)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_uncompiled_shader *so = panfrost_alloc_shader(cso->prog);
   struct panfrost_compiled_shader *v = panfrost_alloc_variant(so);
   memset(v, 0, sizeof *v);

   assert(cso->ir_type == PIPE_SHADER_IR_NIR && "TGSI kernels unsupported");

   panfrost_shader_get(pctx->screen, &ctx->shaders, &ctx->descs, so,
                       &ctx->base.debug, v, cso->static_shared_mem);

   /* The NIR becomes invalid after this. For compute kernels, we never
    * need to access it again. Don't keep a dangling pointer around.
    */
   ralloc_free((void *)so->nir);
   so->nir = NULL;

   return so;
}

static void
panfrost_bind_compute_state(struct pipe_context *pipe, void *cso)
{
   struct panfrost_context *ctx = pan_context(pipe);
   struct panfrost_uncompiled_shader *uncompiled = cso;

   ctx->uncompiled[MESA_SHADER_COMPUTE] = uncompiled;

   ctx->prog[MESA_SHADER_COMPUTE] =
      uncompiled ? util_dynarray_begin(&uncompiled->variants) : NULL;
}

static void
panfrost_get_compute_state_info(struct pipe_context *pipe, void *cso,
                                struct pipe_compute_state_object_info *info)
{
   struct panfrost_device *dev = pan_device(pipe->screen);
   struct panfrost_uncompiled_shader *uncompiled = cso;
   struct panfrost_compiled_shader *cs =
      util_dynarray_begin(&uncompiled->variants);

   info->max_threads = pan_compute_max_thread_count(&dev->kmod.dev->props,
                                                    cs->info.work_reg_count);
   info->private_memory = cs->info.tls_size;
   info->simd_sizes = pan_subgroup_size(dev->arch);
   info->preferred_simd_size = info->simd_sizes;
}

void
panfrost_shader_context_init(struct pipe_context *pctx)
{
   pctx->create_vs_state = panfrost_create_shader_state;
   pctx->delete_vs_state = panfrost_delete_shader_state;
   pctx->bind_vs_state = panfrost_bind_vs_state;

   pctx->create_fs_state = panfrost_create_shader_state;
   pctx->delete_fs_state = panfrost_delete_shader_state;
   pctx->bind_fs_state = panfrost_bind_fs_state;

   pctx->create_compute_state = panfrost_create_compute_state;
   pctx->bind_compute_state = panfrost_bind_compute_state;
   pctx->get_compute_state_info = panfrost_get_compute_state_info;
   pctx->delete_compute_state = panfrost_delete_shader_state;

   panfrost_gs_context_init(pctx); /* GS 默认打开（v10+），RK_GS=0 时不挂 GS 钩子 */

   /* 外壳与域两个阶段的钩子。与 GS 同一个开关（v10 且 RK_GS 不
    * 为 0），关时七个钩子都不挂，前端判空后拒绝建这两个阶段的着色器 */
   panfrost_tess_context_init(pctx);
}
