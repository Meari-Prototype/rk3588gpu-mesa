/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 几何着色器的模拟（v10 起，RK_GS=0 关闭，panfrost_screen::gs_enabled）。
 *
 * bifrost 没有几何着色器阶段，几何着色器照 Asahi 的做法交给 src/poly 改写
 *（agx_state.c 的 agx_compile_variant），拆成四段程序（pan_gs_build_programs）：
 *   - 主 GS：计算程序，网格（图元，实例），写输出索引缓冲与流输出计数；
 *   - count：计算程序，输出数量不是常数时才有；
 *   - pre-GS：1×1×1 计算程序，算间接绘制参数、按缓冲剩余空间截断并推进流输出偏移、
 *     累加查询计数；
 *   - rast：硬件顶点着色器（IDVS），逐个输出顶点重新运行几何着色器选出该顶点的输出。
 * 前置的顶点着色器另编软件变体（panfrost_gs_vs_sw_nir），按 VERTEX 阶段由计算作业
 * 派发，输出写进顶点输出缓冲。poly 胶水与内部直通几何着色器的生成器在
 * src/panfrost/compiler 的 pan_nir_poly.c，与 PanVK 共用。
 *
 * 绘制（本文件末尾一节与 pan_cmdstream_gs.c 的 panfrost_gs_draw_vbo）照 Asahi 直接绘制的
 * 写法（agx_state.c 的 agx_batch_geometry_params）与 PanVK（csf/panvk_vX_cmd_gs.c）：
 *   - 输入装配在 GPU 上按原拓扑做：带索引时 poly_vertex_params 直接指应用的索引缓冲
 *     （index_buffer、index_size_B、index_buffer_range_el），软件顶点变体按索引取顶点，
 *     主 GS 与 rast 按原拓扑取行；CPU 不读索引缓冲；
 *   - 图元重启：libpan 的展开内核（panlib_gs_unroll_restart）在 GPU 上把索引展开成列表，
 *     setup 内核（panlib_gs_setup_indirect）按展开后的数量在 GPU 上填两个参数缓冲；
 *     CPU 按不带重启时的数量取上界，派发网格取上界，多出来的线程由越界判断丢掉；
 *   - 间接绘制、DrawAuto 与细分接几何着色器：数量只在 GPU 内存里，setup 内核按绘制
 *     命令（参数缓冲、命令流算的 DrawAuto 命令或细分前缀和的输出绘制参数）在 GPU 上
 *     填两个参数缓冲、从本批的细分 heap 分各块缓冲并写各级的工作组数，各级按它派发
 *    （照 asahi 的 libagx_gs_setup_indirect 与 PanVK 的 cmd_gs_launch_chain）；
 *   - 流输出：全部经几何链（顶点着色器的流输出由内部直通几何着色器承担），偏移只有
 *     GPU 上的一份；声明用到而没绑目标的槽按已满的缓冲处理（D3D11 功能规范 14.6 节）：
 *     绘制与光栅化正常，这条流不写，PrimitiveStorageNeeded 仍然计数；
 *   - RasterizedStream 不在程序写到的流中时（含 D3D11_SO_NO_RASTERIZED_STREAM），
 *     这一笔按丢弃光栅化处理（panfrost_gs_rasterized_stream_off）。
 * 不走这条路的形态：IA 拓扑与几何着色器声明的输入图元不符、直接绘制超过每批 heap
 *（PANFROST_GS_HEAP_SIZE）或数量超过 32 位；都写原因。
 */
// 文档：D3D-GSSO

#include "pan_gs.h"

#include <inttypes.h>

#include "compiler/nir/nir_builder.h"
#include "nir/tgsi_to_nir.h"
#include "nir_xfb_info.h"   /* 多流声明的 xfb_info 转换 */
#include "util/hash_table.h"
#include "util/log.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"
#include "util/u_debug.h"
#include "util/u_dynarray.h"
#include "util/u_prim.h"
#include "panfrost/lib/pan_gs_draw.h"
#include "pan_bo.h"
#include "pan_compiler.h"
#include "pan_context.h"
#include "pan_index_range.h"
#include "pan_job.h"
#include "pan_nir.h"
#include "pan_screen.h"
#include "pan_sidefx.h"
#include "pan_tess.h"
#include "pan_tess_chain.h"

const char *
panfrost_gs_shape_name(enum poly_gs_shape shape)
{
   switch (shape) {
   case POLY_GS_SHAPE_DYNAMIC_INDEXED:
      return "dynamic-indexed";
   case POLY_GS_SHAPE_STATIC_INDEXED:
      return "static-indexed";
   case POLY_GS_SHAPE_STATIC_PER_PRIM:
      return "static-per-prim";
   case POLY_GS_SHAPE_STATIC_PER_INSTANCE:
      return "static-per-instance";
   default:
      return "?";
   }
}

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

void
panfrost_gs_prepare_nir(nir_shader *gs, unsigned gpu_id)
{
   assert(gs->info.stage == MESA_SHADER_GEOMETRY);

   /* 与 create_vs_state 同样的建时步骤（pan_shader.c），I/O 降成 poly_nir_lower_gs 要的
    * load_per_vertex_input / store_output（poly_nir_lower_gs.c 的 lower_gs_inputs、
    * lower_store_to_var）。之后照 Asahi 重收 shader_info（agx_shader_initialize）。 */
   pan_preprocess_nir(gs, gpu_id);
   pan_nir_lower_texture_early(gs, gpu_id);
   NIR_PASS(_, gs, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
            glsl_type_size, 0);
   nir_shader_gather_info(gs, nir_shader_get_entrypoint(gs));
}

/* ro_to_rw_poly 与 load_rasterization_stream 的降低、poly 内部指令的整套驱动侧
 * 降低（panfrost_nir_lower_poly_intrinsics）在 pan_nir_lower_sysvals.c：几何着色器的
 * 各段与经 src/poly 改写后的外壳、域着色器留下同一批指令，两条路径调用这一个共用入口。 */

/* load_stat_query_address_poly 只有 pre-GS 用（poly_nir_lower_gs.c 的
 * create_pre_gs），对 GS_INVOCATIONS、GS_PRIMITIVES、C_INVOCATIONS、C_PRIMITIVES 四个计数器
 * 做读改写（geometry.cl 的 poly_pre_gs）。四个 BASE（pipe_statistics_query_index 3..6）低
 * 2 位各不相同，各占 4 字节。
 * 这段地址由 sysval PAN_SYSVAL_POLY_STAT_QUERY 取（pan_nir_lower_sysvals.c
 * 降成 UBO 读），绘制派发前填 ctx->poly.stat_query：有 PIPELINE_STATISTICS 查询时指向
 * 上下文的计数缓冲，查询读快照；没有查询时指向每批 scratch 后半段的汇点
 * （PANFROST_GS_SCRATCH_SINK 起 16 字节，清零，谁也不读），不依赖越界写
 * 被丢弃 */

/* 越界线程的丢弃见 pan_nir_poly.h 的 pan_nir_guard_poly_threads（几何着色器各段、
 * 软件顶点变体与域的软件变体共用，与 PanVK 同一份）。 */

/* rast 程序的 store_output 补齐（pan_nir_fixup_rast_outputs）与内存写的位置段守卫
 *（pan_nir_guard_rast_writes）在 pan_nir_poly.c，与 PanVK 共用。gallium 没有 16 位
 * 输出槽，补齐时不传 16 位槽掩码。 */

void
panfrost_gs_lower_nir(nir_shader *gs, unsigned gpu_id,
                      struct panfrost_gs_nir *out)
{
   nir_shader *count = NULL, *rast = NULL, *pre_gs = NULL;
   /* 主 GS 把结果被用到的原子返回值写入转交区，rast 读回；流输出写记录不打开
    *（驱动没有读回的一方）。没有这类原子时 atomic_result_words 为 0，NIR 不变。 */
   const struct poly_gs_debug debug = {
      .forward_atomic_results = true,
   };

   memset(out, 0, sizeof(*out));
   /* 拆分会克隆这份着色器得到 count 与 rast，主 GS 就是它自己。应用的几何着色器
    * 经 tgsi_to_nir 末尾的 nir_lower_uniforms_to_ubo，first_ubo_is_default_ubo
    * 已经是真。内部直通几何着色器用 nir_builder_init_simple_shader 新建，不走那一
    * 步，这一位是假；panfrost_shader_compile 在这里断言。拆分之前置上，三份才带
    * 得上。pre-GS 是 poly 另建的，下面单独置。直通几何着色器不读默认 UBO。 */
   gs->info.first_ubo_is_default_ubo = true;
   poly_nir_lower_gs(gs, &count, &rast, &pre_gs, &out->info, &debug);

   /* 主 GS 与 count：网格（图元，实例），工作组 64×1×1 */
   pan_nir_lower_poly_to_compute(gs, PANFROST_GS_WORKGROUP_SIZE);
   pan_nir_guard_poly_threads(gs, false);
   panfrost_nir_lower_poly_intrinsics(gs);

   if (count) {
      pan_nir_lower_poly_to_compute(count, PANFROST_GS_WORKGROUP_SIZE);
      pan_nir_guard_poly_threads(count, false);
      panfrost_nir_lower_poly_intrinsics(count);
   }

   /* pre-GS：poly 已建成计算程序（create_pre_gs），补工作组大小；它是从头建的，没经过
    * tgsi_to_nir 的 nir_lower_uniforms_to_ubo，补上 panfrost_shader_compile 断言的
    * first_ubo_is_default_ubo（它不读 UBO） */
   pre_gs->info.workgroup_size[0] = 1;
   pre_gs->info.workgroup_size[1] = 1;
   pre_gs->info.workgroup_size[2] = 1;
   pre_gs->info.first_ubo_is_default_ubo = true;
   panfrost_nir_lower_poly_intrinsics(pre_gs);

   /* rast：硬件 VS。poly 建的临时变量要 preprocess 降掉，postprocess 做视口变换 /
    * 点大小，与 create_vs_state 交给编译的 NIR 同一形态 */
   panfrost_nir_lower_poly_intrinsics(rast);
   pan_nir_fixup_rast_outputs(rast, NULL);
   /* rast 编成 IDVS 的两段，流输出的写与几何着色器自己的内存写都只在位置段执行
    * 一次；不带流输出的程序同样要守（几何着色器写 UAV 时两段各写一遍） */
   pan_nir_guard_rast_writes(rast);
   pan_preprocess_nir(rast, gpu_id);
   pan_postprocess_nir(rast, gpu_id);

   out->main = gs;
   out->count = count;
   out->pre_gs = pre_gs;
   out->rast = rast;

   if (out->info.xfb) {
      unsigned xfb_stores = 0;

      nir_foreach_function_impl(impl, rast) {
         nir_foreach_block(block, impl) {
            nir_foreach_instr(instr, block) {
               if (instr->type == nir_instr_type_intrinsic &&
                   nir_instr_as_intrinsic(instr)->intrinsic ==
                      nir_intrinsic_store_global)
                  xfb_stores++;
            }
         }
      }

      static unsigned log_cnt;
      unsigned n = p_atomic_inc_return(&log_cnt);
      if (n <= 16 || (n % 64) == 0)
         mesa_logi("panfrost: geometry shader with stream output: the rast VS "
                   "writes %u global stores; the pre-GS advances the stream "
                   "output offsets on the GPU (#%u)",
                   xfb_stores, n);
   }
}

/* 软件顶点变体（接几何链与接外壳的两份）的输入装配，照 PanVK 的
 * panvk_nir_lower_vs_sw 与 poly 的 poly_nir_lower_sw_vs（src/poly/nir/poly_nir_lower_vs.c）：
 *  - 程序按 VERTEX 阶段编、由 RUN_COMPUTE 派发，网格（索引或顶点位置，实例），工作组
 *    1×1×1；线程 x 是输出写顶点输出缓冲的行号（poly 的 lower_vs_before_gs 写成
 *    load_vertex_id_zero_base，这里换成原始线程号）；
 *  - 顶点号 = 带索引时 poly_vertex_params 指的索引缓冲第 x 项（poly_load_index_buffer
 *    按 index_size_B 取 8、16 或 32 位，越界的索引读第 0 项以免越界访问、结果为 0），
 *    不带索引时 x；再加
 *    load_first_vertex（驱动按绘制填：带索引时是基准顶点，不带索引时是起始顶点）。
 *    派发时 GLOBAL_ATTRIBUTE_OFFSET 为 0，SV_VertexID 就是这个顶点号；
 *  - 实例号是线程 y（0 起）。属性用 load_attribute_pan(顶点号, 实例号) 显式取：每实例
 *    属性按 实例号 / 步进率 取元素，起始实例乘步长加在属性描述符的偏移上
 *    （pan_cmdstream.c 的 panfrost_emit_vertex_data，与 IDVS 绘制同一份表），先除后加，
 *    与 D3D11 功能规范 8.4.1 节相同。
 * 索引缓冲是应用的那一块（或 GPU 展开图元重启后的那一块，见 panfrost_gs_plan_upload），
 * CPU 不读。 */
static bool
lower_vs_sw_attribute(nir_builder *b, nir_intrinsic_instr *intr,
                      UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_input)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   /* 两个操作数先写成 load_vertex_id / load_instance_id，由 poly_nir_lower_sw_vs 与
    * 应用读的 SV_VertexID、SV_InstanceID 一起换成软件输入装配的取值 */
   nir_def *ld = nir_load_attribute_pan(
      b, intr->def.num_components, intr->def.bit_size, nir_load_vertex_id(b),
      nir_load_instance_id(b), nir_get_io_offset_src(intr)->ssa,
      .base = nir_intrinsic_base(intr),
      .component = nir_intrinsic_component(intr),
      .dest_type = nir_intrinsic_dest_type(intr),
      .io_semantics = nir_intrinsic_io_semantics(intr));
   nir_def_replace(&intr->def, ld);
   return true;
}

static bool
lower_vs_sw_row(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_vertex_id_zero_base)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_load_raw_vertex_id_pan(b));
   return true;
}

