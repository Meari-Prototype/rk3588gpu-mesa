/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 外壳（TCS）与域（TES）两个阶段的 pipe 钩子。
 *
 * Mali 没有细分单元，两个阶段与几何着色器一样交给 src/poly 改写：外壳按计算程序运行，
 * 域按读参数缓冲的顶点程序（IDVS）运行。建状态只把七个钩子接上、把两个阶段的对象建
 * 起来，编译推迟到绘制——与几何着色器的做法相同（建状态时不收编译产物，绘制接线单
 * 按各自的键现编），所以建状态读到的只有声明。
 *
 * 外壳的计算变体在这里编（panfrost_tcs_compile）：NIR 一侧走
 * pan_tess.h 的 panfrost_tcs_compile_nir（nir_lower_io → poly_nir_lower_tcs → 计算
 * 程序 → poly 内部指令降低），bifrost 侧走 pan_gs.c 的 panfrost_compile_one_variant 一套；
 * 变体按（外壳，输入控制点数）缓存在状态对象上。编译入口以函数形式就位，单测离线
 * 调的是 NIR 一侧；派发由绘制接线（pan_cmdstream.c）经 pan_csf.c 的
 * csf_launch_tess_vs_hull 做。
 *
 * 开关用 RK_GS，没有另设一个细分开关，理由写在 pan_tess_caps.h 的文件头注与
 * rk3588gpu-win/docs/d3d11/tessellation/pan-stages/design.md：两个阶段与几何着色器的模拟共用软件
 * 顶点着色器与计算派发链。
 *
 * 域的硬件变体由 panfrost_tes_compile 编：NIR 一侧走 pan_tess.h 的
 * panfrost_tes_compile_nir（nir_lower_io → poly_nir_lower_tes(nir, true) → 点大小
 * 写挪槽 → poly 内部指令降低），再补图形阶段在 CSO 建时做的那几步预处理与后处理，
 * 按顶点程序（IDVS）编；编译键与普通顶点着色器同一取法（panfrost_build_vs_key），
 * 变体按（编译键，点模式，像素着色器读图元编号）缓存；寄存器另写份的去留
 *（mirror_strip）在编译键里。
 *
 * 域的软件变体由 panfrost_tes_compile_sw 编：NIR 一侧走
 * pan_tess.h 的 panfrost_tes_sw_compile_nir（poly_nir_lower_tes(nir, false) →
 * poly_nir_lower_vs_before_gs → 越界线程判断 → poly 内部指令降低），补同样的预处理
 * 与后处理，按非 IDVS 的顶点程序编、由计算作业派发；细分接几何着色器与流输出时用。
 *
 * 细分器内核的派发包装（panfrost_tess_launch_kernel 与 panfrost_tess_launch_prefix_sum）
 * 在 pan_csf.c：内核是 Vulkan 细分那一份 libpan 预编译程序（主仓库 mesa/pregen/ 的编号
 * 52～56），参数结构与派发宏随产物一起给出，包装只按域选程序、按补丁数算网格、经
 * panfrost_launch_precomp 派发。包装不放在本文件——本文件在 meson 的 files_panfrost 里
 * 按中性编译（不带 -DPAN_ARCH），#if PAN_ARCH >= 10 的段会被整段排除，产物里没有符号；
 * 按架构编译的 pan_csf.c 已 include pan_precomp.h。细分三段（计数 → 前缀和 → 写域点）
 * 的派发次序与段间等待也在 pan_csf.c（csf_launch_tess_tessellator）。
 *
 * 每笔绘制的计划在 pan_tess_plan.h（纯函数），由本文件的 panfrost_tess_plan_draw
 * 汇总上下文与外壳的取值后调用：计算每实例补丁数、补丁总数、各缓冲的字节数与三段
 * 网格。拒绝时写原因与失败取值；没有补丁是合法的空绘制，不分配也不派发。
 *
 * 带索引的补丁绘制由 GPU 取索引（panfrost_tess_index_buffer）：poly_vertex_params
 * 指应用的索引缓冲（起始索引处），软件顶点着色器按派发线程号取索引再加基准顶点，
 * 属性偏移给 0；补丁拓扑是列表拓扑，图元重启不适用（0xFFFF 与 0xFFFFFFFF 是普通
 * 索引值）。CPU 不读索引缓冲。
 *
 * 顶点与外壳两段的准备在本文件（panfrost_tess_chain_vs_hull）：
 * 分配五块缓冲、按计划与两个阶段的声明填并上传 poly_vertex_params 与
 * poly_tess_params（填法是 pan_tess_chain.h 的纯函数，驱动与单测共用）、把 sysval
 * 要的两份参数地址记进上下文。派发本体在 pan_csf.c（GENX(csf_launch_tess_vs_hull)，
 * 按架构编译，段间等待与缓存维护由它里面的 csf_xfb_barrier 完成）；本文件不接
 * 绘制路径，panfrost_draw_vbo 对补丁拓扑的转接在 pan_cmdstream.c 做。
 */
// 文档：D11-TESS

#include "pan_tess.h"

#include "nir/tgsi_to_nir.h"
#include "util/log.h"
#include "util/os_misc.h"
#include "util/u_atomic.h"
#include "util/u_dynarray.h"
#include "util/u_inlines.h"
#include "util/u_memory.h"
#include "pan_bo.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_gs.h"
#include "pan_index_range.h"
#include "pan_nir.h"
#include "pan_screen.h"
#include "pan_tess_caps.h"
#include "pan_sidefx.h"
#include "pan_tess_chain.h"

/* 每个外壳 / 域状态一行日志用的序号（两个阶段合用一条序号线，与 pan_gs.c 的
 * serial_counter 同用法）：前 16 个各一行，之后每 64 个一行 */
static unsigned tess_serial_counter;

/* RK_TESS_FACTORS=1：只在取数时开的开关（缺省关）。打开时每笔直接补丁绘制登记一条
 *（panfrost_tess_note_factors），flush 交出批次之后读回每个补丁的细分因子打进日志
 *（panfrost_tess_log_factors），用来判"每补丁的因子是不是读到了对的那一份"。每次读
 * 环境变量，与 RK_GS 同一口径（进程生命周期内不变，不缓存）。 */
static bool
pan_tess_factors_enabled(void)
{
   const char *v = os_get_option("RK_TESS_FACTORS");

   return v && strcmp(v, "0") != 0;
}

/* 登记这一笔的外壳输出缓冲：它在批内存池里，批次提交后池 BO 会被放回缓存或释放，
 * 所以另持一份池 BO 的引用（同 heap 诊断，panfrost_tess_batch_heap）。持的是缓冲
 * 所在的那块池 BO，按 CPU 地址在池登记的 BO 里找（同 pan_csf.c 的
 * csf_oom_report_defer）：分配之后同批的其他分配可能已让池换了一块当前 BO
 *（batch->pool.transient_bo），不能取它。找不到时不登记，写一行原因。 */
static void
panfrost_tess_note_factors(struct panfrost_batch *batch, const void *cpu,
                           uint64_t gpu, unsigned patches, unsigned stride)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_bo *pool_bo = NULL;

   util_dynarray_foreach(&batch->pool.bos, struct panfrost_bo *, bo) {
      const uint8_t *base = (*bo)->ptr.cpu;

      if (base && (const uint8_t *)cpu >= base &&
          (const uint8_t *)cpu < base + panfrost_bo_size(*bo)) {
         pool_bo = *bo;
         break;
      }
   }

   if (!pool_bo) {
      static unsigned skip_counter;
      const unsigned nskip = p_atomic_inc_return(&skip_counter);
      if (nskip <= 16 || (nskip % 64) == 0) {
         mesa_logw("panfrost: tess factors NOT read back for batch #%llu"
                   " (failure %u): the hull output buffer (cpu %p) is in none"
                   " of the batch pool's BOs",
                   (unsigned long long)batch->seqnum, nskip, cpu);
      }
      return;
   }

   const struct pan_tess_factor_diag e = {
      .bo = pool_bo,
      .cpu = cpu,
      .gpu = gpu,
      .patches = patches,
      .stride = stride,
   };

   panfrost_bo_reference(pool_bo);
   util_dynarray_append(&ctx->tess.factor_diag, e);
}

