/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 网格着色器主段降低的离线编译单测。
 *
 * 输入是 GLSL 编好的 SPIR-V（mesh_shaders/ 下的 .mesh，命令写在文件头），经
 * spirv_to_nir 与驱动同序的预处理（panvk_preprocess_nir、panvk_lower_nir_io 的
 * 那几步）之后交给 panvk_nir_lower_mesh_main，最后按 v10 编一遍。断言八件事：
 *   1. 四份着色器的布局（槽次序、步长、三段偏移、槽大小、一批的组数）与
 *      panvk_mesh_layout_test.c 里用例 A、C、D、F 的期望逐项相同（两处都按
 *      panvk_mesh_layout.h 的算式推出）；
 *   2. 每份降低后 info.stage 是计算、工作组大小取应用网格的，网格的输出指令一条
 *      不剩，gl_Position 槽的分量类型是 float32；
 *   3. 每条输出写的槽内常量偏移落在布局的槽上；程序开头在首条工作组屏障之前把
 *      [0, max_primitives) 的剔除字各清零一次，应用写剔除位时另有一条它自己的
 *      写；16 位变体的槽在布局里记为 16 位，写进内存的值是 32 位；
 *   4. 工作组号还原的除法与取余的除数取自控制块（运行时的全局读），首尾各加一条
 *      工作组屏障，应用的屏障改成含全局内存的模式；本次绘制与当前批的参数都从控制
 *      块读，sysval 只剩 heap 描述单元一项；
 *   5. 末尾在槽头之后有一次顶点数数组的写，算式里的每图元顶点数就是布局的；对
 *      rast_vertices 有一条 32 位原子加，两条查询地址各有一条 64 位原子加；
 *   6. 声明 300 个输出顶点时降低返回假、原因串含 max_vertices，各份都能按 v10 编
 *      出非空二进制。
 *   7. 用例 H（vkgeom 的 mesh-grid，开发板按 (4,2,3) 派发）：把派发组号与本地调用
 *      号代成常数后折叠，逐组核对三维组号、gl_NumWorkGroups、输出槽地址与末尾的
 *      顶点数数组与 rast_vertices 的计数。
 *   8. 用例 I（mesh_payload.mesh）：带任务段的那一份有一条 nir_loop（在任务记录的
 *      累计组数上二分查找命中记录），两个上下界的初值是 0 与任务记录条数减 1，命中
 *      第 2 条记录时读前一条累计值的地址落在第 1 条记录之内；读 payload 的指令不剩，
 *      能按 v10 编出来；gl_DrawID 与 gl_ViewIndex 的读都换掉，换成控制块 draw_id、
 *      view_index 偏移处的全局读。
 *   9. 光栅段按压缩后的顶点号取组与图元：本批各组的顶点数数组上有一条二分查找的
 *      循环，槽区起点、顶点数数组起点与本批组数从控制块读，除法只剩每图元顶点数 k；
 *      两个上下界的初值是 0 与组数减 1；组数为 1 时查找不执行，组数为 2 与 3 时逐轮
 *      折叠查找循环，整段折成常数之后按每组图元数与累计值的算式核对取到的组的槽内
 *      位置。
 *
 * 期望值按 panvk_mesh_layout.h 与 panvk_mesh_plan.h 的算式以及 Vulkan 的
 * maxMeshWorkGroupCount / maxMeshWorkGroupTotalCount 上限推出：输出槽布局按槽头、
 * 顶点区、图元区与 64 字节取整算；分批按 heap 的 4096 字节控制区、顶点数数组与槽
 * 大小算；顶点号拆分按累计值查第一条大于它的组、本地号再除以每图元顶点数；任务
 * 记录的归属按累计组数查第一条大于它的记录。不取自仓库外的表，也不另运行脚本。
 */
// 文档：VK-GTS-MESH

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "compiler/spirv/nir_spirv.h"
#include "panfrost/compiler/pan_compiler.h"
#include "util/u_dynarray.h"

#include "panvk_clip_cull.h"
#include "panvk_mesh_layout.h"
#include "panvk_mesh_plan.h"
#include "panvk_nir_lower_mesh.h"
#include "panvk_nir_mesh_rast.h"

#include "mesh_shaders/mesh_grid_spv.h"
#include "mesh_shaders/mesh_lines_prim_spv.h"
#include "mesh_shaders/mesh_payload_spv.h"
#include "mesh_shaders/mesh_points_spv.h"
#include "mesh_shaders/mesh_tri_f16_spv.h"
#include "mesh_shaders/mesh_tri_spv.h"
#include "mesh_shaders/mesh_wg128_spv.h"
#include "mesh_shaders/vkgeom_mesh2_payload_mesh_spv.h"

/* 本开发板的 GPU_ID（arch 10、PROD 0x6、VER 0x700），编 v10 的架构分支与型号表都用
 * 它。 */
#define BOARD_GPU_ID 0xa8670005u
#define GPU_ARCH     10u

/* 单测给 sysval 的常数：heap 描述符单元的地址。本次绘制与当前批的参数都从 heap
 * 起点的控制块读，不经过 sysval（第 6 节另给控制块的取值）。 */
#define TEST_HEAP_CELL 0x100000ull

/* sysval 回调被问到的次数与最后一次问的项：降低只许取 heap 描述单元一项。 */
static unsigned sysval_calls;
static enum panvk_mesh_sysval sysval_last;

/* 一份网格着色器的期望布局，按 panvk_mesh_layout.h 的算式推出。 */
struct mesh_case {
   const char *name;
   const uint32_t *spv;
   unsigned words;

   uint32_t max_vertices, max_primitives, prim_verts;

   const uint8_t *vtx_order;
   unsigned vtx_order_count;
   const uint8_t *prim_order;
   unsigned prim_order_count;

   uint32_t vtx_stride_B, prim_stride_B, vtx_off_B, prim_off_B, slot_B;

   /* 每个工作组的调用数（local_size 之积）。 */
   uint32_t workgroup_size;

   /* 写 location 0 的每顶点槽是不是 16 位（mesh_tri 的 F16 变体）。 */
   bool vtx_var0_is_16bit;

   /* 着色器里有一条带输出内存模式的 barrier()。 */
   bool app_barrier;

   /* 写 gl_CullPrimitiveEXT。本测试的着色器都不写。 */
   bool writes_cull;

   /* 着色器读 gl_WorkGroupID 或 gl_NumWorkGroups：只有这类用例的主段才会留下组号还原
    * 的算式，从而读控制块的 grid 与 mesh_first。 */
   bool reads_workgroup_id;
};

static const uint8_t a_vtx_order[] = {VARYING_SLOT_POS, VARYING_SLOT_VAR0};
static const uint8_t c_vtx_order[] = {VARYING_SLOT_POS};
/* 每图元槽按槽号排：PRIMITIVE_ID、LAYER、VAR1。 */
static const uint8_t c_prim_order[] = {
   VARYING_SLOT_PRIMITIVE_ID, VARYING_SLOT_LAYER, VARYING_SLOT_VAR1,
};
/* 输入按 VAR0、PSIZ、POS 写，槽按槽号排成 POS、PSIZ、VAR0。 */
static const uint8_t d_vtx_order[] = {
   VARYING_SLOT_POS, VARYING_SLOT_PSIZ, VARYING_SLOT_VAR0,
};
static const uint8_t f_vtx_order[] = {VARYING_SLOT_POS, VARYING_SLOT_VAR0};
static const uint8_t f_prim_order[] = {VARYING_SLOT_VAR2};

static const struct mesh_case mesh_cases[] = {
   {"A tri-basic", mesh_tri_spv, MESH_TRI_SPV_WORDS, 4, 2, 3, a_vtx_order, 2,
    NULL, 0, 32, 16, 16, 144, 192, 4, false, false, false, false},
   {"A tri-basic f16", mesh_tri_f16_spv, MESH_TRI_F16_SPV_WORDS, 4, 2, 3,
    a_vtx_order, 2, NULL, 0, 32, 16, 16, 144, 192, 4, true, false, false, false},
   {"C line-perprim", mesh_lines_prim_spv, MESH_LINES_PRIM_SPV_WORDS, 8, 4, 2,
    c_vtx_order, 1, c_prim_order, 3, 16, 64, 16, 144, 448, 8, false, false,
    false, false},
   {"D point-psiz", mesh_points_spv, MESH_POINTS_SPV_WORDS, 16, 16, 1,
    d_vtx_order, 3, NULL, 0, 48, 16, 16, 784, 1088, 16, false, false, false,
    false},
   {"F wg128", mesh_wg128_spv, MESH_WG128_SPV_WORDS, 128, 64, 3, f_vtx_order, 2,
    f_prim_order, 1, 32, 32, 16, 4112, 6208, 128, false, true, false, true},
   /* vkgeom 的 mesh-grid：布局与 A 相同（位置与 location 0 两个每顶点槽）。 */
   {"H grid-ids", mesh_grid_spv, MESH_GRID_SPV_WORDS, 4, 2, 3, a_vtx_order, 2,
    NULL, 0, 32, 16, 16, 144, 192, 4, false, false, false, true},
};

static int failures;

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

static int
glsl_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 与 vk_nir.c 同序：内联、去私有变量初值、去掉非入口函数。 */
static void
vk_nir_cleanup_for_test(nir_shader *nir)
{
   nir_lower_variable_initializers(nir, nir_var_function_temp);
   nir_lower_returns(nir);
   nir_inline_functions(nir);
   nir_opt_copy_prop(nir);
   nir_opt_constant_folding(nir);
   nir_opt_deref(nir);
   nir_remove_non_entrypoints(nir);
   nir_lower_variable_initializers(nir, ~0);
   nir_split_var_copies(nir);
   nir_split_per_member_structs(nir);
   nir_remove_dead_variables(nir,
                             nir_var_shader_in | nir_var_shader_out |
                                nir_var_system_value,
                             NULL);
}

/* 共享内存变量的元素大小与对齐，取自 panvk_vX_shader.c 的 shared_type_info：每个
 * 元素是标量或向量，3 个分量的按 4 个算对齐。 */
static void
shared_type_size(const struct glsl_type *type, unsigned *size, unsigned *align)
{
   assert(glsl_type_is_vector_or_scalar(type));

   const uint32_t comp_size =
      glsl_type_is_boolean(type) ? 4 : glsl_get_bit_size(type) / 8;
   const unsigned length = glsl_get_vector_elements(type);

   *size = comp_size * length;
   *align = comp_size * (length == 3 ? 4 : length);
}

/* 一份网格着色器按驱动同序的前处理。
 *
 * panvk_preprocess_nir 是每个架构文件里的静态函数，它另有一段要设备的描述符降低；
 * 这里照它的次序做能离线做的那几步：输出先换成临时变量与退出前一次的拷贝、系统值
 * 降成 intrinsic、panfrost 的预处理；再加上 panvk_lower_nir_io 的变量拷贝与间接
 * 下标降低、I/O 降低，最后收集一次信息（输出的掩码就是 lowering 读的那两个）。
 *
 * 网格的输出不重排 location：布局的槽号就是 gl_varying_slot 的号（索引 27、剔除位
 * 28），与光栅段、命令录制一致。 */
static nir_shader *
mesh_shader_for_test(const uint32_t *spv, unsigned words, const char *name)
{
   struct spirv_to_nir_options opts = {
      .environment = NIR_SPIRV_VULKAN,
   };

   nir_shader *nir = spirv_to_nir(spv, words, NULL, 0, MESA_SHADER_MESH, "main",
                                  &opts,
                                  pan_get_nir_shader_compiler_options(GPU_ARCH));
   CHECK(nir != NULL, "%s: spirv_to_nir returned NULL", name);
   if (nir == NULL)
      return NULL;

   vk_nir_cleanup_for_test(nir);

   nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                   nir_var_shader_out);
   nir_lower_system_values(nir);

   /* 与 panvk_preprocess_nir 同一组选项：有基础工作组号；四边形导数分组的重排只
    * 对 DERIVATIVE_GROUP_QUADS 的着色器生效。 */
   const nir_lower_compute_system_values_options sysval_opts = {
      .has_base_workgroup_id = true,
      .shuffle_local_ids_for_quad_derivatives = true,
   };
   nir_lower_compute_system_values(nir, &sysval_opts);
   pan_preprocess_nir(nir, BOARD_GPU_ID);

   /* panvk_lower_nir 对使用工作组内存的阶段做的两步：共享变量降成显式类型与 32 位
    * 偏移地址。网格的共享数组（用例 F）要过这两步才能编。任务 payload 不在这里
    * 降：驱动的 panvk_lower_nir 也不降它，网格段读 payload 的那一份（用例 I）交给
    * 主段降低时仍是变量访问（load_deref），由主段降低自己显式化。 */
   nir_lower_vars_to_explicit_types(nir, nir_var_mem_shared, shared_type_size);
   nir_lower_explicit_io(nir, nir_var_mem_shared,
                         nir_address_format_32bit_offset);

   /* 驱动的网格一支在 I/O 降低之前先降裁剪与剔除距离。 */
   (void)panvk_nir_lower_clip_cull_distance_to_vec4s(nir);

   nir_lower_var_copies(nir);
   nir_lower_indirect_derefs_to_if_else_trees(
      nir, nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
   nir_lower_io(nir, nir_var_shader_in | nir_var_shader_out, glsl_type_size,
                nir_lower_io_use_interpolated_input_intrinsics);
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   return nir;
}

/* sysval 回调：全部给常数。驱动按图形 sysval 取值，取值不影响降低的形状。
 *
 * 降低只许取 heap 描述单元一项：本次绘制与当前批的参数都在控制块里。问到的项与次数
 * 由用例核对，多于一项说明 sysval 收窄没有做到。 */
static nir_def *
test_sysval_load(nir_builder *b, enum panvk_mesh_sysval sysval, unsigned bit_size,
                 UNUSED void *data)
{
   sysval_calls++;
   sysval_last = sysval;

   switch (sysval) {
   case PANVK_MESH_SYSVAL_HEAP_CELL:
      return nir_imm_intN_t(b, TEST_HEAP_CELL, bit_size);
   }

   UNREACHABLE("unknown mesh sysval");
   return NULL;
}

static const struct panvk_mesh_sysval_loader test_loader = {
   .load = test_sysval_load,
};

/* 降一份用例；返回布局，*nir_out 是降低之后的 NIR。本测试的这几份都是不带任务段的
 * 编法。 */
static struct panvk_mesh_layout
lower_case(const struct mesh_case *c, nir_shader **nir_out)
{
   struct panvk_mesh_layout layout = {0};
   const char *reason = NULL;

   *nir_out = NULL;

   nir_shader *nir = mesh_shader_for_test(c->spv, c->words, c->name);
   if (nir == NULL)
      return layout;

   sysval_calls = 0;
   CHECK(panvk_nir_lower_mesh_main(nir, &test_loader, false, &layout, &reason),
         "%s: the main lowering refused the shader (%s)", c->name,
         reason ? reason : "no reason");
   CHECK(sysval_calls == 1 && sysval_last == PANVK_MESH_SYSVAL_HEAP_CELL,
         "%s: the lowering read %u sysvals, the last one %d; want the heap cell "
         "only",
         c->name, sysval_calls, (int)sysval_last);

   *nir_out = nir;
   return layout;
}

static void
check_slots(const struct panvk_mesh_layout *layout, const uint8_t *want,
            unsigned want_count, bool vtx, const char *name)
{
   const unsigned count =
      vtx ? layout->vtx_slot_count : layout->prim_slot_count;

   CHECK(count == want_count, "%s: %s slot count %u, want %u", name,
         vtx ? "vertex" : "primitive", count, want_count);

   for (unsigned i = 0; i < want_count && i < count; i++) {
      const unsigned got = vtx ? layout->vtx_slots[i] : layout->prim_slots[i];

      CHECK(got == want[i], "%s: %s slot %u is %u, want %u", name,
            vtx ? "vertex" : "primitive", i, got, want[i]);
   }
}

