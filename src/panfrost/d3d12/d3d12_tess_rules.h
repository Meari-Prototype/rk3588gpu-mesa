/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-GTS-TESS
 */

/*
 * 细分规则头（header-only 纯函数，模块文档
 * rk3588gpu-win/docs/d3d12/gs-tess-so/tessellation/）：补丁拓扑到控制点数的换算、
 * 从 SPIR-V 码流读细分执行模式、图形管线状态的细分判定。
 *
 * 三部分：
 *   - d3d12_tess_patch_control_points：D3D 的补丁拓扑原值 33～64（每补丁 1～32
 *     个控制点，1_CONTROL_POINT_PATCHLIST = 0x21）换控制点数，其余取值（基本
 *     图元、表外值）返回 0。
 *   - d3d12_tess_info_from_spirv 与 d3d12_tess_geometry_input_from_spirv：扫描
 *     dxil-spirv 译出的 SPIR-V 码流，找唯一的细分段（执行模型 1、2）或几何段
 *     （执行模型 3）入口点，收集它的 OpExecutionMode，填细分段信息或几何段输入
 *     图元。码流不合法、没有这样的入口点或同一类执行模式出现两个不同值时返回
 *     失败原因码；重复写同一个值不算冲突。失败时不写输出参数。
 *   - d3d12_tess_check_stages 与 d3d12_tess_check_compat：图形管线状态的判定。
 *     D3D11.3 功能规范 11.7：外壳与域两段同时存在才启用细分，只有其中一段时行为
 *     未定义；有外壳与域段时输入装配必须是补丁类型（第
 *     12377～12378 行）；补丁类型而没有外壳与域段时（未细分的补丁，11.8.1）
 *     要有几何段或流输出（d3d12_tess_check_patch_consumer），几何段的输入是补丁
 *     当且仅当拓扑类型是补丁（d3d12_tess_check_geometry_patch）；外壳段与域段的域与控制点数须一致、
 *     输出拓扑须与域相容（线只配等值线，三角只配三角与四边形域，点配任何域，
 *     11.7.15）；有几何段时几何段的输入图元须与细分输出相容
 *     （点模式配点，等值线配线，其余配三角）。图形管线状态按两次调这两个函数：
 *     翻译之前调第一个（只有段的成对与拓扑类型可判），翻译之后调第二个（细分段
 *     信息来自翻译结果）。判定的另两项（内部设备的图形能力、外壳与域段的种类与
 *     根签名一致）依赖设备与着色器对象，在 d3d12_pipeline_gfx.c 里做。
 *
 * SPIR-V 的操作码、执行模型与执行模式数值取 dxil-spirv 自带的头
 * subprojects/dxil-spirv/third_party/spirv-headers/include/spirv/unified1/
 * spirv.hpp；本头按数值写并附名字注释，前端不包含 SPIR-V 头。划分没有 2 的幂
 * 一项：dxil-spirv 把 2 的幂发成 SpacingEqual，硬件也按整数执行（规范 11.7.3
 * ）。等值线不写绕向，输出拓扑取线。
 *
 * 本头不读系统、不写日志、不改状态：拒绝行由调用方按返回的结果码与字段名写。
 */

#ifndef D3D12_TESS_RULES_H
#define D3D12_TESS_RULES_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 补丁拓扑原值的范围：D3D_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST（0x21）
 * 到 32_CONTROL_POINT_PATCHLIST（0x40），每补丁 1～32 个控制点。 */
#define D3D12_TESS_PATCH_TOPOLOGY_FIRST 33u
#define D3D12_TESS_PATCH_TOPOLOGY_LAST 64u

_Static_assert((unsigned)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH == 4,
               "patch is topology type 4");
_Static_assert(D3D12_TESS_PATCH_TOPOLOGY_FIRST == 32 + 1 &&
                  D3D12_TESS_PATCH_TOPOLOGY_LAST == 32 + 32,
               "patch topologies 33..64 carry 1..32 control points");

/* 补丁拓扑原值换每补丁的控制点数：33～64 回原值减 32，其余（基本图元与表外
 * 取值）返回 0。 */