/* 读回并打印登记过的每补丁因子：外壳输出缓冲的每补丁头 6 个 float 是外壳写的
 * outer[0..3] 与 inner[0..1]（poly_nir_lower_tess.c 的 lower_tcs_impl，槽算式见
 * rk3588gpu-win/docs/d3d11/tessellation/pan-stages/design.md 的"因子槽落点对照"）。在批次交出之后
 * 调（panfrost_tess_heap_diag_check）：先等池 BO 上的 GPU 写完，再读 CPU 映射，读完
 * 放引用。每个补丁一行。 */
static void
panfrost_tess_log_factors(struct panfrost_context *ctx)
{
   util_dynarray_foreach(&ctx->tess.factor_diag, struct pan_tess_factor_diag, e) {
      /* 等待失败（设备已移除）时缓冲里不是外壳写的结果：不读，只放引用 */
      if (!panfrost_bo_wait(e->bo, INT64_MAX, false)) {
         mesa_logw("panfrost: tess factors NOT read back: wait for the hull"
                   " output buffer failed (tcs buffer 0x%llx, %u patches)",
                   (unsigned long long)e->gpu, e->patches);
         panfrost_bo_unreference(e->bo);
         continue;
      }

      for (unsigned p = 0; p < e->patches; p++) {
         const float *f =
            (const float *)((const uint8_t *)e->cpu + (size_t)p * e->stride);

         mesa_logi("panfrost: tess factors: patch %u of %u: outer %g %g %g %g"
                   " inner %g %g (tcs buffer 0x%llx, stride %u)",
                   p, e->patches, (double)f[0], (double)f[1], (double)f[2],
                   (double)f[3], (double)f[4], (double)f[5],
                   (unsigned long long)e->gpu, e->stride);
      }

      panfrost_bo_unreference(e->bo);
   }

   util_dynarray_clear(&ctx->tess.factor_diag);
}

bool
panfrost_tess_enabled(struct pipe_screen *pscreen)
{
   /* 每次读环境变量，不缓存：屏填能力位（pan_screen.c 的两个 init）与上下文挂钩子
    *（本文件的 panfrost_tess_context_init）都走这里，取值相同、不会有"报了能力位但
    * 钩子是空的"那种半开状态。环境变量在进程生命周期内不变。 */
   return pan_tess_enabled(pan_device(pscreen)->arch, os_get_option("RK_GS"));
}

/* 建状态：收 NIR（TGSI 先过 tgsi_to_nir）、核声明，把声明记进
 * panfrost_tess_programs。不编译——编译产物由绘制时按各自的键编。
 * 失败返回 NULL，前端把建着色器的失败报成 E_OUTOFMEMORY 并写真实原因（Shader.cpp）。 */
static void *
panfrost_create_tess_state(struct pipe_context *pctx,
                           const struct pipe_shader_state *cso,
                           mesa_shader_stage expected_stage)
{
   const bool from_tgsi = cso->type == PIPE_SHADER_IR_TGSI;
   nir_shader *nir = from_tgsi
                        ? tgsi_to_nir(cso->tokens, pctx->screen, false)
                        : cso->ir.nir;
   const char *why = NULL;
   const unsigned serial = p_atomic_inc_return(&tess_serial_counter);
   const unsigned declared_mode = nir ? (unsigned)nir->info.tess._primitive_mode : 0;
   const unsigned declared_spacing = nir ? (unsigned)nir->info.tess.spacing : 0;
   const unsigned declared_output_cp = nir ? nir->info.tess.tcs_vertices_out : 0;

   if (!nir) {
      /* 只有 TGSI 一路可能编不出 NIR（tgsi_to_nir 拒收时返回 NULL）；
       * 直接给 NIR 时为空是前端把没建成的着色器送了下来 */
      why = from_tgsi ? "tgsi_to_nir returned no NIR" : "no NIR in the state";
   } else if (nir->info.stage != expected_stage) {
      why = "the NIR stage does not match the hook";
   } else if (!pan_tess_primitive_mode_ok(nir->info.tess._primitive_mode)) {
      /* 这个字段是域：外壳与域各声明一份（dcl_tess_domain），经
       * TGSI_PROPERTY_TES_PRIM_MODE 发进各自的阶段（ShaderTGSI_hs.c 的
       * hs_emit_tes_properties），tgsi_to_nir 落成 TESS_PRIMITIVE_*；外壳没声明
       * 域时是 UNSPECIFIED(0)，所以 0 放行。输出拓扑与绕向不在这个字段，在
       * point_mode 与 ccw，换算在 pan_tess_chain.h 的 pan_tess_rast_state。带 D3D
       * 字节码的未定义与保留取值
       * 在翻译层已回错，这里只挡直接给 NIR 的越界值 */
      why = "the declared primitive mode is out of range";
   } else if (!pan_tess_spacing_ok(nir->info.tess.spacing)) {
      /* 划分（gl_tess_spacing）只有四个枚举值，更大的取值没有对应的间隔方式，
       * 也不夹到某个合法值 */
      why = "the declared spacing is out of range";
   } else if (expected_stage == MESA_SHADER_TESS_CTRL &&
              !pan_tess_output_cp_count_ok(nir->info.tess.tcs_vertices_out)) {
      /* 输出控制点数决定外壳计算程序的工作组宽度与输出缓冲的步长，越界没有可夹的
       * 合法值（不夹到 32），无法创建 */
      why = "the output control point count is out of range";
   }

   if (why) {
      /* 拒绝写原因：阶段、序号、哪个字段与取值（期望的阶段、收到的阶段、
       * 声明的域、声明的划分、声明的输出控制点数） */
      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);
      if (nfail <= 16 || (nfail % 64) == 0) {
         /* 前导名写实际收到的阶段（收不到 NIR 时退回钩子的期望阶段）：
          * 钩子与阶段不符的那一种失败，两个名字一个是钩子、一个是实际阶段，
          * 同一行读得出差在哪儿 */
         mesa_loge("panfrost: %s shader #%u NOT created (failure %u): %s -"
                   " hook is for stage %s, NIR stage is %s, declared primitive"
                   " mode %u, declared spacing %u, declared output control"
                   " points %u",
                   nir ? mesa_shader_stage_name(nir->info.stage)
                       : mesa_shader_stage_name(expected_stage),
                   serial, nfail, why,
                   mesa_shader_stage_name(expected_stage),
                   nir ? mesa_shader_stage_name(nir->info.stage) : "none",
                   declared_mode, declared_spacing, declared_output_cp);
      }

      /* 驱动取得 PIPE_SHADER_IR_NIR 的所有权（gallium 的约定，成功路径的
       * ralloc_steal 与 panfrost_create_shader_state 同），失败时同样归这里释放；
       * TGSI 一路的 NIR 是本函数造的，一样释放 */
      if (nir)
         ralloc_free(nir);

      return NULL;
   }

   struct panfrost_uncompiled_shader *so = panfrost_alloc_shader(nir);
   ralloc_steal(so, nir);
   so->nir = nir;
   so->stream_output = cso->stream_output;

   struct panfrost_tess_programs *tess =
      rzalloc(so, struct panfrost_tess_programs);
   so->tess = tess;
   tess->serial = serial;

   /* 声明读一次就够（对照 asahi 的 agx_create_shader_state，两个阶段同样从这里读，
    * 改写过的 NIR 之后不再带这些属性） */
   tess->domain = nir->info.tess._primitive_mode;
   tess->spacing = nir->info.tess.spacing;
   tess->point_mode = nir->info.tess.point_mode;
   tess->ccw = nir->info.tess.ccw;
   tess->output_cp_count = nir->info.tess.tcs_vertices_out;

   if (serial <= 16 || (serial % 64) == 0) {
      mesa_logi("panfrost: %s shader #%u created: primitive mode %u, spacing %u,"
                " point mode %u, ccw %u, %u output control points;"
                " not compiled yet (compiled at draw)",
                mesa_shader_stage_name(expected_stage), serial,
                (unsigned)tess->domain, tess->spacing, (unsigned)tess->point_mode,
                (unsigned)tess->ccw, (unsigned)tess->output_cp_count);
   }

   return so;
}

