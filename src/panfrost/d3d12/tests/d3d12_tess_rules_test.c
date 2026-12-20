/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：D12-GTS-TESS
 */

/*
 * 细分规则头的单测（meson test，套件 d3d12，名称 D12-GTS-TESS (rules)；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 只 include d3d12_tess_rules.h 逐值输入，用例与用例表对应：
 *   - 拓扑换算：15 个拓扑原值逐个核（补丁拓扑 33～64 每补丁 1～32 个控制点，
 *     返回原值减 32；其余基本图元与表外值 0、1、5、10、13、32、65、100 回 0）。
 *   - SPIR-V 读取：手写的最小码流逐字段核（三角/整数/顺时针/3、四边形/分数偶/
 *     逆时针/4、等值线/分数奇/线/2、三角/整数/点模式/1、只有 Triangles 的域段、
 *     几何段五种输入图元各一份）；魔数错、字节长度不是 4 的倍数、头不足 5 个字、
 *     指令字数为 0 与越过码流末尾、没有入口、两个细分入口、同一类执行模式出现
 *     两个不同值各返回对应的原因码；同一输出控制点数写两遍不算冲突；失败时不写
 *     输出参数。外壳与域的 dxc/fxc 语料逐份读取归 d3d12_shader_dxil_test.c 的
 *     细分语料用例，这里只用手写的最小码流。
 *   - 判定：d3d12_tess_check_stages 与 d3d12_tess_check_compat 的每个结果码至少
 *     一个输入；成功的组合覆盖三种域 × 四种输出拓扑里合法的六种、输出控制点 0
 *     （域段输入也是 0）、几何段输入相容的三种与没有几何段；失败组合有只有外壳、
 *     只有域、细分配非补丁拓扑类型（含表外类型 5）、补丁类型没有细分段、外壳
 *     四边形配域三角、外壳输出 4 配域输入 3、线配三角域、三角配等值线、输出
 *     拓扑未写、点模式配几何三角输入、等值线配几何三角输入、带邻接配三角输出、
 *     未知配三角输出。
 */

#include "d3d12_adapter.h"
#include "d3d12_tess_rules.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 手写码流的公共头 5 个字：魔数、版本 1.3、生成器、边界、格式。 */
#define SPIRV_STREAM_HEADER                                                  \
   0x07230203u, 0x00010300u, 0x00080001u, 8u, 0u

/* 名字字符串的码字（UTF-8 加补零，小端）。 */
#define SPIRV_NAME_HS 0x00007368u /* "hs" */
#define SPIRV_NAME_DS 0x00007364u /* "ds" */
#define SPIRV_NAME_GS 0x00007367u /* "gs" */
#define SPIRV_NAME_PS 0x00007370u /* "ps" */

/* 常用指令的码字：OpCapability 17（Shader）、OpEntryPoint 15（模型、入口 id、
 * 一字名字）、OpExecutionMode 16（入口 id、模式，OutputVertices 再带一字面量）。 */
#define SPIRV_CAP_SHADER (2u << 16 | 17u), 1u
#define SPIRV_ENTRY(model, id, name) (4u << 16 | 15u), (model), (id), (name)
#define SPIRV_MODE(id, mode) (3u << 16 | 16u), (id), (mode)
#define SPIRV_MODE_LIT(id, mode, literal)                                    \
   (4u << 16 | 16u), (id), (mode), (literal)

/* 逐字段核对读出的细分段信息（input_control_points 恒为 0，由调用方填）。 */
static void
check_info(const struct d3d12_tess_stage_info *info, enum d3d12_tess_stage stage,
           enum d3d12_tess_domain domain,
           enum d3d12_tess_partitioning partitioning,
           enum d3d12_tess_output_topology output, unsigned output_control_points)
{
   CHECK(info->stage == stage);
   CHECK(info->domain == domain);
   CHECK(info->partitioning == partitioning);
   CHECK(info->output == output);
   CHECK(info->output_control_points == output_control_points);
   CHECK(info->input_control_points == 0);
}

/* ---- 拓扑换算 --------------------------------------------------------------- */

