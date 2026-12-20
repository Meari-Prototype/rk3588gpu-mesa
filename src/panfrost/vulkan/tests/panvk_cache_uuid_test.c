/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * driver_build_sha 布局快照（panvk_cache_uuid.h）的主机单测。
 *
 * 按 PAN_ARCH=10 编译，核对五项：
 *   1. 编出的快照（panvk_shader_layout_compiled）与下面手写的当前布局逐项相同。
 *      序列化的任何结构的布局改变时这一项失败，提醒维护者更新快照与本表，并判断
 *      是否还要递增 PANVK_SHADER_BINARY_FORMAT_VERSION（判断方法见
 *      panvk_cache_uuid.h 开头的说明）。
 *   2. 快照的每组结构列出了该结构的全部成员。成员清单由 clang 的
 *      __builtin_dump_struct 输出，逐个在快照里查找。在填充字节里新增的成员不改变
 *      已列成员的偏移与尺寸，第 1 项无法查出，仅这一项能查出。
 *   3. 同一份布局求两次 driver_build_sha，结果相同。
 *   4. 与当前布局仅差一处嵌套成员的两份布局，driver_build_sha 都与当前布局不同：
 *      交换 bifrost_shader_info 的 wait_6 与 wait_7；在 pan_shader_info 的
 *      fs.untyped_color_outputs 之后的填充字节里新增一个 bool。两种改动都不改变
 *      结构的尺寸，也不改变 pan_shader_info 顶层成员的偏移。
 *   5. Windows 上 pipelineCacheUUID 与 shaderBinaryUUID 的摘要计入模块标识、
 *      盘上缓存的驱动标识串同样计入：模块标识相同的两次结果相同，另一个标识结果
 *      不同；driver_build_sha（driverUUID 的来源）不随模块标识变化。
 * driver_build_sha 由驱动的同一函数 panvk_driver_build_sha 按 Windows 的种子
 * PANVK_WIN_BUILD_ID_SEED 计算。手写的布局是 x86_64 主机上的取值，本测试仅在
 * x64 主机上运行。不创建设备。
 */
// 文档：UMC-CC-DISK

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "panvk_cache_uuid.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 手写的当前布局（x86_64 主机，PAN_ARCH=10），次序与 panvk_shader_layout_compiled
 * 相同。每项依次是名字、偏移、尺寸与个数，含义见 struct panvk_layout_field。 */
