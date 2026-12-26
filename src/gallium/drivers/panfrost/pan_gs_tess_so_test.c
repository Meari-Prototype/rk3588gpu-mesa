/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 域着色器直接写流输出——内部直通几何着色器的形态。
 *
 * 前端的收下（d3d10umd 的 Shader.cpp：ds_5_0 字节码建只做流输出的对象）与 panfrost
 * 建对象那一步的拒绝要 pipe 上下文，本机没有能执行细分的设备，不在单测里运行；它们
 * 的可见结果由下面的形态断言覆盖：几何槽里是一个 TESS_EVAL 的 NIR 加一份流输出声明
 * （nir->xfb_info），绘制时由 pan_gs.h 的 panfrost_gs_passthrough_nir（共用生成器
 * pan_nir_passthrough_gs，与 PanVK 同一份）换成一份直通几何着色器。本单测核三件事：
 *
 *   - 系统值与缺位置：SV_PrimitiveID、SV_RenderTargetArrayIndex 与
 *     SV_ViewportArrayIndex 与普通输出一样逐顶点搬（rast 段各写一次）；域不写位置时
 *     每个输出顶点补一个 NaN 位置；
 *   - 直通程序的形态与改写结果：三种输入图元各搭一份域 NIR（SV_Position 加探针
 *     tess_domain_so、tess_so 域输出那四个单分量输出，流输出声明也照探针那份：四条
 *     声明、掩码 x、0 号槽、步长 16 B），按驱动同样的次序走生成器 → nir_lower_io →
 *     poly_nir_lower_gs，逐项断言几何着色器的阶段、输入与输出图元、顶点数、实例数、
 *     输出位置与流水线里那一份 poly_gs_info（图元、输入顶点数、静态形状、流输出
 *     开关），再核 rast 段只把 xfb 输出降低为 store_global、主 GS 与 pre-GS 都在；
 *   - 两种声明形状：条目数 0（驱动在建对象那一步就拒；在 NIR 里就是没有声明，直通
 *     程序一条记录也写不出）与移到 1 号槽的一组。
 *
 * 另核流输出声明的转换（pan_gs.h 的 panfrost_xfb_from_decl）：步长上限 2048 字节、
 * 标量与半个 vec4 的输出、两条流与探针 tess_domain_so 的声明。
 *
 * 生成器按分量写输出（每个输出顶点、每个槽四条 store_output，标量系统值一条），
 * 与 Asahi 的 hk_nir_passthrough_gs 相同。
 *
 * 分工：编译与缓存（pan_gs.c 的 pan_gs_build_programs、pan_gs_passthrough_get 要
 * 上下文）与绘制接线（pan_cmdstream_tess.c 的 panfrost_tess_draw_vbo）不在单测范围内，
 * 由 d3d10umd 着色器单测（域经 poly 编过 panfrost v10）与离线编译用例覆盖。
 * 文档：D11-TESS-TGSO
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_xfb_info.h"
#include "pan_compiler.h"
#include "pan_gs.h"
#include "pan_nir.h"
#include "poly/nir/poly_nir.h"
#include "util/u_prim.h"

/* 本板是 Valhall v10（细分要的计算派发链与 IDVS 绘制都在 v10 的 CSF 路径上）。
 * GPU 号与 d3d10umd 着色器单测的 TEST_GPU_ID 同值：Mali-G610（RK3588）。 */
#define TEST_ARCH 10

static int failures;

/* 断言失败时立刻把消息刷出去：后面的用例可能触发断言而中止，缓冲里的失败消息会丢 */
#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         fflush(stdout);                                                       \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static const char *const prim_names[] = {
   [MESA_PRIM_POINTS] = "POINTS",
   [MESA_PRIM_LINES] = "LINES",
   [MESA_PRIM_LINE_STRIP] = "LINE_STRIP",
   [MESA_PRIM_TRIANGLES] = "TRIANGLES",
   [MESA_PRIM_TRIANGLE_STRIP] = "TRIANGLE_STRIP",
};

/* 图元名（gallium 的 u_prim_name 在 libgallium 里，本单测不链它） */
static const char *
prim_name(enum mesa_prim prim)
{
   if (prim < ARRAY_SIZE(prim_names) && prim_names[prim])
      return prim_names[prim];

   return "other";
}

/* 域着色器写出的那组输出，与探针 tess_domain_so / tess_so 的域输出同形（探针实测：
 * 探针的域着色器写 SV_Position 加 TU、TV、TW、TPID 四个单分量输出）。extra 是额外
 * 要写的一个系统值，VARYING_SLOT_MAX 表示不写。 */
#define NO_EXTRA VARYING_SLOT_MAX

/* 域写出的 varying 个数（探针的 TU、TV、TW、TPID）：落在 VAR0～VAR3，一条记录
 * 四个 float（16 B）。 */
#define DOMAIN_VARYING_COUNT 4u