static void
test_topology(void)
{
   static const struct {
      unsigned topology;
      unsigned control_points;
   } cases[] = {
      { 0, 0 },   { 1, 0 },   { 5, 0 },  { 10, 0 },  { 13, 0 },
      { 32, 0 },  { 33, 1 },  { 34, 2 }, { 35, 3 },  { 36, 4 },
      { 48, 16 }, { 63, 31 }, { 64, 32 }, { 65, 0 }, { 100, 0 },
   };
   unsigned i;

   CHECK((unsigned)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH == 4);
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      CHECK(d3d12_tess_patch_control_points(cases[i].topology) ==
            cases[i].control_points);
}

/* ---- SPIR-V 读取：外壳与域段 ------------------------------------------------ */

/* 三角域、整数划分、顺时针、3 个输出控制点（外壳段）。 */
static const uint32_t stream_hull_tri_integer_cw_3[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_CAP_SHADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   SPIRV_MODE_LIT(1, D3D12_TESS_MODE_OUTPUT_VERTICES, 3),
   SPIRV_MODE(1, D3D12_TESS_MODE_TRIANGLES),
   SPIRV_MODE(1, D3D12_TESS_MODE_VERTEX_ORDER_CW),
   SPIRV_MODE(1, D3D12_TESS_MODE_SPACING_EQUAL),
};

/* 四边形域、分数偶、逆时针、4 个输出控制点（域段）。 */
static const uint32_t stream_domain_quad_fractional_even_ccw_4[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_CAP_SHADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_EVALUATION, 1, SPIRV_NAME_DS),
   SPIRV_MODE(1, D3D12_TESS_MODE_VERTEX_ORDER_CCW),
   SPIRV_MODE(1, D3D12_TESS_MODE_QUADS),
   SPIRV_MODE_LIT(1, D3D12_TESS_MODE_OUTPUT_VERTICES, 4),
   SPIRV_MODE(1, D3D12_TESS_MODE_SPACING_FRACTIONAL_EVEN),
};

/* 等值线、分数奇、2 个输出控制点（域段；等值线不写绕向，输出取线）。 */
static const uint32_t stream_domain_isoline_fractional_odd_2[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_CAP_SHADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_EVALUATION, 1, SPIRV_NAME_DS),
   SPIRV_MODE_LIT(1, D3D12_TESS_MODE_OUTPUT_VERTICES, 2),
   SPIRV_MODE(1, D3D12_TESS_MODE_ISOLINES),
   SPIRV_MODE(1, D3D12_TESS_MODE_SPACING_FRACTIONAL_ODD),
};

/* 三角域、整数划分、点模式、1 个输出控制点（外壳段；点模式配任何域）。 */
static const uint32_t stream_hull_tri_point_mode_1[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_CAP_SHADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   SPIRV_MODE(1, D3D12_TESS_MODE_SPACING_EQUAL),
   SPIRV_MODE(1, D3D12_TESS_MODE_TRIANGLES),
   SPIRV_MODE(1, D3D12_TESS_MODE_POINT_MODE),
   SPIRV_MODE_LIT(1, D3D12_TESS_MODE_OUTPUT_VERTICES, 1),
};

/* 只有 Triangles 的域段：划分与输出拓扑未写，输出控制点数 0。 */
static const uint32_t stream_domain_triangles_only[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_EVALUATION, 1, SPIRV_NAME_DS),
   SPIRV_MODE(1, D3D12_TESS_MODE_TRIANGLES),
};

/* 同一个输出控制点数写两遍不算冲突。 */
static const uint32_t stream_output_vertices_twice_same[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   SPIRV_MODE_LIT(1, D3D12_TESS_MODE_OUTPUT_VERTICES, 3),
   SPIRV_MODE_LIT(1, D3D12_TESS_MODE_OUTPUT_VERTICES, 3),
};

/* 魔数不是 0x07230203。 */
static const uint32_t stream_bad_magic[] = {
   0x07230204u, 0x00010300u, 0x00080001u, 8u, 0u,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
};

/* 指令字数为 0。 */
static const uint32_t stream_zero_word_count[] = {
   SPIRV_STREAM_HEADER,
   (0u << 16 | 15u),
};

