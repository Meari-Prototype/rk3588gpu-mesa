/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 图形管线状态的组装（模块文档 rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）。
 *
 * pfnCalcPrivatePipelineStateSize、pfnCreatePipelineState 与
 * pfnDestroyPipelineState 三个设备核心表项由计算与图形两条路径共用，按参数结构里
 * 的着色器句柄分路：只有计算着色器走 d3d12_pipeline.c 的计算路径（行为不变）；
 * 只有顶点着色器走本文件的图形路径；两者都有或都没有时返回 E_INVALIDARG。分路的
 * 判断在 d3d12_pipeline.c 的 pipeline_route，两个入口用同一份。
 *
 * 图形路径的创建按次序做五件事：校验参数与各段对象（顶点、成对的外壳与域、
 * 可选的几何与可选的像素五段着色器、三种状态、输入布局）、算各段变体键、把
 * 三种状态与输入布局翻成 Vulkan 状态、把五段按顶点、外壳、域、几何、像素的
 * 次序译成 SPIR-V（外壳取出的补丁位置偏移交给域段，细分一致性在翻译之后判）、
 * 在内部逻辑设备上把各段一起编成 Mali 二进制。对象里只放编译结果的不透明指针、
 * 翻出的状态与一份摘要：不引用运行时的代码缓冲、着色器对象与状态对象。运行时
 * 建成管线状态之后立即销毁它们（计算路径的模块文档已记下这个次序）。
 *
 * 翻出的三组状态与顶点输入按值存在对象里：VkVertexInputBindingDescription、
 * VkVertexInputAttributeDescription、VkVertexInputBindingDivisorDescription 与八个
 * 颜色混合附件都是对象自己的数组，不指向调用方的栈。混合、光栅化与深度模板三组
 * 是纯数据的镜像结构（d3d12_blend_vk.h 等三个头不引 vulkan.h）。
 *
 * 渲染目标格式、深度格式、采样数与拓扑类型存的是 D3D12 的取值：DXGI 到 pipe
 * 格式只经 d3d12_format.h 的 d3d12_format_rtv_pipe 与 d3d12_format_dsv，校验、
 * 编译与绘制三处用同一个结果；换算成 VkFormat 与 VkPrimitiveTopology 在 PanVK
 * 一侧做（d3d12_panvk_backend.h，那里带 Vulkan 的包含路径与依赖）。
 *
 * 销毁：把各段 PanVK 着色器成对交回后端表的 gfx_shader_destroy（外壳、域、几何
 * 与像素段缺席时对应的一项为空），再把存活管线状态数减一。计算路径的销毁不变。
 *
 * 流输出（模块文档 rk3588gpu-win/docs/d3d12/gs-tess-so/stream-output/）：管线状态的参数结构没有
 * 流输出字段，声明随带流输出的着色器对象交来。创建时先在顶点、几何、域三个句柄里
 * 找带流输出的那一份（校验与建两个入口共用 d3d12_pipeline_gfx_check 里的
 * d3d12_so_route），再按内部设备的变换反馈能力校验声明、算流输出表（源阶段的输出
 * 签名加声明，d3d12_so_validate 与 d3d12_so_plan_build），把表交给后端表的
 * gfx_shader_compile。RasterizedStream 为"没有流送光栅化"时置光栅化丢弃并去掉片元
 * 段，为 1～3 时交光栅化流号。对象里记一份摘要（源阶段、项数、四个步长）供绘制准备
 * 取用。带流输出的管线状态不查、不存着色器缓存与管线库：缓存的键不含流输出声明。
 *
 * 文档：D12-PSO-GPSO
 */

#ifndef D3D12_PIPELINE_GFX_H
#define D3D12_PIPELINE_GFX_H

#include "d3d12_adapter.h"

