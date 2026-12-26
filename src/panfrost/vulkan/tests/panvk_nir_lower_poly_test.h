/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 几何着色器各段与软件顶点着色器离线编译单测的共享头。
 */
// 文档：VK-RAST-FILL

#ifndef PANVK_NIR_LOWER_POLY_TEST_H
#define PANVK_NIR_LOWER_POLY_TEST_H

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "gallium/include/pipe/p_defines.h"
/* mesa 的 nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop
#include "compiler/nir/nir_xfb_info.h"
#include "compiler/spirv/nir_spirv.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir.h"
#include "panfrost/compiler/pan_nir_poly.h"
#include "util/bitscan.h"
#include "util/format/u_format.h"

#include "poly/geometry.h"
#include "poly/nir/poly_nir.h"
#include "poly/tessellator.h"

#include "panvk_clip_cull.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_nir_lower_poly.h"
#include "panvk_passthrough_gs.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_tess.h"
#include "panvk_view_index.h"

/* 本开发板的 GPU_ID（arch 10、PROD 0x6、VER 0x700），
 * 编 v10 的架构分支与型号表都用它。 */
#define BOARD_GPU_ID 0xa8670005u
#define GPU_ARCH     10u

extern int failures;

/* 断言失败时立刻把消息刷出去：后面的用例可能触发后端的断言而中止，缓冲里的
 * 失败消息会丢。
 */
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

/* 单测里代替图形 sysval 的推常量位置。驱动传的是 SYSVALS_PUSH_CONST_BASE 与各
 * sysval 的偏移，这些值要按架构编的驱动头才有。实例基数在驱动里是
 * vs_sw.instance_base。 */
#define TEST_SYSVAL_BASE        256u

struct write_stats {
   unsigned store, store_guarded;
   unsigned atomic_unused, atomic_unused_guarded;
   unsigned atomic_used, atomic_used_guarded;
};

/* 细分参数缓冲的替身地址，与 substitute_sysvals_for_test 用的是同一个值。 */
#define TESS_PARAM_TEST_ADDR 0x40000000ull

/* 逐顶点输出：位置（gl_Position）与 location 0 的 v_col */
#define TCS_PER_VERTEX_OUT                                                     \
   (VARYING_BIT_POS | BITFIELD64_BIT(VARYING_SLOT_VAR0))

/* vkgeom 的 tess_tesc.tesc 从推常量取细分级别：pc.outer 是 vec4，pc.inner 也是
 * vec4（只用前两个分量），共 32 字节。这里按同一个布局代入。 */
struct tess_pc {
   float outer[4];
   float inner[2];
};

/* 相邻调用与补丁常量用例的缓冲替身地址。前两个是参数缓冲里的缓冲指针值（控制点
 * 缓冲是 poly_tess_params::tcs_buffer，顶点输出缓冲是 poly_vertex_params::output_buffer），
 * 范围互不重叠，收集到的常数地址按范围分得开；后两个是参数缓冲自身的内联地址，
 * 与 substitute_sysvals_for_test 用的值相同。
 */
#define VERTEX_OUT_TEST_ADDR  0x60000000ull
#define TCS_OUT_TEST_ADDR     0x50000000ull
#define VERTEX_PARAM_TEST_ADDR 0x10000000ull
/* 几何链 count 段的计数缓冲与主段的输出索引缓冲（poly_geometry_params 里的两个
 * 指针值），范围与上面四个不重叠。 */
#define COUNT_BUF_TEST_ADDR   0x70000000ull
#define OUTPUT_INDEX_TEST_ADDR 0x80000000ull

/* 把一个参数缓冲里的字段取出的常数换成常数：s 是程序，base 是参数缓冲自身的内联
 * 地址（与 substitute_sysvals_for_test 用的值相同）。字段的地址由 offsetof 拼出来，
 * value 是驱动在绘制时填的取值。后缀 _FIELD 三个宏只认用例里叫 nir 的程序。
 */
#define SUBSTITUTE_PARAM_FIELD(s, base, type, field, value, bit_size)          \
   substitute_param_imm((s), (base) + offsetof(type, field), (value),          \
                        (bit_size))