/* 布局的每一项按 panvk_mesh_layout.h 的算式推出并与用例的期望相同。 */
static void
check_layout(const struct mesh_case *c, const struct panvk_mesh_layout *layout)
{
   CHECK(layout->max_vertices == c->max_vertices &&
            layout->max_primitives == c->max_primitives &&
            layout->prim_verts == c->prim_verts,
         "%s: limits %u/%u/%u, want %u/%u/%u", c->name, layout->max_vertices,
         layout->max_primitives, layout->prim_verts, c->max_vertices,
         c->max_primitives, c->prim_verts);

   check_slots(layout, c->vtx_order, c->vtx_order_count, true, c->name);
   check_slots(layout, c->prim_order, c->prim_order_count, false, c->name);

   CHECK(layout->vtx_stride_B == c->vtx_stride_B,
         "%s: vertex stride %u, want %u", c->name, layout->vtx_stride_B,
         c->vtx_stride_B);
   CHECK(layout->prim_stride_B == c->prim_stride_B,
         "%s: primitive stride %u, want %u", c->name, layout->prim_stride_B,
         c->prim_stride_B);
   CHECK(layout->vtx_off_B == c->vtx_off_B, "%s: vertex offset %u, want %u",
         c->name, layout->vtx_off_B, c->vtx_off_B);
   CHECK(layout->prim_off_B == c->prim_off_B,
         "%s: primitive offset %u, want %u", c->name, layout->prim_off_B,
         c->prim_off_B);
   CHECK(layout->slot_B == c->slot_B, "%s: slot size %u, want %u", c->name,
         layout->slot_B, c->slot_B);

   /* gl_Position 是 32 位浮点。 */
   const int pos = panvk_mesh_vtx_slot_index(layout, VARYING_SLOT_POS);

   CHECK(pos >= 0 && layout->vtx_types[pos] == nir_type_float32,
         "%s: gl_Position slot %d has type %d, want float32", c->name, pos,
         pos >= 0 ? (int)layout->vtx_types[pos] : -1);

   /* location 0 的槽是不是 16 位，类型是不是 f16 或 f32。只有写了这个槽的用例才查。 */
   bool wants_var0 = false;

   for (unsigned i = 0; i < c->vtx_order_count; i++) {
      if (c->vtx_order[i] == VARYING_SLOT_VAR0)
         wants_var0 = true;
   }

   const int var0 = panvk_mesh_vtx_slot_index(layout, VARYING_SLOT_VAR0);

   CHECK(var0 >= 0 || !wants_var0, "%s: no location 0 vertex slot", c->name);
   CHECK(wants_var0 || var0 < 0,
         "%s: location 0 is written but not in the expected slots", c->name);
   if (var0 >= 0) {
      const bool is16 = (layout->vtx_io16_mask & (1u << var0)) != 0;

      CHECK(is16 == c->vtx_var0_is_16bit,
            "%s: location 0 is 16-bit %d, want %d", c->name, is16,
            c->vtx_var0_is_16bit);
      CHECK(layout->vtx_types[var0] ==
               (c->vtx_var0_is_16bit ? nir_type_float16 : nir_type_float32),
            "%s: location 0 has type %d", c->name,
            (int)layout->vtx_types[var0]);
   }
}

static unsigned
count_intrinsics(nir_shader *s, nir_intrinsic_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }

   return n;
}

/* 执行作用域是工作组的 barrier() 条数。 */
static unsigned
count_workgroup_barriers(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_barrier &&
                nir_intrinsic_execution_scope(intr) >= SCOPE_WORKGROUP)
               n++;
         }
      }
   }

   return n;
}

/* 仍以"输出内存"为内存模式的 barrier() 条数：降低之前应用的那一条是 1，降低之后
 * 是 0。 */
static unsigned
count_output_barriers(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic == nir_intrinsic_barrier &&
                (nir_intrinsic_memory_modes(intr) & nir_var_shader_out))
               n++;
         }
      }
   }

   return n;
}

/* 一条全局写的槽内常量偏移、写的值的位宽与分量数、写掩码、写的值是不是常量 0，
 * 以及它是否落在首条工作组屏障之前。
 *
 * 写的地址形如 heap 起点 + 槽区起点 + 组号 × 槽大小 [+ 下标 × 步长] + 常量偏移；
 * 常量偏移在最外层 iadd 的立即数里。槽头那条写没有槽内偏移，常量偏移是 0；顶点数
 * 数组的写地址里没有立即数，常量偏移也是 0。 */
struct store_info {
   uint32_t const_off;
   unsigned bit_size;
   unsigned comps;
   unsigned write_mask;
   bool constant_zero;
   bool before_first_barrier;

   /* 写进去的值，核对方程式里的常数用。 */
   nir_def *value;
};

/* 比最大的用例多一倍：F 有 128 个顶点 × 2 个每顶点槽、64 个图元 × (索引 + 1 个
 * 每图元槽) 与槽头，再加 64 条剔除位清零，共 449 条。 */
#define MAX_STORES 1024

struct store_list {
   struct store_info stores[MAX_STORES];
   unsigned count;
};

static bool
store_const_offset(nir_intrinsic_instr *store, uint32_t *const_off_out)
{
   nir_def *addr = store->src[1].ssa;
   nir_alu_instr *add = nir_def_as_alu_or_null(addr);

   if (add == NULL || add->op != nir_op_iadd || add->def.num_components != 1)
      return false;

   nir_def *low = NULL;

   for (unsigned i = 0; i < 2; i++) {
      nir_alu_instr *alu = nir_def_as_alu_or_null(add->src[i].src.ssa);

      if (alu != NULL && (alu->op == nir_op_u2u64 || alu->op == nir_op_i2i64)) {
         low = alu->src[0].src.ssa;
         break;
      }
   }

   if (low == NULL)
      return false;

   nir_alu_instr *low_add = nir_def_as_alu_or_null(low);

   if (low_add == NULL || low_add->op != nir_op_iadd ||
       low_add->def.num_components != 1 ||
       !nir_src_is_const(low_add->src[1].src)) {
      /* 槽头那条写没有槽内偏移：组号 × 槽大小就是地址，常量偏移是 0。 */
      *const_off_out = 0;
      return true;
   }

   *const_off_out = nir_src_as_uint(low_add->src[1].src);
   return true;
}

/* 按源码次序收集全局写；走过一条执行作用域为工作组或更广的屏障之后，其后的写
 * 记为不在首条屏障之前。 */
static void
collect_stores(nir_shader *s, struct store_list *out)
{
   out->count = 0;
   unsigned barriers = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_barrier &&
                nir_intrinsic_execution_scope(intr) >= SCOPE_WORKGROUP) {
               barriers++;
               continue;
            }

            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            uint32_t off = 0;

            if (!store_const_offset(intr, &off)) {
               CHECK(false, "a global store has no constant slot offset");
               continue;
            }

            if (out->count < MAX_STORES) {
               out->stores[out->count].const_off = off;
               out->stores[out->count].bit_size = nir_src_bit_size(intr->src[0]);
               out->stores[out->count].comps = nir_src_num_components(intr->src[0]);
               out->stores[out->count].write_mask =
                  nir_intrinsic_write_mask(intr);
               /* 剔除字的清零是标量写；向量写的值不算"常量 0"。 */
               out->stores[out->count].constant_zero =
                  nir_src_is_const(intr->src[0]) &&
                  nir_src_num_components(intr->src[0]) == 1 &&
                  nir_src_as_uint(intr->src[0]) == 0;
               out->stores[out->count].before_first_barrier = barriers == 0;
               out->stores[out->count].value = intr->src[0].ssa;
            }
            out->count++;
         }
      }
   }
}

static bool
store_list_has(const struct store_list *list, uint32_t off)
{
   for (unsigned i = 0; i < list->count && i < MAX_STORES; i++) {
      if (list->stores[i].const_off == off)
         return true;
   }

   return false;
}

static bool
store_list_has_bit_size(const struct store_list *list, uint32_t off,
                        unsigned bit_size)
{
   for (unsigned i = 0; i < list->count && i < MAX_STORES; i++) {
      if (list->stores[i].const_off == off &&
          list->stores[i].bit_size == bit_size)
         return true;
   }

   return false;
}

/* 剔除字：程序开头在首条工作组屏障之前，把 [0, max_primitives) 的剔除字各清零
 * 一次。heap 每条 GPU 队列一块且不复位，应用没写 gl_CullPrimitiveEXT 时该位按规范
 * 为 false，光栅段无条件读这一字；不清零会读到上一次绘制留下的 1。写剔除位的
 * 着色器另有一条它自己的写，落在清零之后。 */
static void
check_cull_zeroing(const struct mesh_case *c,
                   const struct panvk_mesh_layout *layout,
                   const struct store_list *stores)
{
   unsigned app_cull = 0;

   for (unsigned i = 0; i < stores->count && i < MAX_STORES; i++) {
      const struct store_info *store = &stores->stores[i];
      bool is_cull = false;

      for (unsigned p = 0; p < layout->max_primitives; p++) {
         if (store->const_off == panvk_mesh_prim_cull_offset(layout, p)) {
            is_cull = true;
            break;
         }
      }

      if (is_cull && (!store->before_first_barrier || !store->constant_zero))
         app_cull++;
   }

   for (unsigned p = 0; p < layout->max_primitives; p++) {
      const uint32_t off = panvk_mesh_prim_cull_offset(layout, p);
      bool zeroed = false;

      for (unsigned i = 0; i < stores->count && i < MAX_STORES; i++) {
         const struct store_info *store = &stores->stores[i];

         if (store->const_off == off && store->before_first_barrier &&
             store->constant_zero) {
            zeroed = true;
            break;
         }
      }

      CHECK(zeroed,
            "%s: primitive %u cull word at offset %u is not zeroed before the "
            "first workgroup barrier", c->name, p, off);
   }

   if (c->writes_cull)
      CHECK(app_cull > 0,
            "%s: the shader writes the cull word but has no store of its own",
            c->name);
   else
      CHECK(app_cull == 0,
            "%s: %u stores of the cull word besides the zeroing", c->name,
            app_cull);
}

/* 每条输出写落在布局的哪个槽：槽头、每个每顶点槽、索引与每个每图元槽都有一条；
 * 剔除字由 check_cull_zeroing 核对。 */
static void
check_store_offsets(const struct mesh_case *c,
                    const struct panvk_mesh_layout *layout,
                    const struct store_list *stores)
{
   CHECK(store_list_has(stores, 0), "%s: no store into the slot header",
         c->name);

   for (unsigned i = 0; i < layout->vtx_slot_count; i++) {
      const uint32_t off = panvk_mesh_vtx_offset(layout, 0, i);

      CHECK(store_list_has(stores, off),
            "%s: no store into the vertex slot %u at offset %u", c->name, i,
            off);
   }

   CHECK(store_list_has(stores, layout->prim_off_B),
         "%s: no store of the primitive indices at offset %u", c->name,
         layout->prim_off_B);

   for (unsigned i = 0; i < layout->prim_slot_count; i++) {
      const uint32_t off = panvk_mesh_prim_offset(layout, 0, i);

      CHECK(store_list_has(stores, off),
            "%s: no store into the primitive slot %u at offset %u", c->name, i,
            off);
   }

   check_cull_zeroing(c, layout, stores);
}

/* 16 位的槽写进内存的是 32 位：写 location 0 的那几条按布局里的 16 位掩码查。 */
static void
check_16bit_stores(const struct mesh_case *c,
                   const struct panvk_mesh_layout *layout,
                   const struct store_list *stores)
{
   if (!c->vtx_var0_is_16bit)
      return;

   const int var0 = panvk_mesh_vtx_slot_index(layout, VARYING_SLOT_VAR0);

   CHECK(var0 >= 0, "%s: no location 0 slot", c->name);
   if (var0 < 0)
      return;

   const uint32_t off = panvk_mesh_vtx_offset(layout, 0, var0);

   CHECK(store_list_has_bit_size(stores, off, 32),
         "%s: the 16-bit slot at offset %u is not stored as 32-bit words",
         c->name, off);
}

/* 顶点数 = 图元数 × 每图元顶点数 里的每图元顶点数。降低之后的形式是 bcsel（顶点数
 * 或图元数为 0 时写 0）套一层 imul（不是 2 的幂）、ishl（2 的幂）；没有乘法时 k 为
 * 1。返回 -1 表示认不出。 */
static int
vcount_prim_verts(nir_def *value)
{
   nir_alu_instr *alu = nir_def_as_alu_or_null(value);

   if (alu == NULL)
      return 1;

   if (alu->op == nir_op_bcsel) {
      for (unsigned i = 1; i < 3; i++) {
         if (!nir_src_is_const(alu->src[i].src))
            return vcount_prim_verts(alu->src[i].src.ssa);
      }

      return -1;
   }

   if ((alu->op == nir_op_imul || alu->op == nir_op_ishl) &&
       nir_src_is_const(alu->src[1].src) &&
       nir_src_num_components(alu->src[1].src) == 1) {
      const unsigned y = nir_src_as_uint(alu->src[1].src);

      return alu->op == nir_op_imul ? (int)y : (int)(1u << y);
   }

   return -1;
}

/* 原子加的地址是 heap 起点加立即数时，*off_out 是那个立即数。两条查询的地址从控制块
 * 读，是 64 位地址本身，不经过 heap 起点。 */
static bool
atomic_field_offset(nir_intrinsic_instr *intr, uint32_t *off_out)
{
   nir_alu_instr *add = nir_def_as_alu_or_null(intr->src[0].ssa);

   if (add == NULL || add->op != nir_op_iadd ||
       add->def.num_components != 1 || !nir_src_is_const(add->src[1].src))
      return false;

   const nir_const_value *v = nir_src_as_const_value(add->src[1].src);

   *off_out = add->src[1].src.ssa->bit_size == 64 ? (uint32_t)v->u64 : v->u32;
   return true;
}

/* 末尾的计数：槽头之后是一次本组顶点数数组的写（图元数 × 每图元顶点数，两个数量
 * 任一为 0 时写 0），再是对 rast_vertices 的 32 位原子加与两条查询地址的 64 位原子
 * 加。三条都在所有调用的写之后（末尾那条屏障之后）。 */
static void
check_tail_counts(const struct mesh_case *c, const struct store_list *stores,
                  nir_shader *s)
{
   unsigned headers = 0, vcount = 0;
   int vcount_k = -1;

   for (unsigned i = 0; i < stores->count && i < MAX_STORES; i++) {
      const struct store_info *store = &stores->stores[i];

      if (store->before_first_barrier)
         continue;

      /* 槽头：组的 16 字节一次写完。 */
      if (store->comps == 4 && store->write_mask == 0xf &&
          store->const_off == 0) {
         headers++;
         continue;
      }

      /* 顶点数数组：一个 32 位字，值从共享内存的两个数量算出来，不是常数；地址里
       * 没有槽内立即数，常量偏移也是 0。 */
      if (store->comps == 1 && store->bit_size == 32 && store->const_off == 0 &&
          !store->constant_zero) {
         vcount++;
         vcount_k = vcount_prim_verts(store->value);
      }
   }

   CHECK(headers == 1, "%s: %u stores of the slot header at the end, want 1",
         c->name, headers);
   CHECK(vcount == 1,
         "%s: %u stores into the vertex count array at the end, want 1", c->name,
         vcount);
   CHECK(vcount_k == (int)c->prim_verts,
         "%s: the vertex count uses %d vertices per primitive, want %u", c->name,
         vcount_k, c->prim_verts);

   unsigned atomics32 = 0, atomics64 = 0;
   bool rast_vertices = false;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_global_atomic)
               continue;

            CHECK(nir_intrinsic_atomic_op(intr) == nir_atomic_op_iadd,
                  "%s: an atomic add uses op %u", c->name,
                  (unsigned)nir_intrinsic_atomic_op(intr));

            if (intr->def.bit_size == 32) {
               uint32_t off = 0;

               atomics32++;
               rast_vertices |=
                  atomic_field_offset(intr, &off) &&
                  off == offsetof(struct panvk_mesh_ctrl, rast_vertices);
            } else if (intr->def.bit_size == 64) {
               atomics64++;
            } else {
               CHECK(false, "%s: an atomic add of %u bits", c->name,
                     intr->def.bit_size);
            }
         }
      }
   }

   CHECK(atomics32 == 1 && rast_vertices,
         "%s: %u 32-bit atomic adds, rast_vertices is %d", c->name, atomics32,
         (int)rast_vertices);
   CHECK(atomics64 == 2,
         "%s: %u 64-bit atomic adds for the two query addresses, want 2", c->name,
         atomics64);
}