static const struct panvk_layout_field current_fields[] = {
   {"struct panvk_shader_variant.info", 0, 2024, 1},
   {"struct panvk_shader_variant.fau", 0, 20, 1},
   {"struct panvk_shader_variant.cs.local_size", 0, 12, 1},
   {"struct panvk_shader_variant.fs.input_attachment_read", 0, 4, 1},
   {"struct panvk_shader_variant.fs.flat_inputs", 0, 8, 1},
   {"struct panvk_shader.gs_info", 0, 104, 1},
   {"struct panvk_shader.xfb_stride", 0, 2, 4},
   {"struct panvk_shader_desc_info.dyn_bufs.map", 0, 4, 24},
   {"struct pan_shader_info", 0, 2024, 1},
   {"struct pan_shader_info.stage", 0, 4, 1},
   {"struct pan_shader_info.work_reg_count", 4, 4, 1},
   {"struct pan_shader_info.tls_size", 8, 4, 1},
   {"struct pan_shader_info.wls_size", 12, 4, 1},
   {"struct pan_shader_info.stats", 16, 68, 1},
   {"struct pan_shader_info.stats_idvs_varying", 84, 68, 1},
   {"struct pan_shader_info.preload", 152, 8, 1},
   {"struct pan_shader_info.fau_consts_count", 160, 4, 1},
   {"struct pan_shader_info.fau_consts", 164, 4, 128},
   {"struct pan_shader_info.fs", 680, 20, 1},
   {"struct pan_shader_info.fs.reads_frag_coord", 680, 1, 1},
   {"struct pan_shader_info.fs.reads_point_coord", 681, 1, 1},
   {"struct pan_shader_info.fs.reads_primitive_id", 682, 1, 1},
   {"struct pan_shader_info.fs.reads_face", 683, 1, 1},
   {"struct pan_shader_info.fs.can_discard", 684, 1, 1},
   {"struct pan_shader_info.fs.writes_depth", 685, 1, 1},
   {"struct pan_shader_info.fs.writes_stencil", 686, 1, 1},
   {"struct pan_shader_info.fs.writes_coverage", 687, 1, 1},
   {"struct pan_shader_info.fs.sidefx", 688, 1, 1},
   {"struct pan_shader_info.fs.sample_shading", 689, 1, 1},
   {"struct pan_shader_info.fs.early_fragment_tests", 690, 1, 1},
   {"struct pan_shader_info.fs.can_early_z", 691, 1, 1},
   {"struct pan_shader_info.fs.can_fpk", 692, 1, 1},
   {"struct pan_shader_info.fs.untyped_color_outputs", 693, 1, 1},
   {"struct pan_shader_info.fs.outputs_read", 696, 4, 1},
   {"struct pan_shader_info.vs", 680, 32, 1},
   {"struct pan_shader_info.vs.writes_point_size", 680, 1, 1},
   {"struct pan_shader_info.vs.needs_extended_fifo", 681, 1, 1},
   {"struct pan_shader_info.vs.no_psiz_offset", 684, 4, 1},
   {"struct pan_shader_info.vs.idvs", 688, 1, 1},
   {"struct pan_shader_info.vs.secondary_enable", 689, 1, 1},
   {"struct pan_shader_info.vs.secondary_offset", 692, 4, 1},
   {"struct pan_shader_info.vs.secondary_work_reg_count", 696, 4, 1},
   {"struct pan_shader_info.vs.secondary_preload", 704, 8, 1},
   {"struct pan_shader_info.cs", 680, 1, 1},
   {"struct pan_shader_info.cs.allow_merging_workgroups", 680, 1, 1},
   {"struct pan_shader_info.contains_barrier", 712, 1, 1},
   {"struct pan_shader_info.separable", 713, 1, 1},
   {"struct pan_shader_info.writes_global", 714, 1, 1},
   {"struct pan_shader_info.outputs_written", 720, 8, 1},
   {"struct pan_shader_info.ftz_fp16", 728, 1, 1},
   {"struct pan_shader_info.ftz_fp32", 729, 1, 1},
   {"struct pan_shader_info.has_shader_clk_instr", 730, 1, 1},
   {"struct pan_shader_info.sampler_count", 732, 4, 1},
   {"struct pan_shader_info.texture_count", 736, 4, 1},
   {"struct pan_shader_info.ubo_count", 740, 4, 1},
   {"struct pan_shader_info.attributes_read_count", 744, 4, 1},
   {"struct pan_shader_info.attribute_count", 748, 4, 1},
   {"struct pan_shader_info.attributes_read", 752, 4, 1},
   {"struct pan_shader_info.images_used", 760, 8, 1},
   {"struct pan_shader_info.varyings", 768, 608, 1},
   {"struct pan_shader_info.varyings.input_count", 768, 4, 1},
   {"struct pan_shader_info.varyings.input", 772, 8, 37},
   {"struct pan_shader_info.varyings.output_count", 1068, 4, 1},
   {"struct pan_shader_info.varyings.output", 1072, 8, 37},
   {"struct pan_shader_info.varyings.noperspective", 1368, 4, 1},
   {"struct pan_shader_info.varyings.fixed_varyings", 1372, 4, 1},
   {"struct pan_shader_info.push", 1376, 516, 1},
   {"struct pan_shader_info.ubo_mask", 1892, 4, 1},
   {"struct pan_shader_info.quirk_no_auto32", 1896, 1, 1},
   {"struct pan_shader_info.bifrost", 1900, 124, 1},
   {"struct pan_shader_info.midgard", 1900, 8, 1},
   {"struct pan_stats", 0, 68, 1},
   {"struct pan_stats.isa", 0, 4, 1},
   {"struct pan_stats.midgard", 4, 28, 1},
   {"struct pan_stats.bifrost", 4, 64, 1},
   {"struct pan_stats.valhall", 4, 64, 1},
   {"struct midgard_stats", 0, 28, 1},
   {"struct midgard_stats.inst", 0, 4, 1},
   {"struct midgard_stats.bundles", 4, 4, 1},
   {"struct midgard_stats.registers", 8, 2, 1},
   {"struct midgard_stats.threads", 10, 2, 1},
   {"struct midgard_stats.quadwords", 12, 4, 1},
   {"struct midgard_stats.loops", 16, 4, 1},
   {"struct midgard_stats.spills", 20, 4, 1},
   {"struct midgard_stats.fills", 24, 4, 1},
   {"struct bifrost_stats", 0, 64, 1},
   {"struct bifrost_stats.instrs", 0, 4, 1},
   {"struct bifrost_stats.tuples", 4, 4, 1},
   {"struct bifrost_stats.clauses", 8, 4, 1},
   {"struct bifrost_stats.cycles", 12, 4, 1},
   {"struct bifrost_stats.arith", 16, 4, 1},
   {"struct bifrost_stats.t", 20, 4, 1},
   {"struct bifrost_stats.ldst", 24, 4, 1},
   {"struct bifrost_stats.v", 28, 4, 1},
   {"struct bifrost_stats.preloads", 32, 2, 1},
   {"struct bifrost_stats.threads", 34, 2, 1},
   {"struct bifrost_stats.code_size", 36, 4, 1},
   {"struct bifrost_stats.loops", 40, 4, 1},
   {"struct bifrost_stats.spills", 44, 4, 1},
   {"struct bifrost_stats.fills", 48, 4, 1},
   {"struct bifrost_stats.spill_cost", 52, 4, 1},
   {"struct bifrost_stats.registers_used", 56, 4, 1},
   {"struct bifrost_stats.uniforms_used", 60, 4, 1},
   {"struct valhall_stats", 0, 64, 1},
   {"struct valhall_stats.instrs", 0, 4, 1},
   {"struct valhall_stats.cycles", 4, 4, 1},
   {"struct valhall_stats.fma", 8, 4, 1},
   {"struct valhall_stats.cvt", 12, 4, 1},
   {"struct valhall_stats.sfu", 16, 4, 1},
   {"struct valhall_stats.v", 20, 4, 1},
   {"struct valhall_stats.t", 24, 4, 1},
   {"struct valhall_stats.ls", 28, 4, 1},
   {"struct valhall_stats.code_size", 32, 4, 1},
   {"struct valhall_stats.threads", 36, 2, 1},
   {"struct valhall_stats.loops", 40, 4, 1},
   {"struct valhall_stats.spills", 44, 4, 1},
   {"struct valhall_stats.fills", 48, 4, 1},
   {"struct valhall_stats.spill_cost", 52, 4, 1},
   {"struct valhall_stats.registers_used", 56, 4, 1},
   {"struct valhall_stats.uniforms_used", 60, 4, 1},
   {"struct pan_shader_varying", 0, 8, 1},
   {"struct pan_shader_varying.location", 0, 4, 1},
   {"struct pan_shader_varying.format", 4, 4, 1},
   {"struct pan_ubo_push", 0, 516, 1},
   {"struct pan_ubo_push.count", 0, 4, 1},
   {"struct pan_ubo_push.words", 4, 4, 128},
   {"struct pan_ubo_word", 0, 4, 1},
   {"struct pan_ubo_word.ubo", 0, 2, 1},
   {"struct pan_ubo_word.offset", 2, 2, 1},
   {"struct bifrost_shader_info", 0, 124, 1},
   {"struct bifrost_shader_info.blend", 0, 8, 8},
   {"struct bifrost_shader_info.blend_src1_type", 64, 4, 1},
   {"struct bifrost_shader_info.wait_6", 68, 1, 1},
   {"struct bifrost_shader_info.wait_7", 69, 1, 1},
   {"struct bifrost_shader_info.messages", 72, 24, 2},
   {"struct bifrost_shader_info.uses_flat_shading", 120, 1, 1},
   {"struct bifrost_shader_blend_info", 0, 8, 1},
   {"struct bifrost_shader_blend_info.type", 0, 4, 1},
   {"struct bifrost_shader_blend_info.return_offset", 4, 4, 1},
   {"struct bifrost_message_preload", 0, 24, 1},
   {"struct bifrost_message_preload.enabled", 0, 1, 1},
   {"struct bifrost_message_preload.varying_index", 4, 4, 1},
   {"struct bifrost_message_preload.fp16", 8, 1, 1},
   {"struct bifrost_message_preload.num_components", 12, 4, 1},
   {"struct bifrost_message_preload.texture", 16, 1, 1},
   {"struct bifrost_message_preload.skip", 17, 1, 1},
   {"struct bifrost_message_preload.zero_lod", 18, 1, 1},
   {"struct bifrost_message_preload.texture_index", 20, 4, 1},
   {"struct midgard_shader_info", 0, 8, 1},
   {"struct midgard_shader_info.first_tag", 0, 4, 1},
   {"struct midgard_shader_info.vs", 4, 1, 1},
   {"struct midgard_shader_info.vs.reads_raw_vertex_id", 4, 1, 1},
   {"struct panvk_shader_fau_info", 0, 20, 1},
   {"struct panvk_shader_fau_info.used_sysvals", 0, 4, 2},
   {"struct panvk_shader_fau_info.used_push_consts", 8, 4, 1},
   {"struct panvk_shader_fau_info.sysval_count", 12, 4, 1},
   {"struct panvk_shader_fau_info.total_count", 16, 4, 1},
   {"struct pan_compute_dim", 0, 12, 1},
   {"struct pan_compute_dim.x", 0, 4, 1},
   {"struct pan_compute_dim.y", 4, 4, 1},
   {"struct pan_compute_dim.z", 8, 4, 1},
   {"struct poly_gs_info", 0, 104, 1},
   {"struct poly_gs_info.mode", 0, 4, 1},
   {"struct poly_gs_info.count_words", 4, 4, 1},
   {"struct poly_gs_info.max_indices", 8, 4, 1},
   {"struct poly_gs_info.xfb", 12, 1, 1},
   {"struct poly_gs_info.prefix_sum", 13, 1, 1},
   {"struct poly_gs_info.multistream", 14, 1, 1},
   {"struct poly_gs_info.shape", 16, 4, 1},
   {"struct poly_gs_info.topology", 20, 1, 64},
   {"struct poly_gs_info.atomic_result_words", 84, 4, 1},
   {"struct poly_gs_info.index_value_stride", 88, 4, 1},
   {"struct poly_gs_info.patch_vertices", 92, 4, 1},
   {"struct poly_gs_info.rast_expand_vertices", 96, 4, 1},
   {"struct poly_gs_info.rast_expand_prims", 100, 4, 1},
   {"nir_xfb_info", 0, 24, 1},
   {"nir_xfb_info.buffers_written", 0, 1, 1},
   {"nir_xfb_info.streams_written", 1, 1, 1},
   {"nir_xfb_info.buffers", 2, 4, 4},
   {"nir_xfb_info.buffer_to_stream", 18, 1, 4},
   {"nir_xfb_info.output_count", 22, 2, 1},
   {"nir_xfb_info.outputs", 24, 16, 0},
   {"nir_xfb_buffer_info", 0, 4, 1},
   {"nir_xfb_buffer_info.stride", 0, 2, 1},
   {"nir_xfb_buffer_info.varying_count", 2, 2, 1},
   {"nir_xfb_output_info", 0, 16, 1},
   {"nir_xfb_output_info.buffer", 0, 1, 1},
   {"nir_xfb_output_info.offset", 2, 2, 1},
   {"nir_xfb_output_info.location", 4, 1, 1},
   {"nir_xfb_output_info.data_is_16bit", 5, 1, 1},
   {"nir_xfb_output_info.high_16bits", 6, 1, 1},
   {"nir_xfb_output_info.mediump", 7, 1, 1},
   {"nir_xfb_output_info.mediump_upconvert_type", 8, 4, 1},
   {"nir_xfb_output_info.component_mask", 12, 1, 1},
   {"nir_xfb_output_info.component_offset", 13, 1, 1},
};