#define SUBSTITUTE_TESS_FIELD(field, value, bit_size)                          \
   SUBSTITUTE_PARAM_FIELD(nir, TESS_PARAM_TEST_ADDR, struct poly_tess_params,    \
                          field, (value), (bit_size))

#define SUBSTITUTE_VP_FIELD(field, value, bit_size)                            \
   SUBSTITUTE_PARAM_FIELD(nir, VERTEX_PARAM_TEST_ADDR,                           \
                          struct poly_vertex_params, field, (value), (bit_size))

/* 几何参数缓冲自身的内联地址，与 substitute_sysvals_for_test 用的是同一个值。 */
#define GEO_PARAM_TEST_ADDR 0x20000000ull

#define SUBSTITUTE_GP_FIELD(field, value, bit_size)                            \
   SUBSTITUTE_PARAM_FIELD(nir, GEO_PARAM_TEST_ADDR,                              \
                          struct poly_geometry_params, field, (value),           \
                          (bit_size))

/* 程序里全局读写指令的常数地址。代完参数缓冲字段与线程号之后，控制点缓冲与顶点
 * 输出缓冲上的访问地址都是常数；不是常数的留着不记（坐标缓冲那几条的地址里有堆
 * 分配的偏移，用例不判它们）。
 */
struct global_addrs {
   uint64_t load[32];
   unsigned nr_loads;
   uint64_t store[32];
   unsigned nr_stores;
};

/* ---- 主文件导出的共用辅助函数 ---- */

int
glsl_type_size(const struct glsl_type *type, bool bindless);
void
dump_nir(nir_shader *s, const char *where);
nir_shader *
spirv_to_nir_for_test(const uint32_t *words, unsigned word_count,
                      mesa_shader_stage stage);
void
vk_nir_cleanup_for_test(nir_shader *nir);
nir_shader *
spirv_to_nir_vk_for_test(const uint32_t *words, unsigned word_count,
                         mesa_shader_stage stage);
void
check_leftover_intrinsics(nir_shader *s, bool allow_sysvals, const char *where);
void
check_all_sysvals_exercised(void);
void
substitute_sysvals_for_test_with(nir_shader *s, uint32_t provoking_last,
                                 uint32_t rasterization_stream);
void
substitute_sysvals_for_test(nir_shader *s);
void
compile_v10_postprocessed(nir_shader *s, bool no_idvs, bool allow_empty,
                          const char *where);
void
compile_v10(nir_shader *s, bool no_idvs, bool allow_empty, const char *where);
unsigned
count_viewport_sysvals(nir_shader *s);
bool
lower_vs_input_to_attribute(nir_builder *b, nir_intrinsic_instr *intr,
                            UNUSED void *data);
unsigned
lower_vs_sw_for_test_with(nir_shader *vs, uint32_t instance_base);
void
lower_vs_sw_for_test(nir_shader *vs);
void
inject_global_store(nir_shader *s);
void
inject_global_atomic(nir_shader *s, bool used);
bool
if_tests_position_stage(nir_if *nif);
bool
if_tests_thread_grid(nir_if *nif);
void
count_rast_writes(nir_shader *s, bool (*guard)(nir_if *),
                  struct write_stats *st);
void
count_app_writes(nir_shader *s, bool (*guard)(nir_if *), struct write_stats *st);
unsigned
count_external_writes(nir_shader *s);
void
count_global_stores(nir_shader *s, unsigned *total, unsigned *unguarded);
void
check_rast_outputs_io16(nir_shader *s, struct panvk_io16_slots io16);
void
check_rast_outputs(nir_shader *s);
unsigned
count_intrinsics(nir_shader *s, nir_intrinsic_op op);
void
free_segs(struct panvk_gs_nir *segs);
nir_shader *
tess_prepare(const uint32_t *spv, unsigned words, mesa_shader_stage stage);
void
tess_lower_io(nir_shader *nir);
unsigned
count_input_io(nir_shader *s);
unsigned
count_output_io(nir_shader *s);
void
substitute_tess_pc(nir_shader *s, const struct tess_pc *pc);
unsigned
count_push_const_loads(nir_shader *s);
bool
has_constant_global_store_float(nir_shader *s, float want);
bool
has_constant_global_store_uint(nir_shader *s, uint32_t want);
void
finish_tcs_and_compile(nir_shader *nir, const char *where);
unsigned
count_output_stores(nir_shader *s, gl_varying_slot location);
bool
has_output_store(nir_shader *s, gl_varying_slot location);
bool
has_constant_output_component(nir_shader *s, float want);
unsigned
substitute_param_imm(nir_shader *s, uint64_t addr, uint64_t value,
                     unsigned bit_size);