/* 降低之后没有网格的输出指令与读输出的指令。 */
static void
check_no_mesh_io(nir_shader *s, const char *name)
{
   CHECK(count_intrinsics(s, nir_intrinsic_store_per_vertex_output) == 0,
         "%s: store_per_vertex_output left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_store_per_primitive_output) == 0,
         "%s: store_per_primitive_output left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_set_vertex_and_primitive_count) == 0,
         "%s: set_vertex_and_primitive_count left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_load_per_vertex_output) == 0,
         "%s: load_per_vertex_output left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_load_per_primitive_output) == 0,
         "%s: load_per_primitive_output left", name);
   CHECK(count_intrinsics(s, nir_intrinsic_load_output) == 0,
         "%s: load_output left", name);
}

/* heap 本体起点：第一条全局读的结果，它的地址是 sysval 给的 heap 描述单元地址。
 * 控制块各字段的读都从它加偏移。 */
static nir_def *
find_heap_base(nir_shader *s, const char *name)
{
   nir_def *heap_base = NULL;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            const nir_const_value *addr;

            if (intr->intrinsic != nir_intrinsic_load_global)
               continue;

            addr = nir_src_as_const_value(intr->src[0]);
            if (addr != NULL && addr->u64 == TEST_HEAP_CELL)
               heap_base = &intr->def;
         }
      }
   }

   CHECK(heap_base != NULL, "%s: no read of the heap descriptor cell", name);
   return heap_base;
}

/* 控制块里偏移 off 的字段有没有被读：读的地址是 heap 起点加 off，分量数与位宽按
 * 字段给。偏移为 0 的字段（grid）地址就是 heap 起点本身。 */
static bool
ctrl_field_read(nir_shader *s, nir_def *heap_base, size_t off,
                unsigned comps)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_load_global ||
                intr->def.bit_size != 32 || intr->def.num_components != comps)
               continue;

            if (off == 0) {
               if (intr->src[0].ssa == heap_base)
                  return true;
               continue;
            }

            nir_alu_instr *add = nir_def_as_alu_or_null(intr->src[0].ssa);

            if (add == NULL || add->op != nir_op_iadd ||
                add->def.num_components != 1 ||
                add->src[0].src.ssa != heap_base ||
                !nir_src_is_const(add->src[1].src))
               continue;

            const nir_const_value *imm = nir_src_as_const_value(add->src[1].src);
            const uint32_t got =
               add->src[1].src.ssa->bit_size == 64 ? (uint32_t)imm->u64 : imm->u32;

            if (got == off)
               return true;
         }
      }
   }

   return false;
}

/* 控制块的读：组号与组数的还原从 heap 起点的控制块读，字段偏移与
 * panvk_mesh_plan.h 的 struct panvk_mesh_ctrl 相同。地址的形式是 heap 起点加字段
 * 偏移；grid 的偏移是 0，地址就是 heap 起点本身。
 *
 * 槽区与顶点数数组的起点总是读：输出写与末尾的计数用。grid 与 mesh_first 只有应用
 * 读 gl_WorkGroupID 或 gl_NumWorkGroups 的着色器才读得到：不读的着色器里组号还原的
 * 算式没有使用者，随这些读一起被 DCE 删掉。 */
static void
check_control_offsets(nir_shader *s, const char *name, bool reads_workgroup_id)
{
   nir_def *heap_base = find_heap_base(s, name);

   if (heap_base == NULL)
      return;

   if (reads_workgroup_id) {
      CHECK(ctrl_field_read(s, heap_base, 0, 3),
            "%s: no read of the control block grid at offset 0", name);
      CHECK(ctrl_field_read(s, heap_base,
                            offsetof(struct panvk_mesh_ctrl, mesh_first), 1),
            "%s: no read of mesh_first at offset %zu", name,
            offsetof(struct panvk_mesh_ctrl, mesh_first));
   }

   CHECK(ctrl_field_read(s, heap_base,
                         offsetof(struct panvk_mesh_ctrl, slots_off), 1),
         "%s: no read of slots_off at offset %zu", name,
         offsetof(struct panvk_mesh_ctrl, slots_off));
   CHECK(ctrl_field_read(s, heap_base,
                         offsetof(struct panvk_mesh_ctrl, vcount_off), 1),
         "%s: no read of vcount_off at offset %zu", name,
         offsetof(struct panvk_mesh_ctrl, vcount_off));
}

/* gl_DrawID 与 gl_ViewIndex 的读：两条 intrinsic 不剩，换成 heap 起点加 draw_id、
 * view_index 偏移的一字读。网格主段以计算作业派发，preload 里没有这两个值。 */
static void
check_draw_view_reads(nir_shader *s, const char *name)
{
   CHECK(count_intrinsics(s, nir_intrinsic_load_draw_id) == 0,
         "%s: %u load_draw_id left after lowering", name,
         count_intrinsics(s, nir_intrinsic_load_draw_id));
   CHECK(count_intrinsics(s, nir_intrinsic_load_view_index) == 0,
         "%s: %u load_view_index left after lowering", name,
         count_intrinsics(s, nir_intrinsic_load_view_index));

   nir_def *heap_base = find_heap_base(s, name);

   if (heap_base == NULL)
      return;

   CHECK(ctrl_field_read(s, heap_base,
                         offsetof(struct panvk_mesh_ctrl, draw_id), 1),
         "%s: no read of draw_id at offset %zu", name,
         offsetof(struct panvk_mesh_ctrl, draw_id));
   CHECK(ctrl_field_read(s, heap_base,
                         offsetof(struct panvk_mesh_ctrl, view_index), 1),
         "%s: no read of view_index at offset %zu", name,
         offsetof(struct panvk_mesh_ctrl, view_index));
}

/* 编译前把驱动取值的剩下几条 sysval 代成常数：基础工作组号 0、工作组大小取应用
 * 网格的。其余的系统值 bifrost 自己取。 */
static bool
substitute_sysvals(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_base_workgroup_id:
      nir_def_replace(&intr->def, nir_imm_zero(b, 3, intr->def.bit_size));
      return true;

   case nir_intrinsic_load_workgroup_size: {
      const nir_shader *s = b->shader;
      nir_def *sizes = nir_vec3(b, nir_imm_int(b, s->info.workgroup_size[0]),
                                nir_imm_int(b, s->info.workgroup_size[1]),
                                nir_imm_int(b, s->info.workgroup_size[2]));

      nir_def_replace(&intr->def, sizes);
      return true;
   }

   default:
      return false;
   }
}

/* 按 v10 编一遍主段，核对编出非空二进制。 */
static void
compile_v10(nir_shader *s, const char *name)
{
   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   nir_shader_intrinsics_pass(s, substitute_sysvals, nir_metadata_control_flow,
                              NULL);
   pan_postprocess_nir(s, BOARD_GPU_ID);

   /* 后处理可能新生成取 sysval 的指令，再代一次 */
   nir_shader_intrinsics_pass(s, substitute_sysvals, nir_metadata_control_flow,
                              NULL);

   pan_shader_compile(s, &inputs, &binary, &info);

   const unsigned size = util_dynarray_num_elements(&binary, uint8_t);

   CHECK(size > 0, "%s: the lowered compute shader compiled to 0 bytes", name);

   util_dynarray_fini(&binary);
}

/* 光栅段的编译要的几条图形 sysval。后处理里的视口变换会新生成取视口的指令，所以
 * 编译前后各代一次（与 panvk_nir_lower_poly_test 编 rast 段的做法相同）。起始顶点与
 * 实例基数都取 0：本测试的绘制不带索引、首个顶点为 0。 */
static bool
substitute_rast_sysvals(nir_builder *b, nir_intrinsic_instr *intr,
                        UNUSED void *data)
{
   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_viewport_scale:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 1.0f, 1.0f, 1.0f));
      return true;

   case nir_intrinsic_load_viewport_offset:
      nir_def_replace(&intr->def, nir_imm_vec3(b, 0.0f, 0.0f, 0.0f));
      return true;

   case nir_intrinsic_load_first_vertex:
      nir_def_replace(&intr->def, nir_imm_int(b, 0));
      return true;

   case nir_intrinsic_load_base_instance:
      nir_def_replace(&intr->def, nir_imm_int(b, 0));
      return true;

   case nir_intrinsic_load_noperspective_varyings_pan:
      /* 后处理里的平直插值降低会取这个掩码；离线编译没有真实取值，给 0。 */
      nir_def_replace(&intr->def, nir_imm_int(b, 0));
      return true;

   default:
      return false;
   }
}

/* 一条 store_output 的关键字段，供核对槽的次序、base 与写掩码用。 */
struct rast_store {
   unsigned location;
   unsigned base;
   unsigned num_slots;
   unsigned write_mask;
   unsigned components;
   unsigned bit_size;
   nir_alu_type src_type;

   /* 写出的值本身：组数为 1 的那一支按它核对读到的槽内字。 */
   nir_src src;
};

static unsigned
collect_rast_stores(nir_shader *s, struct rast_store *out, unsigned max)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_output)
               continue;

            if (n < max) {
               const nir_io_semantics sem = nir_intrinsic_io_semantics(intr);

               out[n] = (struct rast_store){
                  .location = sem.location,
                  .base = nir_intrinsic_base(intr),
                  .num_slots = sem.num_slots,
                  .write_mask = nir_intrinsic_write_mask(intr),
                  .components = nir_src_num_components(intr->src[0]),
                  .bit_size = nir_src_bit_size(intr->src[0]),
                  .src_type = nir_intrinsic_src_type(intr),
                  .src = intr->src[0],
               };
            }
            n++;
         }
      }
   }

   return n;
}

/* 两侧的槽按槽号升序合并，就是光栅段应当写出的 varying 次序，次序号就是 base。 */
static unsigned
rast_slot_order(const struct panvk_mesh_layout *layout, uint8_t *out)
{
   unsigned n = 0, vi = 0, pi = 0;

   while (vi < layout->vtx_slot_count || pi < layout->prim_slot_count) {
      if (pi == layout->prim_slot_count ||
          (vi < layout->vtx_slot_count &&
           layout->vtx_slots[vi] < layout->prim_slots[pi])) {
         out[n++] = layout->vtx_slots[vi];
         vi++;
      } else {
         out[n++] = layout->prim_slots[pi];
         pi++;
      }
   }

   return n;
}

/* 光栅段的每条 store_output 落在布局的一个槽：条数、location 的次序、base 的编号、
 * num_slots、写掩码、源类型与源位宽逐条核对。图元号、层号与视口号只写 .x；原来写
 * 16 位的槽按 16 位写；其余按 4 个分量写。 */
static void
check_rast_outputs(nir_shader *rast, const struct panvk_mesh_layout *layout,
                   const char *name)
{
   uint64_t outputs = 0;
   uint8_t order[2 * PANVK_MESH_MAX_SLOTS];
   const unsigned order_count = rast_slot_order(layout, order);
   struct rast_store stores[2 * PANVK_MESH_MAX_SLOTS];
   const unsigned store_count =
      collect_rast_stores(rast, stores, ARRAY_SIZE(stores));

   for (unsigned i = 0; i < layout->vtx_slot_count; i++)
      outputs |= BITFIELD64_BIT(layout->vtx_slots[i]);

   for (unsigned i = 0; i < layout->prim_slot_count; i++)
      outputs |= BITFIELD64_BIT(layout->prim_slots[i]);

   CHECK(rast->info.outputs_written == outputs,
         "%s: raster outputs_written 0x%016" PRIx64 ", want 0x%016" PRIx64,
         name, rast->info.outputs_written, outputs);

   CHECK(store_count == order_count, "%s: %u store_output for %u slots", name,
         store_count, order_count);

   for (unsigned i = 0; i < order_count && i < store_count; i++) {
      const unsigned location = order[i];
      const struct rast_store store = stores[i];

      CHECK(store.location == location, "%s: store %u is location %u, want %u",
            name, i, store.location, location);
      CHECK(store.base == i, "%s: location %u has base %u, want %u", name,
            location, store.base, i);
      CHECK(store.num_slots == 1, "%s: location %u has %u slots", name,
            location, store.num_slots);

      /* 图元号、层号与视口号是硬件单独取的标量。 */
      if (location == VARYING_SLOT_PRIMITIVE_ID ||
          location == VARYING_SLOT_LAYER ||
          location == VARYING_SLOT_VIEWPORT) {
         CHECK(store.components == 1 && store.write_mask == 0x1 && store.bit_size == 32,
               "%s: scalar location %u is written as %u components, mask 0x%x, "
               "%u bits",
               name, location, store.components, store.write_mask, store.bit_size);
         CHECK(store.src_type == nir_type_uint32,
               "%s: scalar location %u has src_type %d, want uint32", name,
               location, (int)store.src_type);
         continue;
      }

      const int vtx_index = panvk_mesh_vtx_slot_index(layout, location);
      const int prim_index = panvk_mesh_prim_slot_index(layout, location);

      CHECK(vtx_index >= 0 || prim_index >= 0,
            "%s: written location %u is not in the layout", name, location);

      if (location == VARYING_SLOT_PSIZ) {
         CHECK(store.components == 1 && store.write_mask == 0x1,
               "%s: point size is written as %u components, mask 0x%x", name,
               store.components, store.write_mask);
         CHECK(store.src_type == nir_type_float32,
               "%s: point size has src_type %d, want float32", name,
               (int)store.src_type);
         continue;
      }

      const bool is16 = vtx_index >= 0
                           ? (layout->vtx_io16_mask & (1u << vtx_index)) != 0
                           : (layout->prim_io16_mask & (1u << prim_index)) != 0;

      if (is16) {
         const nir_alu_type layout_type =
            vtx_index >= 0 ? layout->vtx_types[vtx_index]
                           : layout->prim_types[prim_index];
         const nir_alu_type want =
            nir_alu_type_get_base_type(layout_type) == nir_type_float
               ? nir_type_float16
               : nir_type_uint16;

         CHECK(store.bit_size == 16 && store.components == 4,
               "%s: 16-bit location %u is written as %u bits, %u components",
               name, location, store.bit_size, store.components);
         CHECK(store.src_type == want,
               "%s: 16-bit location %u has src_type %d, want %d", name,
               location, (int)store.src_type, (int)want);
      } else {
         CHECK(store.bit_size == 32 && store.components == 4,
               "%s: location %u is written as %u bits, %u components", name,
               location, store.bit_size, store.components);
      }
   }
}

/* 顶点号拆分的除数：组由顶点数数组上的二分查找得出，除法只剩本地号的"÷ k"与
 * "mod k"两处，k 是每图元顶点数。第一阶段按"组 × P × k"排顶点号，除法与取余的除数
 * 是 P × k；压缩之后不再有这个常数。k 为 1 时角号直接写 0，没有取余指令。 */
static void
check_decode_constants(nir_shader *rast, const struct mesh_case *c)
{
   nir_opt_constant_folding(rast);

   const uint32_t per_group = c->max_primitives * c->prim_verts;
   const uint32_t prim_verts = c->prim_verts;

   bool udiv_k = false, umod_k = false;
   bool div_per_group = false;
   bool div_other = false;
   uint32_t other_divisor = 0;

   nir_foreach_function_impl(impl, rast) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_alu)
               continue;

            nir_alu_instr *alu = nir_instr_as_alu(instr);

            if (alu->op != nir_op_udiv && alu->op != nir_op_umod)
               continue;

            if (!nir_src_is_const(alu->src[1].src))
               continue;

            const uint32_t divisor = nir_src_as_uint(alu->src[1].src);

            if (divisor == per_group)
               div_per_group = true;

            if (divisor == prim_verts) {
               if (alu->op == nir_op_udiv)
                  udiv_k = true;
               else
                  umod_k = true;
            } else if (divisor != 1) {
               div_other = true;
               other_divisor = divisor;
            }
         }
      }
   }

   CHECK(!div_per_group,
         "%s: the vertex id is still divided by max_primitives × prim_verts "
         "(%u)",
         c->name, per_group);
   CHECK(udiv_k, "%s: no division by the vertices per primitive (%u)", c->name,
         prim_verts);
   CHECK(c->prim_verts > 1 ? umod_k : !umod_k,
         "%s: the corner remainder by %u is %s", c->name, prim_verts,
         c->prim_verts > 1 ? "missing" : "present, k is 1 and it must fold to 0");
   CHECK(!div_other,
         "%s: a division or remainder by %u besides the vertices per primitive",
         c->name, other_divisor);
}