static nir_shader *
build_domain_two(const nir_shader_compiler_options *options, unsigned extra,
                 unsigned extra2)
{
   static const char *const varying_names[DOMAIN_VARYING_COUNT] = {
      "u", "v", "w", "pid",
   };

   nir_builder b =
      nir_builder_init_simple_shader(MESA_SHADER_TESS_EVAL, options,
                                     "domain with stream output");
   nir_shader *s = b.shader;

   nir_variable *pos =
      nir_variable_create(s, nir_var_shader_out, glsl_vec4_type(), "pos");
   pos->data.location = VARYING_SLOT_POS;
   nir_store_var(&b, pos, nir_imm_vec4(&b, 1.0f, 2.0f, 3.0f, 4.0f), 0xf);

   for (unsigned i = 0; i < DOMAIN_VARYING_COUNT; i++) {
      nir_variable *v = nir_variable_create(s, nir_var_shader_out,
                                            glsl_float_type(),
                                            varying_names[i]);
      v->data.location = VARYING_SLOT_VAR0 + i;
      nir_store_var(&b, v, nir_imm_float(&b, (float)(i + 5u)), 0x1);
   }

   if (extra != NO_EXTRA) {
      nir_variable *sys = nir_variable_create(s, nir_var_shader_out,
                                              glsl_int_type(), "system value");
      sys->data.location = extra;
      nir_store_var(&b, sys, nir_imm_int(&b, 7), 0x1);
   }

   if (extra2 != NO_EXTRA) {
      nir_variable *sys = nir_variable_create(s, nir_var_shader_out,
                                              glsl_int_type(),
                                              "second system value");
      sys->data.location = extra2;
      nir_store_var(&b, sys, nir_imm_int(&b, 9), 0x1);
   }

   nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
   return s;
}

static nir_shader *
build_domain(const nir_shader_compiler_options *options, unsigned extra)
{
   return build_domain_two(options, extra, NO_EXTRA);
}

/* 与驱动同一个入口（pan_gs.c 的 panfrost_gs_tess_passthrough 经
 * pan_gs_passthrough_get 调它）：输出位取域的 outputs_written */
static nir_shader *
domain_passthrough(const nir_shader_compiler_options *options,
                   const nir_shader *domain, enum mesa_prim in_prim)
{
   return panfrost_gs_passthrough_nir(options, in_prim,
                                      domain->info.outputs_written, domain);
}

/* 流输出声明按域的输出转出来的那一份（驱动里是 pan_gs.h 的 panfrost_xfb_from_decl：声明逐项落在
 * 域写过的输出上）。形状照探针 tess_domain_so 与 tess_so 实际用的那份（探针实测）：
 * 四条 D3D 声明 {流 0, TU / TV / TW / TPID, 起始分量 0, 分量数 1, 输出槽 0}，步长
 * 16 B。位置占 0 号寄存器，四条 varying 由运行时解到寄存器 1～4，转成 xfb_info 就是
 * 四条单分量输出：缓冲内偏移 0～3（dword）、掩码 x、流 0、步长 4（dword）。
 *
 * buffer 是条目落的流输出槽：探针全在 0 号槽，移到 1 号槽的一组核槽号随声明走。 */
static void
add_xfb(nir_shader *s, unsigned buffer)
{
   /* 探针一条记录四个 float（TESS_REC_BYTES = 16 B）。nir_xfb_info 的步长按字节，
    * shader_info.xfb_stride 按 dword */
   const unsigned stride = DOMAIN_VARYING_COUNT * 4;
   nir_xfb_info *xfb = ralloc_size(s, nir_xfb_info_size(DOMAIN_VARYING_COUNT));

   memset(xfb, 0, nir_xfb_info_size(DOMAIN_VARYING_COUNT));

   xfb->buffers_written = 1u << buffer;
   xfb->streams_written = 0x1;
   xfb->buffers[buffer].stride = stride;
   xfb->buffers[buffer].varying_count = DOMAIN_VARYING_COUNT;
   xfb->buffer_to_stream[buffer] = 0;
   xfb->output_count = DOMAIN_VARYING_COUNT;

   for (unsigned i = 0; i < DOMAIN_VARYING_COUNT; i++) {
      xfb->outputs[i].buffer = buffer;
      xfb->outputs[i].offset = i * 4;
      xfb->outputs[i].location = VARYING_SLOT_VAR0 + i;
      xfb->outputs[i].component_mask = 0x1;
      xfb->outputs[i].component_offset = 0;
   }

   s->xfb_info = xfb;
   s->info.xfb_stride[buffer] = stride / 4;
   s->info.has_transform_feedback_varyings = true;
}

static const char *shape_name(enum poly_gs_shape shape);
static unsigned count_store_output_location(nir_shader *s, unsigned location);
static unsigned count_store_global(nir_shader *s);
static int glsl_type_size(const struct glsl_type *type, bool bindless);

/* SV_PrimitiveID：域写它时直通程序逐顶点搬（每个输出顶点一条 store_output），poly
 * 的 rast 段把它写进 varying。 */