#define CURRENT_FIELD_COUNT ARRAY_SIZE(current_fields)

static const struct panvk_shader_layout_snapshot current_layout = {
   .fields = current_fields,
   .field_count = CURRENT_FIELD_COUNT,
};

static bool
field_equal(const struct panvk_layout_field *a,
            const struct panvk_layout_field *b)
{
   return strcmp(a->name, b->name) == 0 && a->offset == b->offset &&
          a->size == b->size && a->count == b->count;
}

static void
print_field(const char *label, const struct panvk_layout_field *field)
{
   if (field == NULL)
      printf("  %s (none)\n", label);
   else
      printf("  %s {\"%s\", %u, %u, %u}\n", label, field->name, field->offset,
             field->size, field->count);
}

/* 第 1 项：编出的快照与手写的当前布局逐项相同。不同时最多列出前 16 处。 */
static void
check_compiled_matches_current(void)
{
   const struct panvk_shader_layout_snapshot *compiled =
      panvk_shader_layout_compiled();
   const uint32_t n = MAX2(compiled->field_count, current_layout.field_count);
   unsigned mismatches = 0;

   for (uint32_t i = 0; i < n; i++) {
      const struct panvk_layout_field *c =
         i < compiled->field_count ? &compiled->fields[i] : NULL;
      const struct panvk_layout_field *e =
         i < current_layout.field_count ? &current_fields[i] : NULL;

      if (c != NULL && e != NULL && field_equal(c, e))
         continue;

      if (mismatches++ < 16) {
         printf("FAIL layout entry %u differs:\n", i);
         print_field("compiled", c);
         print_field("expected", e);
      }
   }

   CHECK(mismatches == 0,
         "%u of %u layout entries differ: a serialized shader structure "
         "changed; update the snapshot in panvk_cache_uuid.h and the table in "
         "this test, and increment PANVK_SHADER_BINARY_FORMAT_VERSION if the "
         "serialized meaning changed as well",
         mismatches, n);

   if (mismatches == 0)
      printf("panvk_cache_uuid: compiled layout matches the expected table "
             "(%u entries)\n",
             n);
}