static inline unsigned
d3d12_tess_patch_control_points(unsigned topology)
{
   if (topology >= D3D12_TESS_PATCH_TOPOLOGY_FIRST &&
       topology <= D3D12_TESS_PATCH_TOPOLOGY_LAST)
      return topology - 32u;
   return 0;
}

/* ---- SPIR-V 的操作码、执行模型与执行模式（数值取 spirv.hpp） ---------------- */

/* 头 5 个字：魔数、版本、生成器、边界、格式。 */
#define D3D12_TESS_SPIRV_MAGIC 0x07230203u
#define D3D12_TESS_SPIRV_HEADER_WORDS 5u

/* OpEntryPoint 15、OpExecutionMode 16。 */
#define D3D12_TESS_OP_ENTRY_POINT 15u
#define D3D12_TESS_OP_EXECUTION_MODE 16u

/* 执行模型：TessellationControl 1、TessellationEvaluation 2、Geometry 3。 */
#define D3D12_TESS_MODEL_TESSELLATION_CONTROL 1u
#define D3D12_TESS_MODEL_TESSELLATION_EVALUATION 2u
#define D3D12_TESS_MODEL_GEOMETRY 3u

/* 执行模式：SpacingEqual 1、SpacingFractionalEven 2、SpacingFractionalOdd 3、
 * VertexOrderCw 4、VertexOrderCcw 5、PointMode 10、InputPoints 19、InputLines
 * 20、InputLinesAdjacency 21、Triangles 22、InputTrianglesAdjacency 23、Quads
 * 24、Isolines 25、OutputVertices 26。 */
#define D3D12_TESS_MODE_SPACING_EQUAL 1u
#define D3D12_TESS_MODE_SPACING_FRACTIONAL_EVEN 2u
#define D3D12_TESS_MODE_SPACING_FRACTIONAL_ODD 3u
#define D3D12_TESS_MODE_VERTEX_ORDER_CW 4u
#define D3D12_TESS_MODE_VERTEX_ORDER_CCW 5u
#define D3D12_TESS_MODE_POINT_MODE 10u
#define D3D12_TESS_MODE_INPUT_POINTS 19u
#define D3D12_TESS_MODE_INPUT_LINES 20u
#define D3D12_TESS_MODE_INPUT_LINES_ADJACENCY 21u
#define D3D12_TESS_MODE_TRIANGLES 22u
#define D3D12_TESS_MODE_INPUT_TRIANGLES_ADJACENCY 23u
#define D3D12_TESS_MODE_QUADS 24u
#define D3D12_TESS_MODE_ISOLINES 25u
#define D3D12_TESS_MODE_OUTPUT_VERTICES 26u

/* ---- 细分段信息 ------------------------------------------------------------- */

/* 0 是"未写"：码流没写对应的执行模式时保持 0，判定按不相容拒绝。 */
enum d3d12_tess_stage {
   D3D12_TESS_STAGE_HULL = 1,   /* 外壳段（执行模型 TessellationControl 1） */
   D3D12_TESS_STAGE_DOMAIN = 2, /* 域段（执行模型 TessellationEvaluation 2） */
};

enum d3d12_tess_domain {
   D3D12_TESS_DOMAIN_UNSPECIFIED = 0, /* 未写 */
   D3D12_TESS_DOMAIN_TRI,
   D3D12_TESS_DOMAIN_QUAD,
   D3D12_TESS_DOMAIN_ISOLINE,
};

/* 划分没有 2 的幂：dxil-spirv 把 2 的幂发成 SpacingEqual，这里不出现。 */
enum d3d12_tess_partitioning {
   D3D12_TESS_PARTITIONING_UNSPECIFIED = 0, /* 未写 */
   D3D12_TESS_PARTITIONING_INTEGER,
   D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
   D3D12_TESS_PARTITIONING_FRACTIONAL_EVEN,
};