nir_shader *
panfrost_gs_vs_sw_nir(const nir_shader *vs, void *mem_ctx)
{
   assert(vs->info.stage == MESA_SHADER_VERTEX);

   nir_shader *s = nir_shader_clone(mem_ctx, vs);

   /* 软件变体只写顶点输出缓冲，流输出（如有）由 XFB 变体 / GS 管 */
   s->xfb_info = NULL;
   s->info.has_transform_feedback_varyings = false;

   NIR_PASS(_, s, poly_nir_lower_vs_before_gs);
   NIR_PASS(_, s, nir_shader_intrinsics_pass, lower_vs_sw_attribute,
            nir_metadata_control_flow, NULL);

   /* 顶点号从索引缓冲取（带分支：不带索引时不发读），实例号取线程 y */
   NIR_PASS(_, s, poly_nir_lower_sw_vs);
   NIR_PASS(_, s, nir_shader_intrinsics_pass, lower_vs_sw_row,
            nir_metadata_none, NULL);

   pan_nir_guard_poly_threads(s, true);
   panfrost_nir_lower_poly_intrinsics(s);
   return s;
}

/* ---------------------------------------------------------------------- */
/* 驱动侧：CSO、编译、日志、绘制跳过                                       */
/* ---------------------------------------------------------------------- */

/* 还剩下驱动不认的 *_poly intrinsic 时不进 bifrost（那里是 UNREACHABLE / 断言，开发板的
 * 构建开着断言会 abort），建 GS 失败、前端返回 E_OUTOFMEMORY。三个参数缓冲（vertex /
 * geometry / tess）与管线统计的四个计数器地址由
 * panfrost_nir_lower_sysvals 处理，不算。 */
const char *
panfrost_gs_unsupported_intrinsic(nir_shader *s)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            const char *name = nir_intrinsic_infos[intr->intrinsic].name;
            size_t len = strlen(name);

            if (intr->intrinsic == nir_intrinsic_load_vertex_param_buffer_poly ||
                intr->intrinsic == nir_intrinsic_load_geometry_param_buffer_poly ||
                /* 管线统计四个计数器的地址也由
                 * panfrost_nir_lower_sysvals 降（PAN_SYSVAL_POLY_STAT_QUERY） */
                intr->intrinsic == nir_intrinsic_load_stat_query_address_poly)
               continue;

            if (len > 5 && !strcmp(name + len - 5, "_poly"))
               return name;

            if (intr->intrinsic == nir_intrinsic_emit_vertex ||
                intr->intrinsic == nir_intrinsic_end_primitive ||
                intr->intrinsic == nir_intrinsic_load_per_vertex_input)
               return name;
         }
      }
   }

   return NULL;
}

static unsigned
pan_stats_instrs(const struct pan_stats *stats)
{
   switch (stats->isa) {
   case PAN_STAT_VALHALL:
      return stats->valhall.instrs;
   case PAN_STAT_BIFROST:
      return stats->bifrost.instrs;
   case PAN_STAT_MIDGARD:
      return stats->midgard.inst;
   default:
      return 0;
   }
}

static struct panfrost_compiled_shader *
pan_gs_variant(struct panfrost_uncompiled_shader *p)
{
   return p ? util_dynarray_begin(&p->variants) : NULL;
}

/* 只有一个变体的 CSO：照 panfrost_create_compute_state 编，NIR 用完即丢。用法见
 * pan_gs.h。 */
struct panfrost_uncompiled_shader *
panfrost_compile_one_variant(struct panfrost_context *ctx, nir_shader *nir,
                             const struct panfrost_shader_key *key)
{
   struct panfrost_uncompiled_shader *p = panfrost_alloc_shader(nir);
   ralloc_steal(p, nir);

   struct panfrost_compiled_shader *v =
      util_dynarray_grow(&p->variants, struct panfrost_compiled_shader, 1);
   memset(v, 0, sizeof(*v));
   if (key)
      v->key = *key;

   panfrost_shader_get(ctx->base.screen, &ctx->shaders, &ctx->descs, p,
                       &ctx->base.debug, v, 0);

   ralloc_free((void *)p->nir);
   p->nir = NULL;
   return p;
}

/* rast：照 create_vs_state 先预编一个变体；NIR 留着，绘制接线单按 FS 链接信息
 *（panfrost_vs_key，pan_gs_rast_variant）取别的变体。register_mirrors 是几何着色器的
 * 寄存器另写份掩码，预编之前记上，预编的键按像素着色器一份都不读取另写份的去留
 *（同 pan_shader.c 的 pan_create_shader_state），与绘制时的键相同 */
static struct panfrost_uncompiled_shader *
pan_gs_compile_rast(struct panfrost_context *ctx, nir_shader *nir,
                    uint32_t register_mirrors)
{
   struct panfrost_uncompiled_shader *p = panfrost_alloc_shader(nir);
   ralloc_steal(p, nir);
   p->register_mirrors = register_mirrors;

   struct panfrost_shader_key key = {0};
   key.vs.mirror_strip = panfrost_vs_key_mirror_strip(p, NULL);
   panfrost_new_variant_locked(ctx, p, &key);
   return p;
}

static void
pan_gs_free_programs(struct pipe_context *pctx, struct panfrost_gs_programs *g)
{
   struct panfrost_uncompiled_shader *progs[] = {g->main, g->count, g->pre_gs,
                                                 g->rast};

   for (unsigned i = 0; i < ARRAY_SIZE(progs); i++) {
      if (progs[i])
         panfrost_delete_shader_state(pctx, progs[i]);
   }
}

static bool
pan_gs_compiled_ok(struct panfrost_uncompiled_shader *p)
{
   struct panfrost_compiled_shader *v = pan_gs_variant(p);
   return v && v->bin.gpu != 0;
}

/* 一份几何着色器的四段程序：建时步骤（panfrost_gs_prepare_nir）、poly 改写与驱动侧
 * 降低（panfrost_gs_lower_nir）、残留指令检查、四段编译与空二进制判定。应用的
 * 几何着色器与内部直通几何着色器都经 pan_gs_create_state 调这一处。nir 是 CSO 上
 * 留着的那一份（就地做建时步骤，之后重拆从这里开始），拆分用它的克隆。结构挂在
 * owner 的 ralloc 树上。失败时写原因（几何着色器序号、输入图元与原因）并返回 NULL，
 * 已编的程序已释放。 */
static struct panfrost_gs_programs *
pan_gs_build_programs(struct panfrost_context *ctx,
                      struct panfrost_uncompiled_shader *owner, nir_shader *nir,
                      bool passthrough)
{
   static unsigned serial_counter;
   struct pipe_context *pctx = &ctx->base;
   struct panfrost_device *dev = pan_device(pctx->screen);
   const unsigned gpu_id = panfrost_device_gpu_id(dev);
   const unsigned serial = p_atomic_inc_return(&serial_counter);
   const char *const kind = passthrough ? "internal passthrough " : "";
   const char *why = NULL;

   struct panfrost_gs_programs *g = rzalloc(owner, struct panfrost_gs_programs);
   if (!g) {
      mesa_loge("panfrost: %sgeometry shader #%u NOT created: out of memory for"
                " the %u-byte program table",
                kind, serial, (unsigned)sizeof(*g));
      return NULL;
   }

   g->serial = serial;
   g->passthrough = passthrough;
   g->in_prim = nir->info.gs.input_primitive;

   const enum mesa_prim in_prim = nir->info.gs.input_primitive;
   const enum mesa_prim out_prim = nir->info.gs.output_primitive;
   const unsigned max_vertices = nir->info.gs.vertices_out;

   panfrost_gs_prepare_nir(nir, gpu_id);

   struct panfrost_gs_nir lowered;
   panfrost_gs_lower_nir(nir_shader_clone(NULL, nir), gpu_id, &lowered);
   g->info = lowered.info;

   nir_shader *parts[] = {lowered.main, lowered.count, lowered.pre_gs,
                          lowered.rast};
   char why_buf[96];
   for (unsigned i = 0; i < ARRAY_SIZE(parts) && !why; i++) {
      const char *bad = parts[i] ? panfrost_gs_unsupported_intrinsic(parts[i])
                                 : NULL;
      if (bad) {
         snprintf(why_buf, sizeof(why_buf),
                  "intrinsic %s left after lowering", bad);
         why = why_buf;
      }
   }

   if (why) {
      for (unsigned i = 0; i < ARRAY_SIZE(parts); i++)
         ralloc_free(parts[i]);
   } else {
      /* 编译：所有权交给各自的 CSO */
      g->main = panfrost_compile_one_variant(ctx, lowered.main, NULL);
      g->count = lowered.count
                    ? panfrost_compile_one_variant(ctx, lowered.count, NULL)
                    : NULL;
      g->pre_gs = panfrost_compile_one_variant(ctx, lowered.pre_gs, NULL);
      g->rast =
         pan_gs_compile_rast(ctx, lowered.rast, owner->register_mirrors);

      /* 静态拓扑、没有副作用时主 GS 什么都不用写（poly_nir_lower_gs.c 的
       * optimize_static_topology："effectively eliminates the compute dispatch
       * entirely"），编出来是空的：不留，绘制据 main == NULL 不派发 */
      if (!pan_gs_compiled_ok(g->main) &&
          g->info.shape != POLY_GS_SHAPE_DYNAMIC_INDEXED) {
         panfrost_delete_shader_state(pctx, g->main);
         g->main = NULL;
      }

      if ((g->main && !pan_gs_compiled_ok(g->main)) ||
          (!g->main && g->info.shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) ||
          (g->count && !pan_gs_compiled_ok(g->count)) ||
          !pan_gs_compiled_ok(g->pre_gs) || !pan_gs_compiled_ok(g->rast))
         why = "a program compiled to an empty binary";
   }

   if (why) {
      /* 失败行单独计数限次（前 16 次，之后每 64 次） */
      static unsigned fail_counter;
      unsigned nfail = p_atomic_inc_return(&fail_counter);
      if (nfail <= 16 || (nfail % 64) == 0)
         mesa_loge("panfrost: %sgeometry shader #%u NOT created (failure %u):"
                   " %s (input %s)",
                   kind, serial, nfail, why, u_prim_name(in_prim));
      pan_gs_free_programs(pctx, g);
      ralloc_free(g);
      return NULL;
   }

   /* 每个 GS 一行（前 16 个，之后每 64 个一行）：各程序的工作寄存器数与指令数。
    * rast 是 IDVS，指令数写 位置着色器 + varying 着色器 */
   if (serial <= 16 || (serial % 64) == 0) {
      struct panfrost_compiled_shader *m = pan_gs_variant(g->main);
      struct panfrost_compiled_shader *c = pan_gs_variant(g->count);
      struct panfrost_compiled_shader *pg = pan_gs_variant(g->pre_gs);
      struct panfrost_compiled_shader *r = pan_gs_variant(g->rast);
      char main_str[48] = "empty (static topology, not dispatched)";
      char count_str[48] = "none (static counts)";

      if (m)
         snprintf(main_str, sizeof(main_str), "%u regs %u instrs",
                  m->info.work_reg_count, pan_stats_instrs(&m->info.stats));
      if (c)
         snprintf(count_str, sizeof(count_str), "%u regs %u instrs",
                  c->info.work_reg_count, pan_stats_instrs(&c->info.stats));

      mesa_logi("panfrost: %sgeometry shader #%u compiled: %s -> %s, "
                "max %u vertices, poly shape %s, %u indices/prim, "
                "%u count words%s%s; main %s; count %s; "
                "pre-GS %u regs %u instrs; rast VS %u+%u regs %u+%u instrs",
                kind, serial, u_prim_name(in_prim), u_prim_name(out_prim),
                max_vertices, panfrost_gs_shape_name(g->info.shape),
                g->info.max_indices, g->info.count_words,
                g->info.prefix_sum ? ", prefix sum" : "",
                g->info.xfb ? ", stream output" : "", main_str, count_str,
                pg->info.work_reg_count, pan_stats_instrs(&pg->info.stats),
                r->info.work_reg_count,
                r->info.vs.secondary_enable ? r->info.vs.secondary_work_reg_count
                                            : 0,
                pan_stats_instrs(&r->info.stats),
                pan_stats_instrs(&r->info.stats_idvs_varying));
   }

   return g;
}

/* 建一份几何着色器 CSO。passthrough 为真时是驱动自己生成的内部直通几何着色器
 *（见 pan_gs_passthrough_get），否则是应用绑的几何着色器。两者走同一套拆分、编译
 * 与失败判定（pan_gs_build_programs），只在建立来源与绘制判定上不同。 */