static bool
layout_has(const struct panvk_shader_layout_snapshot *layout, const char *name)
{
   for (uint32_t i = 0; i < layout->field_count; i++) {
      if (strcmp(layout->fields[i].name, name) == 0)
         return true;
   }

   return false;
}

#if __has_builtin(__builtin_dump_struct)

#define DUMP_MAX_DEPTH 4

/* 列出一组结构的成员时的状态 */
struct dump_state {
   /* 结构名，与快照里结构本身那一项的名字相同 */
   const char *group;
   const struct panvk_shader_layout_snapshot *layout;
   /* 当前成员从外到内各层的成员名 */
   const char *path[DUMP_MAX_DEPTH];
   /* 不为 0 时，比这一层深的成员属于另列一组的结构，由那一组核对，这里跳过 */
   unsigned skip_below;
   unsigned members;
};

/*
 * 数组元素的类型是否为标量。clang 按源码的写法输出类型名，不展开 typedef，因此
 * 按名字判定：enum、指针与下表列出的标量类型名是标量；其余类型名一律当作结构或
 * 联合体，要求另列一组。新增元素为标量 typedef 的数组时，把类型名加进下表。
 */
static bool
is_scalar_type(const char *type)
{
   static const char *const scalars[] = {
      "_Bool",    "bool",          "char",     "signed char", "unsigned char",
      "short",    "unsigned short", "int",     "unsigned int", "unsigned",
      "long",     "unsigned long", "long long", "unsigned long long",
      "float",    "double",        "int8_t",   "uint8_t",     "int16_t",
      "uint16_t", "int32_t",       "uint32_t", "int64_t",     "uint64_t",
   };
   const size_t len = strlen(type);

   if (strncmp(type, "enum ", 5) == 0 || (len > 0 && type[len - 1] == '*'))
      return true;

   for (unsigned i = 0; i < ARRAY_SIZE(scalars); i++) {
      if (strcmp(type, scalars[i]) == 0)
         return true;
   }

   return false;
}