/* 最后一条指令声称 8 个字，码流只剩 2 个字。 */
static const uint32_t stream_instruction_overrun[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   (8u << 16 | 16u), 1u,
};

/* 只有像素段入口，没有细分入口。 */
static const uint32_t stream_fragment_only[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(4u /* Fragment */, 1, SPIRV_NAME_PS),
   SPIRV_MODE(1, D3D12_TESS_MODE_TRIANGLES),
};

/* 两个细分入口点（外壳与域翻成两个模块，一份码流只有一个）。 */
static const uint32_t stream_two_tess_entries[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_EVALUATION, 2, SPIRV_NAME_DS),
};

/* 两个 OutputVertices 的字面量不同。 */
static const uint32_t stream_conflicting_output_vertices[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   SPIRV_MODE_LIT(1, D3D12_TESS_MODE_OUTPUT_VERTICES, 3),
   SPIRV_MODE_LIT(1, D3D12_TESS_MODE_OUTPUT_VERTICES, 4),
};

/* 两种划分（SpacingEqual 与 SpacingFractionalOdd）。 */
static const uint32_t stream_conflicting_spacing[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   SPIRV_MODE(1, D3D12_TESS_MODE_SPACING_EQUAL),
   SPIRV_MODE(1, D3D12_TESS_MODE_SPACING_FRACTIONAL_ODD),
};

/* 两种域的图元（Triangles 与 Isolines）。 */
static const uint32_t stream_conflicting_primitive[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   SPIRV_MODE(1, D3D12_TESS_MODE_TRIANGLES),
   SPIRV_MODE(1, D3D12_TESS_MODE_ISOLINES),
};

/* 两种绕向（VertexOrderCw 与 VertexOrderCcw）。 */
static const uint32_t stream_conflicting_winding[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   SPIRV_MODE(1, D3D12_TESS_MODE_VERTEX_ORDER_CW),
   SPIRV_MODE(1, D3D12_TESS_MODE_VERTEX_ORDER_CCW),
};