static struct panfrost_uncompiled_shader *
pan_gs_create_state(struct pipe_context *pctx,
                    const struct pipe_shader_state *cso, bool passthrough,
                    uint32_t register_mirrors)
{
   static unsigned domain_counter;
   struct panfrost_context *ctx = pan_context(pctx);

   nir_shader *nir = (cso->type == PIPE_SHADER_IR_TGSI)
                        ? panfrost_tgsi_to_nir(cso->tokens, pctx->screen)
                        : cso->ir.nir;
   if (!nir)
      return NULL;

   /* 域着色器直接写流输出：D3D 允许用域着色器的字节码建只做流输出的对象，前端把域
    * 翻译成 TGSI 交到这里（d3d10umd 的 Shader.cpp）。程序的输入图元（＝细分输出的
    * 图元）要到补丁绘制时才知道，所以建对象时只留下域的 NIR 与流输出声明，补丁绘制
    * 时按细分输出的图元取内部直通几何着色器（panfrost_gs_tess_passthrough）。 */
   const bool from_domain = nir->info.stage == MESA_SHADER_TESS_EVAL;

   if (nir->info.stage != MESA_SHADER_GEOMETRY && !from_domain) {
      mesa_loge("panfrost: create_gs_state got a %s shader",
                mesa_shader_stage_name(nir->info.stage));
      ralloc_free(nir);
      return NULL;
   }

   /* 只做流输出的对象必须带声明：没有声明的域着色器当几何着色器用没有意义（前端只在
    * 带声明时走这一条）。拒绝写原因并让建状态失败（前端记日志、返回 E_OUTOFMEMORY）。
    * 域的全部输出（含 SV_PrimitiveID 与两个整层选择）都由内部直通几何着色器逐顶点
    * 搬，不另作限制。 */
   if (from_domain && !cso->stream_output.num_outputs) {
      static unsigned reject_counter;
      const unsigned nreject = p_atomic_inc_return(&reject_counter);

      if (nreject <= 16 || (nreject % 64) == 0) {
         mesa_loge("panfrost: stream output object from a domain shader NOT"
                   " created (failure %u): the stream output declaration has no"
                   " entry (%u declaration entries)",
                   nreject, cso->stream_output.num_outputs);
      }
      ralloc_free(nir);
      return NULL;
   }

   /* GS 的流输出声明与 VS 同一份转换（pan_gs.h 的 panfrost_xfb_from_decl）：TGSI 的
    * pipe_stream_output_info → xfb_info，poly 据此在 rast 程序里写流输出、在 pre-GS
    * 里更新偏移。做不到的声明让创建失败。GS 的声明带流号（D3D11），poly 的按流写缓冲
    * 与各流分别截断从 xfb_info 的 buffer_to_stream 取归属。 */
   if (cso->type == PIPE_SHADER_IR_TGSI && cso->stream_output.num_outputs &&
       !panfrost_xfb_from_decl(nir, &cso->stream_output)) {
      ralloc_free(nir);
      return NULL;
   }

   struct panfrost_uncompiled_shader *so = panfrost_alloc_shader(nir);
   ralloc_steal(so, nir);
   so->stream_output = cso->stream_output;
   so->register_mirrors = register_mirrors;

   if (from_domain) {
      /* 域的输出已经换成 xfb_info（上面一段），内部直通几何着色器由它生成：各程序留到
       * 补丁绘制时按细分输出的图元编（panfrost_gs_tess_passthrough），这里 so->gs
       * 为空、只留一行说明。建对象的失败（声明转不了）已在上面拒过，绘制时的失败
       * 另写原因。 */
      const unsigned n = p_atomic_inc_return(&domain_counter);

      if (n <= 8 || (n % 64) == 0) {
         mesa_logi("panfrost: stream output object #%u built from domain shader"
                   " bytecode: %u outputs, buffer 0 stride %u dwords; the"
                   " internal passthrough geometry shader is compiled by the"
                   " first patch draw of each tessellation output primitive",
                   n, cso->stream_output.num_outputs,
                   cso->stream_output.stride[0]);
      }
      return so;
   }

   so->gs = pan_gs_build_programs(ctx, so, nir, passthrough);
   if (!so->gs) {
      panfrost_delete_shader_state(pctx, so);
      return NULL;
   }

   return so;
}

static void *
panfrost_create_gs_state(struct pipe_context *pctx,
                         const struct pipe_shader_state *cso)
{
   return pan_gs_create_state(pctx, cso, false, 0);
}

/* 同 create_gs_state，rast 程序预编前记上掩码。经 panfrost_sw_geom_ops 给
 * pan_shader.c 的 panfrost_create_shader_state_mirrored 调。 */
static void *
panfrost_gs_create_state_mirrored(struct pipe_context *pctx,
                                  const struct pipe_shader_state *cso,
                                  uint32_t register_mirrors)
{
   if (!pan_screen(pctx->screen)->gs_enabled)
      return NULL;

   return pan_gs_create_state(pctx, cso, false, register_mirrors);
}

static void
panfrost_bind_gs_state(struct pipe_context *pctx, void *hwcso)
{
   struct panfrost_context *ctx = pan_context(pctx);

   /* GS 没有单一的编译结果：ctx->prog[GEOMETRY] 恒为空（栈大小等按 prog[] 走的逻辑
    * 都跳过它），各程序在 uncompiled->gs 里，由绘制接线单取用 */
   ctx->uncompiled[MESA_SHADER_GEOMETRY] = hwcso;
   ctx->prog[MESA_SHADER_GEOMETRY] = NULL;
   ctx->dirty_shader[MESA_SHADER_GEOMETRY] |= PAN_DIRTY_STAGE_SHADER;
}

static void
panfrost_delete_gs_state(struct pipe_context *pctx, void *hwcso)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_uncompiled_shader *so = hwcso;

   /* 运行时是否保证先解绑再删未查到，删掉还绑着的就当解绑 */
   if (ctx->uncompiled[MESA_SHADER_GEOMETRY] == so)
      ctx->uncompiled[MESA_SHADER_GEOMETRY] = NULL;

   if (so->gs)
      pan_gs_free_programs(pctx, so->gs);

   /* 域字节码建的流输出对象按细分输出的图元建的内部直通几何着色器挂在它的缓存上，
    * panfrost_delete_shader_state 释放 CSO 时随缓存一起删 */
   panfrost_delete_shader_state(pctx, so);
}

/* D3D11 的 RasterizedStream（0..3，0xFFFFFFFF = D3D11_SO_NO_RASTERIZED_STREAM）记在
 * 流输出来源的 CSO 上：几何着色器的 CSO，或只做流输出时顶点着色器的 CSO（前端用
 * 顶点着色器字节码建的只做流输出对象）。gallium 的 pipe_shader_state 没有这个字段，
 * d3d10umd 的 CreateGeometryShaderWithStreamOutput11_1 在建完状态后调这个补记（声明在
 * pan_wddm_frontend.h）。顶点着色器来源的取值在
 * 取内部直通几何着色器时照抄过去（pan_gs_passthrough_get），之后两种来源同一条路：
 * panfrost_gs_plan_upload 把它放进顶点参数缓冲的保留字（poly_vertex_params::_pad），
 * 多流的 rast 程序从那里选送光栅化的流；不在程序写到的流中时（含 ~0u）这一笔按
 * 丢弃光栅化处理（panfrost_gs_rasterized_stream_off）。几何着色器模拟关着时顶点
 * 着色器来源由硬件 XFB 程序写流输出，取值非 0 时不光栅化（pan_cmdstream.c 的
 * panfrost_single_draw_direct）。缺省 0 = 流 0（D3D10 的唯一写法），所以 10.x 路径
 * 不用调。签名不变。 */
void
panfrost_gs_set_rasterized_stream(struct panfrost_uncompiled_shader *gs_state,
                                  unsigned stream)
{
   gs_state->rasterized_stream = stream;
}

/* 给 pan_shader.c 的三个入口（pan_context.h 的 struct panfrost_sw_geom_ops）。 */
static const struct panfrost_sw_geom_ops pan_gs_sw_geom_ops = {
   .vs_sw_nir = panfrost_gs_vs_sw_nir,
   .compile_vs_sw = panfrost_gs_compile_vs_sw,
   .create_state_mirrored = panfrost_gs_create_state_mirrored,
};

void
panfrost_gs_context_init(struct pipe_context *pctx)
{
   /* 入口表不论开关都装上：RK_GS=0 与 v10 以下时 create_state_mirrored 自己返回
    * NULL，另两个在 pan_shader.c 里被 gs_enabled、so->vs_sw_nir 的判定挡住，行为与
    * 直接调用时相同 */
   pan_context(pctx)->sw_geom_ops = &pan_gs_sw_geom_ops;

   /* GS 默认打开（v10+），RK_GS=0 时三个钩子留空：d3d10umd 判空后对真 GS 回
    * E_OUTOFMEMORY（Shader.cpp），与不支持几何着色器时的行为相同 */
   if (!pan_screen(pctx->screen)->gs_enabled)
      return;

   pctx->create_gs_state = panfrost_create_gs_state;
   pctx->bind_gs_state = panfrost_bind_gs_state;
   pctx->delete_gs_state = panfrost_delete_gs_state;
}

struct panfrost_compiled_shader *
panfrost_gs_compile_vs_sw(struct panfrost_context *ctx,
                          struct panfrost_uncompiled_shader *so,
                          mesa_shader_stage next_stage)
{
   static unsigned log_cnt;
   struct panfrost_device *dev = pan_device(ctx->base.screen);
   const nir_shader *hw_nir = so->nir;
   const bool before_tcs = next_stage == MESA_SHADER_TESS_CTRL;
   const char *next_name = before_tcs ? "hull shader" : "geometry shader";

   /* 只有两种下一阶段用得上软件变体：外壳（控制点写进顶点输出缓冲，由外壳的计算
    * 程序读）与几何着色器（输出给软件装配的几何链）。别的一律不编，写原因：编译
    * 产物会被当成对应的那一份取用，键填错了链就接错。没有源 NIR（RK_GS=0 建的
    * CSO，或不是顶点着色器）时同样写原因。 */
   if ((next_stage != MESA_SHADER_TESS_CTRL &&
        next_stage != MESA_SHADER_GEOMETRY) ||
       !so->vs_sw_nir) {
      static unsigned bad_counter;
      const unsigned nbad = p_atomic_inc_return(&bad_counter);
      if (nbad <= 16 || (nbad % 64) == 0) {
         mesa_loge("panfrost: vertex shader: no software variant for a following"
                   " %s (stage %u, source NIR %s); only hull and geometry"
                   " shaders use one, compiled from the NIR kept at CSO"
                   " creation (not compiled)",
                   mesa_shader_stage_name(next_stage), (unsigned)next_stage,
                   so->vs_sw_nir ? "kept" : "not kept");
      }
      return NULL;
   }

   /* 每种下一阶段一个槽，已编过直接复用 */
   struct panfrost_compiled_shader **slot = before_tcs ? &so->vs_sw_tcs
                                                       : &so->vs_sw;
   if (*slot)
      return *slot;

   /* 源 NIR 在建 CSO 时于后处理之前克隆（pan_shader.c 的
    * panfrost_create_shader_state）：位置是裁剪空间原值，没有做视口变换、点大小没有
    * 转 16 位、noperspective 输出没有乘 w。这里再克隆一份走与硬件变体相同的建时
    * 后半段，源 NIR 留给另一个槽。 */
   nir_shader *sw_nir = nir_shader_clone(NULL, so->vs_sw_nir);

   pan_postprocess_nir(sw_nir, panfrost_device_gpu_id(dev));
   if (so->from_tgsi && dev->arch >= 6)
      NIR_PASS(_, sw_nir, panfrost_nir_retype_tgsi_vs_inputs);

   struct panfrost_compiled_shader *v = calloc(1, sizeof(*v));
   if (!v) {
      ralloc_free(sw_nir);
      mesa_loge("panfrost: vertex shader: software variant for a following %s"
                " NOT compiled: out of memory for the %zu-byte variant",
                next_name, sizeof(*v));
      return NULL;
   }

   v->key.vs.sw_before_gs = !before_tcs;
   v->key.vs.sw_before_tcs = before_tcs;

   so->nir = sw_nir;
   panfrost_shader_get(ctx->base.screen, &ctx->shaders, &ctx->descs, so,
                       &ctx->base.debug, v, 0);
   so->nir = hw_nir;
   ralloc_free(sw_nir);
   *slot = v;

   /* 没有输出的 VS（d3d10umd 建设备时的 empty_vs，Device.cpp）改写后什么也不写，
    * 二进制为空，不是编译失败；绘制接线据 bin.gpu == 0 不派发 */
   const bool no_outputs = hw_nir->info.outputs_written == 0;
   const char *status = v->bin.gpu ? "compiled"
                        : no_outputs ? "empty (VS has no outputs)"
                                     : "NOT compiled";

   unsigned n = p_atomic_inc_return(&log_cnt);
   if (n <= 16 || (n % 64) == 0) {
      mesa_logi("panfrost: vertex shader #%u: software variant for a following "
                "%s %s: %u regs %u instrs, %u outputs "
                "to the vertex output buffer",
                n, next_name, status, v->info.work_reg_count,
                pan_stats_instrs(&v->info.stats),
                util_bitcount64(so->vs_sw_outputs));
   }

   return v;
}

/* ---------------------------------------------------------------------- */
/* 绘制接线                                                                 */
/* ---------------------------------------------------------------------- */

/* 每批 heap 的大小：
 *  - 装每次绘制的顶点输出缓冲（顶点数 × 输出数 × 16 B，poly_tcs_in_size）、动态拓扑的
 *    输出索引缓冲（图元数 × max_indices × 4 B）、count 缓冲与图元重启展开后的索引；
 *  - 装不下时换新批次（panfrost_gs_single_draw）；单次绘制超过整个 heap 的跳过并记日志；
 *  - 远小于 2^31：GPU 端分配（libpan geometry.cl 的 pan_gs_heap_alloc_offs）的溢出标志
 *    在 poly_heap.bottom 第 31 位。Asahi 用 128 MiB（agx_state.c agx_batch_heap）；
 *  - 只给 GPU 用（PAN_BO_INVISIBLE），每批一个，随批次释放，BO 缓存复用。 */
#define PANFROST_GS_HEAP_SIZE (64u << 20)

/* "安全页"：参数里不用的指针。前半段只读（从不写，恒为 0），后半段给 pre-GS 写计数器 */
#define PANFROST_GS_SCRATCH_SIZE 256
#define PANFROST_GS_SCRATCH_SINK 128

/* RK_GS_DEBUG 的位（panfrost_screen::gs_debug），排障用，缺省都不设 */
#define PANFROST_GS_DEBUG_NO_PRE_GS (1u << 0) /* 不派发 pre-GS */
#define PANFROST_GS_DEBUG_DIRECT    (1u << 1) /* rast 用 CPU 算的数直接画，不读间接参数 */
#define PANFROST_GS_DEBUG_LOG_ALL   (1u << 2) /* 每次带 GS 的绘制都记日志 */
/* 位 3（值 8）是 pan_tess_cull.h 的 PAN_TESS_CULL_DEBUG_KEEP_FACES */

enum pan_gs_skip {
   PAN_GS_SKIP_TOPOLOGY,
   PAN_GS_SKIP_TESS_TOPOLOGY,
   PAN_GS_SKIP_TESS_SO_DRAW,
   PAN_GS_SKIP_NO_SHADER,
   PAN_GS_SKIP_VS_SW,
   PAN_GS_SKIP_TOO_LARGE,
   PAN_GS_SKIP_NO_PROGRAM,
   PAN_GS_SKIP_OUT_OF_MEMORY,
   /* 以下两种只在内部直通几何着色器上出现（写外部内存的顶点阶段与邻接拓扑改走几何
    * 链）：拓扑不能直通，或者直通几何着色器无法创建。两者都丢弃这笔绘制，不改回硬件
    * 顶点着色器（改了副作用就多算）。 */
   PAN_GS_SKIP_PASSTHROUGH_TOPOLOGY,
   PAN_GS_SKIP_PASSTHROUGH_CREATE,
   PAN_GS_SKIP_COUNT,
};