static void
check_primitive_id(const nir_shader_compiler_options *options)
{
   const enum mesa_prim in_prim = MESA_PRIM_TRIANGLES;
   const unsigned verts = mesa_vertices_per_prim(in_prim);
   nir_shader *domain = build_domain(options, VARYING_SLOT_PRIMITIVE_ID);

   add_xfb(domain, 0);

   nir_shader *gs = domain_passthrough(options, domain, in_prim);

   CHECK(gs != NULL, "primitive id: the passthrough geometry shader is NULL");
   if (gs) {
      CHECK(gs->info.outputs_written &
               BITFIELD64_BIT(VARYING_SLOT_PRIMITIVE_ID),
            "primitive id: outputs written 0x%" PRIx64 " lack PRIMITIVE_ID",
            gs->info.outputs_written);
      CHECK(count_store_output_location(gs, VARYING_SLOT_PRIMITIVE_ID) ==
               verts * 4,
            "primitive id: %u stores, expected %u (4 components x %u vertices)",
            count_store_output_location(gs, VARYING_SLOT_PRIMITIVE_ID),
            verts * 4, verts);

      nir_shader *count = NULL, *rast = NULL, *pre_gs = NULL;
      struct poly_gs_info info;
      struct poly_gs_debug debug = {0};

      memset(&info, 0, sizeof(info));
      poly_nir_lower_gs(gs, &count, &rast, &pre_gs, &info, &debug);

      CHECK(rast != NULL &&
               count_store_output_location(rast, VARYING_SLOT_PRIMITIVE_ID) >= 1,
            "primitive id: rast writes no primitive id");
      printf("pan_gs_tess_so_test: domain output SV_PrimitiveID carried, rast"
             " writes it %u time(s)\n",
             rast ? count_store_output_location(rast, VARYING_SLOT_PRIMITIVE_ID)
                  : 0);

      ralloc_free(count);
      ralloc_free(rast);
      ralloc_free(pre_gs);
      ralloc_free(gs);
   }

   ralloc_free(domain);
}

/* 域不写位置（只做流输出或只写 UAV）：每个输出顶点写一个 NaN 位置，tiler 不读未写的
 * 位置（PanVK 在开发板上实测，不补时 DATA_INVALID_FAULT）。 */
static void
check_no_position(const nir_shader_compiler_options *options)
{
   const enum mesa_prim in_prim = MESA_PRIM_TRIANGLES;
   const unsigned verts = mesa_vertices_per_prim(in_prim);
   nir_shader *domain = build_domain(options, NO_EXTRA);
   const uint64_t outputs =
      domain->info.outputs_written & ~BITFIELD64_BIT(VARYING_SLOT_POS);

   nir_shader *gs =
      panfrost_gs_passthrough_nir(options, in_prim, outputs, domain);

   CHECK(gs->info.outputs_written & BITFIELD64_BIT(VARYING_SLOT_POS),
         "no position: outputs written 0x%" PRIx64 " lack POS",
         gs->info.outputs_written);
   CHECK(!(gs->info.inputs_read & BITFIELD64_BIT(VARYING_SLOT_POS)),
         "no position: inputs read 0x%" PRIx64 " include POS",
         gs->info.inputs_read);
   CHECK(count_store_output_location(gs, VARYING_SLOT_POS) == verts,
         "no position: %u position stores, expected %u (one NaN vec4 per vertex)",
         count_store_output_location(gs, VARYING_SLOT_POS), verts);
   printf("pan_gs_tess_so_test: a domain shader without SV_Position gets %u NaN"
          " position writes\n",
          count_store_output_location(gs, VARYING_SLOT_POS));

   ralloc_free(gs);
   ralloc_free(domain);
}

/* 两个整层选择：域同时写 SV_Position、四个 varying 与两个整层选择，直通程序按标量
 * 输出逐顶点搬它们，poly 的 rast 段各写一次 store_output。 */
static void
check_layer_viewport(const nir_shader_compiler_options *options)
{
   const enum mesa_prim in_prim = MESA_PRIM_TRIANGLES;
   const unsigned verts = mesa_vertices_per_prim(in_prim);
   nir_shader *domain =
      build_domain_two(options, VARYING_SLOT_LAYER, VARYING_SLOT_VIEWPORT);

   add_xfb(domain, 0);

   nir_shader *gs = domain_passthrough(options, domain, in_prim);

   CHECK(gs != NULL, "layer/viewport: the passthrough geometry shader is NULL");
   if (gs) {
      const uint64_t want = BITFIELD64_BIT(VARYING_SLOT_POS) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR0) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR1) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR2) |
                            BITFIELD64_BIT(VARYING_SLOT_VAR3) |
                            BITFIELD64_BIT(VARYING_SLOT_LAYER) |
                            BITFIELD64_BIT(VARYING_SLOT_VIEWPORT);

      CHECK(gs->info.outputs_written == want,
            "layer/viewport: outputs written 0x%" PRIx64 ", expected 0x%" PRIx64,
            gs->info.outputs_written, want);

      nir_lower_io(gs, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                   0);
      nir_shader_gather_info(gs, nir_shader_get_entrypoint(gs));

      CHECK(count_store_output_location(gs, VARYING_SLOT_LAYER) == verts,
            "layer/viewport: %u layer stores after nir_lower_io, expected %u",
            count_store_output_location(gs, VARYING_SLOT_LAYER), verts);
      CHECK(count_store_output_location(gs, VARYING_SLOT_VIEWPORT) == verts,
            "layer/viewport: %u viewport stores after nir_lower_io, expected %u",
            count_store_output_location(gs, VARYING_SLOT_VIEWPORT), verts);

      nir_shader *count = NULL, *rast = NULL, *pre_gs = NULL;
      struct poly_gs_info info;
      struct poly_gs_debug debug = {0};

      memset(&info, 0, sizeof(info));
      poly_nir_lower_gs(gs, &count, &rast, &pre_gs, &info, &debug);

      CHECK(rast != NULL, "layer/viewport: poly produced no rast program");
      if (rast) {
         /* 两个整层选择对同一图元的所有顶点是同一个值，poly 的 rast 段每图元写
          * 一次（不是每顶点一次），这里核至少写了一次。 */
         CHECK(count_store_output_location(rast, VARYING_SLOT_LAYER) >= 1,
               "layer/viewport: rast writes no layer");
         CHECK(count_store_output_location(rast, VARYING_SLOT_VIEWPORT) >= 1,
               "layer/viewport: rast writes no viewport index");
      }

      printf("pan_gs_tess_so_test: layer/viewport carried: %u stores each after"
             " nir_lower_io, rast %u/%u, poly shape %s\n",
             verts,
             rast ? count_store_output_location(rast, VARYING_SLOT_LAYER) : 0,
             rast ? count_store_output_location(rast, VARYING_SLOT_VIEWPORT) : 0,
             shape_name(info.shape));

      ralloc_free(count);
      ralloc_free(rast);
      ralloc_free(pre_gs);
      ralloc_free(gs);
   }

   ralloc_free(domain);
}

