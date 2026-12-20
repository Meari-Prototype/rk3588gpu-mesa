/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 图形阶段的变体键（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/）。
 *
 * 键是纯数据：阶段、拓扑类型是否为点、像素的三个输出选项（混合状态是否用双源
 * 因子、光栅器采样数、深度范围测试是否打开），以及输入、输出与补丁常量三张表。
 * 图形管线状态（D12-PSO）在建管线状态时按顶点、外壳、域、可选的几何与可选的
 * 像素五份 DDI 签名填好表，按混合状态、采样描述与深度范围测试填三个输出选项；
 * 三个输出选项随翻译入口的参数交给翻译库（深度范围测试一项由编译入口另收，
 * 见下），整份键的摘要与条数进建成行，用于核对两份管线状态的输入输出是否同形。
 * 几何段的键只在管线有几何着色器时填：它记几何的输入与输出两组表，没有几何段时留空，
 * 摘要因此与有几何段的管线不同。外壳与域两段的键只在管线成对给出外壳与域着色器
 * 时填：外壳键记控制点输入与控制点输出两组表加补丁常量输出一张表，域键记控制点
 * 输入与输出两组表加补丁常量输入一张表；补丁常量表里 SystemValue 为 0 的项
 * （用户量）位置号是寄存器加补丁位置偏移，细分因子与内因子是系统值，不占
 * 位置号。
 *
 * 表项由阶段链接（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/linkage/）与输入布局
 * 一侧（d3d12_element_layout_vertex_key_inputs）填，内容只取自 DDI 的签名条目：
 * 系统值、寄存器、掩码、分量类型与最小精度，位置号与分量号按 D3D 的寄存器直连
 * 规则从寄存器与掩码算出。表不交给翻译库：翻译库按 DXIL 元数据的起始行与起始列
 * 定阶段输入输出的位置号与分量号，与表里算出的相同（模块文档的设计一节）。本
 * 文件只定义结构与比较函数，不依赖设备，不做 I/O，也不认识 DDI 的结构。
 *
 * 文档：D12-GSH-COMP
 */

#ifndef D3D12_GFX_SHADER_KEY_H
#define D3D12_GFX_SHADER_KEY_H

#include <stdbool.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 阶段：与程序头高 16 位的种类相同（像素 0、顶点 1、几何 2、外壳 3、域 4、
 * 网格 13、放大 14）。几何一段与另外四段一样按自己的签名填一份键；没有几何段时
 * 这份键留空、不参与摘要。外壳与域成对：两段都给出时各填一份键，否则两份都留空。
 * 网格与放大两段只由网格管线的阶段链接填（网格管线的键不进着色器缓存与管线库，
 * 见 d3d12_pipeline_gfx.c）。 */
enum d3d12_gfx_shader_stage {
   D3D12_GFX_SHADER_PIXEL = 0,
   D3D12_GFX_SHADER_VERTEX = 1,
   D3D12_GFX_SHADER_GEOMETRY = 2,
   D3D12_GFX_SHADER_HULL = 3,
   D3D12_GFX_SHADER_DOMAIN = 4,
   D3D12_GFX_SHADER_MESH = 13,
   D3D12_GFX_SHADER_TASK = 14,
};

/* 一组输入或输出的表项上限。D3D11 与 D3D12 的一个阶段最多 32 个输入或输出
 * 寄存器；键按上限定长，表满时由阶段链接写原因拒绝。 */
#define D3D12_GFX_SHADER_KEY_MAX_IO 32u

/* 一个阶段输入或输出，对应 DDI 签名里的一项。location 与 component 是 Vulkan
 * 的位置号与分量号：用户语义取寄存器号与掩码里最低的置位；系统值与不占寄存器
 * 的项由翻译库发内建变量，两者记 0。 */
struct d3d12_gfx_shader_io {
   unsigned system_value;            /* D3D10_SB_NAME；0 表示没有系统值 */
   unsigned reg;                     /* DDI 签名条目的寄存器号 */
   unsigned mask;                    /* 分量掩码，低 4 位是 x、y、z、w */
   unsigned register_component_type; /* D3D_REGISTER_COMPONENT_TYPE */
   unsigned min_precision;           /* DDI 签名条目的 MinPrecision */
   unsigned location;                /* Vulkan 的位置号 */
   unsigned component;               /* Vulkan 的分量号 */
};