/* 按 v10 编一遍光栅段，核对编出非空二进制。路径与几何着色器的 rast 段相同：
 * 驱动的预处理、后处理（含视口变换与点大小），再交给 pan_shader_compile 做 IDVS
 * 拆分。 */
static void
compile_rast_v10(nir_shader *s, uint32_t view_mask, const char *name)
{
   /* view_mask 与驱动交给编译器的渲染视图掩码相同（多视图时决定位置 FIFO 的格式）。 */
   struct pan_compile_inputs inputs = {
      .gpu_id = BOARD_GPU_ID,
      .gpu_variant = 0,
      .view_mask = view_mask,
   };
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;

   pan_preprocess_nir(s, BOARD_GPU_ID);
   nir_shader_intrinsics_pass(s, substitute_rast_sysvals,
                              nir_metadata_control_flow, NULL);
   pan_postprocess_nir(s, BOARD_GPU_ID);

   /* 后处理会新生成取视口的指令，再代一次 */
   nir_shader_intrinsics_pass(s, substitute_rast_sysvals,
                              nir_metadata_control_flow, NULL);

   pan_shader_compile(s, &inputs, &binary, &info);

   const unsigned size = util_dynarray_num_elements(&binary, uint8_t);

   CHECK(size > 0, "%s: the mesh raster segment compiled to 0 bytes", name);

   util_dynarray_fini(&binary);
}

static unsigned count_loops(nir_shader *s);

/* 光栅段的参数从网格控制块读：槽区起点、顶点数数组起点与本批组数三项。本次绘制的
 * grid、当前批的起始组号与任务记录的字段这一段不用，读到了说明压缩之前的做法还有
 * 残留。 */
static void
check_rast_control(nir_shader *rast, const char *name)
{
   nir_def *heap_base = find_heap_base(rast, name);

   if (heap_base == NULL)
      return;

   CHECK(ctrl_field_read(rast, heap_base,
                         offsetof(struct panvk_mesh_ctrl, slots_off), 1),
         "%s: no read of slots_off at offset %zu", name,
         offsetof(struct panvk_mesh_ctrl, slots_off));
   CHECK(ctrl_field_read(rast, heap_base,
                         offsetof(struct panvk_mesh_ctrl, vcount_off), 1),
         "%s: no read of vcount_off at offset %zu", name,
         offsetof(struct panvk_mesh_ctrl, vcount_off));
   CHECK(ctrl_field_read(rast, heap_base,
                         offsetof(struct panvk_mesh_ctrl, mesh_groups), 1),
         "%s: no read of mesh_groups at offset %zu", name,
         offsetof(struct panvk_mesh_ctrl, mesh_groups));
   CHECK(!ctrl_field_read(rast, heap_base,
                          offsetof(struct panvk_mesh_ctrl, mesh_first), 1),
         "%s: the raster segment reads mesh_first", name);
   CHECK(!ctrl_field_read(rast, heap_base,
                          offsetof(struct panvk_mesh_ctrl, task_groups), 1),
         "%s: the raster segment reads task_groups", name);
}

/* 用主段降低得到的布局生成光栅段，核对并编译。 */
static void
test_rast(const struct mesh_case *c, const struct panvk_mesh_layout *layout)
{
   nir_shader *rast = panvk_nir_build_mesh_rast(
      layout, pan_get_nir_shader_compiler_options(GPU_ARCH), &test_loader, 0,
      "mesh-rast");

   CHECK(rast != NULL, "%s: building the raster segment returned NULL", c->name);
   if (rast == NULL)
      return;

   CHECK(rast->info.stage == MESA_SHADER_VERTEX,
         "%s: the raster segment is stage %s", c->name,
         mesa_shader_stage_name(rast->info.stage));

   check_rast_outputs(rast, layout, c->name);

   /* 顶点号的组由顶点数数组上的二分查找得出，全段只有这一条循环。 */
   const unsigned loops = count_loops(rast);

   CHECK(loops == 1, "%s: the raster segment has %u loops, want the one group "
                     "lookup loop", c->name, loops);

   check_rast_control(rast, c->name);
   check_decode_constants(rast, c);
   compile_rast_v10(rast, 0, c->name);

   ralloc_free(rast);
}

static void
test_case(const struct mesh_case *c)
{
   nir_shader *nir = NULL;
   struct panvk_mesh_layout layout = lower_case(c, &nir);

   if (nir == NULL)
      return;

   check_layout(c, &layout);

   CHECK(nir->info.stage == MESA_SHADER_COMPUTE,
         "%s: the lowered shader is stage %s", c->name,
         mesa_shader_stage_name(nir->info.stage));
   CHECK(nir->info.workgroup_size[0] == c->workgroup_size &&
            nir->info.workgroup_size[1] == 1 &&
            nir->info.workgroup_size[2] == 1,
         "%s: workgroup size %ux%ux%u, want %ux1x1", c->name,
         nir->info.workgroup_size[0], nir->info.workgroup_size[1],
         nir->info.workgroup_size[2], c->workgroup_size);
   CHECK(nir->info.outputs_written == 0,
         "%s: compute outputs_written 0x%016" PRIx64, c->name,
         nir->info.outputs_written);

   check_no_mesh_io(nir, c->name);

   /* 应用的那条屏障已经换成全局内存的模式；首尾各加了一条工作组屏障。 */
   CHECK(count_output_barriers(nir) == 0,
         "%s: %u barriers still use the output memory mode", c->name,
         count_output_barriers(nir));
   CHECK(count_workgroup_barriers(nir) == (c->app_barrier ? 3u : 2u),
         "%s: %u workgroup barriers, want %u", c->name,
         count_workgroup_barriers(nir), c->app_barrier ? 3 : 2);

   struct store_list stores;

   collect_stores(nir, &stores);
   CHECK(stores.count > 0, "%s: no global stores after lowering", c->name);
   check_store_offsets(c, &layout, &stores);
   check_16bit_stores(c, &layout, &stores);
   check_tail_counts(c, &stores, nir);

   check_control_offsets(nir, c->name, c->reads_workgroup_id);

   compile_v10(nir, c->name);

   test_rast(c, &layout);

   ralloc_free(nir);
}

/* ---- DispatchMesh(4,2,3)：多工作组派发的组号、组数与输出槽寻址 ----
 *
 * 输入是 vkgeom 的 mesh-grid 在开发板用的同一份 SPIR-V（mesh_shaders/mesh_grid.mesh），
 * 派发网格取开发板的 (4,2,3)。主段降低之后，把派发组号、本地调用号、heap 描述单
 * 元的 base 与共享内存里的两个数量代成常数，再把控制块的每个字段从一块模拟的内存里
 * 取给全局读，做常数折叠；每条全局写的地址与值都成为常数，按地址把写出的字放进一块
 * 模拟的 heap，逐组核对：
 *   - 应用看到的三维组号：按规范 gl_WorkGroupID 是三维的组号，线性号 x 最快，组
 *     (x,y,z) 画第 x + 4y + 8z 格，颜色 (40+50x, 40+100y, 40+70z)；
 *   - gl_NumWorkGroups 是应用派发的 (4,2,3)：不是时着色器整格写红色；
 *   - 输出槽寻址：批内第 g 组的槽在 heap 起点 + 槽区起点 + g × 槽大小，写不越出本组
 *     的槽；
 *   - 末尾的计数：每组在顶点数数组里写 2 × 3 = 6，rast_vertices 是本批之和。
 * 两种批：从线性组 0 起的一批 24 组（开发板的实际情形），以及从线性组 10 起的一批
 * 14 组（起始组号不为 0 时组号由"起始组号 + 派发组号"还原，槽与顶点数数组仍按派发
 * 组号排）。
 *
 * 期望值按规范与网格着色器的算式算出：线性组号 x 最快，三维组号 x = lin % 4、
 * y = (lin / 4) % 2、z = lin / 8；格左上角为 (8x, 8y)，颜色是
 * (40 + 50x, 40 + 100y, 40 + 70z)；输出槽在 heap 起点 + 槽区起点 + g × 槽大小，
 * 顶点数数组每组写 2 × 3 = 6。这里只保留算出的常数。 */

/* 线性组号 → 三维组号、格的左上角与 8 位颜色。 */
struct grid_group_expect {
   uint8_t x, y, z;
   uint8_t x0, y0;
   uint8_t r, g, b;
};

static const struct grid_group_expect grid_expect[24] = {
   {0, 0, 0, 0, 0, 40, 40, 40},     {1, 0, 0, 8, 0, 90, 40, 40},
   {2, 0, 0, 16, 0, 140, 40, 40},   {3, 0, 0, 24, 0, 190, 40, 40},
   {0, 1, 0, 32, 0, 40, 140, 40},   {1, 1, 0, 40, 0, 90, 140, 40},
   {2, 1, 0, 48, 0, 140, 140, 40},  {3, 1, 0, 56, 0, 190, 140, 40},
   {0, 0, 1, 0, 8, 40, 40, 110},    {1, 0, 1, 8, 8, 90, 40, 110},
   {2, 0, 1, 16, 8, 140, 40, 110},  {3, 0, 1, 24, 8, 190, 40, 110},
   {0, 1, 1, 32, 8, 40, 140, 110},  {1, 1, 1, 40, 8, 90, 140, 110},
   {2, 1, 1, 48, 8, 140, 140, 110}, {3, 1, 1, 56, 8, 190, 140, 110},
   {0, 0, 2, 0, 16, 40, 40, 180},   {1, 0, 2, 8, 16, 90, 40, 180},
   {2, 0, 2, 16, 16, 140, 40, 180}, {3, 0, 2, 24, 16, 190, 40, 180},
   {0, 1, 2, 32, 16, 40, 140, 180}, {1, 1, 2, 40, 16, 90, 140, 180},
   {2, 1, 2, 48, 16, 140, 140, 180}, {3, 1, 2, 56, 16, 190, 140, 180},
};

/* mesh-grid 的布局（与用例 A 相同）。 */
#define GRID_SLOT_B   192u
#define GRID_VTX_OFF  16u
#define GRID_VTX_STR  32u
#define GRID_PRIM_OFF 144u
#define GRID_PRIM_STR 16u
#define GRID_GROUPS   24u

/* 用例 A 的无任务段划分：顶点数数组从 4096 起，槽区从 266240 起（一批的最
 * 大组数是 65535，数组按 64 字节取整）。 */
#define GRID_VCOUNT_OFF 4096u
#define GRID_SLOTS_OFF  266240u
#define GRID_MESH_BATCH 65535u

/* 模拟的 heap 本体起点（descriptor 单元 base 字段读出的值）。 */
#define GRID_HEAP_BASE 0x40000000ull

/* mesh_grid 的 SetMeshOutputsEXT(4, 2)：每个工作组 4 个顶点、2 个三角。 */
#define GRID_OUT_VERTICES 4u
#define GRID_OUT_PRIMITIVES 2u
#define GRID_GROUP_VERTICES (GRID_OUT_PRIMITIVES * 3u)

/* 模拟的 heap：控制块在起点，顶点数数组与各组的槽按 heap 划分排开。 */
#define GRID_HEAP_WORDS ((GRID_SLOTS_OFF + GRID_GROUPS * GRID_SLOT_B) / 4)

/* 命令流在每一批之前写进控制块的内容。 */
static struct panvk_mesh_ctrl grid_ctrl;

/* sysval 回调：与驱动一样只给 heap 描述单元的地址。 */
static nir_def *
grid_sysval_load(nir_builder *b, enum panvk_mesh_sysval sysval,
                 unsigned bit_size, UNUSED void *data)
{
   sysval_calls++;
   sysval_last = sysval;

   switch (sysval) {
   case PANVK_MESH_SYSVAL_HEAP_CELL:
      return nir_imm_intN_t(b, TEST_HEAP_CELL, bit_size);
   }

   UNREACHABLE("unknown mesh sysval");
   return NULL;
}

static const struct panvk_mesh_sysval_loader grid_loader = {
   .load = grid_sysval_load,
};

/* 代成常数的执行环境：派发的组号（一维，批内号）、本地调用号与共享内存里顶点数那
 * 个计数字的偏移（另一个偏移大 4）。 */
struct grid_invocation {
   uint32_t dispatched;
   uint32_t local;
   unsigned count_vtx_base;
};

static void fold_to_constants(nir_shader *s);

/* 一条 64 位地址写的常数取值。 */
static uint64_t
const_address(nir_src src)
{
   const nir_const_value *v = nir_src_as_const_value(src);

   assert(v != NULL);
   return src.ssa->bit_size == 64 ? v->u64 : v->u32;
}

/* 一条共享内存读写的有效字节偏移：地址源 + base。bifrost 后端只取地址源、不读
 * base，降低后的计数字的 base 都是 0，偏移全在地址源里；这里两项相加，地址源不是
 * 常数时返回 UINT32_MAX。intr 是 load_shared 或共享原子（地址在第 0 个源），或
 * store_shared（地址在第 1 个源）。 */
static unsigned
shared_offset(const nir_intrinsic_instr *intr)
{
   const unsigned src = intr->intrinsic == nir_intrinsic_store_shared ? 1 : 0;

   if (!nir_src_is_const(intr->src[src]))
      return UINT32_MAX;

   return (unsigned)nir_src_as_uint(intr->src[src]) + nir_intrinsic_base(intr);
}

static bool
substitute_invocation(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct grid_invocation *inv = data;
   const unsigned bit_size = intr->def.bit_size;

   b->cursor = nir_before_instr(&intr->instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_load_workgroup_id:
      nir_def_replace(&intr->def,
                      nir_imm_uvec3_intN(b, inv->dispatched, 0, 0, bit_size));
      return true;
   case nir_intrinsic_load_local_invocation_id:
      nir_def_replace(&intr->def,
                      nir_imm_uvec3_intN(b, inv->local, 0, 0, bit_size));
      return true;
   case nir_intrinsic_load_local_invocation_index:
      nir_def_replace(&intr->def, nir_imm_intN_t(b, inv->local, bit_size));
      return true;
   case nir_intrinsic_load_shared:
      /* 末尾读的两个数量是应用 SetMeshOutputsEXT 给的值（本例 4 个顶点、2 个
       * 图元）：偏移小的一个是顶点数。 */
      nir_def_replace(&intr->def,
                      nir_imm_intN_t(b,
                                     shared_offset(intr) == inv->count_vtx_base
                                        ? GRID_OUT_VERTICES
                                        : GRID_OUT_PRIMITIVES,
                                     bit_size));
      return true;
   case nir_intrinsic_load_global: {
      /* 已经折叠成常数的地址才代：一条是 heap 描述单元的 base 字段（地址是
       * sysval 给的单元地址），其余是控制块的字段（地址是 heap 起点加字段偏
       * 移）。地址还含未折叠的值时留给下一轮。 */
      const nir_const_value *addr_const = nir_src_as_const_value(intr->src[0]);

      if (addr_const == NULL)
         return false;

      const uint64_t addr = addr_const->u64;
      const unsigned comps = intr->def.num_components;
      const unsigned bytes = intr->def.bit_size / 8;
      const uint8_t *ctrl = (const uint8_t *)&grid_ctrl;
      uint8_t raw[4 * sizeof(uint64_t)] = {0};

      if (addr == TEST_HEAP_CELL + offsetof(struct poly_heap, base)) {
         /* heap 描述单元的 base 字段：模拟的 heap 本体起点。 */
         nir_const_value v =
            nir_const_value_for_raw_uint(GRID_HEAP_BASE, intr->def.bit_size);

         nir_def_replace(&intr->def, nir_build_imm(b, comps, intr->def.bit_size,
                                                   &v));
         return true;
      }

      if (addr < GRID_HEAP_BASE ||
          addr + (uint64_t)comps * bytes >
             GRID_HEAP_BASE + sizeof(grid_ctrl))
         return false;

      memcpy(raw, ctrl + (addr - GRID_HEAP_BASE), (size_t)comps * bytes);

      nir_const_value values[4];

      for (unsigned i = 0; i < comps; i++) {
         uint64_t value = 0;

         memcpy(&value, raw + (size_t)i * bytes, bytes);
         values[i] = nir_const_value_for_raw_uint(value, intr->def.bit_size);
      }

      nir_def_replace(&intr->def,
                      nir_build_imm(b, comps, intr->def.bit_size, values));
      return true;
   }
   default:
      return false;
   }
}