static void *
panfrost_create_tcs_state(struct pipe_context *pctx,
                          const struct pipe_shader_state *cso)
{
   return panfrost_create_tess_state(pctx, cso, MESA_SHADER_TESS_CTRL);
}

static void *
panfrost_create_tes_state(struct pipe_context *pctx,
                          const struct pipe_shader_state *cso)
{
   return panfrost_create_tess_state(pctx, cso, MESA_SHADER_TESS_EVAL);
}

static void
panfrost_bind_tess_state(struct pipe_context *pctx, void *hwcso,
                         mesa_shader_stage stage)
{
   struct panfrost_context *ctx = pan_context(pctx);

   /* 与几何着色器同一处理：本阶段没有单一的编译结果（外壳是计算程序、域是 IDVS 的
    * 顶点程序，产物按绘制时的键才出来），所以 ctx->prog[stage] 恒为空，栈大小等按
    * prog[] 走的逻辑都跳过它；编译好的那一份在 uncompiled->tess 里，由绘制接线单
    * 取用 */
   ctx->uncompiled[stage] = hwcso;
   ctx->prog[stage] = NULL;
   ctx->dirty_shader[stage] |= PAN_DIRTY_STAGE_SHADER;
}

static void
panfrost_bind_tcs_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_bind_tess_state(pctx, hwcso, MESA_SHADER_TESS_CTRL);
}

static void
panfrost_bind_tes_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_bind_tess_state(pctx, hwcso, MESA_SHADER_TESS_EVAL);
}

static void
panfrost_delete_tess_state(struct pipe_context *pctx, void *hwcso,
                           mesa_shader_stage stage)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_uncompiled_shader *so = hwcso;

   if (!so)
      return;

   /* 运行时是否保证先解绑再删未查到（与 panfrost_delete_gs_state 同一问题），
    * 删掉还绑着的就当解绑。prog[] 指向 CSO 里的变体数组，必须一起清 */
   if (ctx->uncompiled[stage] == so) {
      ctx->uncompiled[stage] = NULL;
      ctx->prog[stage] = NULL;
      ctx->dirty_shader[stage] |= PAN_DIRTY_STAGE_SHADER;
   }

   if (so->tess) {
      panfrost_tess_free_programs(pctx, so->tess);
      so->tess = NULL;
   }

   panfrost_delete_shader_state(pctx, so);
}

static void
panfrost_delete_tcs_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_delete_tess_state(pctx, hwcso, MESA_SHADER_TESS_CTRL);
}

static void
panfrost_delete_tes_state(struct pipe_context *pctx, void *hwcso)
{
   panfrost_delete_tess_state(pctx, hwcso, MESA_SHADER_TESS_EVAL);
}

void
panfrost_tess_free_programs(struct pipe_context *pctx,
                            struct panfrost_tess_programs *tess)
{
   /* 变体的释放与 CSO 共用一条路（同 pan_gs_free_programs）：都挂在 CSO 上，
    * 结构体本身挂在 so 下随 so 释放，不单独 free */
   for (unsigned i = 0; i < ARRAY_SIZE(tess->cs); i++) {
      if (tess->cs[i]) {
         panfrost_delete_shader_state(pctx, tess->cs[i]);
         tess->cs[i] = NULL;
      }
   }

   util_dynarray_foreach(&tess->vs_hw, struct panfrost_tes_hw_variant, v) {
      if (v->shader)
         panfrost_delete_shader_state(pctx, v->shader);
   }
   util_dynarray_fini(&tess->vs_hw);

   if (tess->cs_sw) {
      panfrost_delete_shader_state(pctx, tess->cs_sw);
      tess->cs_sw = NULL;
   }
}

/* 编出一个外壳或域的变体之后的一行日志：前 16 个与之后每 64 个，counter 由调用点各给
 * 一份（三种变体各自计数）。what 是变体的说明。二进制为空不是编译失败：一个输出都
 * 没有的着色器编出来就是空的，派发与绘制侧按 bin.gpu == 0 跳过。 */
static void
panfrost_tess_log_variant(unsigned *counter, const char *stage,
                          unsigned serial, const char *what,
                          struct panfrost_uncompiled_shader *p)
{
   const unsigned n = p_atomic_inc_return(counter);

   if (n > 16 && (n % 64) != 0)
      return;

   const struct panfrost_compiled_shader *v =
      util_dynarray_num_elements(&p->variants, struct panfrost_compiled_shader)
         ? util_dynarray_begin(&p->variants)
         : NULL;

   if (v && v->bin.gpu) {
      mesa_logi("panfrost: %s shader #%u: %s compiled: %u regs", stage, serial,
                what, v->info.work_reg_count);
   } else {
      mesa_logi("panfrost: %s shader #%u: %s compiled to an empty binary"
                " (nothing to dispatch or draw)",
                stage, serial, what);
   }
}

/* 外壳的计算变体，按（外壳，每补丁控制点数）缓存在 tess->cs[]。 */
struct panfrost_uncompiled_shader *
panfrost_tcs_compile(struct panfrost_context *ctx,
                     struct panfrost_uncompiled_shader *hull,
                     uint8_t input_cp_count)
{
   struct panfrost_tess_programs *tess = hull->tess;

   /* 键的取值范围：0 是"非补丁拓扑"（pipe 每次设拓扑都调 set_patch_vertices），
    * 没有可派发的外壳；1～32 之外先被 set_patch_vertices 判成 0 存下，正常路径
    * 到不了这里 */
   if (input_cp_count < PAN_TESS_MIN_PATCH_VERTICES ||
       input_cp_count > PAN_TESS_MAX_PATCH_VERTICES) {
      static unsigned bad_counter;
      const unsigned nbad = p_atomic_inc_return(&bad_counter);
      if (nbad <= 16 || (nbad % 64) == 0) {
         mesa_loge("panfrost: tess ctrl shader #%u: no compute variant for %u"
                   " control points per patch, outside 1..%u (patch draws are"
                   " skipped)",
                   tess->serial, input_cp_count, PAN_TESS_MAX_PATCH_VERTICES);
      }
      return NULL;
   }

   /* 缓存命中：同一条外壳代码、同一份每补丁控制点数，复用同一编译产物 */
   if (tess->cs[input_cp_count])
      return tess->cs[input_cp_count];

   /* 现编：NIR 从外壳状态上那份克隆（poly 改写与 panfrost_compile_one_variant 都把它
    * 用掉），NIR 一侧的次序与布局见 pan_tess.h 的 panfrost_tcs_compile_nir */
   struct panfrost_tcs_layout layout;
   nir_shader *nir =
      panfrost_tcs_compile_nir(nir_shader_clone(NULL, hull->nir), &layout);

   /* 布局与输入控制点数无关，编几个变体都是同一组值；记在状态对象上，补丁派发
    * 计划分配 tess 参数缓冲时用（pan_tess_plan.h） */
   tess->per_vertex_outputs = layout.per_vertex_outputs;
   tess->output_stride = layout.output_stride;
   tess->patch_constants = layout.nr_patch_outputs;

   struct panfrost_uncompiled_shader *p =
      panfrost_compile_one_variant(ctx, nir, NULL);
   tess->cs[input_cp_count] = p;

   static unsigned log_cnt;
   char what[96];

   snprintf(what, sizeof(what),
            "compute variant for %u input control points (workgroup %u x 1"
            " x 1)",
            input_cp_count, MAX2((unsigned)tess->output_cp_count, 1u));
   panfrost_tess_log_variant(&log_cnt, "tess ctrl", tess->serial, what, p);

   return p;
}