/*
 * __builtin_dump_struct 的回调。clang 19 对每个成员先调用一次，格式串以
 * "%s%s %s =" 开头，前三个参数依次是缩进（每层两个空格）、类型名与成员名；成员是
 * 结构或联合体时格式串到 "=" 为止，随后逐个列出它的成员。匿名联合体的成员直接
 * 列在外层，与快照的写法（例如 fs.outputs_read）一致。数组不展开，仅输出类型名，
 * 例如 "struct pan_shader_varying[37]"。其余调用（大括号与取值）不含成员信息，
 * 忽略。没有识别出任何成员时（输出格式改变），check_member_coverage 报告失败。
 */
static int
dump_member(struct dump_state *st, const char *fmt, ...)
{
   static const char member_prefix[] = "%s%s %s =";
   const size_t prefix_len = strlen(member_prefix);

   if (strncmp(fmt, member_prefix, prefix_len) != 0)
      return 0;

   va_list ap;
   va_start(ap, fmt);
   const char *indent = va_arg(ap, const char *);
   const char *type = va_arg(ap, const char *);
   const char *name = va_arg(ap, const char *);
   va_end(ap);

   const unsigned depth = strlen(indent) / 2;
   const bool is_record = fmt[prefix_len] == '\0';

   if (st->skip_below != 0 && depth > st->skip_below)
      return 0;
   st->skip_below = 0;

   if (depth == 0 || depth > DUMP_MAX_DEPTH) {
      CHECK(false, "%s: member %s at unexpected depth %u", st->group, name,
            depth);
      return 0;
   }

   st->path[depth - 1] = name;
   st->members++;

   char full[256];
   int len = snprintf(full, sizeof(full), "%s", st->group);
   for (unsigned i = 0; i < depth && len < (int)sizeof(full); i++)
      len += snprintf(full + len, sizeof(full) - len, ".%s", st->path[i]);

   CHECK(layout_has(st->layout, full),
         "member %s (%s) is not in the layout snapshot", full, type);

   /* 另列一组的嵌套结构由那一组核对；没有分组的（匿名结构）在这里逐个核对 */
   if (is_record && layout_has(st->layout, type))
      st->skip_below = depth;

   /* 元素不是标量的数组（含 typedef 的结构数组）必须另列一组，否则元素的成员
    * 没有核对 */
   const char *bracket = strchr(type, '[');
   if (!is_record && bracket != NULL) {
      char elem[128];

      snprintf(elem, sizeof(elem), "%.*s", (int)(bracket - type), type);
      if (!is_scalar_type(elem)) {
         CHECK(layout_has(st->layout, elem),
               "element type %s of %s has no group in the layout snapshot",
               elem, full);
      }
   }

   return 0;
}

#define DEFINE_DUMP(fn, type)                                                  \
   static void fn(struct dump_state *st)                                       \
   {                                                                           \
      static type value;                                                       \
      __builtin_dump_struct(&value, dump_member, st);                          \
   }