static void
test_spirv_info(void)
{
   struct d3d12_tess_stage_info info;
   enum d3d12_tess_info_result r;

   /* 四份完整码流与一份只有域图元的码流，逐字段核。 */
   r = d3d12_tess_info_from_spirv(stream_hull_tri_integer_cw_3,
                                  sizeof(stream_hull_tri_integer_cw_3), &info);
   CHECK(r == D3D12_TESS_INFO_OK);
   check_info(&info, D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
              D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_TRIANGLE_CW, 3);

   r = d3d12_tess_info_from_spirv(
      stream_domain_quad_fractional_even_ccw_4,
      sizeof(stream_domain_quad_fractional_even_ccw_4), &info);
   CHECK(r == D3D12_TESS_INFO_OK);
   check_info(&info, D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_QUAD,
              D3D12_TESS_PARTITIONING_FRACTIONAL_EVEN,
              D3D12_TESS_OUTPUT_TRIANGLE_CCW, 4);

   r = d3d12_tess_info_from_spirv(
      stream_domain_isoline_fractional_odd_2,
      sizeof(stream_domain_isoline_fractional_odd_2), &info);
   CHECK(r == D3D12_TESS_INFO_OK);
   check_info(&info, D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_ISOLINE,
              D3D12_TESS_PARTITIONING_FRACTIONAL_ODD, D3D12_TESS_OUTPUT_LINE, 2);

   r = d3d12_tess_info_from_spirv(stream_hull_tri_point_mode_1,
                                  sizeof(stream_hull_tri_point_mode_1), &info);
   CHECK(r == D3D12_TESS_INFO_OK);
   check_info(&info, D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
              D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS, 1);

   r = d3d12_tess_info_from_spirv(stream_domain_triangles_only,
                                  sizeof(stream_domain_triangles_only), &info);
   CHECK(r == D3D12_TESS_INFO_OK);
   check_info(&info, D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
              D3D12_TESS_PARTITIONING_UNSPECIFIED,
              D3D12_TESS_OUTPUT_UNSPECIFIED, 0);

   r = d3d12_tess_info_from_spirv(stream_output_vertices_twice_same,
                                  sizeof(stream_output_vertices_twice_same),
                                  &info);
   CHECK(r == D3D12_TESS_INFO_OK);
   check_info(&info, D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_UNSPECIFIED,
              D3D12_TESS_PARTITIONING_UNSPECIFIED,
              D3D12_TESS_OUTPUT_UNSPECIFIED, 3);

   /* 魔数错。 */
   r = d3d12_tess_info_from_spirv(stream_bad_magic, sizeof(stream_bad_magic),
                                  &info);
   CHECK(r == D3D12_TESS_INFO_BAD_MAGIC);

   /* 字节长度不是 4 的倍数（少 3 个字节）；头不足 5 个字。 */
   r = d3d12_tess_info_from_spirv(stream_hull_tri_integer_cw_3,
                                  sizeof(stream_hull_tri_integer_cw_3) - 3,
                                  &info);
   CHECK(r == D3D12_TESS_INFO_BAD_LENGTH);
   r = d3d12_tess_info_from_spirv(stream_hull_tri_integer_cw_3, 16, &info);
   CHECK(r == D3D12_TESS_INFO_BAD_LENGTH);

   /* 指令字数为 0 与越过码流末尾（码流不合法）。 */
   r = d3d12_tess_info_from_spirv(stream_zero_word_count,
                                  sizeof(stream_zero_word_count), &info);
   CHECK(r == D3D12_TESS_INFO_BAD_INSTRUCTION);
   r = d3d12_tess_info_from_spirv(stream_instruction_overrun,
                                  sizeof(stream_instruction_overrun), &info);
   CHECK(r == D3D12_TESS_INFO_BAD_INSTRUCTION);

   /* 没有细分入口。 */
   r = d3d12_tess_info_from_spirv(stream_fragment_only,
                                  sizeof(stream_fragment_only), &info);
   CHECK(r == D3D12_TESS_INFO_NO_ENTRY);

   /* 两个细分入口点。 */
   r = d3d12_tess_info_from_spirv(stream_two_tess_entries,
                                  sizeof(stream_two_tess_entries), &info);
   CHECK(r == D3D12_TESS_INFO_MULTIPLE_ENTRIES);

   /* 同一类执行模式出现两个不同值：输出控制点数、划分、域的图元、绕向。 */
   r = d3d12_tess_info_from_spirv(stream_conflicting_output_vertices,
                                  sizeof(stream_conflicting_output_vertices),
                                  &info);
   CHECK(r == D3D12_TESS_INFO_CONFLICTING_MODE);
   r = d3d12_tess_info_from_spirv(stream_conflicting_spacing,
                                  sizeof(stream_conflicting_spacing), &info);
   CHECK(r == D3D12_TESS_INFO_CONFLICTING_MODE);
   r = d3d12_tess_info_from_spirv(stream_conflicting_primitive,
                                  sizeof(stream_conflicting_primitive), &info);
   CHECK(r == D3D12_TESS_INFO_CONFLICTING_MODE);
   r = d3d12_tess_info_from_spirv(stream_conflicting_winding,
                                  sizeof(stream_conflicting_winding), &info);
   CHECK(r == D3D12_TESS_INFO_CONFLICTING_MODE);

   /* 失败时不写输出参数。 */
   info.stage = (enum d3d12_tess_stage)99;
   r = d3d12_tess_info_from_spirv(stream_bad_magic, sizeof(stream_bad_magic),
                                  &info);
   CHECK(r == D3D12_TESS_INFO_BAD_MAGIC);
   CHECK((int)info.stage == 99);
}

/* ---- SPIR-V 读取：几何段 ---------------------------------------------------- */

/* 五种输入图元各一份：InputPoints 19、InputLines 20、InputLinesAdjacency 21、
 * Triangles 22、InputTrianglesAdjacency 23。 */
static const uint32_t stream_geometry_points[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_GEOMETRY, 1, SPIRV_NAME_GS),
   SPIRV_MODE(1, D3D12_TESS_MODE_INPUT_POINTS),
};

static const uint32_t stream_geometry_lines[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_GEOMETRY, 1, SPIRV_NAME_GS),
   SPIRV_MODE(1, D3D12_TESS_MODE_INPUT_LINES),
};