/* 与驱动同样的 glsl_type_size（pan_gs.c 的 panfrost_gs_prepare_nir） */
static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* poly 的形状名（驱动里是 pan_gs.c 的 panfrost_gs_shape_name，那份不链进本单测） */
static const char *
shape_name(enum poly_gs_shape shape)
{
   switch (shape) {
   case POLY_GS_SHAPE_STATIC_INDEXED:
      return "static indexed";
   case POLY_GS_SHAPE_STATIC_PER_PRIM:
      return "static per prim";
   case POLY_GS_SHAPE_STATIC_PER_INSTANCE:
      return "static per instance";
   case POLY_GS_SHAPE_DYNAMIC_INDEXED:
      return "dynamic indexed";
   }

   return "unknown";
}

static unsigned
count_store_global(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic ==
                   nir_intrinsic_store_global)
               n++;
         }
      }
   }

   return n;
}

static unsigned
count_store_output(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic ==
                   nir_intrinsic_store_output)
               n++;
         }
      }
   }

   return n;
}

static unsigned
count_external_writes(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_intrinsic_writes_external_memory(
                   nir_instr_as_intrinsic(instr)))
               n++;
         }
      }
   }

   return n;
}

/* 写某个输出位置的 store_output 条数（两个整层选择各核一条路）。 */
static unsigned
count_store_output_location(nir_shader *s, unsigned location)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_store_output &&
                nir_intrinsic_io_semantics(intr).location == location)
               n++;
         }
      }
   }

   return n;
}