static const char *const pan_gs_skip_names[PAN_GS_SKIP_COUNT] = {
   [PAN_GS_SKIP_TOPOLOGY] =
      "draw topology does not match the geometry shader input primitive",
   /* 细分这一路比的是细分输出的图元（点、线、三角形三者之一），不是 IA 拓扑：
    * 绘制的拓扑是补丁列表，与几何着色器的声明永远不相等，用上面那一句写会把对象
    * 写成错的一项 */
   [PAN_GS_SKIP_TESS_TOPOLOGY] =
      "tessellation output does not match the geometry shader input primitive",
   [PAN_GS_SKIP_TESS_SO_DRAW] =
      "the stream output object was built from domain shader bytecode; it only"
      " works with patch topology (its input is the tessellation output)",
   [PAN_GS_SKIP_NO_SHADER] = "no vertex or fragment shader bound",
   [PAN_GS_SKIP_VS_SW] =
      "the vertex shader software variant is missing (NOT compiled)",
   [PAN_GS_SKIP_TOO_LARGE] = "draw too large for the geometry shader path",
   [PAN_GS_SKIP_NO_PROGRAM] = "rast VS variant failed to compile",
   [PAN_GS_SKIP_OUT_OF_MEMORY] = "out of memory",
   [PAN_GS_SKIP_PASSTHROUGH_TOPOLOGY] =
      "the draw topology cannot be passed through by the internal passthrough "
      "geometry shader",
   [PAN_GS_SKIP_PASSTHROUGH_CREATE] =
      "the internal passthrough geometry shader was not created",
};

/* 每种原因各自计数：前 4 次记，之后每 1024 次记一次 */
static void
pan_gs_skip(enum pan_gs_skip why, const struct pipe_draw_info *info,
            unsigned count, const char *detail)
{
   static unsigned counter[PAN_GS_SKIP_COUNT];
   unsigned n = p_atomic_inc_return(&counter[why]);

   if (n <= 4 || (n % 1024) == 0)
      mesa_logw("panfrost: draw with a geometry shader skipped (%s%s%s; "
                "mode %s, %u vertices x %u instances; #%u of this kind)",
                pan_gs_skip_names[why], detail ? ": " : "",
                detail ? detail : "", u_prim_name(info->mode), count,
                info->instance_count, n);
}

/* 几何着色器声明的输入图元与细分输出的图元是否相符。不符时写原因并返回假，调用方
 * 整笔不画：几何链的输入装配按几何着色器的声明取顶点，邻接声明要多两个顶点，会
 * 读到顶点输出缓冲的行之外。
 *
 * 两处调用：接细分的绘制在派发细分链之前先判一次（pan_cmdstream_tess.c 的
 * panfrost_tess_draw_vbo，两边都在 CPU 上，不符的绘制因此不派发任何一段），几何链
 * 的计划入口再判一次（panfrost_gs_plan_init，作为最后的处理）。原因与取值只在函数里
 * 写一处：对象是两个图元，限频头 4 次之后每 1024 次。 */
bool
panfrost_gs_tess_input_agrees(struct panfrost_context *ctx,
                              const struct pipe_draw_info *info, unsigned count,
                              enum mesa_prim tess_output)
{
   struct panfrost_uncompiled_shader *gso =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];

   /* 域字节码建的流输出对象：内部直通几何着色器的输入图元就取细分输出的图元
    *（panfrost_gs_tess_passthrough 按它编），永远相符 */
   if (gso->nir->info.stage != MESA_SHADER_GEOMETRY)
      return true;

   const enum mesa_prim declared = gso->nir->info.gs.input_primitive;

   if (pan_tess_gs_input_matches(declared, tess_output))
      return true;

   char detail[96];

   snprintf(detail, sizeof(detail),
            "geometry shader input %s, tessellation output %s",
            u_prim_name(declared), u_prim_name(tess_output));
   pan_gs_skip(PAN_GS_SKIP_TESS_TOPOLOGY, info, count, detail);
   return false;
}

/* ---------------------------------------------------------------------- */
/* 内部直通几何着色器（写外部内存的顶点或域着色器、域字节码建的流输出对象） */
/* ---------------------------------------------------------------------- */

/* 一个来源 CSO 上按输入图元缓存的内部直通几何着色器。来源有三种：写外部内存的顶点
 * 着色器（图元取绘制拓扑分解后的图元）、写外部内存的域着色器与域字节码建的只做
 * 流输出的对象（图元取细分输出的图元）。缓存挂在来源 CSO 的 ralloc 树上，经
 * panfrost_uncompiled_shader::passthrough_gs 取，来源 CSO 释放时由析构函数删掉
 * 里面的几何着色器 CSO。一个来源只对应一组程序，不需要全局表。
 *
 * 读写都持来源 CSO 的 lock（与它的变体表同一把锁）。建失败的图元记在 failed 里，
 * 之后的绘制不再重编，直接按失败处理。 */
struct pan_gs_passthrough_cache {
   struct panfrost_uncompiled_shader *gs[MESA_PRIM_COUNT];
   uint32_t failed;

   /* 线框填充的光栅遍几何着色器（多边形模式几何着色器，或由应用几何着色器改写的线框
    * 几何着色器），按（键，输入图元，流）一条（struct pan_gs_polygon_mode_entry）；
    * 建失败的记 gs 为 NULL，之后不再重编 */
   struct util_dynarray polygon_mode;
};

struct pan_gs_polygon_mode_entry {
   struct panfrost_polygon_mode_key key;
   /* 多边形模式几何着色器的输入图元；线框几何着色器取应用几何着色器的声明 */
   enum mesa_prim in_prim;
   /* 线框几何着色器留下的那条流（RasterizedStream）；多边形模式几何着色器为 0 */
   unsigned stream;
   struct panfrost_uncompiled_shader *gs;
};

static_assert(MESA_PRIM_COUNT <= 32, "failed is a 32-bit mask");

/* 释放缓存里的几何着色器 CSO。pctx 传 NULL：两个删除函数只用它解绑上下文里的
 * 状态，缓存的寿命可以长于绘制，这些 CSO 删的时候一定没有绑在上下文上（绘制
 * 结束时已恢复几何槽）。 */
static void
pan_gs_passthrough_drop_cache(void *ptr)
{
   struct pan_gs_passthrough_cache *c = ptr;

   for (unsigned i = 0; i < ARRAY_SIZE(c->gs); i++) {
      struct panfrost_uncompiled_shader *gs = c->gs[i];

      if (!gs)
         continue;

      c->gs[i] = NULL;
      if (gs->gs)
         pan_gs_free_programs(NULL, gs->gs);
      panfrost_delete_shader_state(NULL, gs);
   }

   util_dynarray_foreach(&c->polygon_mode, struct pan_gs_polygon_mode_entry, e) {
      if (!e->gs)
         continue;
      if (e->gs->gs)
         pan_gs_free_programs(NULL, e->gs->gs);
      panfrost_delete_shader_state(NULL, e->gs);
   }
   util_dynarray_fini(&c->polygon_mode);
}

/* 取（第一次时建）来源 src 的缓存。调用方持 src->lock */
static struct pan_gs_passthrough_cache *
pan_gs_passthrough_cache_locked(struct panfrost_uncompiled_shader *src)
{
   if (!src->passthrough_gs) {
      struct pan_gs_passthrough_cache *c =
         rzalloc(src, struct pan_gs_passthrough_cache);

      if (c) {
         util_dynarray_init(&c->polygon_mode, NULL);
         ralloc_set_destructor(c, pan_gs_passthrough_drop_cache);
      }
      src->passthrough_gs = c;
   }

   return src->passthrough_gs;
}

/* 取（第一次时建）来源 src 的 prim 一份直通几何着色器。outputs 是来源软件变体写进
 * 顶点输出缓冲的输出位（见 pan_gs.h 的 panfrost_gs_passthrough_nir）。无法创建时
 * 返回 NULL：失败行由 pan_gs_build_programs 写，调用方按自己的口径写这笔绘制怎么办。 */
static struct panfrost_uncompiled_shader *
pan_gs_passthrough_get(struct panfrost_context *ctx,
                       struct panfrost_uncompiled_shader *src,
                       enum mesa_prim prim, uint64_t outputs)
{
   struct panfrost_uncompiled_shader *gs = NULL;

   assert(prim < MESA_PRIM_COUNT);

   simple_mtx_lock(&src->lock);

   struct pan_gs_passthrough_cache *c = pan_gs_passthrough_cache_locked(src);

   if (!c) {
      simple_mtx_unlock(&src->lock);
      mesa_loge("panfrost: internal passthrough geometry shader NOT created:"
                " out of memory for the %u-byte cache (input %s)",
                (unsigned)sizeof(*c), u_prim_name(prim));
      return NULL;
   }

   gs = c->gs[prim];
   if (!gs && !(c->failed & BITFIELD_BIT(prim))) {
      nir_shader *gs_nir = panfrost_gs_passthrough_nir(
         ctx->base.screen->nir_options[MESA_SHADER_GEOMETRY], prim, outputs,
         src->nir);
      struct pipe_shader_state cso = {
         .type = PIPE_SHADER_IR_NIR,
         .ir.nir = gs_nir,
      };

      gs = pan_gs_create_state(&ctx->base, &cso, true, 0);
      if (gs) {
         /* 流输出声明随来源（域字节码建的对象带声明，xfb_info 由生成器拷过来）：
          * 写入口判据与槽位图按几何槽里的这一份取 */
         gs->stream_output = src->stream_output;
      }

      c->gs[prim] = gs;
      if (!gs)
         c->failed |= BITFIELD_BIT(prim);
   }

   simple_mtx_unlock(&src->lock);

   /* RasterizedStream 记在来源上（panfrost_gs_set_rasterized_stream），每次取时
    * 照抄：几何链按几何槽里的 CSO 读它 */
   if (gs)
      gs->rasterized_stream = src->rasterized_stream;

   return gs;
}

nir_shader *
panfrost_gs_passthrough_from_vs(const nir_shader *vs,
                                const nir_shader_compiler_options *gs_options,
                                enum mesa_prim mode)
{
   return panfrost_gs_passthrough_nir(gs_options, mode,
                                      vs->info.outputs_written, vs);
}

struct panfrost_uncompiled_shader *
panfrost_gs_passthrough_state(struct panfrost_context *ctx,
                              const struct pipe_draw_info *info,
                              unsigned count)
{
   struct panfrost_uncompiled_shader *vs = ctx->uncompiled[MESA_SHADER_VERTEX];
   const enum mesa_prim mode = u_decomposed_prim(info->mode);
   static unsigned routed_counter;

   /* 选路（pan_sidefx.h 的 pan_sidefx_route）已判过：顶点着色器写外部内存，或绘制
    * 拓扑带邻接 */
   if (!vs)
      return NULL;

   /* 补丁由细分链消费，不会走到这里；分解后只剩点、线、三角形与两种邻接列表 */
   if (mode == MESA_PRIM_PATCHES || mode >= MESA_PRIM_COUNT) {
      char detail[48];

      snprintf(detail, sizeof(detail), "decomposed to %s", u_prim_name(mode));
      pan_gs_skip(PAN_GS_SKIP_PASSTHROUGH_TOPOLOGY, info, count, detail);
      return NULL;
   }

   struct panfrost_uncompiled_shader *gs =
      pan_gs_passthrough_get(ctx, vs, mode, vs->vs_sw_outputs);

   if (!gs) {
      pan_gs_skip(PAN_GS_SKIP_PASSTHROUGH_CREATE, info, count, NULL);
      return NULL;
   }

   unsigned n = p_atomic_inc_return(&routed_counter);
   if (n <= 4 || (n % 1024) == 0)
      mesa_logi("panfrost: draw without a geometry shader (vertex shader writes "
                "external memory or adjacency topology) routed through the "
                "internal passthrough geometry shader "
                "(geometry shader #%u, mode %s decomposed to %s, %u vertices x "
                "%u instances; #%u of this kind)",
                gs->gs->serial, u_prim_name(info->mode), u_prim_name(mode),
                count, info->instance_count, n);

   return gs;
}

struct panfrost_uncompiled_shader *
panfrost_gs_polygon_mode_state(struct panfrost_context *ctx,
                               struct panfrost_uncompiled_shader *src,
                               uint64_t outputs, enum mesa_prim in_prim,
                               const struct pipe_draw_info *info,
                               unsigned count)
{
   struct panfrost_uncompiled_shader *gs = NULL;
   const char *why = NULL;
   bool found = false;

   if (!src || !ctx->rasterizer)
      return NULL;

   const bool from_gs = src->nir->info.stage == MESA_SHADER_GEOMETRY;
   const unsigned stream = from_gs ? src->rasterized_stream : 0;

   if (from_gs)
      in_prim = src->nir->info.gs.input_primitive;

   struct panfrost_polygon_mode_key key = panfrost_polygon_mode_key_init(
      &((const struct panfrost_rasterizer_head *)ctx->rasterizer)->base,
      ctx->pipe_framebuffer.zsbuf.texture ? ctx->pipe_framebuffer.zsbuf.format
                                          : PIPE_FORMAT_NONE);

   key.facing =
      panfrost_fs_reads_front_face(ctx->uncompiled[MESA_SHADER_FRAGMENT]);

   simple_mtx_lock(&src->lock);

   struct pan_gs_passthrough_cache *c = pan_gs_passthrough_cache_locked(src);

   if (c) {
      util_dynarray_foreach(&c->polygon_mode, struct pan_gs_polygon_mode_entry,
                            e) {
         if (memcmp(&e->key, &key, sizeof(key)) == 0 &&
             e->in_prim == in_prim && e->stream == stream) {
            gs = e->gs;
            found = true;
            break;
         }
      }

      if (!found) {
         nir_shader *gs_nir =
            from_gs ? panfrost_gs_wireframe_nir(src->nir, &key, stream, &why)
                    : panfrost_polygon_mode_gs_nir(
                         ctx->base.screen->nir_options[MESA_SHADER_GEOMETRY],
                         &key, in_prim, outputs,
                         src->nir->info.clip_distance_array_size,
                         src->nir->info.cull_distance_array_size);

         if (gs_nir) {
            struct pipe_shader_state cso = {
               .type = PIPE_SHADER_IR_NIR,
               .ir.nir = gs_nir,
            };

            /* 展开用的几何着色器原样搬来源的输出，来源的寄存器另写份照来源的掩码
             * 去留 */
            gs = pan_gs_create_state(&ctx->base, &cso, true,
                                     src->register_mirrors);
         }

         const struct pan_gs_polygon_mode_entry e = {
            .key = key,
            .in_prim = in_prim,
            .stream = stream,
            .gs = gs,
         };
         util_dynarray_append(&c->polygon_mode, e);
      }
   }

   simple_mtx_unlock(&src->lock);

   /* 无法创建：调用方按实心画。原因限次写（头 4 次之后每 1024 次） */
   if (!gs) {
      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);

      if (nfail <= 4 || (nfail % 1024) == 0)
         mesa_logw("panfrost: fill mode %s not applied, triangles drawn solid:"
                   " the %s geometry shader from the %s shader was not created"
                   " (%s; mode %s, %u vertices x %u instances; #%u of this"
                   " kind)",
                   key.point_mode ? "POINT" : "LINE",
                   from_gs ? "wireframe" : "polygon mode",
                   mesa_shader_stage_name(src->nir->info.stage),
                   why ? why
                       : (found ? "it failed to build before"
                                : "it failed to compile, see the line above"),
                   u_prim_name(info->mode), count, info->instance_count, nfail);
      return NULL;
   }

   static unsigned routed_counter;
   const unsigned n = p_atomic_inc_return(&routed_counter);

   if (n <= 4 || (n % 1024) == 0)
      mesa_logi("panfrost: fill mode %s draw (mode %s, %u vertices x %u"
                " instances, triangles from the %s shader) rasterized through"
                " the %s geometry shader #%u (cull face %u, front ccw %u, depth"
                " bias %s; #%u of this kind)",
                key.point_mode ? "POINT" : "LINE", u_prim_name(info->mode),
                count, info->instance_count,
                mesa_shader_stage_name(src->nir->info.stage),
                from_gs ? "wireframe" : "polygon mode", gs->gs->serial,
                key.cull_face, key.front_ccw,
                key.bias ? "in the shader" : "off", n);

   return gs;
}