static const uint32_t stream_geometry_lines_adjacency[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_GEOMETRY, 1, SPIRV_NAME_GS),
   SPIRV_MODE(1, D3D12_TESS_MODE_INPUT_LINES_ADJACENCY),
};

static const uint32_t stream_geometry_triangles[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_GEOMETRY, 1, SPIRV_NAME_GS),
   SPIRV_MODE(1, D3D12_TESS_MODE_TRIANGLES),
};

static const uint32_t stream_geometry_triangles_adjacency[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_GEOMETRY, 1, SPIRV_NAME_GS),
   SPIRV_MODE(1, D3D12_TESS_MODE_INPUT_TRIANGLES_ADJACENCY),
};

/* 只有几何段入口，没有写输入图元：UNKNOWN。 */
static const uint32_t stream_geometry_no_input[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_GEOMETRY, 1, SPIRV_NAME_GS),
};

/* 只有外壳段入口，没有几何段入口。 */
static const uint32_t stream_geometry_no_entry[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_TESSELLATION_CONTROL, 1, SPIRV_NAME_HS),
   SPIRV_MODE(1, D3D12_TESS_MODE_TRIANGLES),
};

/* 两种输入图元（InputPoints 与 InputLines）。 */
static const uint32_t stream_geometry_conflicting_input[] = {
   SPIRV_STREAM_HEADER,
   SPIRV_ENTRY(D3D12_TESS_MODEL_GEOMETRY, 1, SPIRV_NAME_GS),
   SPIRV_MODE(1, D3D12_TESS_MODE_INPUT_POINTS),
   SPIRV_MODE(1, D3D12_TESS_MODE_INPUT_LINES),
};

static void
test_spirv_geometry_input(void)
{
   enum d3d12_tess_geometry_input input;
   enum d3d12_tess_info_result r;

   r = d3d12_tess_geometry_input_from_spirv(stream_geometry_points,
                                            sizeof(stream_geometry_points),
                                            &input);
   CHECK(r == D3D12_TESS_INFO_OK);
   CHECK(input == D3D12_TESS_GEO_INPUT_POINTS);

   r = d3d12_tess_geometry_input_from_spirv(stream_geometry_lines,
                                            sizeof(stream_geometry_lines),
                                            &input);
   CHECK(r == D3D12_TESS_INFO_OK);
   CHECK(input == D3D12_TESS_GEO_INPUT_LINES);

   r = d3d12_tess_geometry_input_from_spirv(
      stream_geometry_lines_adjacency, sizeof(stream_geometry_lines_adjacency),
      &input);
   CHECK(r == D3D12_TESS_INFO_OK);
   CHECK(input == D3D12_TESS_GEO_INPUT_LINES_ADJACENCY);

   r = d3d12_tess_geometry_input_from_spirv(stream_geometry_triangles,
                                            sizeof(stream_geometry_triangles),
                                            &input);
   CHECK(r == D3D12_TESS_INFO_OK);
   CHECK(input == D3D12_TESS_GEO_INPUT_TRIANGLES);

   r = d3d12_tess_geometry_input_from_spirv(
      stream_geometry_triangles_adjacency,
      sizeof(stream_geometry_triangles_adjacency), &input);
   CHECK(r == D3D12_TESS_INFO_OK);
   CHECK(input == D3D12_TESS_GEO_INPUT_TRIANGLES_ADJACENCY);

   r = d3d12_tess_geometry_input_from_spirv(stream_geometry_no_input,
                                            sizeof(stream_geometry_no_input),
                                            &input);
   CHECK(r == D3D12_TESS_INFO_OK);
   CHECK(input == D3D12_TESS_GEO_INPUT_UNKNOWN);

   r = d3d12_tess_geometry_input_from_spirv(stream_geometry_no_entry,
                                            sizeof(stream_geometry_no_entry),
                                            &input);
   CHECK(r == D3D12_TESS_INFO_NO_ENTRY);

   r = d3d12_tess_geometry_input_from_spirv(
      stream_geometry_conflicting_input,
      sizeof(stream_geometry_conflicting_input), &input);
   CHECK(r == D3D12_TESS_INFO_CONFLICTING_MODE);
}