#include "d3d12_blend_vk.h"
#include "d3d12_cache_link.h"
#include "d3d12_depth_stencil_vk.h"
#include "d3d12_element_layout.h"
#include "d3d12_format.h"
#include "d3d12_fsc_rules.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_pipeline.h"
#include "d3d12_rasterizer_vk.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_so_rules.h"
#include "d3d12_state_objects.h"
#include "d3d12_tess_rules.h"
#include "d3d12_vertex_input_vk.h"
#include "d3d12_vinst_rules.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 图形管线状态对象的建成标记。计算路径的标记是 0x204F5350（'PSO '），两者都在
 * 对象头的第一个字段，pfnDestroyPipelineState 按它选销毁路径。 */
#define D3D12_PIPELINE_GFX_MAGIC 0x4F535047u /* 'GPSO' 按小端读成的 32 位值 */

/* 原因串的上限。最长的一项写出渲染目标序号、格式与原值，或着色器句柄与种类。 */
#define D3D12_PIPELINE_GFX_REASON_MAX 384u

/* 渲染目标上限，与 D3D12 的渲染目标个数上限相同。 */
#define D3D12_PIPELINE_GFX_RENDER_TARGETS 8u

/* 校验通过之后的取值：创建按它取两份着色器、三种描述、元素表与管线键。
 * 描述是对象里的副本（d3d12_state_objects.h 的查询函数交出的同一次复制）。 */
struct d3d12_pipeline_gfx_checked {
   /* 顶点管线：vertex 必有（kind 1），hull/domain 成对，geometry 与 pixel 可空。
    * 网格管线：mesh 必有（kind 13），amplification 可空（kind 14），vertex、hull、
    * domain 与 geometry 都为空；pixel 与网格管线共用。 */
   struct d3d12_shader_info vertex;
   struct d3d12_shader_info mesh;
   struct d3d12_shader_info amplification;
   struct d3d12_shader_info hull;
   struct d3d12_shader_info domain;
   struct d3d12_shader_info geometry;
   struct d3d12_shader_info pixel;
   bool has_tessellation;
   bool has_geometry;
   bool has_pixel;
   bool has_mesh;
   bool has_amplification;
   /* 流输出：三个句柄（顶点、几何、域）里带流输出的那一份决定源阶段与取字节码的
    * 句柄（d3d12_so_rules.h 的 d3d12_so_route），没有流输出时源阶段为 0。运行时
    * 把带流输出的顶点程序的字节码放在几何句柄里时源阶段是顶点、has_geometry 为假；
    * 放进几何句柄的顶点程序与顶点句柄的程序哈希不同时 hash_mismatch 为真。 */
   enum d3d12_so_stage stream_output_stage;
   enum d3d12_so_carrier stream_output_carrier;
   bool stream_output_hash_mismatch;
   /* 取字节码的那一份句柄上流输出声明的条数（NumEntries）。源阶段非 0 而条数为 0
    * 时不写任何输出，PanVK 也按没有流输出处理（变换反馈信息为空）。 */
   unsigned stream_output_entries;
   D3D12DDI_BLEND_DESC_0010 blend;
   D3D12DDI_DEPTH_STENCIL_DESC_0095 depth_stencil;
   D3D12DDI_RASTERIZER_DESC_0102 rasterizer;
   struct d3d12_element_layout_info elements;
   struct d3d12_root_signature_layout root_signature;
   /* 渲染目标与深度格式是去向定下之后的取值：空附件记 UNKNOWN（null 掩码里的
    * 位同时置上），没有深度模板附件时 dsv_format 为 UNKNOWN。null_note 是第一条
    * 空附件的说明，建立入口写一行。 */
   DXGI_FORMAT render_target_formats[D3D12_PIPELINE_GFX_RENDER_TARGETS];
   unsigned null_attachment_mask;
   /* 应用在 DDI 上声明的渲染目标格式（RTVFormats 的原值，前 render_target_count
    * 项有效，其余为 0），不随空附件改记。 */
   DXGI_FORMAT declared_render_target_formats[D3D12_PIPELINE_GFX_RENDER_TARGETS];
   char null_note[192];
   DXGI_FORMAT dsv_format;
   struct d3d12_format_dsv_info dsv; /* dsv_format 经 d3d12_format_dsv 的换算 */
   unsigned render_target_count;
   unsigned sample_count;
   unsigned sample_quality;
   unsigned sample_mask;
   /* 强制采样数与无附件采样数的计划（d3d12_fsc_rules.h 的 d3d12_fsc_decide）：
   * 建立入口按它把强制采样数交给后端、把无附件采样数当光栅化采样数，绘制一侧
   * （D12-DRAW）按 plan.forced 在绘制前下发取值。 */
   struct d3d12_fsc_plan fsc;
   unsigned topology_type;
   unsigned ib_strip_cut_value;
   D3D12DDI_PIPELINE_STATE_FLAGS flags;
   unsigned node_mask;
   bool point_topology;
   /* 视图实例化（d3d12_vinst_rules.h）：规则头按参数的描述算出的计划。个数为 0
    * 时计划的 hr 为 S_OK、摘要的 view_count 为 0（这条管线不做视图实例化），
    * 建立一侧按它决定要不要按变体编。 */
   struct d3d12_vinst_plan view_instancing;
};