/* 一种输入图元：直通程序的形态与改写后的 poly_gs_info。 */
static void
run_case(const nir_shader_compiler_options *options, enum mesa_prim in_prim)
{
   const unsigned verts = mesa_vertices_per_prim(in_prim);
   const enum mesa_prim out_prim = in_prim == MESA_PRIM_LINES   ? MESA_PRIM_LINE_STRIP
                                 : in_prim == MESA_PRIM_TRIANGLES
                                    ? MESA_PRIM_TRIANGLE_STRIP
                                    : MESA_PRIM_POINTS;
   const char *name = prim_name(in_prim);

   nir_shader *domain = build_domain(options, NO_EXTRA);
   add_xfb(domain, 0);

   nir_shader *gs = domain_passthrough(options, domain, in_prim);

   CHECK(gs != NULL, "%s: the passthrough geometry shader is NULL", name);
   if (!gs) {
      ralloc_free(domain);
      return;
   }

   /* 形态：阶段、输入与输出图元、顶点数、实例数 */
   CHECK(gs->info.stage == MESA_SHADER_GEOMETRY,
         "%s: stage %s, expected GEOMETRY", name,
         mesa_shader_stage_name(gs->info.stage));
   CHECK(gs->info.gs.input_primitive == in_prim,
         "%s: input primitive %s", name,
         prim_name(gs->info.gs.input_primitive));
   /* 输出图元取带（pan_nir_passthrough_gs 照 hk 的取法）：每个输入图元发一条带，
    * 带就正好是一个图元 */
   CHECK(gs->info.gs.output_primitive == out_prim,
         "%s: output primitive %s, expected %s", name,
         prim_name(gs->info.gs.output_primitive), prim_name(out_prim));
   CHECK(gs->info.gs.vertices_in == verts, "%s: %u vertices in, expected %u",
         name, gs->info.gs.vertices_in, verts);
   CHECK(gs->info.gs.vertices_out == verts, "%s: %u vertices out, expected %u",
         name, gs->info.gs.vertices_out, verts);
   CHECK(gs->info.gs.invocations == 1, "%s: %u invocations, expected 1", name,
         gs->info.gs.invocations);

   /* 直通程序只搬域的输出，没有域的内存写（外壳与域的写由细分链执行一遍，
    * 这一份由几何链的 rast 段执行，不能再写一次） */
   CHECK(count_external_writes(gs) == 0,
         "%s: the passthrough geometry shader has %u external memory writes,"
         " expected none",
         name, count_external_writes(gs));

   /* 输出位置：域写过的五个槽都在（位置加探针那四个单分量输出，搬的就是这一组），
    * 流输出声明随程序拷过来 */
   CHECK(gs->info.outputs_written ==
            (BITFIELD64_BIT(VARYING_SLOT_POS) |
             BITFIELD64_BIT(VARYING_SLOT_VAR0) |
             BITFIELD64_BIT(VARYING_SLOT_VAR1) |
             BITFIELD64_BIT(VARYING_SLOT_VAR2) |
             BITFIELD64_BIT(VARYING_SLOT_VAR3)),
         "%s: outputs written 0x%" PRIx64, name, gs->info.outputs_written);
   CHECK(gs->xfb_info != NULL, "%s: no xfb_info on the passthrough shader",
         name);
   CHECK(gs->xfb_info && gs->xfb_info->output_count == DOMAIN_VARYING_COUNT,
         "%s: %u xfb outputs, expected %u", name,
         gs->xfb_info ? gs->xfb_info->output_count : 0,
         DOMAIN_VARYING_COUNT);
   /* 探针那条声明：四条单分量输出同在 0 号槽、流 0、步长 16 B。poly 按 xfb_info 的
    * 字节步长写，不读 8 位的 shader_info.xfb_stride */
   CHECK(gs->xfb_info && gs->xfb_info->buffers[0].stride == 16,
         "%s: xfb stride %u B, expected 16", name,
         gs->xfb_info ? gs->xfb_info->buffers[0].stride : 0);
   CHECK(gs->xfb_info && gs->xfb_info->buffers_written == 0x1 &&
            gs->xfb_info->buffer_to_stream[0] == 0,
         "%s: xfb buffers 0x%x, buffer 0 on stream %u", name,
         gs->xfb_info ? gs->xfb_info->buffers_written : 0,
         gs->xfb_info ? gs->xfb_info->buffer_to_stream[0] : 0);

   /* 驱动同样的次序：建时降低（nir_lower_io）之后再交给 poly */
   nir_lower_io(gs, nir_var_shader_in | nir_var_shader_out, glsl_type_size, 0);
   nir_shader_gather_info(gs, nir_shader_get_entrypoint(gs));

   /* 生成器按分量写：每个输出顶点的位置与四个 varying 各四条 */
   CHECK(count_store_output(gs) == verts * 4u * (DOMAIN_VARYING_COUNT + 1u),
         "%s: %u store_output left after nir_lower_io, expected %u (each of the"
         " %u emitted vertices writes 4 components of position and %u varyings)",
         name, count_store_output(gs), verts * 4u * (DOMAIN_VARYING_COUNT + 1u),
         verts, DOMAIN_VARYING_COUNT);

   nir_shader *count = NULL, *rast = NULL, *pre_gs = NULL;
   struct poly_gs_info info;
   struct poly_gs_debug debug = {0};

   memset(&info, 0, sizeof(info));
   poly_nir_lower_gs(gs, &count, &rast, &pre_gs, &info, &debug);

   /* poly 认出来的形态：输入图元是细分输出的图元、每图元顶点数就是输入顶点数、
    * 静态拓扑（直通程序无条件发射固定的几个顶点）、带流输出 */
   CHECK(info.mode == in_prim, "%s: poly mode %s, expected %s", name,
         prim_name(info.mode), name);
   CHECK(info.max_indices == verts, "%s: %u indices per primitive, expected %u",
         name, info.max_indices, verts);
   CHECK(info.shape != POLY_GS_SHAPE_DYNAMIC_INDEXED,
         "%s: the passthrough shader was classified as dynamic topology", name);
   CHECK(info.xfb, "%s: poly did not see the stream output declaration", name);
   CHECK(info.count_words == 0 && !info.prefix_sum,
         "%s: %u count words, prefix sum %u (fixed output count)", name,
         info.count_words, info.prefix_sum);
   CHECK(rast != NULL && pre_gs != NULL,
         "%s: rast %p, pre-GS %p", name, (void *)rast, (void *)pre_gs);

   /* 改写结果：每发一个顶点，xfb 的四个输出各写一条 store_global（rast 段的全局写）。
    * 同一段里另有写顶点输出的 store_output（varying 交给片元着色器用），不是 xfb 的
    * 那条路，这里不核它 */
   if (rast) {
      const unsigned globals = count_store_global(rast);

      CHECK(globals == verts * DOMAIN_VARYING_COUNT,
            "%s: rast writes %u globals, expected %u (%u vertices x %u xfb"
            " outputs)",
            name, globals, verts * DOMAIN_VARYING_COUNT, verts,
            DOMAIN_VARYING_COUNT);
   }

   printf("pan_gs_tess_so_test: %s in -> %s out, %u vertices, xfb %u outputs,"
          " poly shape %s, %u globals in rast\n",
          name, prim_name(info.mode), info.max_indices,
          gs->xfb_info->output_count,
          shape_name(info.shape),
          rast ? count_store_global(rast) : 0);

   ralloc_free(count);
   ralloc_free(rast);
   ralloc_free(pre_gs);
   ralloc_free(gs);
   ralloc_free(domain);
}

/* 探针那份声明之外的两种形状：条目数 0 与移到 1 号槽的一组。条目数 0 的声明在驱动里
 * 建对象那一步就被拒（pan_gs.c 的 from_domain 分支回"声明一条不剩"），走不到直通程序：
 * NIR 的校验也不接受 output_count 为 0 的 xfb_info（nir_validate.c 要求它大于 0），所以
 * 空声明在 NIR 里的形状就是没有 xfb_info。这一组按那个形状核直通程序一条记录也不写，
 * 也就是那条拒绝的理由。1 号槽那一组核槽号随声明走：驱动按声明用到的缓冲逐个核目标槽
 *（探针全在 0 号槽）。 */