enum d3d12_tess_output_topology {
   D3D12_TESS_OUTPUT_UNSPECIFIED = 0, /* 未写 */
   D3D12_TESS_OUTPUT_POINTS,
   D3D12_TESS_OUTPUT_LINE, /* 等值线不写绕向时取线 */
   D3D12_TESS_OUTPUT_TRIANGLE_CW,
   D3D12_TESS_OUTPUT_TRIANGLE_CCW,
};

/* 未知（码流没写输入图元）与几何段的五种输入图元。 */
enum d3d12_tess_geometry_input {
   D3D12_TESS_GEO_INPUT_UNKNOWN = 0,
   D3D12_TESS_GEO_INPUT_POINTS,
   D3D12_TESS_GEO_INPUT_LINES,
   D3D12_TESS_GEO_INPUT_TRIANGLES,
   D3D12_TESS_GEO_INPUT_LINES_ADJACENCY,
   D3D12_TESS_GEO_INPUT_TRIANGLES_ADJACENCY,
};

/* 外壳段或域段的细分信息。stage、domain、partitioning、output 与
 * output_control_points 由 d3d12_tess_info_from_spirv 从执行模式读出；
 * input_control_points 读不到（SPIR-V 不写它），保持 0 由调用方填（翻译库的
 * dxil_spv_converter_get_patch_vertex_count）。DXIL 与 DXBC 两路译出同一份
 * SPIR-V 执行模式，得到同一份结构。 */
struct d3d12_tess_stage_info {
   enum d3d12_tess_stage stage;
   enum d3d12_tess_domain domain;
   enum d3d12_tess_partitioning partitioning;
   enum d3d12_tess_output_topology output;
   unsigned output_control_points;
   unsigned input_control_points;
};

/* SPIR-V 读取的原因码：0 成功，其余失败。 */
enum d3d12_tess_info_result {
   D3D12_TESS_INFO_OK = 0,
   D3D12_TESS_INFO_BAD_LENGTH,      /* 字节长度不是 4 的倍数，或不足 5 个字的头 */
   D3D12_TESS_INFO_BAD_MAGIC,       /* 魔数不是 0x07230203 */
   D3D12_TESS_INFO_BAD_INSTRUCTION, /* 指令字数为 0 或越过码流末尾 */
   D3D12_TESS_INFO_NO_ENTRY,        /* 没有要找的执行模型的入口点 */
   D3D12_TESS_INFO_MULTIPLE_ENTRIES, /* 这样的入口点有两个以上 */
   D3D12_TESS_INFO_CONFLICTING_MODE, /* 同一类执行模式出现两个不同值 */
};

/* 收集一类执行模式（域的图元、绕向、划分）：0 未写，重复写同一个值不算冲突，
 * 写出不同的值报 CONFLICTING_MODE。 */
static inline enum d3d12_tess_info_result
d3d12_tess_mode_set(unsigned *slot, unsigned value)
{
   if (*slot != 0 && *slot != value)
      return D3D12_TESS_INFO_CONFLICTING_MODE;
   *slot = value;
   return D3D12_TESS_INFO_OK;
}

/* 扫描前的核对：字节长度是 4 的倍数且不少于 5 个字的头，魔数相符。交回码流的
 * 字指针与字数。 */
static inline enum d3d12_tess_info_result
d3d12_tess_check_stream(const void *code, size_t size, const uint32_t **words_out,
                        size_t *word_count_out)
{
   const uint32_t *words = (const uint32_t *)code;

   if (size < D3D12_TESS_SPIRV_HEADER_WORDS * sizeof(uint32_t) ||
       size % sizeof(uint32_t) != 0)
      return D3D12_TESS_INFO_BAD_LENGTH;
   if (words[0] != D3D12_TESS_SPIRV_MAGIC)
      return D3D12_TESS_INFO_BAD_MAGIC;
   *words_out = words;
   *word_count_out = size / sizeof(uint32_t);
   return D3D12_TESS_INFO_OK;
}

/* 在指令流里找执行模型属于 wanted（tess 为真时执行模型 1 或 2，否则 3）的
 * 唯一入口点，交回它的入口 id 与执行模型。OpEntryPoint 的字布局是操作码、
 * 字数、执行模型、入口 id、名字字符串与接口 id 列表。 */