/* 对象里的内容。建成行里的取值与查询函数给出的相同。 */
struct d3d12_pipeline_gfx_info {
   /* 各段着色器程序：程序版本与运行时给的哈希。没有几何段时 geometry 两项为 0，
    * 没有像素着色器时 pixel 两项为 0，像素的 has_pixel 一位见下面；没有细分段
    * 时 hull 与 domain 两项为 0，细分段的 has_tessellation 一位见下面。网格管线
    * 没有顶点段（vertex 两项为 0），网格与放大两段的四项见下面，两位存在标志同
    * 在那里。 */
   unsigned vertex_program_version;
   unsigned mesh_program_version;
   unsigned amplification_program_version;
   unsigned hull_program_version;
   unsigned domain_program_version;
   unsigned geometry_program_version;
   unsigned pixel_program_version;
   D3D12DDI_SHADERCACHE_HASH vertex_hash;
   D3D12DDI_SHADERCACHE_HASH mesh_hash;
   D3D12DDI_SHADERCACHE_HASH amplification_hash;
   D3D12DDI_SHADERCACHE_HASH hull_hash;
   D3D12DDI_SHADERCACHE_HASH domain_hash;
   D3D12DDI_SHADERCACHE_HASH geometry_hash;
   D3D12DDI_SHADERCACHE_HASH pixel_hash;

   /* 各段变体键的摘要与条数。摘要按整份键的字节算（FNV-1a 64 位），用于核对
    * 两份管线状态能否共用翻译结果；条数是位置号表的项数与顶点输入表的项数。
    * 没有几何段时几何键为空，它的摘要与条数因此与有几何段的管线不同；外壳键
    * 与域键没有细分段时为空（外壳键带控制点输入、输出与补丁常量输出三张表，
    * 域键带控制点输入、输出与补丁常量输入三张表）。 */
   uint64_t vertex_key_digest;
   uint64_t hull_key_digest;
   uint64_t domain_key_digest;
   uint64_t geometry_key_digest;
   uint64_t pixel_key_digest;
   bool point_topology;
   unsigned vertex_key_inputs;
   unsigned vertex_key_outputs;
   unsigned hull_key_inputs;
   unsigned hull_key_outputs;
   unsigned domain_key_inputs;
   unsigned domain_key_outputs;
   unsigned geometry_key_inputs;
   unsigned geometry_key_outputs;
   unsigned pixel_key_inputs;
   unsigned pixel_key_outputs;
   unsigned linked_inputs;
   unsigned unwritten_inputs; /* 顶点或几何输出里没有的像素输入，取值未定义 */
   unsigned linked_geometry_inputs;
   unsigned unwritten_geometry_inputs; /* 顶点输出里没有的几何输入，取值未定义 */