/* 代到不能再代：第一轮把 sysval 与调用号化成常数，heap 描述单元的读随之可代；
 * 之后每一轮把上一轮可求出地址的控制块读代掉并折叠。最多四轮，实际只有两三层。 */
static void
substitute_and_fold(nir_shader *s, const struct grid_invocation *inv)
{
   for (unsigned round = 0; round < 4; round++) {
      nir_shader_intrinsics_pass(s, substitute_sysvals,
                                 nir_metadata_control_flow, NULL);
      nir_shader_intrinsics_pass(s, substitute_invocation, nir_metadata_none,
                                 (void *)inv);
      fold_to_constants(s);
   }
}

static void
fold_to_constants(nir_shader *s)
{
   bool progress;

   do {
      progress = false;
      NIR_PASS(progress, s, nir_opt_copy_prop);
      NIR_PASS(progress, s, nir_opt_constant_folding);
      NIR_PASS(progress, s, nir_opt_algebraic);
      NIR_PASS(progress, s, nir_opt_dead_cf);
      NIR_PASS(progress, s, nir_opt_remove_phis);
      NIR_PASS(progress, s, nir_opt_cse);
      NIR_PASS(progress, s, nir_opt_dce);
   } while (progress);
}

/* 模拟的 heap：控制块、顶点数数组与批内最多 24 组的槽，每个 32 位字记值与是否写
 * 过。 */
struct grid_heap {
   uint32_t words[GRID_HEAP_WORDS];
   bool written[GRID_HEAP_WORDS];
};

/* 执行一个调用：把常数化之后的全局写与原子加放进 heap。返回认不出的写与越出本组
 * 槽的写的条数。 */
static unsigned
run_invocation(const nir_shader *lowered, const struct grid_invocation *inv,
               struct grid_heap *heap, const char *name)
{
   nir_shader *s = nir_shader_clone(NULL, lowered);
   unsigned bad = 0;

   substitute_and_fold(s, inv);

   const uint64_t slot_lo =
      GRID_HEAP_BASE + GRID_SLOTS_OFF + (uint64_t)inv->dispatched * GRID_SLOT_B;
   const uint64_t vcount = GRID_HEAP_BASE + GRID_VCOUNT_OFF +
                           (uint64_t)inv->dispatched * sizeof(uint32_t);

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic == nir_intrinsic_global_atomic) {
               /* 末尾的计数。两条查询的地址在模拟的控制块里是 0，分支已经折掉；
                * 留着的是 rast_vertices 的加，值从共享内存的两个数量算出来，折叠
                * 之后也是常数。 */
               const uint64_t a = const_address(intr->src[0]);
               const uint64_t want =
                  GRID_HEAP_BASE +
                  offsetof(struct panvk_mesh_ctrl, rast_vertices);

               if (a != want || !nir_src_is_const(intr->src[1])) {
                  CHECK(false,
                        "%s: dispatched group %u invocation %u: an atomic add at "
                        "heap offset %" PRIu64 "%s",
                        name, inv->dispatched, inv->local, a - GRID_HEAP_BASE,
                        nir_src_is_const(intr->src[1]) ? ""
                                                       : " has no constant value");
                  bad++;
                  continue;
               }

               const unsigned w = (unsigned)((a - GRID_HEAP_BASE) / 4);

               heap->words[w] += (uint32_t)nir_src_as_uint(intr->src[1]);
               heap->written[w] = true;
               continue;
            }

            if (intr->intrinsic != nir_intrinsic_store_global)
               continue;

            if (!nir_src_is_const(intr->src[1])) {
               CHECK(false,
                     "%s: dispatched group %u invocation %u: a global store has "
                     "no constant address",
                     name, inv->dispatched, inv->local);
               bad++;
               continue;
            }

            const uint64_t addr = const_address(intr->src[1]);
            const unsigned comps = nir_src_num_components(intr->src[0]);
            const unsigned mask = nir_intrinsic_write_mask(intr);

            /* 写进去的值都要折叠成常数：槽头与顶点数数组的值来自共享内存里的两个
             * 数量，那两个数量已经代成应用的 SetMeshOutputsEXT 取值。 */
            if (!nir_src_is_const(intr->src[0])) {
               CHECK(false,
                     "%s: dispatched group %u invocation %u: a global store at "
                     "heap offset %" PRIu64 " has no constant value",
                     name, inv->dispatched, inv->local, addr - GRID_HEAP_BASE);
               bad++;
               continue;
            }

            for (unsigned c = 0; c < comps; c++) {
               if (!(mask & (1u << c)))
                  continue;

               const uint64_t a = addr + 4ull * c;

               /* 槽区之内是本组的输出；槽外只许落在本组那一个顶点数数组的字上。 */
               if (a < slot_lo || a >= slot_lo + GRID_SLOT_B) {
                  if (a != vcount + 4ull * c || c != 0) {
                     CHECK(false,
                           "%s: dispatched group %u invocation %u writes heap "
                           "offset %" PRIu64 ", outside its slot [%" PRIu64
                           ", %" PRIu64 ") and not its count word %" PRIu64,
                           name, inv->dispatched, inv->local,
                           a - GRID_HEAP_BASE, slot_lo - GRID_HEAP_BASE,
                           slot_lo - GRID_HEAP_BASE + GRID_SLOT_B,
                           vcount - GRID_HEAP_BASE);
                     bad++;
                     continue;
                  }
               }

               const unsigned w = (unsigned)((a - GRID_HEAP_BASE) / 4);

               heap->words[w] = (uint32_t)nir_src_comp_as_uint(intr->src[0], c);
               heap->written[w] = true;
            }
         }
      }
   }

   ralloc_free(s);
   return bad;
}

static float
word_as_float(uint32_t w)
{
   float f;

   memcpy(&f, &w, sizeof(f));
   return f;
}

/* 颜色分量按 8 位量化后的值。 */
static int
color_8bit(uint32_t w)
{
   return (int)(word_as_float(w) * 255.0f + 0.5f);
}

/* 共享内存里两个计数字的有效偏移（地址源 + base）：末尾的读只有这两条，偏移小的是
 * 顶点数。 */
static unsigned
count_vtx_base(const nir_shader *s)
{
   unsigned lo = UINT32_MAX, count = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_load_shared)
               continue;

            lo = MIN2(lo, shared_offset(intr));
            count++;
         }
      }
   }

   CHECK(count == 2, "the lowered shader loads %u shared words, want the two "
                     "output counts", count);
   return lo == UINT32_MAX ? 0 : lo;
}

/* 控制块按一批的划分填好：本次绘制的组数、槽区与顶点数数组的起点、当前批的起始
 * 组号与组数。 */
static void
grid_ctrl_init(uint32_t first, uint32_t groups)
{
   const struct panvk_mesh_heap_plan plan = panvk_mesh_heap_plan(GRID_SLOT_B, 0);

   CHECK(plan.vcount_off == GRID_VCOUNT_OFF && plan.slots_off == GRID_SLOTS_OFF &&
            plan.mesh_batch == GRID_MESH_BATCH,
         "the heap plan gives vcount_off %u, slots_off %u, B %u", plan.vcount_off,
         plan.slots_off, plan.mesh_batch);

   memset(&grid_ctrl, 0, sizeof(grid_ctrl));
   grid_ctrl.grid[0] = 4;
   grid_ctrl.grid[1] = 2;
   grid_ctrl.grid[2] = 3;
   grid_ctrl.total = 24;
   grid_ctrl.vcount_off = plan.vcount_off;
   grid_ctrl.slots_off = plan.slots_off;
   grid_ctrl.slot_B = GRID_SLOT_B;
   grid_ctrl.mesh_batch = plan.mesh_batch;
   grid_ctrl.mesh_first = first;
   grid_ctrl.mesh_groups = groups;
}

/* 一批：从线性组 first 起 groups 组。逐组、逐调用执行，再按期望核对 heap。 */
static void
check_grid_batch(uint32_t first, uint32_t groups)
{
   char name[64];

   snprintf(name, sizeof(name), "H grid (4,2,3) batch from %u", first);

   nir_shader *nir = mesh_shader_for_test(mesh_grid_spv, MESH_GRID_SPV_WORDS,
                                          name);
   if (nir == NULL)
      return;

   grid_ctrl_init(first, groups);

   struct panvk_mesh_layout layout = {0};
   const char *reason = NULL;

   CHECK(panvk_nir_lower_mesh_main(nir, &grid_loader, false, &layout, &reason),
         "%s: the main lowering refused the shader (%s)", name,
         reason ? reason : "no reason");
   CHECK(layout.slot_B == GRID_SLOT_B && layout.prim_off_B == GRID_PRIM_OFF &&
            layout.vtx_stride_B == GRID_VTX_STR,
         "%s: layout slot %u, prim_off %u, vtx_stride %u", name, layout.slot_B,
         layout.prim_off_B, layout.vtx_stride_B);
   CHECK(count_intrinsics(nir, nir_intrinsic_load_num_workgroups) == 0,
         "%s: load_num_workgroups left after lowering", name);
   CHECK(count_intrinsics(nir, nir_intrinsic_load_workgroup_id) == 1,
         "%s: %u load_workgroup_id left, want the dispatched one only", name,
         count_intrinsics(nir, nir_intrinsic_load_workgroup_id));

   const unsigned vtx_base = count_vtx_base(nir);

   static struct grid_heap heap;

   memset(&heap, 0, sizeof(heap));

   for (uint32_t g = 0; g < groups; g++) {
      for (uint32_t l = 0; l < 4; l++) {
         const struct grid_invocation inv = {
            .dispatched = g,
            .local = l,
            .count_vtx_base = vtx_base,
         };

         run_invocation(nir, &inv, &heap, name);
      }
   }

   static const uint8_t corner[4][2] = {{0, 0}, {8, 0}, {8, 8}, {0, 8}};

   for (uint32_t g = 0; g < groups; g++) {
      const uint32_t lin = first + g;
      const struct grid_group_expect *e = &grid_expect[lin];
      const unsigned slot_w = (GRID_SLOTS_OFF + g * GRID_SLOT_B) / 4;
      const unsigned vcount_w = GRID_VCOUNT_OFF / 4 + g;

      /* 末尾的计数：本组的顶点数数组写 2 个图元 × 3 个顶点。 */
      CHECK(heap.written[vcount_w] && heap.words[vcount_w] == GRID_GROUP_VERTICES,
            "%s: group %u writes %u vertices to the count array, want %u",
            name, g, heap.words[vcount_w], GRID_GROUP_VERTICES);

      /* 槽头的两个数量是 SetMeshOutputsEXT 给的 4 个顶点、2 个图元。 */
      CHECK(heap.written[slot_w] && heap.words[slot_w] == GRID_OUT_VERTICES &&
               heap.written[slot_w + 1] &&
               heap.words[slot_w + 1] == GRID_OUT_PRIMITIVES &&
               heap.written[slot_w + 2] && heap.words[slot_w + 2] == 0 &&
               heap.written[slot_w + 3] && heap.words[slot_w + 3] == 0,
            "%s: group %u slot header is (%u,%u,%u,%u), want (%u,%u,0,0)", name,
            g, heap.words[slot_w], heap.words[slot_w + 1], heap.words[slot_w + 2],
            heap.words[slot_w + 3], GRID_OUT_VERTICES, GRID_OUT_PRIMITIVES);

      for (uint32_t v = 0; v < 4; v++) {
         const unsigned pos_w = slot_w + (GRID_VTX_OFF + v * GRID_VTX_STR) / 4;
         const unsigned col_w = pos_w + 4;
         const float want_x = (float)(e->x0 + corner[v][0]) / 32.0f - 1.0f;
         const float want_y = (float)(e->y0 + corner[v][1]) / 32.0f - 1.0f;

         CHECK(heap.written[pos_w] && heap.written[pos_w + 1] &&
                  heap.written[pos_w + 3],
               "%s: lin %u vertex %u position is not written at heap offset %u",
               name, lin, v, pos_w * 4);
         CHECK(word_as_float(heap.words[pos_w]) == want_x &&
                  word_as_float(heap.words[pos_w + 1]) == want_y &&
                  word_as_float(heap.words[pos_w + 3]) == 1.0f,
               "%s: lin %u (group %u,%u,%u) vertex %u position (%g, %g, w %g), "
               "want (%g, %g, w 1)",
               name, lin, e->x, e->y, e->z, v, word_as_float(heap.words[pos_w]),
               word_as_float(heap.words[pos_w + 1]),
               word_as_float(heap.words[pos_w + 3]), want_x, want_y);

         CHECK(heap.written[col_w] && heap.written[col_w + 1] &&
                  heap.written[col_w + 2],
               "%s: lin %u vertex %u colour is not written at heap offset %u",
               name, lin, v, col_w * 4);
         CHECK(color_8bit(heap.words[col_w]) == e->r &&
                  color_8bit(heap.words[col_w + 1]) == e->g &&
                  color_8bit(heap.words[col_w + 2]) == e->b,
               "%s: lin %u (group %u,%u,%u) vertex %u colour (%d,%d,%d), want "
               "(%u,%u,%u); (255,0,0) means gl_NumWorkGroups is not (4,2,3)",
               name, lin, e->x, e->y, e->z, v, color_8bit(heap.words[col_w]),
               color_8bit(heap.words[col_w + 1]),
               color_8bit(heap.words[col_w + 2]), e->r, e->g, e->b);
      }

      /* 两个三角的索引 (0,1,2)、(0,2,3)，剔除字由程序开头清 0。 */
      static const uint32_t want_idx[2][3] = {{0, 1, 2}, {0, 2, 3}};

      for (uint32_t p = 0; p < 2; p++) {
         const unsigned idx_w = slot_w + (GRID_PRIM_OFF + p * GRID_PRIM_STR) / 4;

         CHECK(heap.written[idx_w] && heap.words[idx_w] == want_idx[p][0] &&
                  heap.written[idx_w + 1] &&
                  heap.words[idx_w + 1] == want_idx[p][1] &&
                  heap.written[idx_w + 2] &&
                  heap.words[idx_w + 2] == want_idx[p][2],
               "%s: lin %u primitive %u indices (%u,%u,%u), want (%u,%u,%u)",
               name, lin, p, heap.words[idx_w], heap.words[idx_w + 1],
               heap.words[idx_w + 2], want_idx[p][0], want_idx[p][1],
               want_idx[p][2]);
         CHECK(heap.written[idx_w + 3] && heap.words[idx_w + 3] == 0,
               "%s: lin %u primitive %u cull word is %u (written %d), want 0",
               name, lin, p, heap.words[idx_w + 3], (int)heap.written[idx_w + 3]);
      }
   }

   /* rast_vertices 是本批各组之和。 */
   const unsigned rast_w = offsetof(struct panvk_mesh_ctrl, rast_vertices) / 4;

   CHECK(heap.written[rast_w] &&
            heap.words[rast_w] == groups * GRID_GROUP_VERTICES,
         "%s: rast_vertices is %u (written %d), want %u", name,
         heap.words[rast_w], (int)heap.written[rast_w],
         groups * GRID_GROUP_VERTICES);

   ralloc_free(nir);
}

/* 控制块读的形状也要能按 v10 编出来：组号的除数取自全局读，不是常数，后处理要把
 * 除法降成乘法序列。这里顺带核对降低只问了 heap 描述单元一项、组号与组数的读都已
 * 换掉。 */