static void
check_decl_shapes(const nir_shader_compiler_options *options)
{
   const enum mesa_prim in_prim = MESA_PRIM_TRIANGLES;
   const unsigned verts = mesa_vertices_per_prim(in_prim);

   /* 条目数 0：域没有流输出声明，直通程序不带任何要写的输出 */
   {
      nir_shader *domain = build_domain(options, NO_EXTRA);
      nir_shader *gs = domain_passthrough(options, domain, in_prim);

      CHECK(gs != NULL, "no entries: the passthrough geometry shader is NULL");
      if (gs) {
         CHECK(gs->xfb_info == NULL,
               "no entries: the passthrough program has an xfb_info (%u"
               " outputs)",
               gs->xfb_info ? gs->xfb_info->output_count : 0);

         nir_lower_io(gs, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size, 0);
         nir_shader_gather_info(gs, nir_shader_get_entrypoint(gs));

         nir_shader *count = NULL, *rast = NULL, *pre_gs = NULL;
         struct poly_gs_info info;
         struct poly_gs_debug debug = {0};

         memset(&info, 0, sizeof(info));
         poly_nir_lower_gs(gs, &count, &rast, &pre_gs, &info, &debug);

         CHECK(!info.xfb, "no entries: poly saw a stream output declaration");
         CHECK(rast != NULL && count_store_global(rast) == 0,
               "no entries: rast writes %u globals, expected 0",
               rast ? count_store_global(rast) : 0);
         printf("pan_gs_tess_so_test: no declaration entries -> the passthrough"
                " program records nothing (the driver rejects the object at"
                " creation)\n");

         ralloc_free(count);
         ralloc_free(rast);
         ralloc_free(pre_gs);
         ralloc_free(gs);
      }
      ralloc_free(domain);
   }

   /* 移到 1 号槽：条目、步长与偏移照旧，缓冲槽随声明走到 1 */
   {
      nir_shader *domain = build_domain(options, NO_EXTRA);
      add_xfb(domain, 1);
      nir_shader *gs = domain_passthrough(options, domain, in_prim);

      CHECK(gs != NULL, "slot 1: the passthrough geometry shader is NULL");
      if (gs) {
         CHECK(gs->xfb_info &&
                  gs->xfb_info->output_count == DOMAIN_VARYING_COUNT,
               "slot 1: %u xfb outputs, expected %u",
               gs->xfb_info ? gs->xfb_info->output_count : 0,
               DOMAIN_VARYING_COUNT);
         CHECK(gs->xfb_info && gs->xfb_info->buffers_written == 0x2,
               "slot 1: xfb buffers 0x%x, expected 0x2",
               gs->xfb_info ? gs->xfb_info->buffers_written : 0);
         CHECK(gs->xfb_info && gs->xfb_info->buffer_to_stream[1] == 0,
               "slot 1: buffer 1 on stream %u, expected 0",
               gs->xfb_info ? gs->xfb_info->buffer_to_stream[1] : 0);
         CHECK(gs->xfb_info && gs->xfb_info->buffers[1].stride == 16 &&
                  gs->xfb_info->buffers[0].stride == 0,
               "slot 1: buffer strides %u/%u B, expected 0/16",
               gs->xfb_info ? gs->xfb_info->buffers[0].stride : 0,
               gs->xfb_info ? gs->xfb_info->buffers[1].stride : 0);

         nir_lower_io(gs, nir_var_shader_in | nir_var_shader_out,
                      glsl_type_size, 0);
         nir_shader_gather_info(gs, nir_shader_get_entrypoint(gs));

         nir_shader *count = NULL, *rast = NULL, *pre_gs = NULL;
         struct poly_gs_info info;
         struct poly_gs_debug debug = {0};

         memset(&info, 0, sizeof(info));
         poly_nir_lower_gs(gs, &count, &rast, &pre_gs, &info, &debug);

         CHECK(info.xfb, "slot 1: poly did not see the stream output"
                         " declaration");
         CHECK(rast != NULL && count_store_global(rast) ==
                                  verts * DOMAIN_VARYING_COUNT,
               "slot 1: rast writes %u globals, expected %u (%u vertices x %u"
               " xfb outputs)",
               rast ? count_store_global(rast) : 0, verts * DOMAIN_VARYING_COUNT,
               verts, DOMAIN_VARYING_COUNT);
         printf("pan_gs_tess_so_test: declaration on output slot 1 -> %u xfb"
                " outputs, stride %u bytes, %u globals in rast\n",
                gs->xfb_info->output_count, gs->xfb_info->buffers[1].stride,
                rast ? count_store_global(rast) : 0);

         ralloc_free(count);
         ralloc_free(rast);
         ralloc_free(pre_gs);
         ralloc_free(gs);
      }
      ralloc_free(domain);
   }
}

/* 声明转换（pan_gs.h 的 panfrost_xfb_from_decl，顶点着色器、几何着色器与域字节码
 * 建的对象共用）。输出按 TGSI 输出号（driver_location）找：0 号是 vec4 位置，1 号是
 * 标量，2 号是从分量 2 起的 vec2。真实输入：探针 tess_domain_so 的四条单分量声明
 *（寄存器 1～4、0 号槽、步长 4 dword）。 */