   /* 编译结果：各段的二进制与共享内存字节数、顶点段是否写点大小、两个阶段是否
    * 写内存、顶点段是否多编了软件变体，以及片元段的五项（写深度、写模板、写覆盖、
    * 按采样执行、显式提前深度测试）。has_geometry 与 has_pixel 是几何段与像素段
    * 是否存在的两位；没有像素着色器时片元段的五项与片元段写内存一位为假。绘制
    * （D12-DRAW）按写深度安排提前深度，按写模板设 stencil_from_shader，按写覆盖
    * 与按采样执行设片元段的状态；写内存的三项说明绘制要不要走计算路径（模块文档
    * rk3588gpu-win/docs/d3d12/gfx-pipelines/uav-all-stages/）。 */
   bool has_geometry;
   bool has_pixel;
   /* 网格管线的两位：has_mesh 为真时这条管线状态的下一个光栅前阶段是网格段（没有
    * 顶点段），绘制一侧按它选网格绘制入口；has_amplification 表示另有放大段。 */
   bool has_mesh;
   bool has_amplification;
   bool vertex_writes_point_size;
   unsigned vertex_binary_size;
   unsigned fragment_binary_size;
   unsigned vertex_shared_size;
   unsigned fragment_shared_size;
   bool vertex_writes_memory;
   bool vertex_software_variant;
   bool fragment_writes_memory;
   bool fragment_writes_depth;
   bool fragment_writes_stencil;
   bool fragment_writes_coverage;
   bool fragment_sample_shading;
   bool fragment_early_fragment_tests;

   /* 细分：has_tessellation 表示这份管线状态带外壳与域两段（D3D12 的细分只在
    * 两段同时存在时启用）；hull_input_control_points 是外壳段声明的输入控制点
    * 数（1～32），没有细分段时为 0。设图形状态在 has_tessellation 为真时交外壳
    * 与域两个阶段描述与 pTessellationState（patchControlPoints 取这里的输入控制
    * 点数；它在补丁控制点数动态状态化之后不被读取，只补结构的必填字段），为假
    * 时两段与那个结构都不交。 */
   bool has_tessellation;
   unsigned hull_input_control_points;

   /* 最后一个光栅前阶段（有几何段时是几何段，否则有细分段时是域段，否则是顶点
    * 段）的输出签名里有 SV_RenderTargetArrayIndex（SystemValue 4，
    * D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX）。取自建立时各段着色器对象的输出
    * 签名副本。绘制一侧没有附件时按它定通道层数（d3d12_cmd_pass.h 的
    * d3d12_cmd_pass_draw_layer_count）：写层号时取上限，否则取 1。视图实例化写的
    * 层号不在签名里，由 view_instancing 的 view_count 另判。 */
   bool writes_layer;

   /* 未细分的补丁作几何段输入（没有外壳与域段、拓扑类型是补丁、几何段声明
    * InputPatch）时几何段的控制点数 1～32，其余为 0。绘制时核拓扑的控制点数与它
    * 相同：几何模拟每个图元按它取顶点。 */
   unsigned geometry_patch_vertices;

   /* 外壳段译出的细分属性（d3d12_tess_rules.h 的枚举，从 SPIR-V 执行模式读
    * 出），建成行的 tess= 段按它们写；没有细分段时三个枚举都是 UNSPECIFIED、
    * 输出控制点数为 0。输入控制点数在上面，输出控制点数是外壳段声明的值。 */
   enum d3d12_tess_domain tess_domain;
   enum d3d12_tess_partitioning tess_partitioning;
   enum d3d12_tess_output_topology tess_output_topology;
   unsigned tess_output_control_points;

   /* 流输出：item_count 是流输出表的项数，0 表示这条管线没有流输出；
    * stream_output_stage 是源阶段（顶点 1、几何 2、域 4），四个步长是表里各缓冲
    * 每个顶点前进的字节数。绘制准备按 item_count 是否非 0 决定要
    * 不要开始变换反馈，建成行的 so= 段按这些值写。 */
   unsigned stream_output_items;
   enum d3d12_so_stage stream_output_stage;
   uint32_t stream_output_strides[D3D12_SO_MAX_BUFFERS];

   /* 三种状态翻出的 Vulkan 状态。 */
   struct d3d12_vk_color_blend_state blend;
   struct d3d12_vk_raster_state raster;
   struct d3d12_vk_depth_stencil_state depth_stencil;

   /* 顶点输入：三组描述的数组按值存在对象里。 */
   struct d3d12_vk_vertex_input vertex_input;