struct panfrost_uncompiled_shader *
panfrost_tes_compile(struct panfrost_context *ctx,
                     struct panfrost_uncompiled_shader *domain,
                     bool point_mode, bool fs_reads_primid)
{
   struct panfrost_tess_programs *tess = domain->tess;

   /* 域的硬件变体是这次绘制光栅化前的最后一个阶段，编译键与普通顶点着色器同一取法
    *（pan_shader.c 的 panfrost_build_vs_key）：片段着色器的 noperspective 输入掩码
    *（编译时内联，两侧按同一个掩码处理 w）、多视口的绘制里没写视口号时补常量 0 的
    * 视口号、片段着色器读层号时写层号原值的副本、寄存器另写份只留片段着色器读的
    * 那几份。没有绑片段着色器时各项按没有读者取（键清零后只填多视口，另写份全删）。 */
   struct panfrost_shader_key key;

   memset(&key, 0, sizeof(key));
   if (ctx->uncompiled[MESA_SHADER_FRAGMENT]) {
      panfrost_build_vs_key(ctx, &key.vs, domain);
   } else {
      panfrost_vs_key_link(&key.vs, 0, panfrost_multi_viewport(ctx), false);
      key.vs.mirror_strip = panfrost_vs_key_mirror_strip(domain, NULL);
   }

   /* 缓存命中：编译键整份相同（按字节比，键以后加的项自动参与比较，含寄存器
    * 另写份的去留 mirror_strip）、同一种点模式、同一路像素着色器读法，复用同一
    * 编译产物。 */
   util_dynarray_foreach(&tess->vs_hw, struct panfrost_tes_hw_variant, v) {
      if (v->point_mode == point_mode &&
          v->fs_reads_primid == fs_reads_primid &&
          memcmp(&v->key, &key, sizeof(key)) == 0)
         return v->shader;
   }

   struct panfrost_device *dev = pan_device(ctx->base.screen);
   nir_shader *nir = panfrost_tes_compile_nir(
      nir_shader_clone(NULL, domain->nir), point_mode, fs_reads_primid);

   /* 图形阶段的预处理与后处理在 CSO 建时做（panfrost_create_shader_state），
    * panfrost_shader_compile 只替计算程序补这几步；这里编的是绘制时现改出来的
    * 顶点程序，要自己补。poly 之后 NIR 里已经没有变量形式的输入输出，建时那一串
    * 里的 nir_lower_io 与 TGSI 输入改型都不必再做。 */
   pan_preprocess_nir(nir, panfrost_device_gpu_id(dev));
   pan_nir_lower_texture_early(nir, panfrost_device_gpu_id(dev));
   pan_postprocess_nir(nir, panfrost_device_gpu_id(dev));

   struct panfrost_uncompiled_shader *p =
      panfrost_compile_one_variant(ctx, nir, &key);

   struct panfrost_tes_hw_variant *slot =
      util_dynarray_grow(&tess->vs_hw, struct panfrost_tes_hw_variant, 1);
   memset(slot, 0, sizeof(*slot));
   slot->shader = p;
   slot->key = key;
   slot->point_mode = point_mode;
   slot->fs_reads_primid = fs_reads_primid;

   static unsigned log_cnt;
   char what[192];

   snprintf(what, sizeof(what),
            "hardware variant for the %s output topology%s (noperspective"
            " 0x%x, multi-viewport %u, layer copy %u, register mirrors 0x%x"
            " dropped 0x%x)",
            point_mode ? "point" : "polygon",
            fs_reads_primid ? " with the patch id output" : "",
            key.vs.noperspective_varyings, (unsigned)key.vs.multi_viewport,
            (unsigned)key.vs.fs_reads_layer, domain->register_mirrors,
            key.vs.mirror_strip);
   panfrost_tess_log_variant(&log_cnt, "tess eval", tess->serial, what, p);

   return p;
}

struct panfrost_uncompiled_shader *
panfrost_tes_compile_sw(struct panfrost_context *ctx,
                        struct panfrost_uncompiled_shader *domain)
{
   struct panfrost_tess_programs *tess = domain->tess;

   /* 缓存命中：同一份域代码只有一份软件变体（点模式不进这个键，见 pan_tess.h
    * 的 panfrost_tes_sw_compile_nir） */
   if (tess->cs_sw)
      return tess->cs_sw;

   struct panfrost_device *dev = pan_device(ctx->base.screen);
   nir_shader *nir =
      panfrost_tes_sw_compile_nir(nir_shader_clone(NULL, domain->nir));

   /* 输出掩码：poly_nir_lower_vs_before_gs 按此刻的 outputs_written 排顶点输出缓冲
    * 的行（地址 = 掩码里该输出之前置位的个数 × 16），上一层 postprocess 可能重收
    * shader_info，所以在这里取。几何链的 poly_vertex_params::outputs 与软件顶点输出
    * 缓冲的字节数都用这一份，与 panfrost_gs_compile_vs_sw 的同一段同口径 */
   const uint64_t outputs = nir->info.outputs_written;

   /* 与硬件变体同一套：图形阶段的预处理与后处理在 CSO 建时做，这一份是绘制时
    * 现改出来的顶点程序（见 panfrost_tes_compile 的同一段注释） */
   pan_preprocess_nir(nir, panfrost_device_gpu_id(dev));
   pan_nir_lower_texture_early(nir, panfrost_device_gpu_id(dev));
   pan_postprocess_nir(nir, panfrost_device_gpu_id(dev));

   /* 键与前置 VS 的软件变体同值（sw_before_gs）：编译时不用 IDVS，由计算作业
    * 派发。软件变体不随点模式分两份，一份覆盖两种输出拓扑 */
   struct panfrost_shader_key key = {0};
   key.vs.sw_before_gs = true;

   struct panfrost_uncompiled_shader *p =
      panfrost_compile_one_variant(ctx, nir, &key);
   p->vs_sw_outputs = outputs;
   tess->cs_sw = p;

   static unsigned log_cnt;
   char what[96];

   snprintf(what, sizeof(what),
            "software variant for a following geometry shader (%u outputs to"
            " the vertex output buffer)",
            util_bitcount64(outputs));
   panfrost_tess_log_variant(&log_cnt, "tess eval", tess->serial, what, p);

   return p;
}

/* ---- 每笔绘制的计划 ---- */

struct pan_tess_draw_plan
panfrost_tess_plan_draw(struct panfrost_context *ctx,
                        struct panfrost_uncompiled_shader *hull,
                        uint64_t vertex_outputs, uint32_t vertex_count,
                        uint32_t instance_count)
{
   struct pan_tess_draw_plan plan;

   /* 没有外壳就没有输出控制点数与输出步长，无法计算外壳与细分器的缓冲。补丁绘制
    * 的绘制前检查已经挡掉这种管线，这里再挡一次，避免按 0 分配后在派发时读到
    * 空缓冲。 */
   if (!hull || !hull->tess) {
      memset(&plan, 0, sizeof(plan));
      plan.status = PAN_TESS_PLAN_NO_HULL;

      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);
      if (nfail <= 16 || (nfail % 64) == 0) {
         mesa_logw("panfrost: tessellation draw skipped: %s (vertices %u,"
                   " instances %u, %u control points per patch; #%u of this"
                   " kind)",
                   pan_tess_plan_status_str(plan.status), vertex_count,
                   instance_count, ctx->patch_vertices, nfail);
      }

      return plan;
   }

   const struct pan_tess_draw_info in = {
      .vertex_count = vertex_count,
      .instance_count = instance_count,
      .input_cp_count = ctx->patch_vertices,
      .output_cp_count = hull->tess->output_cp_count,
      .output_stride = hull->tess->output_stride,
      .vertex_outputs = vertex_outputs,
   };

   pan_tess_plan_draw(&plan, &in);

   /* 拒绝写原因：对象（外壳序号）、字段与取值（顶点数、实例数、两个控制点数、
    * 输出步长与失败取值）。没有补丁是合法的空绘制，不写；否则每次不足一个补丁
    * 的绘制都会写一行。同一原因只在头 16 次与之后每 64 次写一行，与建状态、派发
    * 内核的限频同一口径。 */
   if (plan.status != PAN_TESS_PLAN_OK &&
       plan.status != PAN_TESS_PLAN_NO_PATCHES) {
      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);
      if (nfail <= 16 || (nfail % 64) == 0) {
         mesa_logw("panfrost: tessellation draw skipped: %s (hull shader #%u,"
                   " vertices %u, instances %u, %u control points per patch,"
                   " %u output control points, %u-byte hull output stride,"
                   " failing value %llu; #%u of this kind)",
                   pan_tess_plan_status_str(plan.status), hull->tess->serial,
                   vertex_count, instance_count, ctx->patch_vertices,
                   hull->tess->output_cp_count, hull->tess->output_stride,
                   (unsigned long long)plan.fail_value, nfail);
      }
   }

   return plan;
}