/* ---- 判定 ------------------------------------------------------------------- */

/* 判定用例的细分段信息（input_control_points 按调用方填好的原值交入）。 */
static struct d3d12_tess_stage_info
tess_info(enum d3d12_tess_stage stage, enum d3d12_tess_domain domain,
          enum d3d12_tess_partitioning partitioning,
          enum d3d12_tess_output_topology output, unsigned output_control_points,
          unsigned input_control_points)
{
   struct d3d12_tess_stage_info info;

   info.stage = stage;
   info.domain = domain;
   info.partitioning = partitioning;
   info.output = output;
   info.output_control_points = output_control_points;
   info.input_control_points = input_control_points;
   return info;
}

static void
test_check_stages(void)
{
   const unsigned patch = (unsigned)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   struct d3d12_tess_check_result r;

   /* 都没有且拓扑类型不是补丁：成功（不是细分管线）。未定义、点、线、三角与
    * 表外取值 5、7 都不是补丁。 */
   r = d3d12_tess_check_stages(false, false, 0);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK && r.field == NULL);
   r = d3d12_tess_check_stages(false, false, 1);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);
   r = d3d12_tess_check_stages(false, false, 2);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);
   r = d3d12_tess_check_stages(false, false, 3);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);
   r = d3d12_tess_check_stages(false, false, 5);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);
   r = d3d12_tess_check_stages(false, false, 7);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   /* 补丁类型没有外壳与域段：这一步成功，有没有去处由
    * d3d12_tess_check_patch_consumer 判（test_check_untessellated_patch）。 */
   r = d3d12_tess_check_stages(false, false, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK && r.field == NULL);

   /* 只有外壳段或只有域段：E_INVALIDARG，拓扑类型是补丁与否都一样（成对先判）。 */
   r = d3d12_tess_check_stages(true, false, patch);
   CHECK(r.code == D3D12_TESS_CHECK_UNPAIRED_STAGE);
   CHECK(r.hr == E_INVALIDARG && r.field != NULL);
   r = d3d12_tess_check_stages(false, true, patch);
   CHECK(r.code == D3D12_TESS_CHECK_UNPAIRED_STAGE && r.hr == E_INVALIDARG);
   r = d3d12_tess_check_stages(true, false, 3);
   CHECK(r.code == D3D12_TESS_CHECK_UNPAIRED_STAGE && r.hr == E_INVALIDARG);

   /* 都有但拓扑类型不是补丁：E_INVALIDARG。表外取值 5 同样不是补丁。 */
   r = d3d12_tess_check_stages(true, true, 3);
   CHECK(r.code == D3D12_TESS_CHECK_TOPOLOGY_NOT_PATCH);
   CHECK(r.hr == E_INVALIDARG && r.field != NULL);
   r = d3d12_tess_check_stages(true, true, 5);
   CHECK(r.code == D3D12_TESS_CHECK_TOPOLOGY_NOT_PATCH && r.hr == E_INVALIDARG);

   /* 都有且拓扑类型是补丁：成功。 */
   r = d3d12_tess_check_stages(true, true, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK && r.field == NULL);
}

/* 未细分的补丁（D3D11.3 功能规范 11.8.1）：补丁类型而没有细分时要有几何段或流
 * 输出；没有细分时几何段以补丁为输入当且仅当拓扑类型是补丁。细分管线不经这两项
 * （补丁 + 外壳无域照旧由 d3d12_tess_check_stages 按不成对拒绝）。 */