static void
check_grid_control_block_compile(void)
{
   const char *name = "H grid (4,2,3) control block";
   nir_shader *nir = mesh_shader_for_test(mesh_grid_spv, MESH_GRID_SPV_WORDS,
                                          name);
   if (nir == NULL)
      return;

   grid_ctrl_init(0, GRID_GROUPS);

   struct panvk_mesh_layout layout = {0};
   const char *reason = NULL;

   sysval_calls = 0;
   CHECK(panvk_nir_lower_mesh_main(nir, &grid_loader, false, &layout, &reason),
         "%s: the main lowering refused the shader (%s)", name,
         reason ? reason : "no reason");
   CHECK(sysval_calls == 1 && sysval_last == PANVK_MESH_SYSVAL_HEAP_CELL,
         "%s: the lowering read %u sysvals, the last one %d; want the heap cell "
         "only",
         name, sysval_calls, (int)sysval_last);

   CHECK(count_intrinsics(nir, nir_intrinsic_load_num_workgroups) == 0,
         "%s: load_num_workgroups left after lowering", name);
   CHECK(count_intrinsics(nir, nir_intrinsic_load_workgroup_id) == 1,
         "%s: %u load_workgroup_id left, want the dispatched one only", name,
         count_intrinsics(nir, nir_intrinsic_load_workgroup_id));

   compile_v10(nir, name);
   ralloc_free(nir);
}

static void
test_grid_423(void)
{
   check_grid_batch(0, GRID_GROUPS);
   check_grid_batch(10, GRID_GROUPS - 10);
   check_grid_control_block_compile();
}

/* glslc 不接受 max_vertices = 300（"too large, must be less than
 * gl_MaxMeshOutputVerticesEXT"），改在 NIR 里把 mesh_tri 的输出顶点上限改成 300。
 * 降低必须拒绝，原因串要写出字段与取值。 */
static void
test_max_vertices_reject(void)
{
   nir_shader *nir = mesh_shader_for_test(mesh_tri_spv, MESH_TRI_SPV_WORDS,
                                          "reject max_vertices");
   if (nir == NULL)
      return;

   nir->info.mesh.max_vertices_out = 300;

   struct panvk_mesh_layout layout = {0};
   const char *reason = NULL;

   CHECK(!panvk_nir_lower_mesh_main(nir, &test_loader, false, &layout, &reason),
         "300 output vertices are accepted");
   CHECK(reason != NULL && strstr(reason, "max_vertices") != NULL,
         "the reject reason is \"%s\", want it to name max_vertices",
         reason ? reason : "(none)");
   CHECK(layout.slot_B == 0, "a refused shader leaves a slot size %u",
         layout.slot_B);

   ralloc_free(nir);
}

/* ---- 有任务段：组号与组数从任务记录还原，payload 从记录读 ----
 *
 * 输入是 mesh_shaders/mesh_payload.mesh：带任务段的那一份网格着色器的形状，读
 * taskPayloadSharedEXT 的值，同时读 gl_WorkGroupID、gl_NumWorkGroups、gl_DrawID 与
 * gl_ViewIndex。降低按 has_task 为真的编法：
 *   - 有一条 nir_loop：在任务记录的累计组数上二分查找累计值大于本组线性号的第一条
 *     记录（判定与 panvk_mesh_find_first_greater 相同）；
 *   - 读 payload 的指令一条不剩，都换成对命中记录里 payload 的全局读；
 *   - gl_DrawID 与 gl_ViewIndex 的读不剩，换成控制块 draw_id、view_index 偏移处的
 *     全局读；
 *   - 组号与组数的读都换掉了，能按 v10 编出非空二进制。 */

/* 着色器里的循环条数：每条 loop 构造数一次，含循环体里的嵌套循环。 */
static void
count_loops_in_list(struct exec_list *list, unsigned *n)
{
   foreach_list_typed(nir_cf_node, node, node, list) {
      switch (node->type) {
      case nir_cf_node_if: {
         nir_if *nif = nir_cf_node_as_if(node);

         count_loops_in_list(&nif->then_list, n);
         count_loops_in_list(&nif->else_list, n);
         break;
      }
      case nir_cf_node_loop: {
         nir_loop *loop = nir_cf_node_as_loop(node);

         (*n)++;
         count_loops_in_list(&loop->body, n);
         if (nir_loop_has_continue_construct(loop))
            count_loops_in_list(&loop->continue_list, n);
         break;
      }
      default:
         break;
      }
   }
}

static unsigned
count_loops(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s)
      count_loops_in_list(&impl->body, &n);

   return n;
}

/* 着色器里 nir_var_mem_task_payload 变量的个数。 */
static unsigned
count_payload_vars(nir_shader *s)
{
   unsigned n = 0;

   nir_foreach_variable_with_modes(var, s, nir_var_mem_task_payload)
      n++;

   return n;
}

static void
test_task_payload(void)
{
   const char *name = "I task payload";
   nir_shader *nir = mesh_shader_for_test(mesh_payload_spv,
                                          MESH_PAYLOAD_SPV_WORDS, name);
   if (nir == NULL)
      return;

   /* 降低之前 payload 的读还是变量访问，与驱动交给主段降低的形状相同。 */
   CHECK(count_payload_vars(nir) > 0,
         "%s: the test shader declares no task payload variable", name);
   CHECK(count_intrinsics(nir, nir_intrinsic_load_task_payload) == 0,
         "%s: the payload is already lowered to load_task_payload before the "
         "main lowering, the driver hands it over as variable accesses",
         name);
   CHECK(count_intrinsics(nir, nir_intrinsic_load_draw_id) > 0,
         "%s: the test shader reads no gl_DrawID", name);
   CHECK(count_intrinsics(nir, nir_intrinsic_load_view_index) > 0,
         "%s: the test shader reads no gl_ViewIndex", name);

   /* 一批 4 个任务组：四个任务的三轴组数见下面用例。 */
   grid_ctrl_init(0, 4);
   grid_ctrl.task_off = PANVK_MESH_CTRL_B;
   grid_ctrl.task_stride = panvk_mesh_task_stride(16);
   grid_ctrl.task_batch = panvk_mesh_task_batch(grid_ctrl.task_stride);
   grid_ctrl.task_groups = 4;

   struct panvk_mesh_layout layout = {0};
   const char *reason = NULL;

   sysval_calls = 0;
   CHECK(panvk_nir_lower_mesh_main(nir, &grid_loader, true, &layout, &reason),
         "%s: the main lowering refused the shader (%s)", name,
         reason ? reason : "no reason");
   CHECK(sysval_calls == 1 && sysval_last == PANVK_MESH_SYSVAL_HEAP_CELL,
         "%s: the lowering read %u sysvals, the last one %d; want the heap cell "
         "only",
         name, sysval_calls, (int)sysval_last);

   CHECK(count_intrinsics(nir, nir_intrinsic_load_task_payload) == 0,
         "%s: %u load_task_payload left after lowering", name,
         count_intrinsics(nir, nir_intrinsic_load_task_payload));
   CHECK(count_payload_vars(nir) == 0,
         "%s: %u task payload variable(s) left after lowering, a compute shader "
         "must not carry them",
         name, count_payload_vars(nir));
   CHECK(count_intrinsics(nir, nir_intrinsic_load_deref) == 0,
         "%s: %u load_deref left after lowering", name,
         count_intrinsics(nir, nir_intrinsic_load_deref));
   CHECK(count_intrinsics(nir, nir_intrinsic_load_num_workgroups) == 0,
         "%s: load_num_workgroups left after lowering", name);

   check_draw_view_reads(nir, name);

   const unsigned loops = count_loops(nir);

   CHECK(loops == 1, "%s: %u loops, want the one bisect loop", name, loops);

   compile_v10(nir, name);
   ralloc_free(nir);
}

/* ---- 计数字与应用共享变量不重叠 ----
 *
 * 主段降低把 SetMeshOutputsEXT 的两个数量放在共享内存里应用变量之后的两个字。
 * bifrost 后端发 LOAD/STORE.wls 与共享原子时只取地址源、不读 nir_intrinsic_base
 * （bi_emit_load、bi_emit_store 与 bi_handle_segment），偏移写在 base 里的访问在
 * GPU 上全部落到地址源给的位置。vkgeom -mesh2 的 payload 网格着色器有一个共享变量
 * sh_bad（第 0 字），计数字的偏移若写在 base 里，0 号调用写 sh_bad = 0 会覆盖顶点数，
 * 整组不画。用例核对：
 *
 *   - 降低之后每一条共享内存读写与原子的 base 都是 0；
 *   - 地址源为常数、落在应用共享内存之后的访问只有两个偏移：align(应用大小, 4) 与
 *     其后 4 字节，读写都有；
 *   - 降低之后的 shared_size 装得下这两个字。 */
static void
test_count_words_shared(void)
{
   const char *name = "J count words vs application shared";
   nir_shader *nir = mesh_shader_for_test(vkgeom_mesh2_payload_mesh_spv,
                                          VKGEOM_MESH2_PAYLOAD_MESH_SPV_WORDS,
                                          name);
   if (nir == NULL)
      return;

   const unsigned app_shared = nir->info.shared_size;

   CHECK(app_shared > 0, "%s: the test shader declares no shared variable",
         name);

   grid_ctrl_init(0, 4);
   grid_ctrl.task_off = PANVK_MESH_CTRL_B;
   grid_ctrl.task_stride = panvk_mesh_task_stride(16);
   grid_ctrl.task_batch = panvk_mesh_task_batch(grid_ctrl.task_stride);
   grid_ctrl.task_groups = 4;

   struct panvk_mesh_layout layout = {0};
   const char *reason = NULL;

   CHECK(panvk_nir_lower_mesh_main(nir, &grid_loader, true, &layout, &reason),
         "%s: the main lowering refused the shader (%s)", name,
         reason ? reason : "no reason");

   const unsigned vtx_off = align(app_shared, 4);
   const unsigned prm_off = vtx_off + 4;
   bool vtx_load = false, vtx_store = false, prm_load = false, prm_store = false;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            const bool load = intr->intrinsic == nir_intrinsic_load_shared;
            const bool store = intr->intrinsic == nir_intrinsic_store_shared;
            const bool atomic =
               intr->intrinsic == nir_intrinsic_shared_atomic ||
               intr->intrinsic == nir_intrinsic_shared_atomic_swap;

            if (!load && !store && !atomic)
               continue;

            CHECK(nir_intrinsic_base(intr) == 0,
                  "%s: a %s has base %u, the backend ignores base", name,
                  nir_intrinsic_infos[intr->intrinsic].name,
                  nir_intrinsic_base(intr));

            /* 原子的地址在第 0 个源，与 load_shared 相同。 */
            const unsigned off = shared_offset(intr);

            if (off == UINT32_MAX || off < app_shared)
               continue;

            if (off == vtx_off) {
               vtx_load |= load;
               vtx_store |= store;
            } else if (off == prm_off) {
               prm_load |= load;
               prm_store |= store;
            } else {
               CHECK(false,
                     "%s: a %s at shared offset %u, past the application's %u "
                     "bytes but not one of the count words %u and %u",
                     name, nir_intrinsic_infos[intr->intrinsic].name, off,
                     app_shared, vtx_off, prm_off);
            }
         }
      }
   }

   CHECK(vtx_load && vtx_store && prm_load && prm_store,
         "%s: count word accesses (vertex load %d store %d, primitive load %d "
         "store %d), want a load and a store of each at shared offsets %u and %u",
         name, vtx_load, vtx_store, prm_load, prm_store, vtx_off, prm_off);
   CHECK(nir->info.shared_size >= prm_off + 4,
         "%s: shared_size %u does not hold the count words ending at %u", name,
         nir->info.shared_size, prm_off + 4);

   ralloc_free(nir);
}

/* ---- 光栅段：按压缩后的顶点号取组与图元 ----
 *
 * 顶点号 v 先在本批各组的顶点数数组（主段末尾写、命令流随后派发前缀和）上二分查找
 * 累计值大于 v 的第一组，再由本地号拆出图元与角。多组的查找每一轮取决于 GPU 上前缀
 * 和的结果，主机上折不成常数，取值正确与否由开发板读回核对；这里核对两件事：
 *
 *   - 循环的形状：全段只有一条循环，上下界是两个 phi，循环里读一次顶点数数组（一个
 *     32 位字），跳出条件是上下界比较，中项取右移一位，判定是比较顶点号与中项的
 *     累计值；
 *   - 组数为 1 时的取值：查找不执行，把两个 phi 换成初值并删掉循环体之后，把顶点号、
 *     控制块与 heap 的内容代成常数，整段折成常数，逐条 store_output 核对写出的字就是
 *     该槽位的图案；
 *   - 组数为 2 与 3 时的取值：每一轮的循环体单独折叠一份，回边的常数就是下一轮的
 *     上下界，上下界重合即查找结果；再按结果核对落在哪一组的槽上。
 *
 * 输入取着色器的两组每组图元数：三角 np = [2, 0, 3, 1, 2]（累计
 * 6、6、15、18、24），线 np = [4, 4, 0, 1]（累计 8、16、16、18）。组数取 1 时只用
 * 累计数组的第 0 项，因此顶点号取落在第 0 组的那些（三角的 0 与 5、线的
 * 0 与 7）；组数取 2 时用线的前两组；组数取 3 时用三角的前三组，第 1 组的图元数为
 * 0，它的累计值与第 0 组相同，顶点号 6 与 11 因此落在第 2 组。图元与角是本地号
 * 除以、取模每图元顶点数（三角 3、线 2）。 */

/* 查找的一行：组号、顶点号、图元与角。 */
struct lookup_expect {
   uint32_t group;
   uint32_t vertex;
   uint32_t prim;
   uint32_t corner;
};

/* 第一条 loop 构造；循环在 if 里时递归查找。 */
static nir_loop *
first_loop_in_list(struct exec_list *list)
{
   foreach_list_typed(nir_cf_node, node, node, list) {
      if (node->type == nir_cf_node_loop)
         return nir_cf_node_as_loop(node);

      if (node->type == nir_cf_node_if) {
         nir_if *nif = nir_cf_node_as_if(node);
         nir_loop *found = first_loop_in_list(&nif->then_list);

         if (found == NULL)
            found = first_loop_in_list(&nif->else_list);
         if (found != NULL)
            return found;
      }
   }

   return NULL;
}

/* 查找循环的形状。 */
static void
check_lookup_loop(nir_shader *s, const char *name)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(s);
   nir_loop *loop = first_loop_in_list(&impl->body);

   CHECK(loop != NULL, "%s: no group lookup loop", name);
   if (loop == NULL)
      return;

   unsigned phis = 0, loads = 0, shifts = 0, breaks = 0, greater = 0;

   nir_foreach_block_in_cf_node(block, &loop->cf_node) {
      nir_foreach_instr(instr, block) {
         switch (instr->type) {
         case nir_instr_type_phi:
            phis++;
            break;

         case nir_instr_type_intrinsic: {
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (intr->intrinsic != nir_intrinsic_load_global)
               break;

            loads++;
            CHECK(intr->def.bit_size == 32 && intr->def.num_components == 1,
                  "%s: the loop reads %u components of %u bits from the vertex "
                  "count array, want one 32-bit word",
                  name, intr->def.num_components, intr->def.bit_size);
            break;
         }

         case nir_instr_type_alu: {
            const nir_op op = nir_instr_as_alu(instr)->op;

            /* 中项取 (下界 + 上界) >> 1；跳出条件是比较上下界；判定是比较顶点号与
             * 中项的累计值。 */
            if (op == nir_op_ushr)
               shifts++;
            else if (op == nir_op_uge)
               breaks++;
            else if (op == nir_op_ult)
               greater++;
            break;
         }

         default:
            break;
         }
      }
   }

   CHECK(phis == 2, "%s: the lookup loop has %u bounds, want the lower and upper "
                    "bound", name, phis);
   CHECK(loads == 1, "%s: the lookup loop reads the vertex count array %u times",
         name, loads);
   CHECK(shifts == 1, "%s: the lookup loop has %u shifts, want the middle index",
         name, shifts);
   CHECK(breaks == 1, "%s: the lookup loop has %u bounds comparisons, want one",
         name, breaks);
   CHECK(greater == 1,
         "%s: the lookup loop has %u accumulated count comparisons, want one",
         name, greater);
}

/* 模拟的 heap：起点是控制块，其后按 heap 划分放顶点数数组与各组共用的槽。 */
struct lookup_heap {
   uint8_t *bytes;
   size_t size_B;
   uint64_t base;
   uint32_t slots_off;
   uint32_t slot_B;
   uint32_t groups;
};

/* 槽里除槽头与索引之外的每个字写成可认的值：组号与从槽起点算的字序号。光栅段读哪一
 * 组、哪一个图元、哪一个顶点，写出的 store_output 就应当是这个字。每组的图案不同，
 * 读错组时核对不通过。 */