static inline enum d3d12_tess_info_result
d3d12_tess_find_entry(const uint32_t *words, size_t word_count, bool tess,
                      uint32_t *entry_id, unsigned *model)
{
   size_t i = D3D12_TESS_SPIRV_HEADER_WORDS;
   bool found = false;
   uint32_t id = 0;
   unsigned found_model = 0;

   while (i < word_count) {
      const unsigned opcode = words[i] & 0xffffu;
      const unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > word_count)
         return D3D12_TESS_INFO_BAD_INSTRUCTION;
      if (opcode == D3D12_TESS_OP_ENTRY_POINT && wc >= 3) {
         const bool match =
            tess ? (words[i + 1] == D3D12_TESS_MODEL_TESSELLATION_CONTROL ||
                    words[i + 1] == D3D12_TESS_MODEL_TESSELLATION_EVALUATION)
                 : (words[i + 1] == D3D12_TESS_MODEL_GEOMETRY);
         if (match) {
            if (found && words[i + 2] != id)
               return D3D12_TESS_INFO_MULTIPLE_ENTRIES;
            found = true;
            id = words[i + 2];
            found_model = words[i + 1];
         }
      }
      i += wc;
   }
   if (!found)
      return D3D12_TESS_INFO_NO_ENTRY;
   *entry_id = id;
   *model = found_model;
   return D3D12_TESS_INFO_OK;
}

/* 找到入口之后收集它的执行模式。OpExecutionMode 的字布局是操作码、字数、入口
 * id、模式、字面量；OutputVertices 带一个字面量（输出控制点数），其余不带。
 * 与本头无关的执行模式（能力、几何输入图元、别的模式）跳过。 */
struct d3d12_tess_modes {
   unsigned primitive; /* 22/24/25 之一：域的图元（三角、四边形、等值线） */
   unsigned winding;   /* 4/5 之一：绕向 */
   unsigned spacing;   /* 1/2/3 之一：划分 */
   bool point_mode;    /* PointMode 10 已写 */
   bool have_vertices; /* OutputVertices 已写 */
   uint32_t vertices;  /* 输出控制点数 */
};

static inline enum d3d12_tess_info_result
d3d12_tess_collect_modes(const uint32_t *words, size_t word_count,
                         uint32_t entry_id, struct d3d12_tess_modes *modes)
{
   size_t i = D3D12_TESS_SPIRV_HEADER_WORDS;

   while (i < word_count) {
      const unsigned opcode = words[i] & 0xffffu;
      const unsigned wc = words[i] >> 16;
      enum d3d12_tess_info_result r;

      if (wc == 0 || i + wc > word_count)
         return D3D12_TESS_INFO_BAD_INSTRUCTION;
      if (opcode == D3D12_TESS_OP_EXECUTION_MODE && wc >= 3 &&
          words[i + 1] == entry_id) {
         const unsigned mode = words[i + 2];
         unsigned *slot = NULL;

         switch (mode) {
         case D3D12_TESS_MODE_TRIANGLES:
         case D3D12_TESS_MODE_QUADS:
         case D3D12_TESS_MODE_ISOLINES:
            slot = &modes->primitive;
            break;
         case D3D12_TESS_MODE_VERTEX_ORDER_CW:
         case D3D12_TESS_MODE_VERTEX_ORDER_CCW:
            slot = &modes->winding;
            break;
         case D3D12_TESS_MODE_SPACING_EQUAL:
         case D3D12_TESS_MODE_SPACING_FRACTIONAL_ODD:
         case D3D12_TESS_MODE_SPACING_FRACTIONAL_EVEN:
            slot = &modes->spacing;
            break;
         }
         if (slot != NULL)
            r = d3d12_tess_mode_set(slot, mode);
         else if (mode == D3D12_TESS_MODE_POINT_MODE) {
            modes->point_mode = true;
            r = D3D12_TESS_INFO_OK;
         } else if (mode == D3D12_TESS_MODE_OUTPUT_VERTICES) {
            if (wc < 4)
               return D3D12_TESS_INFO_BAD_INSTRUCTION;
            if (modes->have_vertices && modes->vertices != words[i + 3])
               return D3D12_TESS_INFO_CONFLICTING_MODE;
            modes->have_vertices = true;
            modes->vertices = words[i + 3];
            r = D3D12_TESS_INFO_OK;
         } else {
            /* 与本头无关的执行模式跳过。 */
            r = D3D12_TESS_INFO_OK;
         }
         if (r != D3D12_TESS_INFO_OK)
            return r;
      }
      i += wc;
   }
   return D3D12_TESS_INFO_OK;
}