   /* 渲染目标、深度、采样与拓扑。渲染目标与深度格式是去向定下之后的取值
    * （空附件与没有深度模板附件记 UNKNOWN），采样、拓扑等是原值。
    * 编译与开通道按 render_target_formats 换算。
    * declared_render_target_formats 是应用在 DDI 上声明的格式（RTVFormats 的
    * 原值，前 render_target_count 项有效），绘制时与绑定的渲染目标比对、写进
    * 格式不符行的是它：没有像素着色器时 render_target_formats 全记 UNKNOWN，与
    * 应用声明的格式不同。 */
   unsigned render_target_count;
   DXGI_FORMAT render_target_formats[D3D12_PIPELINE_GFX_RENDER_TARGETS];
   DXGI_FORMAT declared_render_target_formats[D3D12_PIPELINE_GFX_RENDER_TARGETS];
   unsigned null_attachment_mask;
   DXGI_FORMAT dsv_format;
   unsigned sample_count;
   unsigned sample_quality;
   unsigned sample_mask;
   /* 光栅化采样数：建立入口交给编译的同一个取值，绘制时设图形状态读它。没有附件
    * 的管线取计划的无附件采样数（光栅化按 ForcedSampleCount 的样式进行，与渲染
    * 目标的采样数无关），有附件的管线等于 sample_count。sample_count 保留
    * SampleDesc.Count 的原义，供渲染目标采样数核对与建成行使用。 */
   unsigned rasterization_samples;
   /* 强制采样数与无附件采样数（d3d12_fsc_rules.h）：绘制一侧按 plan.forced 下发
    * 取值、按 plan.no_attachment_samples 定无附件通道的光栅化采样数，plan.widen 是
    * 片元段按加宽的覆盖掩码编、plan.note 是规范未定义组合的说明（建立时已写一行，
    * 留在这里供查询）。 */
   struct d3d12_fsc_plan fsc;
   unsigned topology_type;      /* D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE */
   unsigned ib_strip_cut_value; /* D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE */
   D3D12DDI_PIPELINE_STATE_FLAGS flags;
   unsigned node_mask;
   unsigned push_constant_dwords;
   struct d3d12_pipeline_root_signature root_signature;

   /* 视图实例化（d3d12_vinst_rules.h）：规则头的摘要（个数、标志、层掩码、两张
    * 表、要不要写视口号、非空子集的个数）与这条管线实际编出的份数。不做的管线
    * 摘要的 view_count 为 0、份数为 1（只有第 0 份）。绘制一侧按摘要
    * 算有效层掩码与变体下标（d3d12_vinst_effective_mask 与
    * d3d12_vinst_variant_index）。 */
   struct d3d12_vinst_state view_instancing;
   unsigned view_instancing_variants;
};

/* 图形管线状态对象的私有内存字节数：对象头、上面那份摘要（含顶点输入的三组
 * 数组）、十五份视图实例化变体的各段 PanVK 着色器对象指针。与参数无关。 */
SIZE_T
d3d12_pipeline_gfx_private_size(void);