DEFINE_DUMP(dump_pan_shader_info, struct pan_shader_info)
DEFINE_DUMP(dump_pan_stats, struct pan_stats)
DEFINE_DUMP(dump_midgard_stats, struct midgard_stats)
DEFINE_DUMP(dump_bifrost_stats, struct bifrost_stats)
DEFINE_DUMP(dump_valhall_stats, struct valhall_stats)
DEFINE_DUMP(dump_pan_shader_varying, struct pan_shader_varying)
DEFINE_DUMP(dump_pan_ubo_push, struct pan_ubo_push)
DEFINE_DUMP(dump_pan_ubo_word, struct pan_ubo_word)
DEFINE_DUMP(dump_bifrost_shader_info, struct bifrost_shader_info)
DEFINE_DUMP(dump_bifrost_shader_blend_info, struct bifrost_shader_blend_info)
DEFINE_DUMP(dump_bifrost_message_preload, struct bifrost_message_preload)
DEFINE_DUMP(dump_midgard_shader_info, struct midgard_shader_info)
DEFINE_DUMP(dump_panvk_shader_fau_info, struct panvk_shader_fau_info)
DEFINE_DUMP(dump_pan_compute_dim, struct pan_compute_dim)
DEFINE_DUMP(dump_poly_gs_info, struct poly_gs_info)
DEFINE_DUMP(dump_nir_xfb_info, nir_xfb_info)
DEFINE_DUMP(dump_nir_xfb_buffer_info, nir_xfb_buffer_info)
DEFINE_DUMP(dump_nir_xfb_output_info, nir_xfb_output_info)

static const struct {
   const char *group;
   void (*dump)(struct dump_state *st);
} dump_groups[] = {
   {"struct pan_shader_info", dump_pan_shader_info},
   {"struct pan_stats", dump_pan_stats},
   {"struct midgard_stats", dump_midgard_stats},
   {"struct bifrost_stats", dump_bifrost_stats},
   {"struct valhall_stats", dump_valhall_stats},
   {"struct pan_shader_varying", dump_pan_shader_varying},
   {"struct pan_ubo_push", dump_pan_ubo_push},
   {"struct pan_ubo_word", dump_pan_ubo_word},
   {"struct bifrost_shader_info", dump_bifrost_shader_info},
   {"struct bifrost_shader_blend_info", dump_bifrost_shader_blend_info},
   {"struct bifrost_message_preload", dump_bifrost_message_preload},
   {"struct midgard_shader_info", dump_midgard_shader_info},
   {"struct panvk_shader_fau_info", dump_panvk_shader_fau_info},
   {"struct pan_compute_dim", dump_pan_compute_dim},
   {"struct poly_gs_info", dump_poly_gs_info},
   {"nir_xfb_info", dump_nir_xfb_info},
   {"nir_xfb_buffer_info", dump_nir_xfb_buffer_info},
   {"nir_xfb_output_info", dump_nir_xfb_output_info},
};

/* 第 2 项：快照的每组结构列出了全部成员；快照的每一组在上表里都有列成员的
 * 函数。结构本身那一项的名字不含点号。 */
static void
check_member_coverage(void)
{
   const struct panvk_shader_layout_snapshot *compiled =
      panvk_shader_layout_compiled();
   const int failures_before = failures;
   unsigned members = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(dump_groups); i++) {
      struct dump_state st = {
         .group = dump_groups[i].group,
         .layout = compiled,
      };

      CHECK(layout_has(compiled, st.group),
            "%s is listed in this test but has no group in the snapshot",
            st.group);

      dump_groups[i].dump(&st);

      CHECK(st.members > 0,
            "%s: no member recognized in the __builtin_dump_struct output",
            st.group);
      members += st.members;
   }

   unsigned groups = 0;
   for (uint32_t i = 0; i < compiled->field_count; i++) {
      const char *name = compiled->fields[i].name;
      bool listed = false;

      if (strchr(name, '.') != NULL)
         continue;

      groups++;
      for (unsigned j = 0; j < ARRAY_SIZE(dump_groups); j++)
         listed = listed || strcmp(dump_groups[j].group, name) == 0;

      CHECK(listed, "group %s has no member dump in this test", name);
   }

   if (failures == failures_before)
      printf("panvk_cache_uuid: %u members of %u structures are all in the "
             "snapshot\n",
             members, groups);
}

#else

static void
check_member_coverage(void)
{
   printf("panvk_cache_uuid: member coverage not checked, the compiler has "
          "no __builtin_dump_struct\n");
}

#endif

static void
build_sha(const struct panvk_shader_layout_snapshot *layout,
          unsigned char sha[SHA1_DIGEST_LENGTH])
{
   const struct panvk_shader_layout_snapshot *const layouts[] = {layout};

   panvk_driver_build_sha(PANVK_WIN_BUILD_ID_SEED,
                          sizeof(PANVK_WIN_BUILD_ID_SEED), layouts,
                          ARRAY_SIZE(layouts), sha);
}

static uint32_t
field_index(const struct panvk_layout_field *fields, uint32_t count,
            const char *name)
{
   for (uint32_t i = 0; i < count; i++) {
      if (strcmp(fields[i].name, name) == 0)
         return i;
   }

   CHECK(false, "%s is not in the table", name);
   return 0;
}