static void
test_check_untessellated_patch(void)
{
   const unsigned patch = (unsigned)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;
   const unsigned triangle = (unsigned)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   struct d3d12_tess_check_result r;

   /* 去处：几何段、流输出或两者都有收；都没有回 E_INVALIDARG。 */
   r = d3d12_tess_check_patch_consumer(false, true, false, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK && r.field == NULL);
   r = d3d12_tess_check_patch_consumer(false, false, true, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);
   r = d3d12_tess_check_patch_consumer(false, true, true, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);
   r = d3d12_tess_check_patch_consumer(false, false, false, patch);
   CHECK(r.code == D3D12_TESS_CHECK_PATCH_WITHOUT_TESS);
   CHECK(r.hr == E_INVALIDARG && r.field != NULL);
   /* 不是补丁类型或有细分：不判。 */
   r = d3d12_tess_check_patch_consumer(false, false, false, triangle);
   CHECK(r.code == D3D12_TESS_CHECK_OK);
   r = d3d12_tess_check_patch_consumer(true, false, false, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK);

   /* 几何段的输入：补丁类型配补丁输入（1、3、32 个控制点）收，配非补丁输入拒；
    * 非补丁类型配补丁输入拒、配非补丁输入收。 */
   r = d3d12_tess_check_geometry_patch(false, 3, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK && r.field == NULL);
   r = d3d12_tess_check_geometry_patch(false, 1, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK);
   r = d3d12_tess_check_geometry_patch(false, 32, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK);
   r = d3d12_tess_check_geometry_patch(false, 0, patch);
   CHECK(r.code == D3D12_TESS_CHECK_GEOMETRY_PATCH_MISMATCH);
   CHECK(r.hr == E_INVALIDARG && r.field != NULL);
   r = d3d12_tess_check_geometry_patch(false, 3, triangle);
   CHECK(r.code == D3D12_TESS_CHECK_GEOMETRY_PATCH_MISMATCH &&
         r.hr == E_INVALIDARG);
   r = d3d12_tess_check_geometry_patch(false, 0, triangle);
   CHECK(r.code == D3D12_TESS_CHECK_OK);
   /* 细分管线的几何输入由 d3d12_tess_check_compat 判，这里不判。 */
   r = d3d12_tess_check_geometry_patch(true, 0, patch);
   CHECK(r.code == D3D12_TESS_CHECK_OK);
}