static nir_shader *
build_decl_shader(const nir_shader_compiler_options *options)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_TESS_EVAL, options,
                                                  "stream output declaration");
   nir_shader *s = b.shader;

   nir_variable *pos =
      nir_variable_create(s, nir_var_shader_out, glsl_vec4_type(), "pos");
   pos->data.location = VARYING_SLOT_POS;
   pos->data.driver_location = 0;

   nir_variable *scalar =
      nir_variable_create(s, nir_var_shader_out, glsl_float_type(), "scalar");
   scalar->data.location = VARYING_SLOT_VAR0;
   scalar->data.driver_location = 1;

   nir_variable *half =
      nir_variable_create(s, nir_var_shader_out, glsl_vec_type(2), "half");
   half->data.location = VARYING_SLOT_VAR1;
   half->data.location_frac = 2;
   half->data.driver_location = 2;

   for (unsigned i = 0; i < DOMAIN_VARYING_COUNT; i++) {
      nir_variable *v = nir_variable_create(s, nir_var_shader_out,
                                            glsl_float_type(), "probe");
      v->data.location = VARYING_SLOT_VAR2 + i;
      v->data.driver_location = 3 + i;
   }

   return s;
}

static bool
convert(const nir_shader_compiler_options *options,
        const struct pipe_stream_output_info *so, nir_shader **out)
{
   nir_shader *s = build_decl_shader(options);
   const bool ok = panfrost_xfb_from_decl(s, so);

   CHECK(ok == (s->xfb_info != NULL),
         "the result %d and the xfb_info %p disagree", ok,
         (void *)s->xfb_info);
   *out = s;
   return ok;
}

static void
check_xfb_decl(const nir_shader_compiler_options *options)
{
   struct pipe_stream_output_info so;
   nir_shader *s;

   /* 步长 2048 字节（512 dword）：接受，字节步长进 xfb_info，8 位的
    * shader_info.xfb_stride 不写 */
   memset(&so, 0, sizeof(so));
   so.num_outputs = 1;
   so.output[0].register_index = 0;
   so.output[0].num_components = 4;
   so.stride[0] = 512;
   CHECK(convert(options, &so, &s),
         "stride 2048 bytes rejected");
   CHECK(s->xfb_info && s->xfb_info->buffers[0].stride == 2048 &&
            s->info.xfb_stride[0] == 0,
         "stride 2048 bytes: xfb_info stride %u, shader_info stride %u",
         s->xfb_info ? s->xfb_info->buffers[0].stride : 0,
         s->info.xfb_stride[0]);
   ralloc_free(s);

   /* 513 dword 超过 D3D11 的上限 */
   so.stride[0] = 513;
   CHECK(!convert(options, &so, &s),
         "stride 2052 bytes accepted");
   ralloc_free(s);

   /* 标量输出：x 分量收，y 分量越出变量 */
   memset(&so, 0, sizeof(so));
   so.num_outputs = 1;
   so.output[0].register_index = 1;
   so.output[0].num_components = 1;
   so.stride[0] = 1;
   CHECK(convert(options, &so, &s) &&
            s->xfb_info->outputs[0].location == VARYING_SLOT_VAR0 &&
            s->xfb_info->outputs[0].component_mask == 0x1,
         "scalar output rejected or misplaced");
   ralloc_free(s);
   so.output[0].start_component = 1;
   CHECK(!convert(options, &so, &s),
         "component y of a scalar output accepted");
   ralloc_free(s);

   /* location_frac 为 2 的 vec2：zw 收，分量偏移 2、掩码 0xc；xy 不在变量里 */
   memset(&so, 0, sizeof(so));
   so.num_outputs = 1;
   so.output[0].register_index = 2;
   so.output[0].start_component = 2;
   so.output[0].num_components = 2;
   so.stride[0] = 2;
   CHECK(convert(options, &so, &s) &&
            s->xfb_info->outputs[0].component_offset == 2 &&
            s->xfb_info->outputs[0].component_mask == 0xc,
         "the zw half of a vec4 rejected or misplaced");
   ralloc_free(s);
   so.output[0].start_component = 0;
   CHECK(!convert(options, &so, &s),
         "the xy of a zw-only output accepted");
   ralloc_free(s);

   /* 两条流写同一个输出放行，同一流写两次拒绝 */
   memset(&so, 0, sizeof(so));
   so.num_outputs = 2;
   so.output[0].register_index = 0;
   so.output[0].num_components = 4;
   so.output[1].register_index = 0;
   so.output[1].num_components = 4;
   so.output[1].output_buffer = 1;
   so.output[1].stream = 1;
   so.stride[0] = 4;
   so.stride[1] = 4;
   CHECK(convert(options, &so, &s) &&
            s->xfb_info->buffer_to_stream[1] == 1 &&
            s->xfb_info->streams_written == 0x3,
         "two streams writing the same output rejected");
   ralloc_free(s);
   so.output[1].stream = 0;
   CHECK(!convert(options, &so, &s),
         "the same output streamed twice in one stream accepted");
   ralloc_free(s);

   /* 探针 tess_domain_so：寄存器 1～4 的单分量输出、0 号槽、步长 4 dword */
   memset(&so, 0, sizeof(so));
   so.num_outputs = DOMAIN_VARYING_COUNT;
   for (unsigned i = 0; i < DOMAIN_VARYING_COUNT; i++) {
      so.output[i].register_index = 3 + i;
      so.output[i].num_components = 1;
      so.output[i].dst_offset = i;
   }
   so.stride[0] = DOMAIN_VARYING_COUNT;
   CHECK(convert(options, &so, &s) &&
            s->xfb_info->output_count == DOMAIN_VARYING_COUNT &&
            s->xfb_info->buffers[0].stride == 16 &&
            s->xfb_info->outputs[3].offset == 12,
         "the tess_domain_so declaration did not convert as on the board");
   ralloc_free(s);

   printf("pan_gs_tess_so_test: stream output declarations: 2048-byte stride,"
          " scalar, zw-only, two-stream and probe shapes checked\n");
}