/* 第 3、4 项 */
static void
check_build_sha(void)
{
   unsigned char current_a[SHA1_DIGEST_LENGTH];
   unsigned char current_b[SHA1_DIGEST_LENGTH];
   unsigned char compiled_sha[SHA1_DIGEST_LENGTH];
   unsigned char swapped_sha[SHA1_DIGEST_LENGTH];
   unsigned char inserted_sha[SHA1_DIGEST_LENGTH];
   char hex[SHA1_DIGEST_STRING_LENGTH];
   const int failures_before = failures;

   build_sha(&current_layout, current_a);
   build_sha(&current_layout, current_b);
   CHECK(memcmp(current_a, current_b, SHA1_DIGEST_LENGTH) == 0,
         "the same layout gave two different driver_build_sha values");

   build_sha(panvk_shader_layout_compiled(), compiled_sha);
   CHECK(memcmp(current_a, compiled_sha, SHA1_DIGEST_LENGTH) == 0,
         "the compiled layout and the expected table give different "
         "driver_build_sha values");

   /* 布局乙：交换 bifrost_shader_info 的 wait_6 与 wait_7 */
   static struct panvk_layout_field swapped[CURRENT_FIELD_COUNT];
   memcpy(swapped, current_fields, sizeof(current_fields));

   const uint32_t w6 = field_index(swapped, CURRENT_FIELD_COUNT,
                                   "struct bifrost_shader_info.wait_6");
   const uint32_t w7 = field_index(swapped, CURRENT_FIELD_COUNT,
                                   "struct bifrost_shader_info.wait_7");
   const uint32_t w6_offset = swapped[w6].offset;
   swapped[w6].offset = swapped[w7].offset;
   swapped[w7].offset = w6_offset;

   const struct panvk_shader_layout_snapshot swapped_layout = {
      .fields = swapped,
      .field_count = CURRENT_FIELD_COUNT,
   };
   build_sha(&swapped_layout, swapped_sha);
   CHECK(memcmp(current_a, swapped_sha, SHA1_DIGEST_LENGTH) != 0,
         "swapping wait_6 and wait_7 did not change driver_build_sha");

   /* 布局丙：在 fs.untyped_color_outputs 之后的填充字节里新增一个 bool。
    * fs.outputs_read 的偏移与 pan_shader_info 的尺寸都不变。 */
   static struct panvk_layout_field inserted[CURRENT_FIELD_COUNT + 1];
   const uint32_t after =
      field_index(current_fields, CURRENT_FIELD_COUNT,
                  "struct pan_shader_info.fs.untyped_color_outputs");
   const uint32_t outputs_read =
      field_index(current_fields, CURRENT_FIELD_COUNT,
                  "struct pan_shader_info.fs.outputs_read");
   const struct panvk_layout_field added = {
      .name = "struct pan_shader_info.fs.added_flag",
      .offset = current_fields[after].offset + 1,
      .size = 1,
      .count = 1,
   };

   CHECK(added.offset < current_fields[outputs_read].offset,
         "fs.untyped_color_outputs is no longer followed by padding");

   memcpy(inserted, current_fields, (after + 1) * sizeof(inserted[0]));
   inserted[after + 1] = added;
   memcpy(&inserted[after + 2], &current_fields[after + 1],
          (CURRENT_FIELD_COUNT - after - 1) * sizeof(inserted[0]));

   const struct panvk_shader_layout_snapshot inserted_layout = {
      .fields = inserted,
      .field_count = CURRENT_FIELD_COUNT + 1,
   };
   build_sha(&inserted_layout, inserted_sha);
   CHECK(memcmp(current_a, inserted_sha, SHA1_DIGEST_LENGTH) != 0,
         "a bool added after fs.untyped_color_outputs did not change "
         "driver_build_sha");

   /* 这里只计入 v10 一份快照；驱动计入五个架构的快照，实际值与此不同 */
   _mesa_sha1_format(hex, current_a);
   printf("panvk_cache_uuid: seed \"%s\", v10-only digest %s (not the "
          "driver's driver_build_sha, which hashes all five architectures)\n",
          PANVK_WIN_BUILD_ID_SEED, hex);

   if (failures == failures_before) {
      printf("panvk_cache_uuid: the same layout twice and the compiled "
             "layout give the same driver_build_sha\n");
      printf("panvk_cache_uuid: swapped wait_6/wait_7 and an added bool in "
             "the fs padding each change driver_build_sha\n");
   }
}

/* 第 5 项：Windows 上 pipelineCacheUUID 与 shaderBinaryUUID 的摘要计入模块标识
 * （panvk_cache_uuid_hash_module），盘上缓存的驱动标识串同样计入
 * （panvk_disk_cache_driver_key）。两个逻辑的纯函数在这里逐项核：同一模块标识
 * 结果相同，另一个标识结果不同；driver_build_sha（driverUUID 的来源）不经过这两
 * 个函数，同一份布局的结果不变。模块标识本身取摘要的字节，不写死模块文件时间。 */