/* ---- 细分 heap ---- */

bool
panfrost_tess_batch_heap(struct panfrost_batch *batch, uint64_t *desc,
                         uint64_t *base)
{
   struct panfrost_context *ctx = batch->ctx;

   *desc = 0;
   *base = 0;

   if (!batch->tess.heap_desc) {
      /* 上下文一块只给 GPU 用的缓冲：细分内核在 GPU 上从它分域点与 u32 索引。
       * 各批共用这一块（每批的描述符把 bottom 归 0），批次先后由下面的写访问记录
       * 串起来。 */
      if (!ctx->tess.heap) {
         ctx->tess.heap =
            pipe_buffer_create(ctx->base.screen, PIPE_BIND_GLOBAL,
                               PIPE_USAGE_DEFAULT, PANFROST_TESS_HEAP_SIZE);
         if (!ctx->tess.heap) {
            /* 拒绝写原因：对象（细分 heap）、字段与取值（字节数、批次序号） */
            static unsigned fail_counter;
            const unsigned nfail = p_atomic_inc_return(&fail_counter);
            if (nfail <= 16 || (nfail % 64) == 0) {
               mesa_loge("panfrost: tessellation heap NOT created (failure %u):"
                         " pipe_buffer_create returned no buffer for %u bytes"
                         " (batch #%llu); tessellation draws in this context"
                         " are skipped",
                         nfail, PANFROST_TESS_HEAP_SIZE,
                         (unsigned long long)batch->seqnum);
            }
            return false;
         }
      }

      struct panfrost_bo *heap_bo = pan_resource(ctx->tess.heap)->bo;

      /* 每批一个新的描述符，放在批内存池里：基址为这块缓冲、bottom 归 0、size
       * 取整块。GPU 从 bottom 往后分，本批的细分绘制共用它。 */
      struct pan_ptr T =
         pan_pool_alloc_aligned(&batch->pool.base, sizeof(struct poly_heap), 16);
      if (!T.cpu) {
         static unsigned fail_counter;
         const unsigned nfail = p_atomic_inc_return(&fail_counter);
         if (nfail <= 16 || (nfail % 64) == 0) {
            mesa_loge("panfrost: tessellation heap descriptor NOT allocated"
                      " (failure %u): batch #%llu has no room for the %zu-byte"
                      " descriptor; tessellation draws in this batch are"
                      " skipped",
                      nfail, (unsigned long long)batch->seqnum,
                      sizeof(struct poly_heap));
         }
         return false;
      }

      const struct poly_heap heap = {
         .base = heap_bo->ptr.gpu,
         .bottom = 0,
         .size = PANFROST_TESS_HEAP_SIZE,
      };
      memcpy(T.cpu, &heap, sizeof(heap));

      /* 批次按写访问记这块缓冲：交出本批之前等前一个批次读它的工作完成，之后
       * 才轮到本批的细分内核往后分。依据见 dispatch-chain/design.md 的"批次先后"
       * 一节（panfrost_batch_write_bo → 提交时的 BO 同步点）。 */
      panfrost_batch_write_bo(batch, heap_bo, MESA_SHADER_VERTEX);

      batch->tess.heap_desc = T.gpu;
      batch->tess.heap_desc_cpu = T.cpu;
      batch->tess.draws = 0;

      /* 诊断登记：描述符随批次的池一起释放，另持一份池 BO 的引用，flush 交出
       * 批次之后还能读 bottom 的溢出位。池 BO 拿不到时（调试选项把对象放进单独
       * 的 BO）不登记，原因写一行。 */
      if (ctx->tess.debug & PANFROST_TESS_DEBUG_OVERFLOW) {
         struct panfrost_bo *pool_bo = batch->pool.transient_bo;

         if (pool_bo) {
            struct pan_tess_heap_diag e = {
               .bo = pool_bo,
               .desc = T.cpu,
               .batch_seqnum = batch->seqnum,
               .heap_size = PANFROST_TESS_HEAP_SIZE,
            };

            panfrost_bo_reference(pool_bo);
            util_dynarray_append(&ctx->tess.diag, e);
            batch->tess.diag_slot =
               util_dynarray_num_elements(&ctx->tess.diag,
                                          struct pan_tess_heap_diag);
         } else {
            static unsigned skip_counter;
            const unsigned nskip = p_atomic_inc_return(&skip_counter);
            if (nskip <= 16 || (nskip % 64) == 0) {
               mesa_logw("panfrost: tessellation heap overflow is NOT read back"
                         " for batch #%llu (failure %u): the descriptor is not"
                         " in the batch pool's transient BO",
                         (unsigned long long)batch->seqnum, nskip);
            }
         }
      }
   }

   batch->tess.draws++;

   /* 诊断行按 flush 时的笔数、补丁数与累计上界写，登记的那一条跟着更新 */
   if (batch->tess.diag_slot &&
       batch->tess.diag_slot <=
          util_dynarray_num_elements(&ctx->tess.diag, struct pan_tess_heap_diag)) {
      struct pan_tess_heap_diag *e =
         util_dynarray_element(&ctx->tess.diag, struct pan_tess_heap_diag,
                               batch->tess.diag_slot - 1);
      e->draws = batch->tess.draws;
      e->patches = batch->tess.patches;
      e->bound = batch->tess.bound_used;
   }

   *desc = batch->tess.heap_desc;
   *base = pan_resource(ctx->tess.heap)->bo->ptr.gpu;
   return true;
}

void
panfrost_tess_context_cleanup(struct panfrost_context *ctx)
{
   util_dynarray_foreach(&ctx->tess.diag, struct pan_tess_heap_diag, e)
      panfrost_bo_unreference(e->bo);

   util_dynarray_fini(&ctx->tess.diag);

   util_dynarray_foreach(&ctx->tess.factor_diag, struct pan_tess_factor_diag, e)
      panfrost_bo_unreference(e->bo);

   util_dynarray_fini(&ctx->tess.factor_diag);

   if (ctx->tess.heap)
      pipe_resource_reference(&ctx->tess.heap, NULL);
}