static void
test_check_compat(void)
{
   struct d3d12_tess_check_result r;
   struct d3d12_tess_stage_info hull;
   struct d3d12_tess_stage_info domain;

   /* 三种域 × 四种输出拓扑里合法的六种。 */
   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS, 1,
                    3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS,
                      1, 1);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK && r.field == NULL);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_QUAD,
                    D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS, 4,
                    4);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_QUAD,
                      D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS,
                      4, 4);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_ISOLINE,
                    D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                    D3D12_TESS_OUTPUT_POINTS, 2, 2);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_ISOLINE,
                      D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                      D3D12_TESS_OUTPUT_POINTS, 2, 2);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_ISOLINE,
                    D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                    D3D12_TESS_OUTPUT_LINE, 2, 2);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_ISOLINE,
                      D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                      D3D12_TESS_OUTPUT_LINE, 2, 2);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER,
                    D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER,
                      D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_QUAD,
                    D3D12_TESS_PARTITIONING_FRACTIONAL_EVEN,
                    D3D12_TESS_OUTPUT_TRIANGLE_CCW, 4, 4);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_QUAD,
                      D3D12_TESS_PARTITIONING_FRACTIONAL_EVEN,
                      D3D12_TESS_OUTPUT_TRIANGLE_CCW, 4, 4);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   /* 外壳输出 0 个控制点，域段输入也是 0。 */
   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS, 0,
                    3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS,
                      3, 0);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   /* 几何段输入与细分输出相容的三种：三角配三角输出、点配点模式、线配等值线；
    * 没有几何段时不看输入图元。 */
   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER,
                    D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER,
                      D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   r = d3d12_tess_check_compat(&hull, &domain, true,
                               D3D12_TESS_GEO_INPUT_TRIANGLES);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS, 1,
                    1);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS,
                      1, 1);
   r = d3d12_tess_check_compat(&hull, &domain, true, D3D12_TESS_GEO_INPUT_POINTS);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_ISOLINE,
                    D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                    D3D12_TESS_OUTPUT_LINE, 2, 2);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_ISOLINE,
                      D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                      D3D12_TESS_OUTPUT_LINE, 2, 2);
   r = d3d12_tess_check_compat(&hull, &domain, true, D3D12_TESS_GEO_INPUT_LINES);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER,
                    D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER,
                      D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_LINES_ADJACENCY);
   CHECK(r.code == D3D12_TESS_CHECK_OK && r.hr == S_OK);

   /* 外壳四边形配域三角：域不同。 */
   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_QUAD,
                    D3D12_TESS_PARTITIONING_INTEGER,
                    D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER,
                      D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_DOMAIN_MISMATCH);
   CHECK(r.hr == E_INVALIDARG && r.field != NULL);

   /* 外壳输出 4 配域输入 3：控制点数不同。 */
   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS, 4,
                    3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS,
                      3, 3);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_CONTROL_POINTS_MISMATCH);
   CHECK(r.hr == E_INVALIDARG && r.field != NULL);

   /* 线配三角域、三角配等值线、输出拓扑未写：输出拓扑与域不相容。 */
   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_LINE, 3,
                    3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_LINE, 3,
                      3);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OUTPUT_TOPOLOGY_MISMATCH);
   CHECK(r.hr == E_INVALIDARG && r.field != NULL);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_ISOLINE,
                    D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                    D3D12_TESS_OUTPUT_TRIANGLE_CW, 2, 2);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_ISOLINE,
                      D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                      D3D12_TESS_OUTPUT_TRIANGLE_CW, 2, 2);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OUTPUT_TOPOLOGY_MISMATCH &&
         r.hr == E_INVALIDARG);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER,
                    D3D12_TESS_OUTPUT_UNSPECIFIED, 3, 3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER,
                      D3D12_TESS_OUTPUT_UNSPECIFIED, 3, 3);
   r = d3d12_tess_check_compat(&hull, &domain, false,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_OUTPUT_TOPOLOGY_MISMATCH &&
         r.hr == E_INVALIDARG);

   /* 点模式配几何三角输入、等值线配几何三角输入、带邻接与未知配三角输出：
    * 几何段输入图元不相容。 */
   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS, 1,
                    1);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER, D3D12_TESS_OUTPUT_POINTS,
                      1, 1);
   r = d3d12_tess_check_compat(&hull, &domain, true,
                               D3D12_TESS_GEO_INPUT_TRIANGLES);
   CHECK(r.code == D3D12_TESS_CHECK_GEOMETRY_INPUT_MISMATCH);
   CHECK(r.hr == E_INVALIDARG && r.field != NULL);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_ISOLINE,
                    D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                    D3D12_TESS_OUTPUT_LINE, 2, 2);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_ISOLINE,
                      D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
                      D3D12_TESS_OUTPUT_LINE, 2, 2);
   r = d3d12_tess_check_compat(&hull, &domain, true,
                               D3D12_TESS_GEO_INPUT_TRIANGLES);
   CHECK(r.code == D3D12_TESS_CHECK_GEOMETRY_INPUT_MISMATCH &&
         r.hr == E_INVALIDARG);

   hull = tess_info(D3D12_TESS_STAGE_HULL, D3D12_TESS_DOMAIN_TRI,
                    D3D12_TESS_PARTITIONING_INTEGER,
                    D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   domain = tess_info(D3D12_TESS_STAGE_DOMAIN, D3D12_TESS_DOMAIN_TRI,
                      D3D12_TESS_PARTITIONING_INTEGER,
                      D3D12_TESS_OUTPUT_TRIANGLE_CW, 3, 3);
   r = d3d12_tess_check_compat(&hull, &domain, true,
                               D3D12_TESS_GEO_INPUT_LINES_ADJACENCY);
   CHECK(r.code == D3D12_TESS_CHECK_GEOMETRY_INPUT_MISMATCH &&
         r.hr == E_INVALIDARG);
   r = d3d12_tess_check_compat(&hull, &domain, true,
                               D3D12_TESS_GEO_INPUT_UNKNOWN);
   CHECK(r.code == D3D12_TESS_CHECK_GEOMETRY_INPUT_MISMATCH &&
         r.hr == E_INVALIDARG);
}

int
main(void)
{
   test_topology();
   test_spirv_info();
   test_spirv_geometry_input();
   test_check_stages();
   test_check_untessellated_patch();
   test_check_compat();

   printf("d3d12_tess_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