static uint32_t
lookup_pattern(uint32_t group, uint32_t slot_word)
{
   return 0x3e000000u + group * 0x4000u + slot_word;
}

/* 填一份模拟的 heap。顶点数数组只填前 groups 项，槽只填前 groups 组的。槽头的顶点
 * 数取应用声明的上限、图元数取这一组的图元数，每个图元的索引写成角号、剔除字写
 * 0，因此这一组图元数之内的每个图元都有效，读到的顶点下标就是角号。 */
static void
lookup_heap_init(struct lookup_heap *heap, const struct mesh_case *c,
                 const struct panvk_mesh_layout *layout,
                 const uint32_t *inclusive, const uint32_t *primitives,
                 unsigned groups)
{
   const struct panvk_mesh_heap_plan plan =
      panvk_mesh_heap_plan(layout->slot_B, 0);

   CHECK(plan.vcount_off == 4096 && plan.mesh_batch == 65535,
         "%s: the heap plan gives vcount_off %u and %u groups per batch, want "
         "4096 and 65535",
         c->name, plan.vcount_off, plan.mesh_batch);

   /* 组的图案偏移按 0x4000 个字递增：一个槽最大约 9232 个字，两组不会重叠。 */
   CHECK(layout->slot_B / 4 <= 0x4000,
         "%s: a slot of %u bytes does not fit the group pattern offset",
         c->name, layout->slot_B);

   heap->base = 0x10000000ull;
   heap->slots_off = plan.slots_off;
   heap->slot_B = layout->slot_B;
   heap->groups = groups;
   heap->size_B = plan.slots_off + (size_t)groups * layout->slot_B;
   heap->bytes = calloc(1, heap->size_B);

   CHECK(heap->bytes != NULL, "%s: no memory for the simulated heap", c->name);
   if (heap->bytes == NULL)
      return;

   const struct panvk_mesh_ctrl ctrl = {
      .vcount_off = plan.vcount_off,
      .slots_off = plan.slots_off,
      .slot_B = layout->slot_B,
      .mesh_groups = groups,
   };

   memcpy(heap->bytes, &ctrl, sizeof(ctrl));

   uint32_t *vcount = (uint32_t *)(heap->bytes + plan.vcount_off);

   for (unsigned g = 0; g < groups; g++)
      vcount[g] = inclusive[g];

   for (unsigned g = 0; g < groups; g++) {
      uint32_t *slot =
         (uint32_t *)(heap->bytes + plan.slots_off + (size_t)g * layout->slot_B);
      const uint32_t primitives_g = primitives[g];

      for (uint32_t w = 0; w < layout->slot_B / 4; w++)
         slot[w] = lookup_pattern(g, w);

      slot[0] = c->max_vertices;
      slot[1] = primitives_g;
      slot[2] = 0;
      slot[3] = 0;

      for (unsigned p = 0; p < primitives_g; p++) {
         const uint32_t index_off = panvk_mesh_prim_index_offset(layout, p);

         for (unsigned corner = 0; corner < layout->prim_verts; corner++)
            memcpy((uint8_t *)slot + index_off + corner * 4, &corner, 4);

         const uint32_t zero = 0;

         memcpy((uint8_t *)slot + panvk_mesh_prim_cull_offset(layout, p), &zero,
                4);
      }
   }
}

/* 一条顶点号的执行：顶点号本身与模拟 heap 的内容代成常数。 */
struct lookup_run {
   uint32_t vertex_id;
   const struct lookup_heap *heap;
};

static bool
substitute_lookup(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   const struct lookup_run *run = data;
   const struct lookup_heap *heap = run->heap;

   b->cursor = nir_before_instr(&intr->instr);

   if (intr->intrinsic == nir_intrinsic_load_vertex_id) {
      nir_def_replace(&intr->def, nir_imm_int(b, run->vertex_id));
      return true;
   }

   if (intr->intrinsic != nir_intrinsic_load_global)
      return false;

   /* 地址折成常数的读才代：一条是 heap 描述单元的 base 字段（地址是 sysval 给的单元
    * 地址），其余是控制块、顶点数数组与槽里的字。地址还含未折叠的值时留给下一轮。 */
   const nir_const_value *addr_const = nir_src_as_const_value(intr->src[0]);

   if (addr_const == NULL)
      return false;

   const uint64_t addr = addr_const->u64;
   const unsigned bytes = intr->def.bit_size / 8;
   const unsigned comps = intr->def.num_components;

   if (addr == TEST_HEAP_CELL + offsetof(struct poly_heap, base)) {
      nir_const_value value =
         nir_const_value_for_raw_uint(heap->base, intr->def.bit_size);

      nir_def_replace(&intr->def,
                      nir_build_imm(b, comps, intr->def.bit_size, &value));
      return true;
   }

   if (addr < heap->base ||
       addr + (uint64_t)comps * bytes > heap->base + heap->size_B)
      return false;

   nir_const_value values[4];
   const uint8_t *raw = heap->bytes + (addr - heap->base);

   for (unsigned i = 0; i < comps; i++) {
      uint64_t word = 0;

      memcpy(&word, raw + (size_t)i * bytes, bytes);
      values[i] = nir_const_value_for_raw_uint(word, intr->def.bit_size);
   }

   nir_def_replace(&intr->def,
                   nir_build_imm(b, comps, intr->def.bit_size, values));
   return true;
}

/* 循环头部的两个 phi：下界在前、上界在后。任务记录查找与光栅段的组查找共用这一对
 * 上下界。 */
static bool
find_bound_phis(nir_loop *loop, nir_phi_instr **lo_phi,
                nir_phi_instr **hi_phi, const char *name)
{
   nir_block *header = nir_loop_first_block(loop);
   nir_instr *first = nir_block_first_instr(header);
   nir_instr *second = first == NULL ? NULL : nir_instr_next(first);

   if (first == NULL || second == NULL || first->type != nir_instr_type_phi ||
       second->type != nir_instr_type_phi) {
      CHECK(false, "%s: the loop does not start with the two bound phis", name);
      return false;
   }

   *lo_phi = nir_instr_as_phi(first);
   *hi_phi = nir_instr_as_phi(second);
   return true;
}

/* 一个 phi 在 block 上的来源已折成常数时取回它的值。 */
static bool
bound_source_const(nir_phi_instr *phi, nir_block *block, uint32_t *out)
{
   nir_phi_src *src = nir_phi_get_src_from_block(phi, block);
   const nir_const_value *value =
      src == NULL ? NULL : nir_src_as_const_value(src->src);

   if (value == NULL)
      return false;

   *out = value->u32;
   return true;
}

/* 把两个上下界换成常数：来源改成循环之前那一段末尾的立即数。phi 本身留着，回边的
 * 来源要在折叠之后取回。 */
static void
set_bound_phis(nir_loop *loop, nir_phi_instr *lo_phi, nir_phi_instr *hi_phi,
               uint32_t lo, uint32_t hi)
{
   nir_block *preheader =
      nir_cf_node_as_block(nir_cf_node_prev(&loop->cf_node));
   nir_builder b = nir_builder_at(nir_after_block_before_jump(preheader));

   nir_def_rewrite_uses(&lo_phi->def, nir_imm_int(&b, lo));
   nir_def_rewrite_uses(&hi_phi->def, nir_imm_int(&b, hi));
}

/* 折叠一轮：不运行死代码删除，两个 phi 在这时已经没有使用者（上下界已换成
 * 常数），删掉就取不回回边的来源。 */
static void
fold_loop_iteration(nir_shader *s)
{
   bool progress;

   do {
      progress = false;
      NIR_PASS(progress, s, nir_opt_copy_prop);
      NIR_PASS(progress, s, nir_opt_constant_folding);
      NIR_PASS(progress, s, nir_opt_algebraic);
      NIR_PASS(progress, s, nir_opt_cse);
   } while (progress);
}

/* 求一轮查找的结果用的一遍替换与折叠：顶点数数组的读要等地址换成常数之后才代的掉，
 * 折叠要运行几遍，折叠的方式与整段不同（见 fold_loop_iteration）。 */
static void
substitute_and_fold_iteration(nir_shader *s, const struct lookup_run *run)
{
   for (unsigned round = 0; round < 4; round++) {
      nir_shader_intrinsics_pass(s, substitute_lookup, nir_metadata_none,
                                 (void *)run);
      fold_loop_iteration(s);
   }
}

/* 上下界的初值：一批有 n 条时应当是 0 与 n - 1。n 减 1 写成 1 减 n 时，n 不小于 2 的
 * 取值在 32 位下回绕成 0xFFFFFFFF。unit 是被数的东西（网格组或任务记录）。 */
static void
check_bound_init(nir_shader *s, uint32_t count, const char *unit,
                 const char *name)
{
   nir_loop *loop = first_loop_in_list(&nir_shader_get_entrypoint(s)->body);
   nir_phi_instr *lo_phi, *hi_phi;

   CHECK(loop != NULL, "%s: no lookup loop", name);
   if (loop == NULL)
      return;

   if (!find_bound_phis(loop, &lo_phi, &hi_phi, name))
      return;

   nir_block *preheader =
      nir_cf_node_as_block(nir_cf_node_prev(&loop->cf_node));
   uint32_t lo = 0, hi = 0;
   const bool lo_const = bound_source_const(lo_phi, preheader, &lo);
   const bool hi_const = bound_source_const(hi_phi, preheader, &hi);

   CHECK(lo_const && hi_const,
         "%s: the lookup bounds have no constant initial value", name);
   CHECK(lo_const && lo == 0, "%s: the lookup lower bound starts at %u, want 0",
         name, lo);
   CHECK(hi_const && hi == count - 1,
         "%s: the lookup upper bound starts at %u, want %u (the batch has %u "
         "%s)",
         name, hi, count - 1, count, unit);
}

/* 在主机上求二分查找的结果。主机上没有执行循环的手段，但每一轮的循环体可以单独
 * 折叠：把这一轮的上下界代成常数，判定与中项、顶点数数组的读随之折成常数，回边的
 * 两个来源就是下一轮的上下界。上下界重合时循环跳出，这对常数就是命中的组号。
 *
 * 每一轮的循环体克隆一份来折叠，最后的这一份把两个 phi 换成命中的组号、删掉循环，
 * 其余部分与 GPU 上执行的结果相同。 */
static void
eval_lookup_loop(nir_shader *s, const struct lookup_run *run, const char *name)
{
   nir_loop *loop = first_loop_in_list(&nir_shader_get_entrypoint(s)->body);
   nir_phi_instr *lo_phi, *hi_phi;

   CHECK(loop != NULL, "%s: no group lookup loop", name);
   if (loop == NULL)
      return;

   if (!find_bound_phis(loop, &lo_phi, &hi_phi, name))
      return;

   nir_block *preheader =
      nir_cf_node_as_block(nir_cf_node_prev(&loop->cf_node));
   uint32_t lo = 0, hi = 0;

   if (!bound_source_const(lo_phi, preheader, &lo) ||
       !bound_source_const(hi_phi, preheader, &hi)) {
      CHECK(false, "%s: the lookup bounds have no constant initial value", name);
      return;
   }

   /* 一批不超过 65535 组，查找最多 16 轮，这里留到 32 轮。 */
   for (unsigned round = 0; round < 32 && lo < hi; round++) {
      nir_shader *one = nir_shader_clone(NULL, s);
      nir_loop *one_loop =
         first_loop_in_list(&nir_shader_get_entrypoint(one)->body);
      nir_phi_instr *one_lo, *one_hi;

      if (one_loop == NULL ||
          !find_bound_phis(one_loop, &one_lo, &one_hi, name)) {
         ralloc_free(one);
         return;
      }

      set_bound_phis(one_loop, one_lo, one_hi, lo, hi);
      substitute_and_fold_iteration(one, run);

      nir_block *back_edge = nir_loop_last_block(one_loop);
      const bool lo_const = bound_source_const(one_lo, back_edge, &lo);
      const bool hi_const = bound_source_const(one_hi, back_edge, &hi);

      if (!lo_const || !hi_const) {
         CHECK(false,
               "%s: the lookup did not fold after %u iteration(s), bounds %u "
               "and %u",
               name, round + 1, lo, hi);
         ralloc_free(one);
         return;
      }

      ralloc_free(one);
   }

   CHECK(lo == hi, "%s: the lookup bounds %u and %u do not meet after %u "
                   "steps",
         name, lo, hi, 32);

   set_bound_phis(loop, lo_phi, hi_phi, lo, hi);
   nir_cf_node_remove(&loop->cf_node);
}

/* 代到不能再代：一轮把顶点号与地址已成常数的全局读代成常数，再折叠；循环里的那一条
 * 顶点数数组的读要等上下界换成常数之后才代的掉，因此分两段调用。 */
static void
lookup_substitute_and_fold(nir_shader *s, const struct lookup_run *run)
{
   for (unsigned round = 0; round < 4; round++) {
      nir_shader_intrinsics_pass(s, substitute_lookup, nir_metadata_none,
                                 (void *)run);
      fold_to_constants(s);
   }
}

/* 一条顶点号：折成常数之后逐条 store_output 核对读到的槽内字。 */
static void
check_lookup_vertex(nir_shader *rast, const struct panvk_mesh_layout *layout,
                    const struct lookup_heap *heap,
                    const struct lookup_expect *e, const char *name)
{
   nir_shader *s = nir_shader_clone(NULL, rast);
   const struct lookup_run run = {
      .vertex_id = e->vertex,
      .heap = heap,
   };

   /* 先代顶点号与控制块的字段：两个上下界的初值来自控制块的组数，换成常数之后才能
    * 核对初值并求查找的结果。 */
   lookup_substitute_and_fold(s, &run);

   /* 上界的初值是组数减 1；查找按用例给出的顶点数与累计值逐轮折叠，得到命中的组。 */
   check_bound_init(s, heap->groups, "groups", name);
   eval_lookup_loop(s, &run, name);

   /* 查找的结果已换成常数，heap 里数组与槽的字随之折成常数。 */
   lookup_substitute_and_fold(s, &run);

   CHECK(count_intrinsics(s, nir_intrinsic_load_global) == 0,
         "%s: %u global loads left, the slot address did not fold", name,
         count_intrinsics(s, nir_intrinsic_load_global));

   uint8_t order[2 * PANVK_MESH_MAX_SLOTS];
   const unsigned order_count = rast_slot_order(layout, order);
   struct rast_store stores[2 * PANVK_MESH_MAX_SLOTS];
   const unsigned store_count =
      collect_rast_stores(s, stores, ARRAY_SIZE(stores));

   CHECK(store_count == order_count, "%s: %u store_output for %u slots", name,
         store_count, order_count);

   const uint32_t *slot = (const uint32_t *)(heap->bytes + heap->slots_off +
                                             (size_t)e->group * heap->slot_B);

   for (unsigned i = 0; i < order_count && i < store_count; i++) {
      const struct rast_store store = stores[i];
      const unsigned location = order[i];
      const int vtx_index = panvk_mesh_vtx_slot_index(layout, location);
      const int prim_index = panvk_mesh_prim_slot_index(layout, location);

      uint32_t off;

      /* 每图元槽从图元 e->prim 读；每顶点槽从钳制后的顶点读，槽里的索引写成了角号，
       * 因此顶点下标就是 e->corner。 */
      if (prim_index >= 0) {
         off = panvk_mesh_prim_offset(layout, e->prim, (unsigned)prim_index);
      } else if (vtx_index >= 0) {
         off = panvk_mesh_vtx_offset(layout, e->corner, (unsigned)vtx_index);
      } else {
         CHECK(false, "%s: location %u is not in the layout", name, location);
         continue;
      }

      const bool scalar = location == VARYING_SLOT_PSIZ ||
                          location == VARYING_SLOT_PRIMITIVE_ID ||
                          location == VARYING_SLOT_LAYER ||
                          location == VARYING_SLOT_VIEWPORT ||
                          location == VARYING_SLOT_VIEW_INDEX;
      const unsigned comps = scalar ? 1 : 4;
      const nir_const_value *value = nir_src_as_const_value(store.src);

      CHECK(value != NULL,
            "%s: location %u is written from a value that did not fold", name,
            location);
      if (value == NULL)
         continue;

      for (unsigned c = 0; c < comps; c++) {
         const uint32_t want = slot[(off + 4 * c) / 4];
         const uint32_t got = value[c].u32;

         CHECK(got == want,
               "%s: location %u component %u is 0x%08x, want the word at slot "
               "offset %u (0x%08x) of group %u primitive %u corner %u",
               name, location, c, got, off + 4 * c, want, e->group, e->prim,
               e->corner);
      }
   }

   ralloc_free(s);
}