/* 校验图形管线状态的参数结构、三类对象与格式。两个入口用同一份判断：
 * pfnCalcPrivatePipelineStateSize 拒绝时返回 0，pfnCreatePipelineState 按同一份判断
 * 再判一次并返回错误码。out 为空时只判不填。
 *
 * 库引用（LibraryReference.hLibrary）非空时不拒绝：建立时按下标取管线库条目，取
 * 不到或键不同时写原因后照普通建管线编译（d3d12_pipeline.c 与 d3d12_pipeline_gfx.c
 * 的建管线一处）。
 *
 * 拒绝的条件与码：
 * - 只有放大段而没有网格段、网格段与顶点/外壳/域/几何任一段同用、网格管线带流
 *   输出声明：E_INVALIDARG；
 * - 视图实例化的描述按 d3d12_vinst_rules.h 的判定次序判：个数大于 4 或位置数组
 *   为空 E_INVALIDARG，多视图与两张表的能力不足、层号重复或超上限 E_NOTIMPL；
 * - NodeMask 不是 0 或 1、Flags 有已知位（0x4、0x8）之外的位：E_INVALIDARG；
 * - 根签名句柄为空、各段着色器句柄不是建成的对象或种类不符、着色器与管线状态的
 *   根签名不是同一个、三种状态对象或输入布局不是建成的对象：E_INVALIDARG；
 * - 细分阶段不成对（只有外壳或只有域）、有外壳与域段而拓扑类型不是补片：
 *   E_INVALIDARG；拓扑类型是补片而没有外壳与域段：E_NOTIMPL（未细分的补丁作
 *   几何段输入与流输出本驱动不支持）；
 * - NumRenderTargets 越过 8、IBStripCutValue 越出三个取值、渲染目标或深度格式
 *   不在格式表内：E_INVALIDARG；
 * - SampleDesc.Count（取 0 时按 1）不是 1、2、4、8、16，或有附件的格式在这一
 *   采样数下没有质量档：E_NOTIMPL。
 * 不拒绝的情形：UNKNOWN 与在表内而不能作附件的渲染目标格式当空附件；不能作深度
 * 模板目标的深度格式按没有深度模板附件；SampleDesc.Quality 不校验（vkd3d-proton
 * 的做法）。
 * 成功时返回 S_OK，reason 为空串。 */
HRESULT
d3d12_pipeline_gfx_check(struct d3d12_device *dev,
                         const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                         struct d3d12_pipeline_gfx_checked *out, char *reason,
                         size_t reason_size, const char **key);

/* pfnCreatePipelineState 的图形路径。memory 是运行时给的私有内存（大小由
 * pfnCalcPrivatePipelineStateSize 回答），就地构造对象。hRTPipelineState 是运
 * 行时管线状态句柄，随两段的查缓存与存缓存交下去，0118 版按 {Handle, Type} 交给
 * 运行时的回调。成功时把存活管线状态数加一并写建成行；拒绝时写一行原因并返回错
 * 误码，设备上不留半个对象。 */
HRESULT
d3d12_pipeline_gfx_create(struct d3d12_device *dev,
                          const D3D12DDIARG_CREATE_PIPELINE_STATE_0099 *args,
                          void *memory,
                          D3D12DDI_HRTPIPELINESTATE hRTPipelineState);

/* 拆一个图形管线状态对象：各段 PanVK 着色器成对交回后端表的 gfx_shader_destroy，
 * 存活管线状态数减一，建成标记清零。调用方已按标记确认对象建成过。 */
void
d3d12_pipeline_gfx_destroy(struct d3d12_device *dev, void *memory);

/* 取对象里的内容；memory 为空或不是建成的图形管线状态时返回假，out 不动。 */
bool
d3d12_pipeline_gfx_get_info(const void *memory,
                            struct d3d12_pipeline_gfx_info *out);

/* 取各段编译结果（PanVK 着色器对象的不透明指针）：图形绘制（D12-DRAW）绑定时
 * 用。没有几何段时几何段返回空，没有像素着色器时片元段返回空，没有细分段时
 * 外壳段与域段返回空。memory 为空或不是建成的图形对象时返回空。这五个取第 0
 * 份，与按变体取（下面的五个 _variant 入口）传 0 相同。 */
void *
d3d12_pipeline_gfx_get_vertex_shader(const void *memory);

/* 网格管线的任务（放大）段与网格段的编译结果：网格绘制绑定时用。
 * 顶点管线两段都返回空，网格管线没有放大段时任务段返回空。 */
void *
d3d12_pipeline_gfx_get_task_shader(const void *memory);

void *
d3d12_pipeline_gfx_get_mesh_shader(const void *memory);

void *
d3d12_pipeline_gfx_get_hull_shader(const void *memory);

void *
d3d12_pipeline_gfx_get_domain_shader(const void *memory);

void *
d3d12_pipeline_gfx_get_geometry_shader(const void *memory);

void *
d3d12_pipeline_gfx_get_fragment_shader(const void *memory);