void
panfrost_tess_heap_diag_check(struct panfrost_context *ctx)
{
   /* RK_TESS_FACTORS=1 登记的每补丁因子与 heap 诊断在同一时机读 */
   panfrost_tess_log_factors(ctx);

   if (!(ctx->tess.debug & PANFROST_TESS_DEBUG_OVERFLOW) ||
       !util_dynarray_num_elements(&ctx->tess.diag, struct pan_tess_heap_diag))
      return;

   /* 调用点在各批都交出之后：等 GPU 用完这块缓冲再读描述符。诊断开关打开时才走
    * 这一步，等待只在开关打开时发生。 */
   if (ctx->tess.heap)
      panfrost_bo_wait(pan_resource(ctx->tess.heap)->bo, INT64_MAX, false);

   util_dynarray_foreach(&ctx->tess.diag, struct pan_tess_heap_diag, e) {
      const struct poly_heap *heap = e->desc;

      /* 每批一行用量，不论有没有溢出：绑定的累计上界与实际用量一起写，供日后按
       * 实测收紧上界（pan_tess_plan.h 的 pan_tess_heap_patch_bound）。第 31 位是
       * 溢出位、不是一个字节数，用量按低 31 位写，溢出另由下面一行报原因。 */
      mesa_logi("panfrost: tessellation heap usage: batch #%llu, %u draws,"
                " %u patches, bound %llu bytes, used %u bytes",
                (unsigned long long)e->batch_seqnum, e->draws, e->patches,
                (unsigned long long)e->bound,
                (unsigned)(heap->bottom & ~PANFROST_TESS_HEAP_OVERFLOW));

      if (heap->bottom & PANFROST_TESS_HEAP_OVERFLOW) {
         /* 原因行：批次序号、本批细分笔数、heap 大小与 bottom。前缀和分索引缓冲
          * 失败时内核把这一位置起、这次绘制被丢弃；poly_heap_alloc_points 失败时
          * 内核 abort，只结束那一个 GPU 调用，不会留下这一位可读 */
         static unsigned overflow_counter;
         const unsigned noverflow = p_atomic_inc_return(&overflow_counter);
         if (noverflow <= 16 || (noverflow % 64) == 0) {
            mesa_loge("panfrost: tessellation heap overflow (failure %u): batch"
                      " #%llu, %u tessellation draws, %u-byte heap, heap bottom"
                      " 0x%08x - the draw that overflowed was dropped; split"
                      " the draw or use fewer patches/tessellation levels",
                      noverflow, (unsigned long long)e->batch_seqnum, e->draws,
                      e->heap_size, heap->bottom);
         }
      }

      panfrost_bo_unreference(e->bo);
   }

   util_dynarray_clear(&ctx->tess.diag);
}

/* ---- 顶点与外壳两段：准备在 pan_tess.c，派发在 pan_csf.c ---- */

/* 带索引的补丁绘制的索引缓冲：GPU 地址（起始索引处）与从那里起的可用项数。软件
 * 顶点着色器按派发线程号从这里取索引（pan_gs.c 的 panfrost_gs_vs_sw_nir，
 * poly_load_index_buffer 按 8、16 或 32 位取；越界的索引读第 0 项以免越界访问，结果
 * 为 0），再加基准顶点。照 PanVK
 * 的 panvk_cmd_tess_upload_vertex_params：CPU 不读索引缓冲，写它的批次由依赖跟踪排在
 * 前面（panfrost_batch_read_rsrc）。用户索引上传到批内存池。
 *
 * 补丁拓扑是列表拓扑，D3D 的切带索引只对条带定义，所以这里不认图元重启：0xFFFF 与
 * 0xFFFFFFFF 与其它索引一样加基准顶点（[推断] 按 D3D 的规则）。
 *
 * 起始索引越过缓冲末尾时可用项数为 0、地址取缓冲起点，绘制仍然进行，每个索引读到
 * 0（功能规范 8.19.2 节：越界读回 0；与间接一侧 poly_index_buffer 和几何链的
 * pan_gs_index_buffer 同一结果）。用户索引上传失败时整笔不画并写原因（对象是这次
 * 绘制的索引段：起始索引、索引数、宽度、基准顶点）。 */
static bool
panfrost_tess_index_buffer(struct panfrost_batch *batch,
                           const struct pipe_draw_info *info,
                           const struct pipe_draw_start_count_bias *draw,
                           uint64_t *ib_gpu, unsigned *range_el)
{
   const uint64_t off = (uint64_t)draw->start * info->index_size;
   const char *why = NULL;

   *ib_gpu = 0;
   *range_el = 0;

   if (info->has_user_indices) {
      *range_el = draw->count;
      if (draw->count) {
         *ib_gpu = pan_pool_upload_aligned(
            &batch->pool.base, (const uint8_t *)info->index.user + off,
            (size_t)draw->count * info->index_size, 4);
      }
      if (!*ib_gpu)
         why = draw->count ? "no room in the batch pool for the user indices"
                           : "the draw asks for no indices";
   } else {
      struct pipe_resource *ib = info->index.resource;
      struct panfrost_resource *rsrc = pan_resource(ib);

      *range_el = pan_index_range_el(ib->width0, off, info->index_size);
      *ib_gpu = rsrc->plane.base + (*range_el ? off : 0);
      panfrost_batch_read_rsrc(batch, rsrc, MESA_SHADER_VERTEX);
   }

   if (why) {
      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);
      if (nfail <= 16 || (nfail % 64) == 0) {
         mesa_loge("panfrost: tessellation draw skipped: %s (start index %u,"
                   " %u indices, %u-bit indices, base vertex %d, %u usable"
                   " indices; #%u of this kind)",
                   why, draw->start, draw->count, info->index_size * 8u,
                   draw->index_bias, *range_el, nfail);
      }
      return false;
   }

   return true;
}

/* 每处分配失败的原因行：对象（这一块的用途）、字节数与批次序号，限频头 16 次之后每
 * 64 次 */
static void
panfrost_tess_alloc_fail(struct panfrost_batch *batch, const char *what,
                         size_t bytes)
{
   static unsigned fail_counter;
   const unsigned nfail = p_atomic_inc_return(&fail_counter);

   if (nfail <= 16 || (nfail % 64) == 0) {
      mesa_loge("panfrost: tessellation buffers NOT allocated (failure %u):"
                " batch #%llu has no room for the %zu-byte %s; tessellation"
                " draw skipped",
                nfail, (unsigned long long)batch->seqnum, bytes, what);
   }
}

/* 顶点与外壳两段的准备：分配缓冲、填并上传 poly_vertex_params 与 poly_tess_params
 *（填法在 pan_tess_chain.h，驱动与单测共用）、把两份参数的地址记进上下文（sysval 在
 * 发常量时从 ctx->poly 取，见 panfrost_upload_sysvals）。带索引的绘制另取这次绘制的
 * 索引缓冲的 GPU 地址（panfrost_tess_index_buffer），软件顶点着色器在 GPU 上取索引。
 * 管线统计查询进行中时另把细分链要累加的三格地址填进链（域点数与前缀和的两个 C 计数），
 * 没有查询时三格为 0。
 *
 * 间接补丁绘制（indirect_draw 非 0）照 PanVK 的 cmd_tess_upload_indirect_params：补丁数
 * 只在 GPU 上，外壳输出缓冲、坐标分配表、计数与软件顶点输出缓冲由 setup 内核从细分
 * heap 分，这里只分输出绘制参数（五个字，前缀和写）与三段的工作组数，两份参数的数量
 * 与这几个地址按 0 填，由 setup 内核写。
 *
 * 派发本体在 pan_csf.c：两段是 GENX(csf_launch_tess_vs_hull)，其后的细分器三段是
 * GENX(csf_launch_tess_tessellator)，没有几何着色器时最后还有 rast 段
 * GENX(csf_launch_tess_rast)；后面接几何着色器时几何链按输出绘制参数继续运行
 *（pan_cmdstream.c 的 panfrost_tess_single_draw）。本函数不派发、不碰线程栈。
 *
 * 返回假表示这一笔不画（批次装不下或分配失败），原因已按各自的口径写过；*chain 清零
 *（params 为 0），调用方据此跳过后面各段。 */
bool
panfrost_tess_chain_vs_hull(struct panfrost_batch *batch,
                            const struct pan_tess_draw_plan *plan,
                            struct panfrost_uncompiled_shader *vs,
                            struct panfrost_compiled_shader *vs_sw,
                            struct panfrost_uncompiled_shader *hull,
                            struct panfrost_compiled_shader *hull_cs,
                            struct panfrost_compiled_shader *tes_prog,
                            struct panfrost_uncompiled_shader *domain,
                            const struct pipe_draw_info *info,
                            const struct pipe_draw_start_count_bias *draw,
                            uint64_t indirect_draw,
                            struct pan_tess_chain *chain)
{
   struct panfrost_context *ctx = batch->ctx;

   memset(chain, 0, sizeof(*chain));