/* 细分输出的图元只有点、线、三角形三种（pan_tess_chain.h 的 pan_tess_rast_prim）。
 * 其余取值说明调用方传错，写原因（来源、图元）并返回 false。 */
static bool
pan_gs_tess_prim_ok(enum mesa_prim in_prim, const char *source)
{
   if (in_prim == MESA_PRIM_POINTS || in_prim == MESA_PRIM_LINES ||
       in_prim == MESA_PRIM_TRIANGLES)
      return true;

   static unsigned prim_counter;
   const unsigned nprim = p_atomic_inc_return(&prim_counter);

   if (nprim <= 4 || (nprim % 1024) == 0) {
      mesa_loge("panfrost: patch draw with %s skipped: the tessellation output"
                " primitive %s is not points, lines or triangles, the internal"
                " passthrough geometry shader cannot take it (#%u of this kind)",
                source, u_prim_name(in_prim), nprim);
   }
   return false;
}

struct panfrost_uncompiled_shader *
panfrost_gs_tess_passthrough(struct panfrost_context *ctx,
                             enum mesa_prim in_prim)
{
   struct panfrost_uncompiled_shader *so = ctx->uncompiled[MESA_SHADER_GEOMETRY];
   const char *source = "a stream output object built from domain shader"
                        " bytecode";

   assert(so && so->nir->info.stage == MESA_SHADER_TESS_EVAL);

   if (!pan_gs_tess_prim_ok(in_prim, source))
      return NULL;

   struct panfrost_uncompiled_shader *gs =
      pan_gs_passthrough_get(ctx, so, in_prim, so->nir->info.outputs_written);

   if (!gs) {
      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);

      if (nfail <= 16 || (nfail % 64) == 0) {
         mesa_loge("panfrost: patch draw with %s skipped: its internal"
                   " passthrough geometry shader was not created (see the"
                   " geometry shader NOT created line; tessellation output %s;"
                   " #%u of this kind)",
                   source, u_prim_name(in_prim), nfail);
      }
   }

   return gs;
}

struct panfrost_uncompiled_shader *
panfrost_gs_tess_domain_passthrough(struct panfrost_context *ctx,
                                    enum mesa_prim in_prim)
{
   struct panfrost_uncompiled_shader *domain =
      ctx->uncompiled[MESA_SHADER_TESS_EVAL];
   const char *source = "a domain shader that writes external memory";

   if (!domain || !domain->writes_external_memory)
      return NULL;

   if (!pan_gs_tess_prim_ok(in_prim, source))
      return NULL;

   struct panfrost_uncompiled_shader *gs = pan_gs_passthrough_get(
      ctx, domain, in_prim, domain->nir->info.outputs_written);

   if (!gs) {
      static unsigned fail_counter;
      const unsigned nfail = p_atomic_inc_return(&fail_counter);

      if (nfail <= 16 || (nfail % 64) == 0) {
         mesa_loge("panfrost: patch draw with %s skipped: its internal"
                   " passthrough geometry shader was not created (see the"
                   " geometry shader NOT created line; tessellation output %s,"
                   " domain shader #%u; #%u of this kind)",
                   source, u_prim_name(in_prim),
                   domain->tess ? domain->tess->serial : 0, nfail);
      }
      return NULL;
   }

   static unsigned routed_counter;
   const unsigned nrouted = p_atomic_inc_return(&routed_counter);

   if (nrouted <= 4 || (nrouted % 1024) == 0) {
      mesa_logi("panfrost: draw with a domain shader that writes external"
                " memory routed through the internal passthrough geometry shader"
                " (geometry shader #%u, tessellation output %s, domain shader"
                " #%u; #%u of this kind)",
                gs->gs->serial, u_prim_name(in_prim),
                domain->tess ? domain->tess->serial : 0, nrouted);
   }

   return gs;
}

/* 流输出声明用到的缓冲槽。两个来源取并集：
 *  - pipe 的声明（cso->stream_output）：应用绑的几何着色器与域字节码建的对象；
 *  - NIR 的 xfb_info（nir->xfb_info->buffers_written）：内部直通几何着色器的声明
 *    从来源复制过来。
 * 两处对同一个声明给出的槽位相同。 */
static uint32_t
pan_gs_so_used(const struct panfrost_uncompiled_shader *gso)
{
   uint32_t used = 0;

   for (unsigned i = 0; i < gso->stream_output.num_outputs; i++)
      used |= BITFIELD_BIT(gso->stream_output.output[i].output_buffer);

   if (gso->nir && gso->nir->xfb_info)
      used |= gso->nir->xfb_info->buffers_written;

   return used;
}

/* 剪空判据的两个输入（pan_tess_cull.h 的 pan_tess_cull_written_so_slots）。补丁绘制在
 * 取批次之后、几何链的计划上传之前就要判，这里从未编译的 CSO 与 ctx->streamout 上取
 * 同一对取值，与计划里的 so_used、so_bound 同一口径。几何槽里没有 CSO 或程序不带
 * 流输出时声明位图为 0。 */
uint32_t
panfrost_gs_so_declared_slots(const struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *gso =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];

   if (!gso || !gso->gs || !gso->gs->info.xfb)
      return 0;

   return pan_gs_so_used(gso);
}

uint32_t
panfrost_gs_so_bound_slots(const struct panfrost_context *ctx)
{
   uint32_t bound = 0;

   for (unsigned b = 0; b < ARRAY_SIZE(ctx->streamout.targets); b++) {
      if (ctx->streamout.targets[b])
         bound |= BITFIELD_BIT(b);
   }

   return bound;
}

/* RasterizedStream 不在几何槽里那份程序写到的流中：D3D11_SO_NO_RASTERIZED_STREAM
 *（~0u），或指向一条程序不写的流（D3D11 功能规范 14.3 节："It is valid for no stream to
 * set this true"）。这一笔按丢弃光栅化处理：流输出照写，不出像素。多流程序内部按
 * rasterized_stream 选流（poly 的 lower_rasterization_stream_poly）照旧；单流程序与
 * 内部直通几何着色器（只写流 0）由这里挡。线框绘制的捕获遍（ctx->wireframe_capture，
 * 见 pan_sidefx.h 的 pan_wireframe_passes）同样丢弃光栅化。 */
bool
panfrost_gs_rasterized_stream_off(const struct panfrost_context *ctx)
{
   const struct panfrost_uncompiled_shader *gso =
      ctx->uncompiled[MESA_SHADER_GEOMETRY];

   if (!gso)
      return false;

   if (ctx->wireframe_capture)
      return true;

   const unsigned stream = gso->rasterized_stream;
   const unsigned written = gso->nir->info.stage == MESA_SHADER_GEOMETRY
                               ? gso->nir->info.gs.active_stream_mask
                               : 1u;

   return stream >= POLY_MAX_VERTEX_STREAMS ||
          !(written & BITFIELD_BIT(stream));
}

/* 绘制形态能不能走几何链。不能的跳过并记日志，返回 false。带索引（GPU 取索引，
 * 图元重启在 GPU 上展开）、实例化、间接绘制与 DrawAuto（数量在 GPU 内存里，由 setup
 * 内核读）都能走；声明用到而没绑目标的流输出槽按已满的缓冲处理，不跳过。 */
bool
panfrost_gs_draw_supported(struct panfrost_context *ctx,
                           const struct pipe_draw_info *info, unsigned count)
{
   struct panfrost_uncompiled_shader *gso = ctx->uncompiled[MESA_SHADER_GEOMETRY];
   struct panfrost_uncompiled_shader *vs = ctx->uncompiled[MESA_SHADER_VERTEX];
   enum pan_gs_skip why = PAN_GS_SKIP_COUNT;
   char detail[96];
   bool has_detail = false;

   if (gso->nir->info.stage != MESA_SHADER_GEOMETRY)
      /* 域字节码建的流输出对象只能画补丁拓扑（它的输入是细分输出）：非补丁拓扑的
       * 绘制没有细分器写下的域点，内部直通几何着色器一个顶点也取不到 */
      why = PAN_GS_SKIP_TESS_SO_DRAW;
   else if (!gso->gs)
      why = PAN_GS_SKIP_NO_SHADER;
   else if (u_decomposed_prim(info->mode) !=
            gso->nir->info.gs.input_primitive) {
      /* D3D 运行时要求 IA 拓扑与 GS 输入图元一致；不一致时 GS 按自己的图元取顶点，
       * 会读出顶点输出缓冲，不画 */
      why = PAN_GS_SKIP_TOPOLOGY;
      snprintf(detail, sizeof(detail), "geometry shader input %s",
               u_prim_name(gso->nir->info.gs.input_primitive));
      has_detail = true;
   } else if (!vs || !ctx->uncompiled[MESA_SHADER_FRAGMENT] ||
              !ctx->prog[MESA_SHADER_VERTEX] ||
              !ctx->prog[MESA_SHADER_FRAGMENT])
      why = PAN_GS_SKIP_NO_SHADER;
   else if (!vs->vs_sw || (!vs->vs_sw->bin.gpu && vs->vs_sw_outputs))
      why = PAN_GS_SKIP_VS_SW;

   if (why == PAN_GS_SKIP_COUNT)
      return true;

   pan_gs_skip(why, info, count, has_detail ? detail : NULL);
   return false;
}

/* rast 程序的变体：键与普通顶点着色器同一取法（pan_shader.c 的 panfrost_build_vs_key：
 * 片段着色器的 noperspective 掩码、多视口、层号副本与寄存器另写份的删留），调用方
 *（panfrost_gs_plan_init）已核过片段着色器绑着。持 uncompiled->lock 查找或编译，与
 * panfrost_update_shader_variant 一样 */
static struct panfrost_compiled_shader *
pan_gs_rast_variant(struct panfrost_context *ctx,
                    struct panfrost_uncompiled_shader *rast)
{
   struct panfrost_compiled_shader *v = NULL;
   struct panfrost_shader_key key = {0};

   panfrost_build_vs_key(ctx, &key.vs, rast);

   simple_mtx_lock(&rast->lock);
   util_dynarray_foreach(&rast->variants, struct panfrost_compiled_shader, so) {
      if (memcmp(&key, &so->key, sizeof(key)) == 0) {
         v = so;
         break;
      }
   }
   if (!v)
      v = panfrost_new_variant_locked(ctx, rast, &key);
   simple_mtx_unlock(&rast->lock);

   return v;
}

/* 一笔几何链绘制的计划。输入有三种来源（pan_context.h 的 panfrost_gs_input）：
 *  - 直接绘制：输入装配见 pan_sidefx.h 的 pan_gs_input_assembly，各段网格与缓冲
 *    大小在 CPU 上算（带图元重启时是上界，实际数量由 GPU 上的展开决定，只会更少）；
 *  - 间接绘制与细分输出（dynamic）：数量只在 GPU 内存里。CPU 只定各级程序、rast 的
 *    绘制形态与 setup 内核要的常数，网格、缓冲与 rast 的数量都由 setup 内核写（照
 *    asahi 的 libagx_gs_setup_indirect 与 PanVK 的 cmd_gs_prepare_gpu_params）；分配
 *    失败时内核把这一笔清成 0 个图元并在 heap->bottom 置溢出位，不在 CPU 上核。 */
bool
panfrost_gs_plan_init(struct panfrost_context *ctx,
                      const struct pipe_draw_info *info,
                      const struct panfrost_gs_input *in,
                      struct panfrost_gs_plan *p)
{
   static unsigned draw_serial;
   static int logged_count;
   struct panfrost_screen *screen = pan_screen(ctx->base.screen);
   struct panfrost_uncompiled_shader *gso = ctx->uncompiled[MESA_SHADER_GEOMETRY];
   struct panfrost_uncompiled_shader *vs = ctx->uncompiled[MESA_SHADER_VERTEX];
   const struct panfrost_gs_programs *g = gso->gs;
   const struct poly_gs_info *gi = &g->info;
   const struct pipe_draw_start_count_bias *draw = in->draw;
   const unsigned log_count = draw ? draw->count : 0;

   memset(p, 0, sizeof(*p));
   p->gs_serial = g->serial;
   p->draw_mode = info->mode;
   p->in_mode = info->mode;
   p->instances = info->instance_count;
   p->start_instance = info->start_instance;
   p->index_size = info->index_size;
   p->so_used = gi->xfb ? pan_gs_so_used(gso) : 0;
   p->so_bound = p->so_used & panfrost_gs_so_bound_slots(ctx);
   p->rast_stream_off = panfrost_gs_rasterized_stream_off(ctx);
   p->gs_shape = gi->shape;
   p->gs_max_indices = gi->max_indices;
   p->gs_prefix_sum = gi->prefix_sum;
   p->vertex_base_word = -1;
   p->instance_word = -1;
   p->dynamic = !draw;
   p->unroll_in_draw = in->indirect_draw;