/* 从译出的 SPIR-V 码流读外壳段或域段（两段各翻成一个模块）的细分信息。成功时
 * *out 清零后填读到的值（input_control_points 保持 0 由调用方填），失败时 *out
 * 不动并交回原因码。 */
static inline enum d3d12_tess_info_result
d3d12_tess_info_from_spirv(const void *code, size_t size,
                           struct d3d12_tess_stage_info *out)
{
   const uint32_t *words;
   size_t word_count;
   uint32_t entry_id;
   unsigned model;
   struct d3d12_tess_modes modes = { 0 };
   enum d3d12_tess_info_result r = d3d12_tess_check_stream(code, size, &words,
                                                           &word_count);

   if (r != D3D12_TESS_INFO_OK)
      return r;
   r = d3d12_tess_find_entry(words, word_count, true, &entry_id, &model);
   if (r != D3D12_TESS_INFO_OK)
      return r;
   r = d3d12_tess_collect_modes(words, word_count, entry_id, &modes);
   if (r != D3D12_TESS_INFO_OK)
      return r;

   *out = (struct d3d12_tess_stage_info){ 0 };
   out->stage = model == D3D12_TESS_MODEL_TESSELLATION_CONTROL
                   ? D3D12_TESS_STAGE_HULL
                   : D3D12_TESS_STAGE_DOMAIN;
   switch (modes.primitive) {
   case D3D12_TESS_MODE_TRIANGLES:
      out->domain = D3D12_TESS_DOMAIN_TRI;
      break;
   case D3D12_TESS_MODE_QUADS:
      out->domain = D3D12_TESS_DOMAIN_QUAD;
      break;
   case D3D12_TESS_MODE_ISOLINES:
      out->domain = D3D12_TESS_DOMAIN_ISOLINE;
      break;
   default:
      out->domain = D3D12_TESS_DOMAIN_UNSPECIFIED;
      break;
   }
   switch (modes.spacing) {
   case D3D12_TESS_MODE_SPACING_EQUAL:
      out->partitioning = D3D12_TESS_PARTITIONING_INTEGER;
      break;
   case D3D12_TESS_MODE_SPACING_FRACTIONAL_ODD:
      out->partitioning = D3D12_TESS_PARTITIONING_FRACTIONAL_ODD;
      break;
   case D3D12_TESS_MODE_SPACING_FRACTIONAL_EVEN:
      out->partitioning = D3D12_TESS_PARTITIONING_FRACTIONAL_EVEN;
      break;
   default:
      out->partitioning = D3D12_TESS_PARTITIONING_UNSPECIFIED;
      break;
   }
   /* 输出拓扑：点模式取点；等值线取线（等值线不写绕向）；其余按绕向，没写绕向
    * 保持未写。 */
   if (modes.point_mode)
      out->output = D3D12_TESS_OUTPUT_POINTS;
   else if (modes.primitive == D3D12_TESS_MODE_ISOLINES)
      out->output = D3D12_TESS_OUTPUT_LINE;
   else if (modes.winding == D3D12_TESS_MODE_VERTEX_ORDER_CW)
      out->output = D3D12_TESS_OUTPUT_TRIANGLE_CW;
   else if (modes.winding == D3D12_TESS_MODE_VERTEX_ORDER_CCW)
      out->output = D3D12_TESS_OUTPUT_TRIANGLE_CCW;
   else
      out->output = D3D12_TESS_OUTPUT_UNSPECIFIED;
   out->output_control_points =
      modes.have_vertices ? (unsigned)modes.vertices : 0;
   out->input_control_points = 0;
   return D3D12_TESS_INFO_OK;
}