/* 拒绝时记的条目号是出问题的那一条（日志里的 entry）。前面的条目都合法，出问题的
 * 条目号不为 0，才能区分"记了这一条"与"记了下一条"；步长那条拒绝记缓冲槽。 */
static void
check_xfb_decl_reject_entry(const nir_shader_compiler_options *options)
{
   struct pipe_stream_output_info so;
   struct panfrost_xfb_decl_reject rej;
   nir_shader *s;

   /* 条目 1 的寄存器不是输出 */
   memset(&so, 0, sizeof(so));
   so.num_outputs = 3;
   so.output[0].register_index = 0;
   so.output[0].num_components = 4;
   so.output[1].register_index = 9;
   so.output[1].num_components = 1;
   so.output[1].dst_offset = 4;
   so.output[2].register_index = 1;
   so.output[2].num_components = 1;
   so.output[2].dst_offset = 5;
   so.stride[0] = 6;
   s = build_decl_shader(options);
   memset(&rej, 0, sizeof(rej));
   CHECK(!panfrost_xfb_decl_convert(s, &so, &rej) &&
            !s->xfb_info && rej.entry == 1 &&
            !strcmp(rej.field, "register_index") && rej.value == 9,
         "unknown register: entry %u field %s value %u, want entry 1 "
         "register_index 9",
         rej.entry, rej.field ? rej.field : "(null)", rej.value);
   ralloc_free(s);

   /* 条目 2 在同一流里再写条目 0 已写的分量 */
   so.output[1].register_index = 1;
   so.output[2].register_index = 0;
   so.output[2].num_components = 1;
   s = build_decl_shader(options);
   memset(&rej, 0, sizeof(rej));
   CHECK(!panfrost_xfb_decl_convert(s, &so, &rej) &&
            rej.entry == 2 && !strcmp(rej.field, "varying slot") &&
            rej.value == VARYING_SLOT_POS,
         "duplicate component: entry %u field %s value %u, want entry 2 "
         "varying slot %u",
         rej.entry, rej.field ? rej.field : "(null)", rej.value,
         (unsigned)VARYING_SLOT_POS);
   ralloc_free(s);

   /* 条目 1 写 2 号缓冲，那个缓冲的步长超过上限：记缓冲槽 2 */
   memset(&so, 0, sizeof(so));
   so.num_outputs = 2;
   so.output[0].register_index = 0;
   so.output[0].num_components = 4;
   so.output[1].register_index = 1;
   so.output[1].num_components = 1;
   so.output[1].output_buffer = 2;
   so.stride[0] = 4;
   so.stride[2] = PANFROST_XFB_MAX_STRIDE_DWORDS + 1;
   s = build_decl_shader(options);
   memset(&rej, 0, sizeof(rej));
   CHECK(!panfrost_xfb_decl_convert(s, &so, &rej) &&
            rej.entry == 2 && !strcmp(rej.field, "stride") &&
            rej.value == PANFROST_XFB_MAX_STRIDE_DWORDS + 1,
         "stride above the limit: entry %u field %s value %u, want buffer 2",
         rej.entry, rej.field ? rej.field : "(null)", rej.value);
   ralloc_free(s);

   printf("pan_gs_tess_so_test: rejected declarations report the offending "
          "entry\n");
}

int
main(void)
{
   /* 单测不建屏，GLSL 类型缓存要自己起（panfrost 的屏在 pan_screen.c 里做同一件事） */
   glsl_type_singleton_init_or_ref();

   const nir_shader_compiler_options *options =
      pan_get_nir_shader_compiler_options(TEST_ARCH);

   CHECK(options != NULL, "panfrost returned no compiler options");
   if (!options)
      return 1;

   check_primitive_id(options);
   check_no_position(options);
   check_layer_viewport(options);

   /* 细分输出的三种图元（点模式的输出拓扑给点、等值线域给线、三角与四边形域给
    * 三角形）：各一份直通程序 */
   run_case(options, MESA_PRIM_POINTS);
   run_case(options, MESA_PRIM_LINES);
   run_case(options, MESA_PRIM_TRIANGLES);

   /* 探针那份声明之外的两种形状：条目数 0 与移到 1 号槽 */
   check_decl_shapes(options);
   check_xfb_decl(options);
   check_xfb_decl_reject_entry(options);

   if (failures) {
      fprintf(stderr, "pan_gs_tess_so_test: %d check(s) failed\n", failures);
      return 1;
   }

   return 0;
}