   if (draw) {
      p->start = draw->start;
      p->count = draw->count;
      p->index_bias = draw->index_bias;
   }

   if (in->from_tess) {
      /* 几何着色器的输入图元声明要与细分输出的图元一致（点、线、三角形三者之一）：
       * D3D 运行时按整条管线核这一条。调用方在派发细分链之前已判过一次
       *（panfrost_tess_draw_vbo），这里为防御：不符时整次不画，原因与取值由
       * panfrost_gs_tess_input_agrees 写。 */
      if (!panfrost_gs_tess_input_agrees(ctx, info, 0, in->tess_prim))
         return false;

      /* 输入是细分输出：索引是细分器写在 heap 里的 u32 索引，域软件变体按调用号经
       * poly_load_tes_index 自己取（index_size 为 0），几何链按位置号取顶点输出缓冲
       * 的行。细分器把全部实例的补丁展开进同一份索引缓冲，命令里的实例数是 1 */
      p->from_tess = true;
      p->index_size = 0;
      p->in_mode = in->tess_prim;
      p->instances = 1;
   } else if (draw) {
      /* 实例数由调用方（d3d10umd）保证非 0；防御性丢掉 */
      if (!p->instances)
         return false;

      const struct pan_gs_input_assembly ia = pan_gs_input_assembly(
         info->mode, draw->count, info->index_size, info->primitive_restart);

      if (ia.vs_count > UINT32_MAX) {
         char detail[96];

         snprintf(detail, sizeof(detail),
                  "%llu vertex shader invocations after unrolling the primitive"
                  " restarts",
                  (unsigned long long)ia.vs_count);
         pan_gs_skip(PAN_GS_SKIP_TOO_LARGE, info, draw->count, detail);
         return false;
      }

      p->in_mode = ia.in_mode;
      p->prims = ia.prims;
      p->vs_count = (unsigned)ia.vs_count;
      p->restart = ia.unroll_restart;
      p->unroll_bytes = ia.unroll_bytes;
   } else {
      /* 间接绘制：拓扑与图元重启在 CPU 上已定，数量在命令里 */
      const struct pan_gs_input_assembly ia = pan_gs_input_assembly(
         info->mode, 0, info->index_size, info->primitive_restart);
      const struct pan_indirect_draw_words words =
         pan_indirect_draw_words(info->index_size);

      p->in_mode = ia.in_mode;
      p->restart = ia.unroll_restart;
      p->vertex_base_word = words.vertex_base;
      p->instance_word = words.instance;
   }

   if (!in->from_tess && info->index_size) {
      p->ib_resource = info->has_user_indices ? NULL : info->index.resource;
      p->ib_user = info->has_user_indices ? info->index.user : NULL;
      p->restart_index = info->restart_index;
   }

   /* 用户索引只出现在直接绘制里：gallium 的间接绘制要求索引在缓冲里 */
   if (p->dynamic && p->ib_user) {
      pan_gs_skip(PAN_GS_SKIP_NO_PROGRAM, info, log_count,
                  "user indices with an indirect draw");
      return false;
   }

   /* 顶点输出缓冲的输出掩码：应用绘制取前置 VS 的软件变体记下的那一份；细分输出
    * 取域软件变体的那一份（两个掩码各自排自己的行，不能混用） */
   p->outputs = in->from_tess ? in->tess_outputs : vs->vs_sw_outputs;

   uint64_t rast_count = 0, rast_instances = 1;

   if (!p->dynamic) {
      /* 凑不出一个整图元（如 TRIANGLELIST 只给 2 个顶点）：什么都不画（不带 GS 时
       * 硬件同样丢掉不完整的图元），各级都不派发 */
      if (!p->prims)
         return false;

      /* rast 绘制的数量（poly_gs_rast_vertices / poly_gs_rast_instances）。按 64 位
       * 核对不回绕：poly_geometry_params_set_draw 在 32 位里算同样的数。与 PanVK
       * 同一算式（pan_gs_draw.h）；STATIC_INDEXED、STATIC_PER_PRIM 每个输入图元一个
       * 硬件实例 */
      rast_count = pan_gs_rast_vertices64(gi->shape, gi->max_indices, p->prims,
                                          p->instances);
      rast_instances = pan_gs_rast_instances64(gi->shape, gi->max_indices,
                                               p->prims, p->instances);

      /* GS 静态地一个顶点都不输出：没有东西要光栅化 */
      if (!rast_count)
         return false;

      p->vb_bytes = (uint64_t)p->vs_count * p->instances *
                    util_bitcount64(p->outputs) * 16;
      if (gi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED)
         p->ib_bytes =
            (uint64_t)p->prims * p->instances * gi->max_indices * 4;

      /* 输出数量可变的 GS 加流输出：count 缓冲的项数 = 图元数 × 实例数（与
       * poly_geometry_params_set_draw 的 input_primitives 同一公式），每项 count_words
       * 个字。没有前缀和时不分配：count 缓冲没人读，gp.count_buffer 仍指只读段 */
      p->input_primitives = (uint64_t)p->prims * p->instances;
      if (gi->prefix_sum)
         p->count_bytes = p->input_primitives * gi->count_words * 4;

      /* 每次 GS 调用转交原子返回值占的字数由 poly 统计。带图元重启时这里按
       * CPU 上界预留，GPU 展开后的调用数只会更少。先挡住 64 位乘法溢出；
       * 超过 poly_heap::size 的 32 位范围时由下面的 TOO_LARGE 整笔跳过。 */
      if (gi->atomic_result_words) {
         const uint64_t bytes_per_call = gi->atomic_result_words * 4ull;

         p->atomic_bytes = p->input_primitives > UINT64_MAX / bytes_per_call
                              ? UINT64_MAX
                              : p->input_primitives * bytes_per_call;
      }

      /* 每块按 16 字节对齐，与 GPU 端分配（pan_gs_heap_alloc_offs）的取整一致：带
       * 图元重启时四块都由 GPU 在本笔的那一段 heap 里分，这个和就是那一段的大小 */
      p->heap_bytes = ALIGN_POT(p->vb_bytes, 16) + ALIGN_POT(p->ib_bytes, 16) +
                      ALIGN_POT(p->count_bytes, 16) +
                      ALIGN_POT(p->unroll_bytes, 16);

      /* rast 的索引数与动态拓扑的索引值都要放得进 32 位。索引值上界与 PanVK 同一
       * 算式（pan_gs_draw.h 的 pan_gs_rast_indices_fit、pan_gs_index_value_end64），
       * 包含流号乘数：索引值 = ((实例 << ⌈log2 图元数⌉) + 图元) ×
       * index_value_stride + i（poly_nir_lower_gs.c calc_unrolled_index_id，
       * index_value_stride = pot(vertices_out × invocations) × 流号乘数），最大值不能
       * 等于重启值 0xffffffff */
      uint64_t fit_value = 0;

      if (pan_gs_rast_indices_fit(gi->shape, gi->max_indices,
                                  gi->index_value_stride, p->prims,
                                  p->instances,
                                  &fit_value) != PAN_GS_INDEX_FIT_OK ||
          p->input_primitives > UINT32_MAX || p->atomic_bytes > UINT32_MAX ||
          p->heap_bytes + ALIGN_POT(p->atomic_bytes, 16) >
             PANFROST_GS_HEAP_SIZE) {
         char detail[256];
         snprintf(detail, sizeof(detail),
                  "%llu B of vertex outputs + %llu B of indices + %llu B of"
                  " counts + %llu B of unrolled indices + %llu B of atomic"
                  " results (heap %u B), %llu rasterized vertices",
                  (unsigned long long)p->vb_bytes,
                  (unsigned long long)p->ib_bytes,
                  (unsigned long long)p->count_bytes,
                  (unsigned long long)p->unroll_bytes,
                  (unsigned long long)p->atomic_bytes, PANFROST_GS_HEAP_SIZE,
                  (unsigned long long)rast_count);
         pan_gs_skip(PAN_GS_SKIP_TOO_LARGE, info, draw->count, detail);
         return false;
      }
   }

   /* 各级程序。VS 软件变体为空（VS 没有输出，如 d3d10umd 的 empty_vs）时不派发，
    * GS 读到的输入是安全页上的 0。细分输入时第一段由调用方换成域的软件变体，
    * 那时可能没有 VS 或没有它的软件变体（panfrost_gs_draw_supported 的判空只覆盖
    * 应用绘制那一路，细分输入不经过它），这里一律判空后再取 */
   p->vs_sw = (vs && vs->vs_sw && vs->vs_sw->bin.gpu) ? vs->vs_sw : NULL;
   p->pre_gs = (screen->gs_debug & PANFROST_GS_DEBUG_NO_PRE_GS)
                  ? NULL
                  : pan_gs_variant(g->pre_gs);
   p->main = pan_gs_variant(g->main);
   if (p->main) {
      /* ⌈图元数 / 64⌉，不回绕的写法；工作组大小与编译时的 info.workgroup_size、
       * geometry params 的 grid[3] 相同。数量在 GPU 内存里时不用这一格 */
      p->main_wg_size = PANFROST_GS_WORKGROUP_SIZE;
      p->main_groups = p->prims / PANFROST_GS_WORKGROUP_SIZE +
                       !!(p->prims % PANFROST_GS_WORKGROUP_SIZE);
   }

   p->rast = pan_gs_rast_variant(ctx, g->rast);
   if (!p->rast || !p->rast->bin.gpu) {
      pan_gs_skip(PAN_GS_SKIP_NO_PROGRAM, info, log_count, NULL);
      return false;
   }

   /* count 着色器与前缀和：只在流输出读计数时派发（poly 的 prefix_sum 就是
    * count_words > 0 且带流输出，见 poly_nir_lower_gs.c）。网格同主 GS：（图元，实例），
    * 工作组 64，多出来的线程由越界判断丢掉。输出数量可变但不带流输出时没人读 count
    * 缓冲，仍不派发，日志记一次 */
   p->count_shader = gi->prefix_sum ? pan_gs_variant(g->count) : NULL;
   if (p->count_shader) {
      assert(gi->count_words > 0 && (p->dynamic || p->count_bytes > 0));
      p->count_wg_size = PANFROST_GS_WORKGROUP_SIZE;
      p->count_groups = p->prims / PANFROST_GS_WORKGROUP_SIZE +
                        !!(p->prims % PANFROST_GS_WORKGROUP_SIZE);
      p->prefix_sum_words = gi->count_words;
   } else if (g->count && !p_atomic_xchg(&logged_count, 1)) {
      mesa_logi("panfrost: geometry shader #%u has a count shader but no stream "
                "output; the count shader and the prefix sum are not dispatched "
                "(nothing reads the counts; logged once)",
                g->serial);
   }

   p->rast_count = rast_count;
   p->rast_instances = rast_instances;
   p->rast_info = (struct pipe_draw_info){
      .mode = gi->mode,
      .index_size = poly_gs_index_size(gi->shape),
      .primitive_restart = poly_gs_indexed(gi->shape),
      .restart_index = poly_gs_index_size(gi->shape) == 1 ? 0xFF : ~0u,
      .instance_count = rast_instances,
   };

   p->serial = p_atomic_inc_return(&draw_serial);
   return true;
}

static uint64_t
pan_gs_batch_scratch(struct panfrost_batch *batch)
{
   if (!batch->gs.scratch) {
      struct pan_ptr T = pan_pool_alloc_aligned(&batch->pool.base,
                                                PANFROST_GS_SCRATCH_SIZE, 64);
      if (!T.cpu)
         return 0;

      memset(T.cpu, 0, PANFROST_GS_SCRATCH_SIZE);
      batch->gs.scratch = T.gpu;
   }

   return batch->gs.scratch;
}

bool
panfrost_gs_heap_fits(struct panfrost_batch *batch, uint64_t bytes)
{
   return (uint64_t)batch->gs.heap_used + bytes <= PANFROST_GS_HEAP_SIZE;
}

/* ---- 细分链与动态几何绘制共用的每批 heap ---- */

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
 * 缓冲无法创建或批内存池分配失败时返回 false 并写原因，调用方不派发。
 *
 * 函数名沿用细分的叫法（它管的是 ctx->tess.heap，声明在 pan_context.h）：细分链
 * （pan_tess.c）与数量在 GPU 上的几何绘制（本文件的 panfrost_gs_plan_upload）都从
 * 这块 heap 分，定义放在本文件，pan_gs.c 不调 pan_tess.c。 */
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

/* 从每批 heap 上按 16 字节对齐切一块（CPU 端顺序分配）。poly_heap 描述符的 bottom
 * 跟着更新。带图元重启的绘制另在切出的那一块上建自己的 poly_heap 描述符，GPU 端的
 * 分配只落在那一块里（见 panfrost_gs_plan_upload），不会与 CPU 切的块重叠 */
static bool
pan_gs_heap_alloc(struct panfrost_batch *batch, uint64_t bytes, uint64_t *gpu)
{
   if (!batch->gs.heap) {
      struct pan_ptr T = pan_pool_alloc_aligned(&batch->pool.base,
                                                sizeof(struct poly_heap), 16);
      if (!T.cpu)
         return false;

      struct panfrost_bo *bo = panfrost_batch_create_bo(
         batch, PANFROST_GS_HEAP_SIZE, PAN_BO_INVISIBLE, MESA_SHADER_VERTEX,
         "Geometry shader heap");
      if (!bo)
         return false;

      struct poly_heap heap = {
         .base = bo->ptr.gpu,
         .bottom = 0,
         .size = PANFROST_GS_HEAP_SIZE,
      };
      memcpy(T.cpu, &heap, sizeof(heap));

      batch->gs.heap = bo;
      batch->gs.heap_desc = T.gpu;
      batch->gs.heap_desc_cpu = T.cpu;
      batch->gs.heap_used = 0;
   }

   bytes = ALIGN_POT(bytes, 16);
   if (!panfrost_gs_heap_fits(batch, bytes))
      return false;

   *gpu = batch->gs.heap->ptr.gpu + batch->gs.heap_used;
   batch->gs.heap_used += bytes;
   ((struct poly_heap *)batch->gs.heap_desc_cpu)->bottom = batch->gs.heap_used;
   return true;
}