/* 从译出的 SPIR-V 码流读几何段（执行模型 3）的输入图元。成功时 *out 填读到的
 * 图元（码流没写输入图元时为 UNKNOWN），失败时 *out 不动并交回原因码。 */
static inline enum d3d12_tess_info_result
d3d12_tess_geometry_input_from_spirv(const void *code, size_t size,
                                     enum d3d12_tess_geometry_input *out)
{
   const uint32_t *words;
   size_t word_count;
   uint32_t entry_id;
   unsigned model;
   unsigned input = 0; /* 19～23 之一，0 未写 */
   enum d3d12_tess_info_result r = d3d12_tess_check_stream(code, size, &words,
                                                           &word_count);

   if (r != D3D12_TESS_INFO_OK)
      return r;
   r = d3d12_tess_find_entry(words, word_count, false, &entry_id, &model);
   if (r != D3D12_TESS_INFO_OK)
      return r;

   {
      size_t i = D3D12_TESS_SPIRV_HEADER_WORDS;

      while (i < word_count) {
         const unsigned opcode = words[i] & 0xffffu;
         const unsigned wc = words[i] >> 16;

         if (wc == 0 || i + wc > word_count)
            return D3D12_TESS_INFO_BAD_INSTRUCTION;
         if (opcode == D3D12_TESS_OP_EXECUTION_MODE && wc >= 3 &&
             words[i + 1] == entry_id) {
            const unsigned mode = words[i + 2];

            if (mode >= D3D12_TESS_MODE_INPUT_POINTS &&
                mode <= D3D12_TESS_MODE_INPUT_TRIANGLES_ADJACENCY) {
               r = d3d12_tess_mode_set(&input, mode);
               if (r != D3D12_TESS_INFO_OK)
                  return r;
            }
         }
         i += wc;
      }
   }

   switch (input) {
   case D3D12_TESS_MODE_INPUT_POINTS:
      *out = D3D12_TESS_GEO_INPUT_POINTS;
      break;
   case D3D12_TESS_MODE_INPUT_LINES:
      *out = D3D12_TESS_GEO_INPUT_LINES;
      break;
   case D3D12_TESS_MODE_INPUT_LINES_ADJACENCY:
      *out = D3D12_TESS_GEO_INPUT_LINES_ADJACENCY;
      break;
   case D3D12_TESS_MODE_TRIANGLES:
      *out = D3D12_TESS_GEO_INPUT_TRIANGLES;
      break;
   case D3D12_TESS_MODE_INPUT_TRIANGLES_ADJACENCY:
      *out = D3D12_TESS_GEO_INPUT_TRIANGLES_ADJACENCY;
      break;
   default:
      *out = D3D12_TESS_GEO_INPUT_UNKNOWN;
      break;
   }
   return D3D12_TESS_INFO_OK;
}

/* ---- 图形管线状态的判定 ------------------------------------------------------ */

/* 判定的结果码：0 成功，其余失败。 */
enum d3d12_tess_check_code {
   D3D12_TESS_CHECK_OK = 0,
   D3D12_TESS_CHECK_UNPAIRED_STAGE,            /* 只有外壳段或只有域段 */
   D3D12_TESS_CHECK_TOPOLOGY_NOT_PATCH,        /* 有外壳与域段但拓扑类型不是补丁 */
   D3D12_TESS_CHECK_PATCH_WITHOUT_TESS,        /* 补丁类型没有细分、几何段与流输出 */
   D3D12_TESS_CHECK_DOMAIN_MISMATCH,           /* 外壳段与域段的域不同 */
   D3D12_TESS_CHECK_CONTROL_POINTS_MISMATCH,   /* 输出与输入控制点数不同 */
   D3D12_TESS_CHECK_OUTPUT_TOPOLOGY_MISMATCH,  /* 输出拓扑与域不相容 */
   D3D12_TESS_CHECK_GEOMETRY_INPUT_MISMATCH,   /* 几何段输入图元与细分输出不相容 */
   D3D12_TESS_CHECK_GEOMETRY_PATCH_MISMATCH,   /* 没有细分时几何段输入是不是补丁与拓扑类型不符 */
};