/* 一份布局：生成光栅段，核对循环的形状，再按用例给出的顶点号核对取值。 */
static void
check_lookup_case(const struct mesh_case *c, const uint32_t *inclusive,
                  const uint32_t *primitives, unsigned groups,
                  const struct lookup_expect *ids, unsigned n_ids)
{
   nir_shader *nir = NULL;
   struct panvk_mesh_layout layout = lower_case(c, &nir);

   if (nir == NULL)
      return;

   nir_shader *rast = panvk_nir_build_mesh_rast(
      &layout, pan_get_nir_shader_compiler_options(GPU_ARCH), &test_loader, 0,
      "mesh-rast");

   CHECK(rast != NULL, "%s: building the raster segment returned NULL", c->name);
   if (rast == NULL) {
      ralloc_free(nir);
      return;
   }

   check_lookup_loop(rast, c->name);

   struct lookup_heap heap;

   lookup_heap_init(&heap, c, &layout, inclusive, primitives, groups);

   if (heap.bytes != NULL) {
      for (unsigned i = 0; i < n_ids; i++) {
         char name[96];

         snprintf(name, sizeof(name), "%s vertex %u", c->name, ids[i].vertex);
         check_lookup_vertex(rast, &layout, &heap, &ids[i], name);
      }

      free(heap.bytes);
   }

   ralloc_free(rast);
   ralloc_free(nir);
}

static void
test_rast_compact(void)
{
   /* 三角每组图元数 [2, 0, 3, 1, 2] 的累计顶点数。组数取 1 时只用第 0 项，
    * 顶点号 0 与 5 落在 (图元, 角) = (0,0) 与 (1,2)；组数取 3 时前两组是 [2, 0]、
    * 累计 6、6，顶点号 6 与 11 落在第 2 组的 (0,0) 与 (1,2)，它们的本地号要减掉前
    * 一条（第 1 组）的累计值 6。本地号 14 落在第 2 组的 (2,2)，图元号 2 不小于
    * 应用声明的最多图元数 2，光栅段按无效处理，因此取同一数组里的 11。 */
   static const uint32_t tri_inclusive[3] = {6, 6, 15};
   static const uint32_t tri_primitives[3] = {2, 0, 3};
   static const struct lookup_expect tri_one[] = {
      {.vertex = 0, .prim = 0, .corner = 0},
      {.vertex = 5, .prim = 1, .corner = 2},
   };
   static const struct lookup_expect tri_three[] = {
      {.vertex = 0, .prim = 0, .corner = 0},
      {.vertex = 5, .prim = 1, .corner = 2},
      {.vertex = 6, .group = 2, .prim = 0, .corner = 0},
      {.vertex = 11, .group = 2, .prim = 1, .corner = 2},
   };
   /* 线：每组图元数 [4, 4, 0, 1] 的累计顶点数（k = 2）。前两组都非空，组数取 1 时
    * 顶点号 0 与 7 落在第 0 组的 (0,0) 与 (3,1)；组数取 2 时顶点号 8 与 15 落在第 1
    * 组的 (0,0) 与 (3,1)，本地号要减掉第 0 组的累计值 8。 */
   static const uint32_t line_inclusive[2] = {8, 16};
   static const uint32_t line_primitives[2] = {4, 4};
   static const struct lookup_expect line_one[] = {
      {.vertex = 0, .prim = 0, .corner = 0},
      {.vertex = 7, .prim = 3, .corner = 1},
   };
   static const struct lookup_expect line_two[] = {
      {.vertex = 0, .prim = 0, .corner = 0},
      {.vertex = 7, .prim = 3, .corner = 1},
      {.vertex = 8, .group = 1, .prim = 0, .corner = 0},
      {.vertex = 15, .group = 1, .prim = 3, .corner = 1},
   };

   check_lookup_case(&mesh_cases[0], tri_inclusive, tri_primitives, 1, tri_one,
                     ARRAY_SIZE(tri_one));
   check_lookup_case(&mesh_cases[0], tri_inclusive, tri_primitives, 3, tri_three,
                     ARRAY_SIZE(tri_three));
   check_lookup_case(&mesh_cases[2], line_inclusive, line_primitives, 1, line_one,
                     ARRAY_SIZE(line_one));
   check_lookup_case(&mesh_cases[2], line_inclusive, line_primitives, 2, line_two,
                     ARRAY_SIZE(line_two));
}

/* ---- 光栅段的多视图输出 ----
 *
 * 多视图渲染里分块器按 PRIMITIVE_FLAGS 的视图掩码逐位取位置 FIFO 里这一视图的一份；
 * 后端按 store_per_view_output 的视图号源（绝对视图号，panfrost 不设
 * compact_view_index）乘步长定这一份的位置。光栅段因此对掩码的每一位、每个输出各写
 * 一条 store_per_view_output，不写 store_output。命令流逐视图重放整次绘制，控制块的
 * view_index 是这一遍的视图号：位置只在视图号相等的那一份取槽里的值，其余视图写
 * (2,2,2,1)。
 *
 * 用例取 A tri-basic 的布局、一组 2 个三角（累计顶点数 6），顶点号 0 是图元 0 的第 0
 * 个角，有效。掩码取 0b11 与 0b101（视图号与序号不同）。 */
static void
check_rast_multiview(uint32_t view_mask)
{
   const struct mesh_case *c = &mesh_cases[0];
   static const uint32_t inclusive[1] = {6};
   static const uint32_t primitives[1] = {2};
   char name[64];

   snprintf(name, sizeof(name), "K multiview rast mask 0x%x", view_mask);

   nir_shader *nir = NULL;
   struct panvk_mesh_layout layout = lower_case(c, &nir);

   if (nir == NULL)
      return;

   nir_shader *rast = panvk_nir_build_mesh_rast(
      &layout, pan_get_nir_shader_compiler_options(GPU_ARCH), &test_loader,
      view_mask, "mesh-rast");

   CHECK(rast != NULL, "%s: building the raster segment returned NULL", name);
   if (rast == NULL) {
      ralloc_free(nir);
      return;
   }

   const unsigned views = util_bitcount(view_mask);
   const unsigned locations = util_bitcount64(rast->info.outputs_written);

   CHECK(rast->info.view_mask == view_mask,
         "%s: info.view_mask is 0x%x", name, rast->info.view_mask);
   CHECK(rast->info.per_view_outputs == rast->info.outputs_written,
         "%s: per_view_outputs 0x%" PRIx64 ", want every output 0x%" PRIx64,
         name, rast->info.per_view_outputs, rast->info.outputs_written);
   CHECK(count_intrinsics(rast, nir_intrinsic_store_output) == 0,
         "%s: %u store_output, want only per-view stores", name,
         count_intrinsics(rast, nir_intrinsic_store_output));
   CHECK(count_intrinsics(rast, nir_intrinsic_store_per_view_output) ==
            locations * views,
         "%s: %u store_per_view_output, want %u outputs x %u views", name,
         count_intrinsics(rast, nir_intrinsic_store_per_view_output), locations,
         views);

   /* 每个 (视图, location) 恰好一条，视图号是掩码里的位。 */
   uint64_t seen[32] = {0};

   nir_foreach_function_impl(impl, rast) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_per_view_output)
               continue;

            const unsigned location = nir_intrinsic_io_semantics(intr).location;

            CHECK(nir_src_is_const(intr->src[1]),
                  "%s: location %u has a non-constant view source", name,
                  location);
            if (!nir_src_is_const(intr->src[1]))
               continue;

            const unsigned view = (unsigned)nir_src_as_uint(intr->src[1]);

            CHECK(view < 32 && (view_mask & BITFIELD_BIT(view)),
                  "%s: location %u is written for view %u, not in the mask",
                  name, location, view);
            if (view >= 32)
               continue;

            CHECK(!(seen[view] & BITFIELD64_BIT(location)),
                  "%s: location %u is written twice for view %u", name,
                  location, view);
            seen[view] |= BITFIELD64_BIT(location);
         }
      }
   }

   u_foreach_bit(view, view_mask) {
      CHECK(seen[view] == rast->info.outputs_written,
            "%s: view %u writes outputs 0x%" PRIx64 ", want 0x%" PRIx64, name,
            view, seen[view], rast->info.outputs_written);
   }

   /* 每一遍：控制块的 view_index 写这一遍的视图号，折成常数后核对每个视图的位置。 */
   struct lookup_heap heap;

   lookup_heap_init(&heap, c, &layout, inclusive, primitives, 1);

   const int pos_index = panvk_mesh_vtx_slot_index(&layout, VARYING_SLOT_POS);

   CHECK(pos_index >= 0, "%s: the layout has no position slot", name);

   if (heap.bytes != NULL && pos_index >= 0) {
      const uint32_t *slot = (const uint32_t *)(heap.bytes + heap.slots_off);
      const uint32_t pos_off =
         panvk_mesh_vtx_offset(&layout, 0, (unsigned)pos_index);
      const float outside[4] = {2.0f, 2.0f, 2.0f, 1.0f};

      u_foreach_bit(pass, view_mask) {
         const uint32_t pass_view = pass;

         memcpy(heap.bytes + offsetof(struct panvk_mesh_ctrl, view_index),
                &pass_view, sizeof(pass_view));

         nir_shader *s = nir_shader_clone(NULL, rast);
         const struct lookup_run run = {
            .vertex_id = 0,
            .heap = &heap,
         };

         lookup_substitute_and_fold(s, &run);
         eval_lookup_loop(s, &run, name);
         lookup_substitute_and_fold(s, &run);

         nir_foreach_function_impl(impl, s) {
            nir_foreach_block(block, impl) {
               nir_foreach_instr(instr, block) {
                  if (instr->type != nir_instr_type_intrinsic)
                     continue;

                  nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
                  if (intr->intrinsic != nir_intrinsic_store_per_view_output ||
                      nir_intrinsic_io_semantics(intr).location !=
                         VARYING_SLOT_POS ||
                      !nir_src_is_const(intr->src[1]))
                     continue;

                  const unsigned view = (unsigned)nir_src_as_uint(intr->src[1]);
                  const nir_const_value *value =
                     nir_src_as_const_value(intr->src[0]);

                  CHECK(value != NULL,
                        "%s: pass %u: the position of view %u did not fold",
                        name, pass, view);
                  if (value == NULL)
                     continue;

                  for (unsigned comp = 0; comp < 4; comp++) {
                     uint32_t want;

                     if (view == pass)
                        want = slot[(pos_off + 4 * comp) / 4];
                     else
                        memcpy(&want, &outside[comp], sizeof(want));

                     CHECK(value[comp].u32 == want,
                           "%s: pass %u: view %u position component %u is "
                           "0x%08x, want 0x%08x (%s)",
                           name, pass, view, comp, value[comp].u32, want,
                           view == pass ? "the slot word" : "outside the clip "
                                                             "volume");
                  }
               }
            }
         }

         ralloc_free(s);
      }

      free(heap.bytes);
   }

   compile_rast_v10(rast, view_mask, name);

   ralloc_free(rast);
   ralloc_free(nir);
}

static void
test_rast_multiview(void)
{
   check_rast_multiview(0x3);
   check_rast_multiview(0x5);
}

/* 一条地址已折成常数的全局读是否落在 [lo, hi) 里。 */
static bool
has_global_load_in(nir_shader *s, uint64_t lo, uint64_t hi)
{
   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            const nir_const_value *addr;

            if (intr->intrinsic != nir_intrinsic_load_global)
               continue;

            addr = nir_src_as_const_value(intr->src[0]);
            if (addr != NULL && addr->u64 >= lo && addr->u64 < hi)
               return true;
         }
      }
   }

   return false;
}

/* ---- 任务记录的查找：上界是记录条数减 1，前一条记录的下标是记录号减 1 ----
 *
 * mesh_payload.mesh 带任务段，主段在本批 [0, task_groups) 条任务记录的第 3 字（累计
 * 组数）上二分查找累计值大于 L 的第一条记录。用例取前两条记录（累计组数 2、2，第 1
 * 条的累计值与第 0 条相同，派生的网格是 (0,5,1)），核对两件事：
 *
 *   - 上下界的初值是 0 与 1。记录条数减 1 写成 1 减条数时，条数不小于 2 的取值在 32
 *     位下回绕成 0xFFFFFFFF；
 *   - 记录号 2 命中时（第三条记录），读前一条累计值的地址落在记录号 1 的记录
 *     之内。前一条的下标写成 1 减记录号时是 0xFFFFFFFF，地址回绕到任务区之前的一个
 *     字，读到的是控制块里的 0。
 *
 * 主机上没有执行循环的手段，第二条把两个 phi 的结果直接代成记录号 2 再折叠：查找之后
 * 的算式（记录地址、前一条的累计值、本地号）都只依赖这两个结果。 */
static void
test_task_record_lookup(void)
{
   const char *name = "I task records";
   nir_shader *nir =
      mesh_shader_for_test(mesh_payload_spv, MESH_PAYLOAD_SPV_WORDS, name);
   if (nir == NULL)
      return;

   /* 一批 2 条任务记录。 */
   grid_ctrl_init(0, 4);
   grid_ctrl.task_off = PANVK_MESH_CTRL_B;
   grid_ctrl.task_stride = panvk_mesh_task_stride(16);
   grid_ctrl.task_batch = panvk_mesh_task_batch(grid_ctrl.task_stride);
   grid_ctrl.task_groups = 2;

   struct panvk_mesh_layout layout = {0};
   const char *reason = NULL;

   CHECK(panvk_nir_lower_mesh_main(nir, &grid_loader, true, &layout, &reason),
         "%s: the main lowering refused the shader (%s)", name,
         reason ? reason : "no reason");

   const struct grid_invocation inv = {
      .dispatched = 0,
      .local = 0,
      .count_vtx_base = count_vtx_base(nir),
   };

   nir_shader *s = nir_shader_clone(NULL, nir);

   substitute_and_fold(s, &inv);

   /* 控制块折成常数之后核对查找的初值：2 条记录的上下界是 0 与 1。 */
   check_bound_init(s, 2, "records", name);

   nir_loop *loop = first_loop_in_list(&nir_shader_get_entrypoint(s)->body);
   nir_phi_instr *lo_phi, *hi_phi;

   CHECK(loop != NULL, "%s: no task lookup loop", name);
   if (loop != NULL && find_bound_phis(loop, &lo_phi, &hi_phi, name)) {
      /* 命中记录号 2：两个 phi 的结果都代成 2，查找之后的算式成常数。 */
      set_bound_phis(loop, lo_phi, hi_phi, 2, 2);
      substitute_and_fold(s, &inv);

      const uint64_t prev_lo =
         GRID_HEAP_BASE + grid_ctrl.task_off + (uint64_t)grid_ctrl.task_stride;
      const uint64_t prev_hi = prev_lo + grid_ctrl.task_stride;

      CHECK(has_global_load_in(s, prev_lo, prev_hi),
            "%s: no read of the previous record's count in heap offset "
            "[%" PRIu64 ", %" PRIu64 "), the record index wrapped",
            name, prev_lo - GRID_HEAP_BASE, prev_hi - GRID_HEAP_BASE);
   }

   ralloc_free(s);
   ralloc_free(nir);
}

int
main(void)
{
   /* SPIR-V 的解析要用 glsl 类型表，进程里第一次解析之前要初始化一次（驱动在建设备
    * 时做同一件事）。 */
   glsl_type_singleton_init_or_ref();

   for (unsigned i = 0; i < ARRAY_SIZE(mesh_cases); i++) {
      test_case(&mesh_cases[i]);
      fflush(stdout);
   }

   test_grid_423();
   fflush(stdout);

   test_max_vertices_reject();
   fflush(stdout);

   test_task_payload();
   fflush(stdout);

   test_count_words_shared();
   fflush(stdout);

   test_rast_compact();
   fflush(stdout);

   test_rast_multiview();
   fflush(stdout);

   test_task_record_lookup();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);

   glsl_type_singleton_decref();
   return failures ? 1 : 0;
}