/* 按视图实例化的变体下标取各段编译结果（D12-X12-VINST 的绘制一侧用）：带实例
 * 掩码标志的管线状态按层掩码的非空子集各编一份，绘制按有效层掩码算出的下标取
 * 那一份。memory 为空或不是建成的图形对象时返回空；下标不小于这条管线实际编出
 * 的份数时写一行原因（只写第一次）并交回第 0 份。 */
void *
d3d12_pipeline_gfx_get_vertex_shader_variant(const void *memory,
                                             unsigned variant);

void *
d3d12_pipeline_gfx_get_task_shader_variant(const void *memory,
                                           unsigned variant);

void *
d3d12_pipeline_gfx_get_mesh_shader_variant(const void *memory,
                                           unsigned variant);

void *
d3d12_pipeline_gfx_get_hull_shader_variant(const void *memory,
                                           unsigned variant);

void *
d3d12_pipeline_gfx_get_domain_shader_variant(const void *memory,
                                             unsigned variant);

void *
d3d12_pipeline_gfx_get_geometry_shader_variant(const void *memory,
                                               unsigned variant);

void *
d3d12_pipeline_gfx_get_fragment_shader_variant(const void *memory,
                                               unsigned variant);

/* 取对象里的视图实例化摘要。memory 为空或不是建成的图形管线状态时返回假，out
 * 不动；否则填好 out 并回答这条管线做不做视图实例化（摘要的 view_count 非 0）。
 * 不带视图实例化的管线状态填全 0 并返回假。 */
bool
d3d12_pipeline_gfx_view_instancing(const void *memory,
                                   struct d3d12_vinst_state *out);

/* ---- 着色器缓存的接入 --------------------------------------
 *
 * 建图形管线状态时两段各按 d3d12_cache_rules.h 的键先查运行时的缓存：两段都
 * 命中时用反序列化交回的两段、跳过翻译与编译；任一段未命中时两段仍然一起翻译
 * 与链接（一段的二进制是针对另一段链接编出的，不能与命中的那段混用），全部校验
 * 通过之后两段各存一次。命中与未命中各写一行
 * "shader cache hit|miss: stage <vertex|pixel> key <键的前 8 字节>"。缓存的任何
 * 失败都按未命中处理，建成结果不受影响。
 *
 * 各段的键在创建时各存一份进对象（堆上，销毁时释放；七块，次序顶点、像素、
 * 外壳、域、几何、网格、放大），供管线库按阶段取用。网格与放大两块的键与补出
 * 的空片元段的合成像素键只由 d3d12_pipeline_gfx_get_library_key 取，运行时的
 * 着色器缓存与编译器插件用的 d3d12_pipeline_gfx_get_cache_key 仍取不到它们。 */

/* 取该阶段创建时存下的运行时缓存键。stage 取 enum d3d12_gfx_shader_stage：像素 0、
 * 顶点 1、几何 2、外壳 3、域 4。对象没有这一段时返回假，out 不动：没有像素
 * 着色器时取像素段、没有细分段时取外壳与域、没有几何段时取几何段、网格管线取
 * 顶点段都返回假。顶点与像素的行为与只有两段键时相同，编译器插件
 * （d3d12_compile_device.c）按它们取键。网格管线一律回假（这两段不进缓存）；
 * 补出的空片元段（程序版本为 0）也回假。 */
bool
d3d12_pipeline_gfx_get_cache_key(const void *memory, unsigned stage,
                                 struct d3d12_cache_key *out);

/* 取该阶段创建时存下的管线库键。与 get_cache_key 的差别是网格管线的网格 13、
 * 放大 14 两段，以及深度范围测试补出的空片元段的合成键（阶段 0、码流字节数 0）
 * 也在这里给出。顶点管线取顶点段；网格管线取网格段（有放大段时另取放大段）；
 * 对象没有这一段时返回假。管线库存条目与按引用取条目时用这个入口。 */
bool
d3d12_pipeline_gfx_get_library_key(const void *memory, unsigned stage,
                                   struct d3d12_cache_key *out);