   /* 后面接几何着色器（细分链后面接几何链）时，统计的 C 两格交给几何链的 pre-GS 去
    * 数。判据与 pan_cmdstream.c 的分流同源：几何阶段绑着就是接几何链。绕向不按它
    * 分（见下面的 decl.ccw）。 */
   const bool with_gs = ctx->uncompiled[MESA_SHADER_GEOMETRY] != NULL;

   /* 计划的状态由调用方分流：OK 才到这里。 */
   if (plan->status != PAN_TESS_PLAN_OK) {
      assert(plan->status == PAN_TESS_PLAN_OK);
      return false;
   }

   /* 细分 heap：本批第一次调用时建描述符、记写访问，之后命中。失败已写原因
    *（缓冲无法创建或批内存池装不下描述符）。 */
   uint64_t heap_desc = 0, heap_base = 0;
   if (!panfrost_tess_batch_heap(batch, &heap_desc, &heap_base))
      return false;

   /* 声明按两阶段的分工拼：划分、输出拓扑与绕向一律取外壳的 NIR（真实的 ds_5_0 只
    * 声明域，域里那三项是未指定或假值），域取域自己声明的域；输出控制点数与补丁
    * 常量数取外壳。建状态时已核过域与划分的取值，换算失败只剩"外壳没声明域"
    *（翻译层没发域属性、NIR 落成 UNSPECIFIED）一种。
    *
    * 绕向取外壳声明的输出拓扑，接不接几何着色器同值（pan_tess_params.h 的注释）：
    * 没有几何着色器时域绘制按它换面朝向位，接了几何着色器时决定域软件变体换不换
    * 索引，几何着色器按行号取到的次序因此与声明一致。 */
   const struct pan_tess_declaration decl = {
      .domain = (unsigned)domain->tess->domain,
      .spacing = hull->tess->spacing,
      .point_mode = hull->tess->point_mode,
      .ccw = hull->tess->ccw,
      .output_cp_count = hull->tess->output_cp_count,
      .patch_constants = hull->tess->patch_constants,
   };

   /* 带索引：软件变体从这次绘制的索引缓冲在 GPU 上取索引。直接绘制取起始索引处的
    * 地址与之后的项数；间接绘制的首个索引在命令里，取缓冲起点与整个缓冲的项数，由
    * setup 内核加首个索引。不带索引时取数三件套保持 0，软件变体按线程号取顶点。 */
   uint64_t index_buffer = 0;
   unsigned index_range_el = 0;

   if (info->index_size && !indirect_draw &&
       !panfrost_tess_index_buffer(batch, info, draw, &index_buffer,
                                   &index_range_el)) {
      /* 原因已由入口写过（哪一段、取值多少），整笔不画 */
      return false;
   }

   if (info->index_size && indirect_draw) {
      struct panfrost_resource *rsrc = pan_resource(info->index.resource);

      index_buffer = rsrc->plane.base;
      index_range_el =
         pan_index_range_el(info->index.resource->width0, 0, info->index_size);
      panfrost_batch_read_rsrc(batch, rsrc, MESA_SHADER_VERTEX);
   }

   struct pan_ptr pb = {0};

   if (!indirect_draw) {
      /* 软件顶点输出缓冲单独一块（按全部顶点数，被余数丢掉的顶点也经过软件顶点
       * 着色器）；没有输出时留一个清零的槽位当安全页（外壳的控制点输入按 D3D 的签名
       * 匹配不该读它，指针不落在 0 上）。外壳输出、坐标分配表、计数与输出绘制参数
       * 按计划排成一段，前缀和写输出绘制参数时只用一个基址加偏移。 */
      const unsigned vo_bytes = MAX2(plan->vertex_output_bytes, 16u);
      struct pan_ptr vo =
         pan_pool_alloc_aligned(&batch->pool.base, vo_bytes, 16);
      if (!vo.cpu) {
         panfrost_tess_alloc_fail(batch, "vertex output buffer", vo_bytes);
         return false;
      }
      if (!plan->vertex_output_bytes)
         memset(vo.cpu, 0, 16);

      pb = pan_pool_alloc_aligned(&batch->pool.base, plan->param_block_bytes,
                                  16);
      if (!pb.cpu) {
         panfrost_tess_alloc_fail(batch, "parameter block",
                                  plan->param_block_bytes);
         return false;
      }

      *chain = (struct pan_tess_chain){
         .vertex_output = vo.gpu,
         .tcs_buffer = pb.gpu,
         .coord_allocs = pb.gpu + plan->tcs_output_bytes,
         .counts = pb.gpu + plan->tcs_output_bytes + plan->coord_alloc_bytes,
         .out_draws = pb.gpu + plan->tcs_output_bytes +
                      plan->coord_alloc_bytes + plan->count_bytes,
      };
   } else {
      /* 输出绘制参数五个字（前缀和写）、三段工作组数（setup 内核写）先清零：setup
       * 内核丢弃这笔绘制时各段读到的是 0 */
      const size_t out_bytes = 5 * sizeof(uint32_t);
      const size_t wg_bytes = 3 * PAN_TESS_WG_COUNT_STRIDE;
      struct pan_ptr od =
         pan_pool_alloc_aligned(&batch->pool.base, out_bytes, 16);
      struct pan_ptr wg = pan_pool_alloc_aligned(&batch->pool.base, wg_bytes, 16);

      if (!od.cpu || !wg.cpu) {
         panfrost_tess_alloc_fail(batch, "indirect draw parameters",
                                  out_bytes + wg_bytes);
         return false;
      }
      memset(od.cpu, 0, out_bytes);
      memset(wg.cpu, 0, wg_bytes);

      const struct pan_indirect_draw_words words =
         pan_indirect_draw_words(info->index_size);

      *chain = (struct pan_tess_chain){
         .out_draws = od.gpu,
         .indirect_draw = indirect_draw,
         .wg_counts = wg.gpu,
         .index_buffer = index_buffer,
         .index_size = info->index_size,
         .index_range_el = index_range_el,
         .vs_outputs = vs->vs_sw_outputs,
         .vertex_base_word = words.vertex_base,
         .instance_word = words.instance,
      };
   }

   chain->heap_desc = heap_desc;
   chain->heap_base = heap_base;

   /* 管线统计：查询进行中时把细分链要累加的三格接到上下文里的 GPU 计数缓冲
    *（panfrost_gs_stats：细分器累加域点、前缀和累加细分输出的图元），把写访问记进
    * 批次——与几何链的 pre-GS 同一做法（pan_gs.c 的 panfrost_gs_plan_upload）。没有
    * 查询时三格留 0：细分器与前缀和的累加分支都不进。分配失败按 OOM 跳过整次绘制。 */
   if (ctx->pipeline_stats_query) {
      if (!pan_gs_ensure_stats(ctx)) {
         static unsigned fail_counter;
         const unsigned nfail = p_atomic_inc_return(&fail_counter);
         if (nfail <= 16 || (nfail % 64) == 0) {
            mesa_loge("panfrost: tessellation draw skipped (failure %u): no"
                      " buffer for the pipeline statistics counters (hull"
                      " shader #%u, %u patches)",
                      nfail, hull->tess->serial, plan->patch_count);
         }
         memset(chain, 0, sizeof(*chain));
         return false;
      }

      struct panfrost_resource *stats = pan_resource(ctx->gs_stats);
      const uint64_t base = stats->plane.base;

      util_range_add(&stats->base, &stats->valid_buffer_range, 0,
                     sizeof(struct panfrost_gs_stats));
      panfrost_batch_write_rsrc(batch, stats, MESA_SHADER_TESS_CTRL);

      chain->statistic =
         base + offsetof(struct panfrost_gs_stats, ds_invocations);
      chain->c_primitives =
         base + offsetof(struct panfrost_gs_stats, c_primitives);
      chain->c_invocations =
         base + offsetof(struct panfrost_gs_stats, c_invocations);
      /* 后面接几何着色器时 C 由几何链的 pre-GS 在 GPU 上数：两处都加就把同一个
       * 图元数算两遍 */
      chain->increment_stats = !with_gs;
   }