static void
check_module_identifier(void)
{
   const uint8_t base[4] = {0x11, 0x22, 0x33, 0x44};
   uint8_t identifier_a[SHA1_DIGEST_LENGTH];
   uint8_t identifier_b[SHA1_DIGEST_LENGTH];
   uint8_t uuid_a[SHA1_DIGEST_LENGTH];
   uint8_t uuid_b[SHA1_DIGEST_LENGTH];
   uint8_t uuid_c[SHA1_DIGEST_LENGTH];
   uint8_t build_sha_a[SHA1_DIGEST_LENGTH];
   uint8_t build_sha_b[SHA1_DIGEST_LENGTH];
   char key_a[SHA1_DIGEST_STRING_LENGTH];
   char key_b[SHA1_DIGEST_STRING_LENGTH];
   struct mesa_sha1 ctx;
   const int failures_before = failures;

   for (unsigned i = 0; i < sizeof(identifier_a); i++) {
      identifier_a[i] = (uint8_t)i;
      identifier_b[i] = (uint8_t)i;
   }
   identifier_b[SHA1_DIGEST_LENGTH - 1] ^= 0x01;

   /* UUID 摘要：模块标识相同的两次结果相同，另一个标识结果不同 */
   _mesa_sha1_init(&ctx);
   _mesa_sha1_update(&ctx, base, sizeof(base));
   panvk_cache_uuid_hash_module(&ctx, identifier_a);
   _mesa_sha1_final(&ctx, uuid_a);

   _mesa_sha1_init(&ctx);
   _mesa_sha1_update(&ctx, base, sizeof(base));
   panvk_cache_uuid_hash_module(&ctx, identifier_a);
   _mesa_sha1_final(&ctx, uuid_b);
   CHECK(memcmp(uuid_a, uuid_b, SHA1_DIGEST_LENGTH) == 0,
         "the same module identity gave two different pipeline cache digests");

   _mesa_sha1_init(&ctx);
   _mesa_sha1_update(&ctx, base, sizeof(base));
   panvk_cache_uuid_hash_module(&ctx, identifier_b);
   _mesa_sha1_final(&ctx, uuid_c);
   CHECK(memcmp(uuid_a, uuid_c, SHA1_DIGEST_LENGTH) != 0,
         "a different module identity did not change the pipeline cache digest");

   /* 盘上缓存的驱动标识串：同样的两个输入两次相同，换模块标识后不同 */
   build_sha(&current_layout, build_sha_a);
   panvk_disk_cache_driver_key(build_sha_a, identifier_a, key_a);
   panvk_disk_cache_driver_key(build_sha_a, identifier_a, key_b);
   CHECK(strcmp(key_a, key_b) == 0,
         "the same driver_build_sha and module identity gave two different "
         "driver keys");
   CHECK(strlen(key_a) == SHA1_DIGEST_STRING_LENGTH - 1,
         "the driver key must be %d hexadecimal characters (got %zu)",
         SHA1_DIGEST_STRING_LENGTH - 1, strlen(key_a));

   panvk_disk_cache_driver_key(build_sha_a, identifier_b, key_b);
   CHECK(strcmp(key_a, key_b) != 0,
         "a different module identity did not change the driver key");

   /* driver_build_sha 不随模块标识变化：两次算 driver_build_sha 的输入里都没有它 */
   build_sha(&current_layout, build_sha_b);
   CHECK(memcmp(build_sha_a, build_sha_b, SHA1_DIGEST_LENGTH) == 0,
         "driver_build_sha changed while the module identity changed");

   if (failures == failures_before) {
      printf("panvk_cache_uuid: the same module identity keeps the pipeline "
             "cache digest and the driver key, a different one changes both\n");
      printf("panvk_cache_uuid: driver_build_sha does not include the module "
             "identity\n");
   }
}

int
main(void)
{
   /* Windows 的种子带有格式版本号：版本 14 起编译环境多三个光线追踪调优字节
    * （panvk_shader_compile_env.h），换驱动包后旧管线缓存与着色器二进制一律失效 */
   CHECK(strstr(PANVK_WIN_BUILD_ID_SEED,
                "shader-format-" PANVK_SHADER_BINARY_FORMAT_VERSION_STRING) !=
            NULL,
         "the build-id seed \"%s\" does not carry the shader format version "
         "%s",
         PANVK_WIN_BUILD_ID_SEED, PANVK_SHADER_BINARY_FORMAT_VERSION_STRING);

   check_compiled_matches_current();
   check_member_coverage();
   check_build_sha();
   check_module_identifier();

   if (failures != 0) {
      printf("panvk_cache_uuid: %d failure(s)\n", failures);
      return 1;
   }

   printf("panvk_cache_uuid: all checks passed\n");
   return 0;
}