/* 取这条图形管线状态建成的链接记录（d3d12_cache_link.h）的副本：段组成含几何、
 * 细分、流输出、视图实例化、补空片元段或网格任一项时建管线分配一份，其余管线
 * 状态没有。memory 为空、不是建成的对象或没有链接记录时返回假，out 不动。管线库
 * 存多段条目时按它取比对字段与派生字段；视图实例化段的字段由建管线时的计划填。
 * 派生字段与 d3d12_pipeline_gfx_get_info 的同名字段同源。 */
bool
d3d12_pipeline_gfx_get_link(const void *memory, struct d3d12_cache_link *out);

/* 取第 variant 份里某一段的编译结果（PanVK 着色器对象的不透明指针）：管线库存
 * 多段条目时按阶段表与份号逐段取用。stage 取 enum d3d12_gfx_shader_stage 的七个
 * 图形阶段（顶点 1、任务 14、网格 13、外壳 3、域 4、几何 2、像素 0）；对象没有
 * 这一段、stage 不是这七段之一或 variant 不小于实际编出的份数时返回空（越界写
 * 一行原因，只写第一次，不退回第 0 份）。memory 为空或不是建成的对象时返回空。 */
void *
d3d12_pipeline_gfx_get_stage_shader_variant(const void *memory,
                                            unsigned variant, unsigned stage);

/* 取第 0 份变体里某一段的编译结果：与 d3d12_pipeline_gfx_get_stage_shader_variant
 * 传 0 相同。 */
void *
d3d12_pipeline_gfx_get_stage_shader(const void *memory, unsigned stage);

/* 顶点段的配对记录（d3d12_cache_rules.h 的 struct d3d12_cache_pair_record）：
 * 按对象里第 0 份变体的顶点段与片元段取，规则与本模块存缓存时写进条目头的
 * 记录相同（同一个函数）：有片元段时种类 D3D12_CACHE_PAIR_VERTEX_FIXED、掩码取
 * 片元段的 noperspective 掩码，没有时种类 D3D12_CACHE_PAIR_VERTEX_DYNAMIC、
 * 掩码 0。编译器插件存顶点段的元数据时用它，使插件写的条目与用户态驱动写的
 * 带同一份记录。memory 为空、不是建成的对象、out 为空或对象没有顶点段时返回假；
 * 后端取不到两段的接口时写一行原因（同一原因只写第一次）并返回假。 */
struct d3d12_cache_pair_record;
bool
d3d12_pipeline_gfx_get_vertex_pair_record(const void *memory,
                                          struct d3d12_cache_pair_record *out);

/* 这个图形管线状态有没有像素段（与 d3d12_pipeline_gfx_info 的 has_pixel 相同：
 * 按建管线时给的像素着色器句柄）。memory 为空或不是建成的对象时返回假。 */
bool
d3d12_pipeline_gfx_has_pixel(const void *memory);

/* 这条图形管线状态是网格管线（有网格段、没有顶点段）：绘制入口按
 * 它选网格绘制一侧。与 d3d12_pipeline_gfx_info 的 has_mesh 相同。memory 为空或不是
 * 建成的对象时返回假。 */
bool
d3d12_pipeline_gfx_has_mesh(const void *memory);

/* ---- 流输出 ------------------------------------------------ */

/* 图形管线状态对象里的流输出摘要：源阶段、表项数与四个步长。绘制准备
 * 与间接绘制按它判断这条管线要不要开始变换反馈。 */
struct d3d12_pipeline_gfx_stream_output {
   enum d3d12_so_stage stage;  /* 源阶段：顶点 1、几何 2、域 4；没有流输出时为 0 */
   unsigned item_count;        /* 流输出表的项数；0 表示没有流输出 */
   uint32_t strides[D3D12_SO_MAX_BUFFERS]; /* 四个缓冲每个顶点前进的字节数 */
};

/* 取对象里的流输出摘要。memory 为空或不是建成的图形管线状态时返回假，out 不动；
 * 否则填好 out 并回答这条管线有没有流输出表项（项数非 0）。 */
bool
d3d12_pipeline_gfx_stream_output(
   const void *memory, struct d3d12_pipeline_gfx_stream_output *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_PIPELINE_GFX_H */