/* 流输出的 GPU 计数（SO_STATISTICS 与溢出谓词）。缓冲随上下文建一次，pre-GS 只增
 * 不清；查询的 Begin / End 由命令流拷快照（pan_context.c）。资源长期保留，跨批次累加 */
bool
pan_gs_ensure_so_counters(struct panfrost_context *ctx)
{
   struct panfrost_so_counters zero = {0};

   if (ctx->so_counters)
      return true;

   ctx->so_counters = pipe_buffer_create_with_data(
      &ctx->base, PIPE_BIND_GLOBAL, PIPE_USAGE_DEFAULT, sizeof(zero), &zero);

   return ctx->so_counters != NULL;
}

/* 管线统计的 GPU 计数（poly 的 pre-GS 与细分链的内核读改写）。同 so_counters：缓冲随
 * 上下文建一次，只增不清，查询的 Begin / End 由命令流拷快照。细分链的准备（pan_tess.c
 * 的 panfrost_tess_chain_vs_hull）也调这里取同一个缓冲 */
bool
pan_gs_ensure_stats(struct panfrost_context *ctx)
{
   struct panfrost_gs_stats zero = {0};

   if (ctx->gs_stats)
      return true;

   ctx->gs_stats = pipe_buffer_create_with_data(
      &ctx->base, PIPE_BIND_GLOBAL, PIPE_USAGE_DEFAULT, sizeof(zero), &zero);

   return ctx->gs_stats != NULL;
}

/* 这一笔的索引缓冲的 GPU 地址与可用项数。应用的缓冲直接取地址并记读访问（写它的批次
 * 由依赖跟踪排在前面，CPU 不读）；用户索引上传到批内存池。直接绘制时地址与项数从
 * 起始索引起算；间接绘制时首个索引在命令里，由展开内核或 setup 内核加，这里取缓冲
 * 起点与整个缓冲的项数。可用项数为 0 时地址指只读零页，poly_load_index 越界时读
 * 第 0 项以免越界访问、结果为 0。失败返回 false。 */
static bool
pan_gs_index_buffer(struct panfrost_batch *batch, struct panfrost_gs_plan *p,
                    uint64_t zeros)
{
   const uint64_t off = p->dynamic ? 0 : (uint64_t)p->start * p->index_size;

   if (p->ib_user) {
      p->ib_range_el = p->count;
      p->ib_gpu = p->count ? pan_pool_upload_aligned(
                                &batch->pool.base,
                                (const uint8_t *)p->ib_user + off,
                                (size_t)p->count * p->index_size, 4)
                           : zeros;
      return p->ib_gpu != 0;
   }

   struct panfrost_resource *rsrc = pan_resource(p->ib_resource);
   const uint64_t width = p->ib_resource->width0;

   p->ib_range_el = pan_index_range_el(width, off, p->index_size);
   p->ib_gpu = p->ib_range_el ? rsrc->plane.base + off : zeros;

   panfrost_batch_read_rsrc(batch, rsrc, MESA_SHADER_VERTEX);
   return true;
}

/* 切 heap、填并上传 poly_vertex_params / poly_geometry_params（照 Asahi 直接绘制的写法，
 * agx_state.c agx_batch_geometry_params，与 PanVK 的 csf/panvk_vX_cmd_gs.c），地址交给
 * sysval（ctx->poly）。数量在 GPU 内存里时（p->dynamic）两份参数只填常数部分，网格、
 * 数量与各块缓冲由 setup 内核在本批的细分 heap 里写（csf_gs_setup） */
bool
panfrost_gs_plan_upload(struct panfrost_batch *batch,
                        struct panfrost_gs_plan *p)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_screen *screen = pan_screen(ctx->base.screen);
   const struct poly_gs_info *gi =
      &ctx->uncompiled[MESA_SHADER_GEOMETRY]->gs->info;
   uint64_t scratch = pan_gs_batch_scratch(batch);
   uint64_t zeros = scratch, sink = scratch + PANFROST_GS_SCRATCH_SINK;
   uint64_t index_out = zeros, count_out = zeros;

   if (!scratch)
      goto oom;

   /* 带流输出时 pre-GS 要写 GPU 计数（未绑目标的槽也计 PrimitiveStorageNeeded）。
    * 分配失败按 OOM 跳过整次绘制 */
   if (p->so_used && !pan_gs_ensure_so_counters(ctx))
      goto oom;

   if (p->index_size && !pan_gs_index_buffer(batch, p, zeros))
      goto oom;

   p->vertex_out = zeros;
   if (p->restart || p->dynamic) {
      /* setup 内核写的两份工作组数（+0 软件顶点段、+16 几何段），先清零 */
      struct pan_ptr wg = pan_pool_alloc_aligned(&batch->pool.base, 32, 16);

      if (!wg.cpu)
         goto oom;
      memset(wg.cpu, 0, 32);
      p->unroll_wg = wg.gpu;
   }

   if (p->restart) {
      struct pan_ptr out_draw = pan_pool_alloc_aligned(
         &batch->pool.base, sizeof(struct poly_indirect_draw), 16);

      if (!out_draw.cpu)
         goto oom;
      memset(out_draw.cpu, 0, sizeof(struct poly_indirect_draw));
      p->unroll_out_draw = out_draw.gpu;
   }

   if (p->dynamic) {
      /* 数量在 GPU 内存里：本笔的各块缓冲由 setup 内核（与展开内核）从本批的细分
       * heap 分（GPU 端分配，同一批的细分绘制与间接几何绘制依次往后分）。细分输入
       * 的输出绘制参数与索引本来就在这块 heap 里 */
      uint64_t heap_desc = 0, heap_base = 0;

      if (!panfrost_tess_batch_heap(batch, &heap_desc, &heap_base))
         goto oom;

      p->unroll_heap_desc = heap_desc;
      p->unroll_heap = heap_base;
      p->unroll_heap_size = PANFROST_TESS_HEAP_SIZE;
      index_out = heap_base;
   } else if (p->restart) {
      /* 直接绘制的图元重启：本笔四块（展开后的索引、count 缓冲、顶点输出缓冲、输出
       * 索引缓冲）都由 GPU 在每批 heap 的这一段里分，段的大小按 CPU 算的上界。段上
       * 另建一份 poly_heap 描述符，两个内核只在段内分配 */
      struct pan_ptr desc =
         pan_pool_alloc_aligned(&batch->pool.base, sizeof(struct poly_heap), 16);
      struct pan_ptr in_draw = pan_pool_alloc_aligned(
         &batch->pool.base, sizeof(struct poly_indirect_draw), 16);

      if (!desc.cpu || !in_draw.cpu ||
          !pan_gs_heap_alloc(batch, p->heap_bytes, &p->unroll_heap))
         goto oom;

      const struct poly_heap heap = {
         .base = p->unroll_heap,
         .bottom = 0,
         .size = (uint32_t)p->heap_bytes,
      };
      memcpy(desc.cpu, &heap, sizeof(heap));

      /* 展开内核的输入：索引数、实例数、首个索引（地址已含起始索引，给 0）、
       * 基准顶点、起始实例（属性描述符已含，给 0） */
      const uint32_t draw_in[5] = {p->count, p->instances, 0,
                                   (uint32_t)p->index_bias, 0};
      memcpy(in_draw.cpu, draw_in, sizeof(draw_in));

      p->unroll_heap_desc = desc.gpu;
      p->unroll_heap_size = (uint32_t)p->heap_bytes;
      p->unroll_in_draw = in_draw.gpu;
      p->vertex_out = p->unroll_heap;
      index_out = p->unroll_heap;
   } else {
      if (p->vb_bytes && !pan_gs_heap_alloc(batch, p->vb_bytes, &p->vertex_out))
         goto oom;
      if (p->ib_bytes && !pan_gs_heap_alloc(batch, p->ib_bytes, &index_out))
         goto oom;
      /* count 着色器写它、前缀和原地改它、pre-GS 与 rast 读它，所以随本批 heap 分配 */
      if (p->count_bytes && !pan_gs_heap_alloc(batch, p->count_bytes, &count_out))
         goto oom;
   }

   /* VS 软件变体按 VERTEX 阶段的计算作业派发：工作组 1×1×1，网格（顶点，实例）。
    * grid[3..5] 给 setup 内核换算工作组数（libpan geometry.cl） */
   const uint32_t vs_wg[3] = {1, 1, 1};
   const uint32_t gs_wg[3] = {PANFROST_GS_WORKGROUP_SIZE, 1, 1};

   struct poly_vertex_params vp;
   poly_vertex_params_init(&vp, p->outputs, vs_wg);
   poly_vertex_params_set_draw(&vp, p->vs_count, p->dynamic ? 0 : p->instances);
   vp.output_buffer = p->vertex_out;
   /* D3D11 的 RasterizedStream 放进保留字（poly_vertex_params::_pad），多流的 rast
    * 程序从它选送光栅化的流（lower_rasterization_stream_poly）。值记在几何槽的 CSO 上
    *（panfrost_gs_set_rasterized_stream；缺省 0 = 流 0）。 */
   vp._pad = ctx->uncompiled[MESA_SHADER_GEOMETRY]->rasterized_stream;

   if (p->index_size) {
      /* 软件顶点变体按 index_size_B 从这里取索引（poly_load_index_buffer）。setup
       * 内核派发时（图元重启或数量在 GPU 内存里）由它把地址与项数写为这一次绘制的值 */
      const bool by_setup = p->restart || p->dynamic;

      vp.index_buffer = by_setup ? zeros : p->ib_gpu;
      vp.index_size_B = p->index_size;
      vp.index_buffer_range_el = by_setup ? 0 : p->ib_range_el;
   }

   struct poly_geometry_params gp;
   poly_geometry_params_init(&gp, p->in_mode, gs_wg);

   /* 主 GS → rast 的原子返回值转交区。直接绘制（含图元重启的 CPU 上界）
    * 从每批 heap 单独切一块，并用 bottom 为 0 的描述符限定在这次绘制内；
    * 数量在 GPU 上时紧接 setup 的分配，使用本批细分 heap 的 base/bottom/size。
    * 区内不清零：rast 只读主 GS 本次写过的位置。没有要转交的原子时保持
    * poly_geometry_params_init 写入的 0，poly 不读这个字段。 */
   if (gi->atomic_result_words) {
      if (p->dynamic) {
         gp.atomic_results_heap = p->unroll_heap_desc;
      } else {
         struct pan_ptr desc = pan_pool_alloc_aligned(
            &batch->pool.base, sizeof(struct poly_heap), 16);

         if (!desc.cpu ||
             !pan_gs_heap_alloc(batch, p->atomic_bytes, &p->atomic_results))
            goto oom;

         const struct poly_heap heap = {
            .base = p->atomic_results,
            .bottom = 0,
            .size = (uint32_t)p->atomic_bytes,
         };
         memcpy(desc.cpu, &heap, sizeof(heap));
         gp.atomic_results_heap = desc.gpu;
      }
   }

   /* 不用的指针指向安全页：
    *  - count_buffer：输出数量不定时 count 着色器写、前缀和就地改、pre-GS 与 rast 读
    *   （poly_previous_xfb_primitives）；不派发这两级时指只读段，读到 0；
    *  - xfb_offs_ptrs：只在带流输出时读，指只读段；
    *  - 各计数器：pre-GS 读改写；带流输出时指向上下文里的 GPU 计数（查询拷快照），
    *   否则指可写的汇点；
    *  - output_index_buffer：只有动态拓扑写（heap 上的索引缓冲），其余指只读段。 */
   gp.count_buffer = count_out;
   for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; ++i) {
      gp.prims_generated_counter[i] = sink;
      gp.xfb_prims_generated_counter[i] = sink;
      gp.xfb_overflow[i] = sink;
   }
   gp.xfb_any_overflow = sink;

   /* 带流输出时把三个 GPU 计数器指向上下文里的计数缓冲。pre-GS 累加，
    * SO_STATISTICS / 溢出谓词在查询的 Begin / End 拷快照 */
   if (p->so_used) {
      struct panfrost_resource *cnt = pan_resource(ctx->so_counters);
      uint64_t cnt_base = cnt->plane.base;

      util_range_add(&cnt->base, &cnt->valid_buffer_range, 0,
                     sizeof(struct panfrost_so_counters));
      panfrost_batch_write_rsrc(batch, cnt, MESA_SHADER_VERTEX);

      for (unsigned i = 0; i < POLY_MAX_VERTEX_STREAMS; ++i) {
         gp.prims_generated_counter[i] =
            cnt_base + offsetof(struct panfrost_so_counters, generated) +
            i * sizeof(uint32_t);
         gp.xfb_prims_generated_counter[i] =
            cnt_base + offsetof(struct panfrost_so_counters, written) +
            i * sizeof(uint32_t);
         gp.xfb_overflow[i] =
            cnt_base + offsetof(struct panfrost_so_counters, overflow) +
            i * sizeof(uint32_t);
      }
      gp.xfb_any_overflow =
         cnt_base + offsetof(struct panfrost_so_counters, any_overflow);
   }
   for (unsigned i = 0; i < POLY_MAX_SO_BUFFERS; ++i) {
      gp.xfb_offs_ptrs[i] = zeros;
      gp.xfb_base_original[i] = sink;
      gp.xfb_base[i] = sink;
   }

   /* 管线统计查询进行中时把四个计数器指到上下文的计数缓冲（sysval
    * PAN_SYSVAL_POLY_STAT_QUERY，这里填地址）；没有查询时指本批次 scratch 上的汇点。
    * 分配失败按 OOM 跳过整次绘制（同 so_used） */
   uint64_t stat_query = sink;
   if (ctx->pipeline_stats_query) {
      if (!pan_gs_ensure_stats(ctx))
         goto oom;

      struct panfrost_resource *stats = pan_resource(ctx->gs_stats);

      util_range_add(&stats->base, &stats->valid_buffer_range, 0,
                     sizeof(struct panfrost_gs_stats));
      panfrost_batch_write_rsrc(batch, stats, MESA_SHADER_VERTEX);
      stat_query = stats->plane.base;
   }

   /* 流输出目标。poly 的 pre-GS 按 xfb_size（整个缓冲）与偏移槽里的当前偏移算还能写
    * 几个整图元，再由 rast VS 按 xfb_verts 截断；偏移由 pre-GS 在 GPU 上推进，偏移槽
    * 跨绘制保留（panfrost_streamout_target::offset_buf，这是偏移唯一的一份）。
    * xfb_base_original 是缓冲基址 + 目标偏移，poly 再加上偏移槽。
    *
    * 声明用到而没绑目标的槽按已满的缓冲处理（D3D11 功能规范 14.6 节：that output
    * buffer slot is treated as if a full buffer is attached）：xfb_size 为 0、基址指
    * 汇点、偏移槽指只读零页。pre-GS 算出可写 0 个图元并记截断，PrimitiveStorageNeeded
    * 仍然计数，这条流什么也不写。 */
   u_foreach_bit(b, p->so_bound) {
      struct pipe_stream_output_target *t = ctx->streamout.targets[b];
      struct panfrost_streamout_target *st = pan_so_target(t);
      struct panfrost_resource *rsrc = pan_resource(t->buffer);
      struct panfrost_resource *offs = pan_resource(st->offset_buf);

      util_range_add(&rsrc->base, &rsrc->valid_buffer_range,
                     t->buffer_offset, t->buffer_offset + t->buffer_size);
      panfrost_batch_write_rsrc(batch, rsrc, MESA_SHADER_VERTEX);
      panfrost_batch_write_rsrc(batch, offs, MESA_SHADER_VERTEX);

      gp.xfb_base_original[b] = rsrc->plane.base + t->buffer_offset;
      gp.xfb_size[b] = t->buffer_size;
      gp.xfb_offs_ptrs[b] = offs->plane.base;
   }
   gp.output_index_buffer = index_out;

   gp.count_buffer_stride = gi->count_words * 4;
   poly_geometry_params_set_draw(&gp, p->in_mode, gi->shape, gi->max_indices,
                                 p->vs_count, p->dynamic ? 0 : p->instances);

   if (!p->dynamic) {
      assert(gp.draw.index_count == p->rast_count);
      assert(gp.draw.instance_count == p->rast_instances);
      /* count 缓冲的项数按 poly 的公式核对（前缀和按 input_primitives 扫，pre-GS 读
       * 最后一项当总数）。pre-GS 的网格也用 gp.grid，两者必须一致 */
      assert(gp.input_primitives == p->input_primitives);
   }

   p->vertex_params =
      pan_pool_upload_aligned(&batch->pool.base, &vp, sizeof(vp), 16);
   p->geometry_params =
      pan_pool_upload_aligned(&batch->pool.base, &gp, sizeof(gp), 16);
   if (!p->vertex_params || !p->geometry_params)
      goto oom;

   p->draw_params = (screen->gs_debug & PANFROST_GS_DEBUG_DIRECT) &&
                          !p->restart && !p->dynamic
                       ? 0
                       : p->geometry_params +
                            offsetof(struct poly_geometry_params, draw);

   if (gi->shape == POLY_GS_SHAPE_STATIC_INDEXED) {
      /* 静态索引（8 位，重启值 0xFF，poly_gs_info.topology），每次绘制传一份 */
      p->index_buffer = pan_pool_upload_aligned(
         &batch->pool.base, gi->topology, gi->max_indices, 16);
      p->index_buffer_size = gi->max_indices;
      if (!p->index_buffer)
         goto oom;
   } else if (gi->shape == POLY_GS_SHAPE_DYNAMIC_INDEXED) {
      /* setup 内核派发时输出索引缓冲由它在 heap 里分，rast 的首个索引是相对 heap
       * 起点的偏移（gp.draw.first_index），索引缓冲取整段 */
      p->index_buffer = index_out;
      p->index_buffer_size =
         (unsigned)(p->restart || p->dynamic ? p->unroll_heap_size
                                             : p->ib_bytes);
   }

   ctx->poly.vertex_params = p->vertex_params;
   ctx->poly.geometry_params = p->geometry_params;
   ctx->poly.stat_query = stat_query;
   return true;