unsigned
substitute_sysval_imm(nir_shader *s, nir_intrinsic_op op, uint32_t x,
                      uint32_t y, uint32_t z);
void
substitute_undef_with_zero(nir_shader *s);
void
fold_constants_to_fixpoint(nir_shader *s);
unsigned
count_intrinsic(nir_shader *s, nir_intrinsic_op op);
unsigned
count_workgroup_barriers(nir_shader *s);
unsigned
count_v10_barrier_instrs(const struct util_dynarray *binary);
void
collect_global_addrs(nir_shader *s, struct global_addrs *out);
bool
addrs_has_load(const struct global_addrs *a, uint64_t want);
bool
addrs_has_store(const struct global_addrs *a, uint64_t want);
bool
same_global_addrs(const struct global_addrs *a, const struct global_addrs *b,
                  const char **what, uint64_t *got, uint64_t *want);
uint64_t
tcs_out_test_addr(unsigned patch, unsigned vtx, gl_varying_slot location,
                  unsigned nr_patch_out, unsigned patch_size, uint64_t mask);
bool
global_store_channel_is(nir_shader *s, uint64_t addr, unsigned channel,
                        float want);

/* ---- panvk_nir_lower_poly_test_swvs.c ---- */

void
test_software_vs(void);
void
test_sw_vs_position_board(void);
void
test_sw_vs_instance_attribs(void);
void
test_wg_z_ignored_sw_vs(void);
void
test_sw_vs_instance_chunks(void);
void
test_wg_z_ignored_tcs(void);
void
test_wg_z_ignored_gs(void);
void
test_wg_fold_restores_instances(void);

/* ---- panvk_nir_lower_poly_test_gs.c ---- */

void
test_geometry_shader(void);
void
test_stat_query_address(void);
void
test_fs_stats(void);
void
test_empty_compute_shader(void);
void
test_poly_dynamic_values(void);
void
test_ro_to_rw(void);

/* ---- panvk_nir_lower_poly_test_tess.c ---- */

void
test_tess_control_shader(void);
void
test_tess_levels(void);
void
test_tess_patch_vertices_dynamic(void);
void
test_tess_eval_shader(void);
void
test_tes_primid_sw(void);
void
test_tes_primid_hw(void);
void
test_gs_primid(void);
void
test_tess_clip_cull_distance(void);
void
test_tes_execution_modes(void);
void
test_tess_serialize(void);
void
test_tess_variants_needed(void);
void
test_tess_info_merge(void);
void
test_tess_merge_nir_info(void);
void
test_tes_point_mode_no_outputs(void);
void
test_tes_domain_spacings(void);

/* ---- panvk_nir_lower_poly_test_tess_cs.c ---- */

void
test_tess_control_neighbors(void);
void
test_tess_control_barrier(void);
void
test_tess_control_patch_constants(void);
void
test_tess_eval_patch_constants(void);

/* ---- panvk_nir_lower_poly_test_io16.c ---- */

void
test_gs_rast_point_size(void);
void
test_io16(void);

/* ---- panvk_nir_lower_poly_test_expand.c ---- */

void
test_view_index_non_multiview(void);
void
test_gs_expand_off(void);
void
test_gs_expand_strip(void);
void
test_gs_expand_lines(void);
void
test_gs_expand_points(void);
void
test_rast_corner_first(void);
void
test_gs_expand_xfb(void);

#endif /* PANVK_NIR_LOWER_POLY_TEST_H */