struct d3d12_tess_check_result {
   enum d3d12_tess_check_code code;
   HRESULT hr;        /* 成功 S_OK，失败 E_INVALIDARG 或 E_NOTIMPL */
   const char *field; /* 原因串用的字段名（英文短语），成功时为 NULL */
};

static inline struct d3d12_tess_check_result
d3d12_tess_check_pass(void)
{
   struct d3d12_tess_check_result r = { D3D12_TESS_CHECK_OK, S_OK, NULL };

   return r;
}

static inline struct d3d12_tess_check_result
d3d12_tess_check_fail(enum d3d12_tess_check_code code, HRESULT hr,
                      const char *field)
{
   struct d3d12_tess_check_result r = { code, hr, field };

   return r;
}

/* 输出拓扑与域相容：点配任何域；线只配等值线；顺时针与逆时针三角只配三角与
 * 四边形域；输出拓扑未写不相容（外壳段必写输出拓扑）。 */
static inline bool
d3d12_tess_output_matches_domain(enum d3d12_tess_output_topology output,
                                 enum d3d12_tess_domain domain)
{
   switch (output) {
   case D3D12_TESS_OUTPUT_POINTS:
      return domain == D3D12_TESS_DOMAIN_TRI ||
             domain == D3D12_TESS_DOMAIN_QUAD ||
             domain == D3D12_TESS_DOMAIN_ISOLINE;
   case D3D12_TESS_OUTPUT_LINE:
      return domain == D3D12_TESS_DOMAIN_ISOLINE;
   case D3D12_TESS_OUTPUT_TRIANGLE_CW:
   case D3D12_TESS_OUTPUT_TRIANGLE_CCW:
      return domain == D3D12_TESS_DOMAIN_TRI ||
             domain == D3D12_TESS_DOMAIN_QUAD;
   default:
      return false;
   }
}

/* 几何段的输入图元与细分输出相容：点模式配点，等值线配线，其余（三角与四边形
 * 域的三角输出）配三角；带邻接的输入与未知不相容。 */
static inline bool
d3d12_tess_geometry_input_matches(enum d3d12_tess_geometry_input input,
                                  enum d3d12_tess_output_topology output)
{
   switch (output) {
   case D3D12_TESS_OUTPUT_POINTS:
      return input == D3D12_TESS_GEO_INPUT_POINTS;
   case D3D12_TESS_OUTPUT_LINE:
      return input == D3D12_TESS_GEO_INPUT_LINES;
   case D3D12_TESS_OUTPUT_TRIANGLE_CW:
   case D3D12_TESS_OUTPUT_TRIANGLE_CCW:
      return input == D3D12_TESS_GEO_INPUT_TRIANGLES;
   default:
      return false;
   }
}

/* 第一个判定：外壳与域成对、拓扑类型。翻译之前调用；两段都不存在时成功（不是
 * 细分管线，调用方不再调第二个）。两段都不存在而拓扑类型是补丁（未细分的补丁）
 * 由 d3d12_tess_check_patch_consumer 与 d3d12_tess_check_geometry_patch 判。 */
static inline struct d3d12_tess_check_result
d3d12_tess_check_stages(bool has_hull, bool has_domain, unsigned topology_type)
{
   /* 外壳与域成对：只有一段时行为未定义（规范 11.7 的启用一段），拒绝。 */
   if (has_hull != has_domain)
      return d3d12_tess_check_fail(D3D12_TESS_CHECK_UNPAIRED_STAGE,
                                   E_INVALIDARG, "hull and domain stages");
   if (has_hull) {
      if (topology_type != (unsigned)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH)
         return d3d12_tess_check_fail(D3D12_TESS_CHECK_TOPOLOGY_NOT_PATCH,
                                      E_INVALIDARG, "PrimitiveTopologyType");
      return d3d12_tess_check_pass();
   }
   return d3d12_tess_check_pass();
}