   struct poly_tess_params tp;
   enum pan_tess_kernel kernel;
   const enum pan_tess_params_status status = pan_tess_chain_fill_params(
      &tp, &kernel, &decl, plan, chain, ctx->patch_vertices,
      hull->tess->output_stride, hull->tess->per_vertex_outputs);

   if (status != PAN_TESS_PARAMS_OK) {
      /* 拒绝写原因：对象（两个阶段的序号）、字段（哪个声明）与取值 */
      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);
      if (nfail <= 16 || (nfail % 64) == 0) {
         mesa_loge("panfrost: tessellation draw skipped: %s (hull shader #%u,"
                   " domain shader #%u, failing value %u)",
                   pan_tess_params_status_str(status), hull->tess->serial,
                   domain->tess->serial,
                   pan_tess_params_fail_value(&decl, status));
      }
      memset(chain, 0, sizeof(*chain));
      return false;
   }

   chain->kernel = kernel;

   /* 两份参数上传进批内存池，地址记进上下文：sysval 的上传在每次绘制发常量时
    * 读 ctx->poly（panfrost_upload_sysvals），两个阶段（软件顶点取 VERTEX、
    * 外壳取 TESS_CTRL 的常量）各拿一份。间接绘制时数量按 0 填、输出缓冲指安全页，
    * setup 内核改写。 */
   struct poly_vertex_params vp;

   if (!indirect_draw) {
      pan_tess_chain_fill_vertex_params(&vp, plan, vs->vs_sw_outputs,
                                        chain->vertex_output, index_buffer,
                                        info->index_size, index_range_el);
   } else {
      const uint32_t wg[3] = {1, 1, 1};

      poly_vertex_params_init(&vp, vs->vs_sw_outputs, wg);
      vp.output_buffer = chain->heap_base;
      vp.index_buffer = index_buffer;
      vp.index_size_B = index_buffer ? info->index_size : 0;
      vp.index_buffer_range_el = index_buffer ? index_range_el : 0;
      tp.patches_per_instance = 0;
      tp.nr_patches = 0;
   }

   const uint64_t vertex_params =
      pan_pool_upload_aligned(&batch->pool.base, &vp, sizeof(vp), 16);

   struct pan_ptr pm =
      pan_pool_alloc_aligned(&batch->pool.base, sizeof(tp), 16);
   if (!vertex_params || !pm.cpu) {
      panfrost_tess_alloc_fail(batch, "parameter structs",
                               sizeof(vp) + sizeof(tp));
      memset(chain, 0, sizeof(*chain));
      return false;
   }
   memcpy(pm.cpu, &tp, sizeof(tp));

   ctx->poly.vertex_params = vertex_params;
   ctx->poly.tess_params = pm.gpu;
   chain->params = pm.gpu;
   chain->vertex_params = vertex_params;

   /* RK_TESS_FACTORS=1：登记这一笔外壳输出缓冲的 CPU 映射地址（pb 的起点就是
    * tcs_buffer）与补丁步长，批次交出之后读回每个补丁的因子。间接绘制的外壳输出
    * 缓冲由 setup 内核在细分 heap 里分（CPU 映射不到），不登记 */
   if (!indirect_draw && pan_tess_factors_enabled())
      panfrost_tess_note_factors(batch, pb.cpu, chain->tcs_buffer,
                                 plan->patch_count, hull->tess->output_stride);

   /* 每笔一行摘要（前 16 次，之后每 256 次；另加每个外壳着色器的第一笔）：
    * 两段的网格、补丁数与各缓冲地址，开发板按地址对页错误是哪一级的缓冲。 */
   static unsigned log_cnt;
   static uint32_t last_hull_serial;
   const unsigned n = p_atomic_inc_return(&log_cnt);
   const bool new_hull = last_hull_serial != hull->tess->serial;
   if (new_hull)
      last_hull_serial = hull->tess->serial;
   if (n <= 16 || (n % 256) == 0 || new_hull) {
      if (indirect_draw) {
         mesa_logi("panfrost: tessellation draw #%u: hull #%u, domain #%u,"
                   " indirect (draw command at 0x%llx, counts and buffers from"
                   " the setup kernel), %u input control points, tcs stride %u,"
                   " params 0x%llx, heap 0x%llx",
                   n, hull->tess->serial, domain->tess->serial,
                   (unsigned long long)indirect_draw, ctx->patch_vertices,
                   hull->tess->output_stride,
                   (unsigned long long)chain->params,
                   (unsigned long long)chain->heap_base);
      } else {
         mesa_logi("panfrost: tessellation draw #%u: hull #%u, domain #%u,"
                   " %u patches x %u instances (start %u of %u), per instance"
                   " %u patches, %u input control points, tcs stride %u, hull"
                   " patch constants %u, per-vertex outputs 0x%llx, vertex grid"
                   " %u x %u, hull workgroups %u x %u of %u, vertex output"
                   " 0x%llx, hull output 0x%llx, params 0x%llx, heap 0x%llx",
                   n, hull->tess->serial, domain->tess->serial,
                   plan->patch_count, plan->hull_grid[1], info->start_instance,
                   info->instance_count, plan->patches_per_instance,
                   ctx->patch_vertices, hull->tess->output_stride,
                   decl.patch_constants,
                   (unsigned long long)hull->tess->per_vertex_outputs,
                   plan->vs_grid[0], plan->vs_grid[1], plan->hull_grid[0],
                   plan->hull_grid[1], plan->hull_wg[0],
                   (unsigned long long)chain->vertex_output,
                   (unsigned long long)chain->tcs_buffer,
                   (unsigned long long)chain->params,
                   (unsigned long long)chain->heap_base);
      }
   }

   return true;
}

static void
panfrost_set_patch_vertices(struct pipe_context *pctx, uint8_t patch_vertices)
{
   struct panfrost_context *ctx = pan_context(pctx);

   if (!pan_tess_patch_vertices_ok(patch_vertices)) {
      static unsigned bad_counter;
      const unsigned nbad = p_atomic_inc_return(&bad_counter);
      if (nbad <= 16 || (nbad % 64) == 0) {
         mesa_loge("panfrost: set_patch_vertices #%u got %u control points per"
                   " patch, outside 1..%u - stored as 0 (no usable patch size)"
                   ", patch draws are skipped",
                   nbad, patch_vertices, PAN_TESS_MAX_PATCH_VERTICES);
      }

      /* 越界不夹到 32：夹了会按错误的大小算工作组与输出缓冲，画错比不画难查。
       * 存 0 让派发计划按"没有可用的控制点数"处理并写原因，这一笔整次不画 */
      patch_vertices = 0;
   }

   /* 对照 asahi 的 agx_set_patch_vertices（agx_state.c）：只是记在上下文上，
    * 不在这里换算，绘制时与外壳声明的输出控制点数一起用 */
   ctx->patch_vertices = patch_vertices;
}

void
panfrost_tess_context_init(struct pipe_context *pctx)
{
   /* 开关关（架构不到 v10，或 RK_GS=0）时七个钩子一个都不挂：前端判空后对两个阶段
    * 的建入口返回 E_OUTOFMEMORY 并写原因（Shader.cpp 的阶段能力判定），
    * set_patch_vertices 判空后只在补丁拓扑写一行原因（InputAssembly.cpp） */
   if (!panfrost_tess_enabled(pctx->screen))
      return;

   pctx->create_tcs_state = panfrost_create_tcs_state;
   pctx->bind_tcs_state = panfrost_bind_tcs_state;
   pctx->delete_tcs_state = panfrost_delete_tcs_state;

   pctx->create_tes_state = panfrost_create_tes_state;
   pctx->bind_tes_state = panfrost_bind_tes_state;
   pctx->delete_tes_state = panfrost_delete_tes_state;

   pctx->set_patch_vertices = panfrost_set_patch_vertices;
}