/* 图形阶段的变体键。dual_source_blending、sample_count、widen_coverage 与
 * depth_bounds 只对像素阶段有意义：dual_source_blending 表示混合状态的目标 0 用了
 * 双源混合因子（翻译库据此把 SV_Target0 与 SV_Target1 发成位置号 0 的 Index 0 与
 * 1），sample_count 是光栅器的采样数（翻译库用它回答 GetRenderTargetSampleCount 与
 * GetSamplePosition，0 表示管线组装还没有填，翻译时不设该选项），widen_coverage
 * 表示片元段的覆盖掩码加宽到全部采样（强制采样数大于 1 且有颜色渲染目标，编出的
 * 二进制与不加宽的不同），depth_bounds 见下面字段的说明。四者由图形管线状态的组装
 * 填。patch 一张表只有外壳与域两段的键用：外壳键记补丁常量输出，域键记补丁常量
 * 输入，其余阶段的键留空（patch_count 为 0）。 */
struct d3d12_gfx_shader_key {
   unsigned stage;       /* enum d3d12_gfx_shader_stage */
   bool point_topology;  /* 拓扑类型是否为点（D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT） */
   bool dual_source_blending; /* 混合状态的目标 0 是否用双源混合因子 */
   unsigned sample_count;     /* 光栅器采样数，0 表示未填 */
   bool widen_coverage;       /* 片元段的覆盖掩码加宽 */
   /* 像素阶段的深度范围测试：图形管线状态的 DepthBoundsTestEnable 非 0 且
    * DSVFormat 不是 UNKNOWN 时为真。为真的管线状态给片元段编一份带序言的变体
    * （序言读当前深度、按两个界限丢弃不通过的样本），为假时片元段的程序与没有
    * 这一项时逐条相同。顶点、几何、外壳与域各段的键恒为假。 */
   bool depth_bounds;
   unsigned input_count;
   struct d3d12_gfx_shader_io input[D3D12_GFX_SHADER_KEY_MAX_IO];
   unsigned output_count;
   struct d3d12_gfx_shader_io output[D3D12_GFX_SHADER_KEY_MAX_IO];
   unsigned patch_count;
   struct d3d12_gfx_shader_io patch[D3D12_GFX_SHADER_KEY_MAX_IO];
};

/* 清空键并把阶段与点拓扑设为给定值。表的项数清零。 */
static inline void
d3d12_gfx_shader_key_init(struct d3d12_gfx_shader_key *key, unsigned stage,
                          bool point_topology)
{
   if (key == NULL)
      return;
   memset(key, 0, sizeof(*key));
   key->stage = stage;
   key->point_topology = point_topology;
}

static inline bool
io_equal(const struct d3d12_gfx_shader_io *a,
         const struct d3d12_gfx_shader_io *b)
{
   return a->system_value == b->system_value && a->reg == b->reg &&
          a->mask == b->mask &&
          a->register_component_type == b->register_component_type &&
          a->min_precision == b->min_precision &&
          a->location == b->location && a->component == b->component;
}

/* 两个键是否相同：阶段、点拓扑、像素的四个输出选项与输入、输出、补丁常量三张表
 * 的每一项都相同。任一方为空时只在两者都为空时返回真。 */
static inline bool
d3d12_gfx_shader_key_equal(const struct d3d12_gfx_shader_key *a,
                           const struct d3d12_gfx_shader_key *b)
{
   unsigned i;

   if (a == NULL || b == NULL)
      return a == b;
   if (a->stage != b->stage || a->point_topology != b->point_topology ||
       a->dual_source_blending != b->dual_source_blending ||
       a->sample_count != b->sample_count ||
       a->widen_coverage != b->widen_coverage ||
       a->depth_bounds != b->depth_bounds ||
       a->input_count != b->input_count || a->output_count != b->output_count ||
       a->patch_count != b->patch_count)
      return false;
   if (a->input_count > D3D12_GFX_SHADER_KEY_MAX_IO ||
       a->output_count > D3D12_GFX_SHADER_KEY_MAX_IO ||
       a->patch_count > D3D12_GFX_SHADER_KEY_MAX_IO)
      return false;
   for (i = 0; i < a->input_count; i++) {
      if (!io_equal(&a->input[i], &b->input[i]))
         return false;
   }
   for (i = 0; i < a->output_count; i++) {
      if (!io_equal(&a->output[i], &b->output[i]))
         return false;
   }
   for (i = 0; i < a->patch_count; i++) {
      if (!io_equal(&a->patch[i], &b->patch[i]))
         return false;
   }
   return true;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_GFX_SHADER_KEY_H */