/* 未细分的补丁（没有外壳与域段而拓扑类型是补丁）要有去处：D3D11.3 功能规范
 * 11.8.1 "Patches can be used at the Input Assembler without tessellation ... as
 * long as the Geometry Shader and/or Stream Output are being used"；补丁到达光栅
 * 化时行为未定义（11.8.1.3）。既没有几何段也没有流输出时返回 E_INVALIDARG。知道有
 * 没有流输出之后、查着色器缓存之前调用。has_geometry 是真正的几何程序（几何句柄
 * 里只放流输出声明的不算）；has_stream_output 是流输出声明条数非 0（声明 0 条的
 * 句柄不写任何输出，不算去处）。 */
static inline struct d3d12_tess_check_result
d3d12_tess_check_patch_consumer(bool has_tessellation, bool has_geometry,
                                bool has_stream_output, unsigned topology_type)
{
   if (has_tessellation ||
       topology_type != (unsigned)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH)
      return d3d12_tess_check_pass();
   if (!has_geometry && !has_stream_output)
      return d3d12_tess_check_fail(D3D12_TESS_CHECK_PATCH_WITHOUT_TESS,
                                   E_INVALIDARG, "PrimitiveTopologyType");
   return d3d12_tess_check_pass();
}

/* 没有细分时几何段的输入与拓扑类型相符：拓扑类型是补丁当且仅当几何段以补丁为
 * 输入（geometry_patch_vertices 非 0，取自翻译结果）。不符时返回 E_INVALIDARG：
 * 几何段每个图元取几个顶点按它声明的输入定，配别的拓扑会按错的个数取。翻译之后
 * 只在有几何段时调用；细分管线的几何段输入由 d3d12_tess_check_compat 判。 */
static inline struct d3d12_tess_check_result
d3d12_tess_check_geometry_patch(bool has_tessellation,
                                unsigned geometry_patch_vertices,
                                unsigned topology_type)
{
   const bool patch_type =
      topology_type == (unsigned)D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_PATCH;

   if (has_tessellation)
      return d3d12_tess_check_pass();
   if (patch_type != (geometry_patch_vertices != 0))
      return d3d12_tess_check_fail(D3D12_TESS_CHECK_GEOMETRY_PATCH_MISMATCH,
                                   E_INVALIDARG, "geometry input primitive");
   return d3d12_tess_check_pass();
}

/* 第二个判定：外壳与域段的细分信息一致、几何段的输入图元相容。翻译之后调用，
 * hull 与 domain 是两份从 SPIR-V 读出的细分段信息（input_control_points 由
 * 调用方填好：外壳段填补丁控制点数，域段填外壳段的输出控制点数），
 * geometry_input 是几何段的输入图元（没有几何段时不读，交 UNKNOWN）。 */
static inline struct d3d12_tess_check_result
d3d12_tess_check_compat(const struct d3d12_tess_stage_info *hull,
                        const struct d3d12_tess_stage_info *domain,
                        bool has_geometry,
                        enum d3d12_tess_geometry_input geometry_input)
{
   if (hull->domain != domain->domain)
      return d3d12_tess_check_fail(D3D12_TESS_CHECK_DOMAIN_MISMATCH,
                                   E_INVALIDARG, "domain");
   if (hull->output_control_points != domain->input_control_points)
      return d3d12_tess_check_fail(D3D12_TESS_CHECK_CONTROL_POINTS_MISMATCH,
                                   E_INVALIDARG, "control point count");
   if (!d3d12_tess_output_matches_domain(hull->output, hull->domain))
      return d3d12_tess_check_fail(D3D12_TESS_CHECK_OUTPUT_TOPOLOGY_MISMATCH,
                                   E_INVALIDARG, "output topology");
   if (has_geometry &&
       !d3d12_tess_geometry_input_matches(geometry_input, hull->output))
      return d3d12_tess_check_fail(D3D12_TESS_CHECK_GEOMETRY_INPUT_MISMATCH,
                                   E_INVALIDARG, "geometry input primitive");
   return d3d12_tess_check_pass();
}

#endif /* D3D12_TESS_RULES_H */