oom: {
      struct pipe_draw_info info = {.mode = p->in_mode, .instance_count = 1};
      pan_gs_skip(PAN_GS_SKIP_OUT_OF_MEMORY, &info, p->count, NULL);
      return false;
   }
}

static void
pan_gs_fmt_dispatch(char *buf, size_t size,
                    const struct panfrost_compiled_shader *cs, unsigned groups,
                    unsigned wg, const char *none)
{
   if (cs)
      snprintf(buf, size, "%u workgroup%s of %u", groups,
               groups == 1 ? "" : "s", wg);
   else
      snprintf(buf, size, "%s", none);
}

/* 每次带 GS 的绘制一行（前 16 次，之后每 256 次；RK_GS_DEBUG 位 2 时每次）：派发了哪几级、
 * 各级工作组数、绘制形态（索引格式 / 起始索引 / 基准顶点 / 实例 / DrawAuto / 图元重启）
 * 与各缓冲的 GPU 地址（开发板 MMU 故障时按地址对出是哪一级的缓冲） */
void
panfrost_gs_log_draw(struct panfrost_batch *batch,
                     const struct panfrost_gs_plan *p)
{
   struct panfrost_screen *screen = pan_screen(batch->ctx->base.screen);
   const struct poly_gs_info *gi =
      &batch->ctx->uncompiled[MESA_SHADER_GEOMETRY]->gs->info;

   /* 带流输出的绘制单独计数（前 16 次、之后每 64 次），不让普通 GS 绘制的限频挡住
    * 它们 */
   static unsigned so_draw_serial;
   unsigned so_serial =
      p->so_used ? p_atomic_inc_return(&so_draw_serial) : 0;
   const bool log_so =
      so_serial && (so_serial <= 16 || (so_serial % 64) == 0);

   /* 细分接几何着色器（p->from_tess）的绘制另计一份，前 64 次之后每 16 次 */
   static unsigned tess_draw_serial;
   unsigned tess_serial =
      p->from_tess ? p_atomic_inc_return(&tess_draw_serial) : 0;
   const bool log_tess = tess_serial && (tess_serial <= 64 ||
                                         (tess_serial % 16) == 0);

   if (!(p->serial <= 16 || (p->serial % 256) == 0 || log_so || log_tess ||
         (screen->gs_debug & PANFROST_GS_DEBUG_LOG_ALL)))
      return;

   char vs_str[48], pre_str[48], main_str[64], count_str[64], psum_str[64];
   char params_str[96], draw_str[192];
   unsigned stages = !!p->vs_sw + !!p->pre_gs + !!p->main + !!p->count_shader +
                     !!p->prefix_sum_words + (p->restart ? 2 : 0);

   if (p->vs_sw && p->dynamic)
      snprintf(vs_str, sizeof(vs_str), "grid from the setup kernel");
   else if (p->vs_sw)
      snprintf(vs_str, sizeof(vs_str), "grid %u x %u workgroups of 1",
               p->vs_count, p->instances);
   else
      snprintf(vs_str, sizeof(vs_str), "not dispatched (VS has no outputs)");
   pan_gs_fmt_dispatch(pre_str, sizeof(pre_str), p->pre_gs, 1, 1,
                       "not dispatched (RK_GS_DEBUG)");
   pan_gs_fmt_dispatch(main_str, sizeof(main_str), p->main, p->main_groups,
                       PANFROST_GS_WORKGROUP_SIZE,
                       "not dispatched (static topology)");
   /* count 着色器与主 GS 同一个网格；前缀和每个 count 字一个工作组 */
   pan_gs_fmt_dispatch(count_str, sizeof(count_str), p->count_shader,
                       p->count_groups, p->count_wg_size,
                       "not dispatched (static counts)");
   if (p->prefix_sum_words)
      snprintf(psum_str, sizeof(psum_str), "%u workgroup%s, one per count word",
               p->prefix_sum_words, p->prefix_sum_words == 1 ? "" : "s");
   else
      snprintf(psum_str, sizeof(psum_str), "not dispatched (no counts)");

   if (p->dynamic)
      snprintf(params_str, sizeof(params_str),
               "indirect draw params at 0x%" PRIx64 " written by the setup"
               " kernel from the draw command at 0x%" PRIx64,
               p->draw_params, p->unroll_in_draw);
   else if (p->draw_params)
      snprintf(params_str, sizeof(params_str),
               "indirect draw params at 0x%" PRIx64 " = {%s%u, %u, 0}",
               p->draw_params, p->restart ? "at most " : "", p->rast_count,
               p->rast_instances);
   else
      snprintf(params_str, sizeof(params_str),
               "direct draw {%u, %u} (RK_GS_DEBUG)", p->rast_count,
               p->rast_instances);

   if (p->index_size && p->restart)
      snprintf(draw_str, sizeof(draw_str),
               "; indexed (%u-bit, start %u, bias %d, index buffer 0x%" PRIx64
               " %u usable indices, primitive restart 0x%x unrolled on the GPU "
               "into at most %u %s vertices)%s",
               p->index_size * 8, p->start, p->index_bias, p->ib_gpu,
               p->ib_range_el, p->restart_index, p->vs_count,
               u_prim_name(p->in_mode), p->dynamic ? ", indirect" : "");
   else if (p->index_size)
      snprintf(draw_str, sizeof(draw_str),
               "; indexed (%u-bit, start %u, bias %d, index buffer 0x%" PRIx64
               " %u usable indices, fetched on the GPU)%s",
               p->index_size * 8, p->start, p->index_bias, p->ib_gpu,
               p->ib_range_el, p->dynamic ? ", indirect" : "");
   else if (p->dynamic && !p->from_tess)
      snprintf(draw_str, sizeof(draw_str),
               "; indirect (counts in the draw command on the GPU)");
   else
      draw_str[0] = 0;

   if (p->so_used) {
      size_t len = strlen(draw_str);

      /* 偏移由 pre-GS 在 GPU 上推进，日志里给槽位图便于对地址；声明用到而没绑目标的
       * 槽按已满的缓冲处理 */
      snprintf(draw_str + len, sizeof(draw_str) - len,
               "; stream output slots 0x%x (bound 0x%x, unbound ones are full "
               "buffers), SO draw #%u",
               p->so_used, p->so_bound, so_serial);
   }

   if (p->rast_stream_off) {
      size_t len = strlen(draw_str);

      snprintf(draw_str + len, sizeof(draw_str) - len,
               "; rasterized stream %u is not written, not rasterized",
               batch->ctx->uncompiled[MESA_SHADER_GEOMETRY]->rasterized_stream);
   }

   char atomic_str[192];

   if (gi->atomic_result_words && p->dynamic) {
      snprintf(atomic_str, sizeof(atomic_str),
               "; atomic results at tess heap 0x%" PRIx64 " + GPU bottom"
               " (descriptor 0x%" PRIx64 ", input_primitives * %u B on GPU)",
               p->unroll_heap, p->unroll_heap_desc,
               gi->atomic_result_words * 4);
   } else if (gi->atomic_result_words) {
      snprintf(atomic_str, sizeof(atomic_str),
               "; atomic results 0x%" PRIx64 " (+%" PRIu64 " B)",
               p->atomic_results, p->atomic_bytes);
   } else {
      atomic_str[0] = 0;
   }

   /* 输入是细分输出时另有三个取值只在这一行里：几何链的软件变体线程数、由它折出的
    * 图元数、几何链的实例数（细分输出这一路恒为 1，见 pan_gs_plan_init 的 tess_in
    * 分支） */
   char tess_str[112];

   if (p->from_tess) {
      snprintf(tess_str, sizeof(tess_str),
               "; tessellation input: index count in the output draw parameters"
               " at 0x%" PRIx64 " (GPU)",
               p->unroll_in_draw);
   } else {
      tess_str[0] = 0;
   }

   /* 绑着的流输出目标逐槽给地址、长度与偏移槽的地址（偏移在 GPU 上）。缓冲按四个
    * 槽各一条留足（PIPE_MAX_SO_BUFFERS 为 4，一条约 103 字节），循环里仍先判余量 */
   char so_target_str[4 * 104 + 1];
   size_t so_len = 0;

   so_target_str[0] = 0;

   u_foreach_bit(b, p->so_bound) {
      struct pipe_stream_output_target *t = batch->ctx->streamout.targets[b];

      if (so_len + 1 >= sizeof(so_target_str))
         break;

      const int n = snprintf(
         so_target_str + so_len, sizeof(so_target_str) - so_len,
         "; stream output slot %u target 0x%" PRIx64 " +%u of %u bytes,"
         " offset slot 0x%" PRIx64,
         b, pan_resource(t->buffer)->plane.base, t->buffer_offset,
         t->buffer_size, pan_resource(pan_so_target(t)->offset_buf)->plane.base);

      if (n > 0)
         so_len += MIN2((size_t)n, sizeof(so_target_str) - 1 - so_len);
   }

   mesa_logi(
      "panfrost: GS draw #%u (geometry shader #%u, %s): %s, %u vertices from "
      "%u -> %u primitives x %u instances (start %u)%s; %u compute dispatch%s "
      "+ 1 draw: VS software variant %s; count shader %s; prefix sum %s; "
      "pre-GS %s; main GS %s; rast VS "
      "%s%s %u x %u instances, %s; vertex outputs 0x%" PRIx64 " (+%" PRIu64
      " B), index buffer 0x%" PRIx64 " (+%u B), vertex params 0x%" PRIx64
      ", geometry params 0x%" PRIx64 ", heap 0x%" PRIx64 " used %u of %u B%s%s%s",
      p->serial, p->gs_serial, panfrost_gs_shape_name(gi->shape),
      u_prim_name(p->draw_mode), p->count, p->start, p->prims, p->instances,
      p->start_instance, draw_str, stages, stages == 1 ? "" : "es", vs_str,
      count_str, psum_str, pre_str, main_str, u_prim_name(p->rast_info.mode),
      !p->rast_info.index_size       ? ""
      : p->rast_info.index_size == 1 ? " indexed (8-bit, restart)"
                                     : " indexed (32-bit, restart)",
      p->rast_count, p->rast_instances, params_str, p->vertex_out, p->vb_bytes,
      p->index_buffer, p->index_buffer_size, p->vertex_params,
      p->geometry_params, batch->gs.heap ? batch->gs.heap->ptr.gpu : 0,
      batch->gs.heap_used, PANFROST_GS_HEAP_SIZE, atomic_str, tess_str,
      so_target_str);
}
