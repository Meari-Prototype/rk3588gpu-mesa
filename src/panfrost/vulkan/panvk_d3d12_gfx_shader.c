/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-GSH-COMP、D12-GTS-TESS、D12-DXIL-HOOK、D12-GTS-GEOM
 *
 * D3D12 前端的图形着色器编译入口：把网格管线的任务段（放大段）、网格段与像素段，
 * 或顶点管线的顶点段、可选的外壳与域两段（成对）、可选的几何段与可选的片元段的
 * SPIR-V 经 Vulkan 运行时的公共编译路径交给 PanVK，给出
 * 的各段在同一次调用里编译并链接。路径与 vkCreateShadersEXT 的链接阶段相同：
 *
 *   每段 SPIR-V 各经 panvk_d3d12_shader_spirv_to_nir（panvk_d3d12_shader.c，
 *   与计算入口共用的前半段：码流头检查、各按自己的阶段取 NIR 与 SPIR-V 选项、
 *   vk_spirv_to_nir、preprocess_nir）译成 NIR → 按 Vulkan 的阶段次序（任务、
 *   网格、顶点、外壳、域、几何、片元）填一至七份 vk_shader_compile_info → 一次
 *   panvk_per_arch(compile_shaders_polygon_mode) 调用，着色器数 1 至 7。
 *
 * 两种管线互斥：顶点管线必须有顶点段；网格管线必须有网格段，另有可选的任务段与
 * 片元段，不得有顶点、外壳、域、几何段（MeshShader.md 的管线状态一节），不带
 * 流输出，也不做逐视图展开的一份（层号由网格段按顶点写）。没有任务段时网格段的
 * 编译信息带 VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT，PanVK 按这一位决定网格主段
 * 的编法。网格管线的拓扑由网格段的输出决定，状态里的拓扑不参与核对。
 *
 * 描述符集与推送常量的阶段掩码记在摘要里：顶点管线是 VK_SHADER_STAGE_ALL_GRAPHICS
 * （0x1f），网格管线另含任务与网格两位（0xdf）。推送常量仍按一段范围交给每一段，
 * 阶段各不同；绑定入口接受 0x1f 与 0xdf（见 panvk_d3d12_bind.c）。
 *
 * 网格管线的像素段另有按图元取值的输入（PerPrimitiveEXT 的对应物）：网格段的
 * 图元输出组与像素段的输入按寄存器号与掩码对位，沿用五段链接的寄存器直连规则
 * （DDI 签名条目没有语义名字段，翻译库也不装阶段输入输出回调，位置号与分量号由
 * DXIL 元数据的起始行与起始列决定，与键的寄存器直连一致），对位在前端的阶段链接
 * 里做。前端按位置号与掩码交来，本入口把对上的像素段输入标成 per_primitive。详见
 * panvk_d3d12_gfx_mark_primitive_inputs 上方的注释。
 *
 * 这个编译入口与 vk_device_shader_ops 的 compile 回调走同一个 compile_shaders
 * （panvk_vX_shader.c），只多收一项"多边形模式可能非 FILL"：D3D12 的填充模式在
 * 管线状态里是静态的，由编译状态的 wireframe 给出。链接在同一次调用里完成：
 * compile_shaders 按 Vulkan 的阶段次序倒着遍历，先编片元段，把片元段的静态
 * 插值方式作为下一段编译的输入；外壳与域的执行模式（域、划分、绕向或点模式）
 * 也在同一次编译里取并集（panvk_tess.h 的 panvk_tess_merge_nir_info），因此
 * 外壳与域必须在一次调用里给出。本文件不建 Vulkan 的管线对象。调用方给的各
 * 份编译信息都带 VK_SHADER_CREATE_LINK_STAGE_BIT_EXT（只有一段时不带），阶段
 * 次序按 vk_shader_cmp_graphics_stages：顶点、外壳、域、几何、片元。
 *
 * 外壳与域两段成对：D3D12 只在外壳与域同时存在时启用细分，只给一段（另一半为
 * 空）按参数不合法拒绝，不调 PanVK。两段都给出时编译状态的拓扑必须是补丁列表
 * （VK_PRIMITIVE_TOPOLOGY_PATCH_LIST），两段都为空时不得是它。外壳段译成 NIR
 * 之后 info.tess.tcs_vertices_out 为 0 时改为 1 并写一行详细档日志：Vulkan 的
 * OutputVertices 大于 0，而 D3D12 允许外壳输出 0 个控制点（此时控制点阶段不写
 * 输出，外壳计算程序的工作组宽度取 1）；外壳输出 0 个时域段的输入控制点数也是
 * 0，域段在这种管线里不读控制点。
 *
 * 几何段为空时行为与没有几何着色器时相同；片段为空时只编顶点与外壳、域、几何。
 * 顶点段的 next_stage_mask 指向实际给出的下一段，PanVK 按它决定顶点段多编哪些
 * 软件变体（下一阶段是外壳或几何着色器时必编，见 panvk_tess.h 的
 * panvk_vs_sw_variant_needed）。
 *
 * 外壳与域两段非空而内部设备没有启用 tessellationShader、几何段非空而内部设备
 * 没有启用 geometryShader 时，本入口在译成 NIR 之前写出阶段、入口名、字段与
 * 取值回 VK_ERROR_FEATURE_NOT_PRESENT，不调 PanVK：编译器在能力没打开时不认识
 * 这些阶段。
 *
 * 没有片元着色器时只编到片元之前的各段（Vulkan 允许只有顶点段的图形管线）。
 * PanVK 的 compile_shaders 接受着色器数 1 的顶点段：它只是不取片元段的插值
 * 方式，命令缓冲在绘制时从图形状态的 sysval 取同一组值。
 *
 * 深度范围测试（state->depth_bounds 为真）在片元段加一段序言：经不带
 * InputAttachmentIndex 的深度输入附件读当前深度，不在 sysval 给的 [min, max]
 * 内的样本丢弃（单采样 demote，多重采样合成覆盖掩码），见
 * panvk_d3d12_depth_bounds_apply 与 panvk_d3d12.h。这条管线没有像素着色器时补
 * 一份只有序言的空片元着色器（depth_bounds_empty_fragment）。深度写打开而片元
 * 段声明了提前深度测试时，变体去掉那一位（序言读的是已存深度，提前测试会让
 * 深度写先发生），摘要的 fragment_early_fragment_tests_dropped 记下这件事。
 * state->depth_bounds 为假时整条路径与没有这一项时逐条相同。
 *
 * 编译所需的状态子集见 panvk_d3d12.h 的 struct panvk_d3d12_gfx_state。PanVK
 * 编图形各段时只读 vk_graphics_pipeline_state 的四项：渲染通道状态的视图掩码
 * （顶点段的按视图循环与视图号降低）、颜色附件个数、多重采样状态的
 * sample_shading_enable 一位（片元段的 uses_sample_shading）与
 * rasterization_samples。D3D12 没有渲染通道，视图掩码由调用方
 * 按视图实例化交来（单视图为 0，逐条不变；多视图时编译、通道与图形状态
 * 三处必须相同，见 panvk_d3d12.h 的调用条件）；也没有 Vulkan 的
 * sampleShadingEnable 开关，但按采样执行不由这一位决定：
 * 像素着色器读 SV_SampleIndex 或按采样插值时，spirv_to_nir 按 SampleId 与
 * Sample 修饰自己置 uses_sample_shading，PanVK 编片元段时只是再按这位置位一次、
 * 不覆盖。因此本文件构造一份只含这四项的状态交给编译器，按采样执行不因
 * 零值状态丢失；拓扑、渲染目标格式、采样数与 alpha 转覆盖只在这里做合法性
 * 检查，不改变编出的二进制，例外是强制采样数大于 1 且有一个以上非空颜色渲染
 * 目标格式时片元段的覆盖掩码加宽（见文件末尾的编译调用）：这一位经颜色附件个数
 * 与 rasterization_samples 交给 PanVK 的片元编译，rasterization_samples 填的是
 * 强制采样数本身（0 与 1 都填 1），不是渲染目标的采样数，以免与多重采样混淆；
 * 渲染通道状态的附件信息另标成无效（MESA_VK_RP_ATTACHMENT_INFO_INVALID）作为
 * 判别位，原生 Vulkan 管线的这一项由运行时填成有效值，多重采样管线不会加宽。
 * 理由见模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/。
 *
 * 启用特性传设备的启用特性表（&device->vk.enabled_features），与计算路径相同：
 * 这是 panvk_d3d12_device.c 建内部设备时按物理设备报告取的交集（一百零六项，见
 * panvk_d3d12.h 的 panvk_d3d12_internal_enabled_features），绘制读的
 * dev->vk.enabled_features 也是这一份，编译与绘制按同一口径。PanVK 按特性编进
 * 的降低因此生效：片元段的裁剪与剔除距离检查（panvk_clip_cull.h）、固定槽
 * varying 的排布（shaderClipDistance、shaderCullDistance、multiViewport）都由这份
 * 启用特性决定。
 *
 * 流输出表（参数 xfb，可空）在译成 NIR 之后、编译之前交给 panvk_d3d12_xfb_apply，
 * 由它按表在最后一个光栅化前的阶段（有几何段时是几何段，有域段而没有几何段时是
 * 域段，否则是顶点段）建 nir_xfb_info（panvk_d3d12_xfb.c）。表为空时整条路径与
 * 逐条不变：不收集 info.outputs_written、不改 NIR、摘要的流输出表项数为 0。
 * 表与 NIR 对不上时按参数不合法拒绝并释放各段 NIR。
 *
 * D3D12 视图实例化逐视图展开的一份（state->layer 非 0）在同一个阶段写定值的 Layer
 * 输出（panvk_d3d12_fixed_layer_apply）：这一份按单视图编译（视图掩码 0），画进
 * 视图位置给定的数组层。layer 为 0 时不改 NIR。
 *
 * 越界行为固定，与计算路径是同一份（panvk_d3d12_shader_robustness）：存储
 * 缓冲与统一缓冲按 robustBufferAccess、图像按 robustImageAccess。顶点属性的
 * 越界由输入布局与硬件处理，不在着色器编译里。
 *
 * 顶点段总是编出硬件变体，必要时另编软件变体：写内存、填充模式是线框（设备
 * 启用了 fillModeNonSolid 时）、下一阶段是外壳或几何着色器或设备启用了
 * geometryShader（邻接拓扑可能用到）等情形，判据见 panvk_tess.h 的
 * panvk_vs_sw_variant_needed。实心的管线状态不为多边形模式多编软件变体：绘制
 * 时多边形模式恒为 FILL，不经多边形模式几何着色器。软件变体只在几何链里执行，
 * 实际绘制的硬件变体是 variants[0]，摘要的二进制长度与"是否写点大小"都取它。
 * 点大小不在编译里补：PanVK 绘制点图元时见到顶点段没有写点大小就按 1.0 取值。
 *
 * 每份编译信息各带一条推送常量范围（阶段各不同、偏移 0、长度由调用方给）；
 * 四套描述符集布局与计算路径是同一组，各自独立（不要求与管线布局兼容）。
 *
 * 编译无论成败都消耗给出的各段 NIR（vk_shader.h 对 compile 回调的约定，这个入口
 * 相同），调用之后不再碰它们。编译成功时各段的二进制已经上传到 GPU 内存
 * （compile_shaders 里调 panvk_shader_upload），销毁入口放掉各段各自的 BO。
 *
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的同一份静态库，
 * 带 -DPAN_ARCH=10），Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 *
 * 函数声明与每个入口的返回值含义在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/），设计选择在模块文档
 * rk3588gpu-win/docs/d3d12/shaders/compile-hook/ 与 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/。
 */

#include <string.h>

#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_device.h"
#include "vk_graphics_state.h"
#include "vk_log.h"
#include "vk_nir.h"
#include "vk_pipeline.h"
#include "vk_shader.h"
#include "vk_util.h"

#include "../d3d12/d3d12_shader_comment.h"

#include "spirv/nir_spirv.h"

/* 视图掩码非 0 时按降低前的 NIR 判顶点段是否写内存：需要
 * nir_shader_gather_info 与 nir_shader_get_entrypoint。 */
#include "nir.h"

/* 逐视图展开写层号要建指令。nir_builder.h 有一处缩进告警，与本文件无关，只关掉
 * 这一条（与 panvk_view_index.h 相同）。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "nir_builder.h"
#pragma clang diagnostic pop

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_shader.h"

#include "pan_props.h"

#ifdef PAN_WDDM

/* 本文件按 v10 编译一次，编译入口按架构各编一份：这里声明各架构的原型，再经
 * panvk_arch_dispatch_ret 按设备的架构调用，与 vk_device_shader_ops 的 compile
 * 回调选到的是同一份实现。写法与 panvk_d3d12_queue.c 相同。 */
#define PANVK_D3D12_GFX_COMPILE_PER_ARCH(_ver)                                 \
   VkResult panvk_v##_ver##_compile_shaders_polygon_mode(                      \
      struct vk_device *vk_dev, uint32_t shader_count,                        \
      struct vk_shader_compile_info *infos,                                   \
      const struct vk_graphics_pipeline_state *state,                         \
      const struct vk_features *enabled_features,                             \
      bool polygon_mode_may_be_non_fill,                                      \
      const VkAllocationCallbacks *pAllocator, struct vk_shader **shaders_out)

PANVK_D3D12_GFX_COMPILE_PER_ARCH(6);
PANVK_D3D12_GFX_COMPILE_PER_ARCH(7);
PANVK_D3D12_GFX_COMPILE_PER_ARCH(10);
PANVK_D3D12_GFX_COMPILE_PER_ARCH(12);
PANVK_D3D12_GFX_COMPILE_PER_ARCH(13);

/* 拒绝与失败的原因：同一种原因只写第一次，之后只计数（与"着色器"一节相同）。 */
enum panvk_d3d12_gfx_shader_log_reason {
   PANVK_D3D12_GFX_LOG_PARAMS,
   PANVK_D3D12_GFX_LOG_TOPOLOGY,
   PANVK_D3D12_GFX_LOG_RENDER_TARGETS,
   PANVK_D3D12_GFX_LOG_SAMPLES,
   PANVK_D3D12_GFX_LOG_MESH_STAGES,
   PANVK_D3D12_GFX_LOG_MESH_FEATURE,
   PANVK_D3D12_GFX_LOG_MESH_XFB,
   PANVK_D3D12_GFX_LOG_MESH_LAYER,
   PANVK_D3D12_GFX_LOG_PRIMITIVE_INPUTS,
   PANVK_D3D12_GFX_LOG_TESS_PAIR,
   PANVK_D3D12_GFX_LOG_TESS_FEATURE,
   PANVK_D3D12_GFX_LOG_GEOMETRY_FEATURE,
   PANVK_D3D12_GFX_LOG_VIEW_MASK_FEATURE,
   PANVK_D3D12_GFX_LOG_MULTIVIEW_GEOMETRY,
   PANVK_D3D12_GFX_LOG_MULTIVIEW_TESS,
   PANVK_D3D12_GFX_LOG_VS_VIEW_MASK_MEMORY,
   PANVK_D3D12_GFX_LOG_FIXED_LAYER_STAGE,
   PANVK_D3D12_GFX_LOG_FIXED_LAYER_OWN,
   PANVK_D3D12_GFX_LOG_WIDEN_COVERAGE,
   PANVK_D3D12_GFX_LOG_WIDEN_COVERAGE_OWN,
   PANVK_D3D12_GFX_LOG_LINK,
   PANVK_D3D12_GFX_LOG_COMPILE,
   PANVK_D3D12_GFX_LOG_COUNT,
};

static uint32_t panvk_d3d12_gfx_shader_log_counts[PANVK_D3D12_GFX_LOG_COUNT];

static uint32_t
panvk_d3d12_gfx_shader_log_once(enum panvk_d3d12_gfx_shader_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_gfx_shader_log_counts[reason]) == 1;
}

bool
panvk_d3d12_fixed_layer_apply(struct nir_shader *nir, uint32_t layer)
{
   if (layer == 0)
      return true;
   if (nir == NULL || (nir->info.stage != MESA_SHADER_VERTEX &&
                       nir->info.stage != MESA_SHADER_TESS_EVAL &&
                       nir->info.stage != MESA_SHADER_GEOMETRY)) {
      if (panvk_d3d12_gfx_shader_log_once(
             PANVK_D3D12_GFX_LOG_FIXED_LAYER_STAGE))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: layer %u "
                   "is to be written by the %s shader; the layer of a view is "
                   "written by a vertex, a tessellation evaluation or a "
                   "geometry shader",
                   layer,
                   nir != NULL ? _mesa_shader_stage_to_string(nir->info.stage)
                               : "absent");
      return false;
   }

   /* 着色器自己写了 Layer：规范的层级 1 不允许光栅化前的最后一段写它
    * [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:487]，本驱动报层级 1。
    * 这种程序照它自己的值画，不再加位置的层号，写一行原因。 */
   if (nir_find_variable_with_location(nir, nir_var_shader_out,
                                       VARYING_SLOT_LAYER) != NULL) {
      if (panvk_d3d12_gfx_shader_log_once(
             PANVK_D3D12_GFX_LOG_FIXED_LAYER_OWN))
         mesa_loge("panvk_d3d12: graphics shader compile: the %s shader "
                   "writes its own Layer output, view instancing tier 1 does "
                   "not allow it; the location layer %u is not added",
                   _mesa_shader_stage_to_string(nir->info.stage), layer);
      return true;
   }

   nir_variable *var = nir_variable_create(nir, nir_var_shader_out,
                                           glsl_uint_type(), "d3d12_view_layer");
   var->data.location = VARYING_SLOT_LAYER;

   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);

   if (nir->info.stage == MESA_SHADER_GEOMETRY) {
      /* 几何段每发一个顶点都要带层号：在每条 emit_vertex 之前写。 */
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            if (instr->type != nir_instr_type_intrinsic ||
                nir_instr_as_intrinsic(instr)->intrinsic !=
                   nir_intrinsic_emit_vertex)
               continue;
            b.cursor = nir_before_instr(instr);
            nir_store_var(&b, var, nir_imm_int(&b, (int)layer), 0x1);
         }
      }
   } else {
      /* 顶点与域段：spirv_to_nir 已降低提前返回，程序末尾就是唯一的出口。 */
      b.cursor = nir_after_impl(impl);
      nir_store_var(&b, var, nir_imm_int(&b, (int)layer), 0x1);
   }
   nir_progress(true, impl, nir_metadata_control_flow);
   return true;
}

/* ---- 深度范围测试的片元序言（D12-ADV） --------------------------------
 *
 * 模拟 D3D12 的深度范围测试：当前深度缓冲里的值在 [min, max] 内（含端点）的样本
 * 通过，其余丢弃；没有深度缓冲时前端交上来的两个界限是 ±FLT_MAX，一律通过。
 * Vulkan 的固定功能 depthBounds 在本驱动不打开（PanVK 不报 depthBounds），这一步
 * 因此由像素着色器做。序言放在入口块的第一条指令之前，判定次序见
 * panvk_d3d12.h 的 panvk_d3d12_depth_bounds_apply。
 *
 * 单个样本：读当前深度，不在界限内时 demote。多个样本：逐样本各读一次，通过的
 * 样本位合成覆盖掩码，着色器本来就写 SV_Coverage 时与它相与，全为 0 时 demote。
 * 深度与模板的写入、颜色写入都由不通过的样本被丢弃而自然不发生。
 *
 * 深度写打开而着色器声明了提前深度测试时去掉那一位：序言读的是已存的深度，提前
 * 测试会让深度写先发生，之后读到的就不是"本片元写之前"的值。
 */

/* 序言读当前深度用的输入附件变量。不带 InputAttachmentIndex（data.index 为
 * NIR_VARIABLE_NO_INDEX，PanVK 的输入附件降低把它映射到深度附件），只读。 */
static nir_variable *
depth_bounds_image(nir_builder *b, bool multisampled)
{
   nir_variable *var = nir_variable_create(
      b->shader, nir_var_uniform,
      glsl_image_type(multisampled ? GLSL_SAMPLER_DIM_SUBPASS_MS
                                   : GLSL_SAMPLER_DIM_SUBPASS,
                      false, GLSL_TYPE_FLOAT),
      multisampled ? "d3d12_depth_bounds_ms" : "d3d12_depth_bounds");

   var->data.index = NIR_VARIABLE_NO_INDEX;
   var->data.access = ACCESS_NON_WRITEABLE;
   return var;
}

/* 一次深度输入附件读，返回 vec4 的 float 结果（只用第 0 个分量）。坐标为 0：
 * 输入附件的降低按样本号取瓦片缓冲，不用像素坐标。 */
static nir_def *
depth_bounds_load(nir_builder *b, nir_deref_instr *deref, bool multisampled,
                  unsigned sample)
{
   nir_intrinsic_instr *intrin =
      nir_intrinsic_instr_create(b->shader, nir_intrinsic_image_deref_load);

   intrin->num_components = 4;
   nir_def_init(&intrin->instr, &intrin->def, 4, 32);
   intrin->src[0] = nir_src_for_ssa(&deref->def);
   intrin->src[1] = nir_src_for_ssa(nir_imm_ivec4(b, 0, 0, 0, 0));
   intrin->src[2] = nir_src_for_ssa(nir_imm_int(b, sample));
   intrin->src[3] = nir_src_for_ssa(nir_imm_int(b, 0));
   nir_intrinsic_set_image_dim(intrin, multisampled ? GLSL_SAMPLER_DIM_SUBPASS_MS
                                                    : GLSL_SAMPLER_DIM_SUBPASS);
   nir_intrinsic_set_image_array(intrin, 0);
   nir_intrinsic_set_format(intrin, PIPE_FORMAT_NONE);
   nir_intrinsic_set_access(intrin, ACCESS_NON_WRITEABLE);
   nir_intrinsic_set_dest_type(intrin, nir_type_float32);
   nir_builder_instr_insert(b, &intrin->instr);
   return &intrin->def;
}

/* 深度在界限内（含端点）为真。min 与 max 反了时没有深度能同时满足两条，一律
 * 不通过；界限为 NaN 时两条比较都为假、样本通过（运行时已把 NaN 的界限换成 0，
 * 走到这里的界限不是 NaN）。 */
static nir_def *
depth_bounds_pass(nir_builder *b, nir_def *depth, nir_def *min, nir_def *max)
{
   nir_def *below = nir_flt(b, depth, min);
   nir_def *above = nir_flt(b, max, depth);

   return nir_inot(b, nir_ior(b, below, above));
}

/* 把变量的每个写入与 mask 相与。写入都是覆盖掩码的一个字（本驱动最多 16 个
 * 采样）；不是一个字时回假，由调用方写原因。 */
static bool
depth_bounds_mask_stores(nir_shader *nir, nir_variable *var, nir_def *mask)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_builder b = nir_builder_create(impl);
   bool ok = true;

   nir_foreach_block(block, impl) {
      nir_foreach_instr_safe(instr, block) {
         nir_intrinsic_instr *intrin;
         nir_deref_instr *deref;

         if (instr->type != nir_instr_type_intrinsic)
            continue;
         intrin = nir_instr_as_intrinsic(instr);
         if (intrin->intrinsic != nir_intrinsic_store_deref)
            continue;
         deref = nir_src_as_deref(intrin->src[0]);
         if (deref == NULL || nir_deref_instr_get_variable(deref) != var)
            continue;
         if (intrin->src[1].ssa->num_components != 1) {
            ok = false;
            continue;
         }
         b.cursor = nir_before_instr(instr);
         nir_src_rewrite(&intrin->src[1],
                         nir_iand(&b, intrin->src[1].ssa, mask));
      }
   }
   return ok;
}

bool
panvk_d3d12_depth_bounds_apply(struct nir_shader *nir, unsigned sample_count,
                               bool depth_write_enable,
                               bool *out_early_fragment_tests_dropped)
{
   const bool multisampled = sample_count > 1;
   nir_function_impl *impl;
   nir_builder b;
   nir_variable *image, *mask_out;
   nir_deref_instr *image_deref;
   nir_def *bounds, *min, *max;
   unsigned sample;

   if (out_early_fragment_tests_dropped != NULL)
      *out_early_fragment_tests_dropped = false;
   assert(nir->info.stage == MESA_SHADER_FRAGMENT);

   if (depth_write_enable && nir->info.fs.early_fragment_tests) {
      nir->info.fs.early_fragment_tests = false;
      if (out_early_fragment_tests_dropped != NULL)
         *out_early_fragment_tests_dropped = true;
   }

   impl = nir_shader_get_entrypoint(nir);
   b = nir_builder_create(impl);
   b.cursor = nir_before_block(nir_start_block(impl));

   image = depth_bounds_image(&b, multisampled);
   image_deref = nir_build_deref_var(&b, image);

   /* 两个界限按偏移直接读图形 sysval：不新增 NIR 内建（src/compiler/ 不改），
    * 用到的字由 collect_push_constant 按偏移记账。 */
   bounds = nir_load_push_constant(
      &b, 2, 32,
      nir_imm_int(&b, offsetof(struct panvk_graphics_sysvals, depth_bounds)),
      .base = SYSVALS_PUSH_CONST_BASE);
   min = nir_channel(&b, bounds, 0);
   max = nir_channel(&b, bounds, 1);

   if (!multisampled) {
      nir_def *depth = nir_channel(
         &b, depth_bounds_load(&b, image_deref, false, 0), 0);
      nir_def *pass = depth_bounds_pass(&b, depth, min, max);

      nir_push_if(&b, nir_inot(&b, pass));
      nir_demote(&b);
      nir_pop_if(&b, NULL);
   } else {
      nir_def *mask = nir_imm_int(&b, 0);

      for (sample = 0; sample < sample_count && sample < 32; sample++) {
         nir_def *depth = nir_channel(
            &b, depth_bounds_load(&b, image_deref, true, sample), 0);
         nir_def *pass = depth_bounds_pass(&b, depth, min, max);

         mask = nir_ior(&b, mask,
                        nir_bcsel(&b, pass, nir_imm_int(&b, BITFIELD_BIT(sample)),
                                  nir_imm_int(&b, 0)));
      }

      mask_out = nir_find_variable_with_location(nir, nir_var_shader_out,
                                                 FRAG_RESULT_SAMPLE_MASK);
      if (mask_out != NULL) {
         if (!depth_bounds_mask_stores(nir, mask_out, mask)) {
            mesa_loge("panvk_d3d12: depth bounds: the %u-sample pixel shader "
                      "writes a sample mask wider than one word; the sample "
                      "mask is not combined with the bound checks and the "
                      "shader is rejected",
                      sample_count);
            return false;
         }
      } else {
         mask_out = nir_variable_create(nir, nir_var_shader_out,
                                        glsl_uint_type(),
                                        "d3d12_depth_bounds_mask");
         mask_out->data.location = FRAG_RESULT_SAMPLE_MASK;
         b.cursor = nir_after_impl(impl);
         nir_store_var(&b, mask_out, mask, 0x1);
      }

      /* 一个样本都没通过：整个片元按丢弃处理。 */
      b.cursor = nir_after_impl(impl);
      nir_push_if(&b, nir_ieq_imm(&b, mask, 0));
      nir_demote(&b);
      nir_pop_if(&b, NULL);
   }

   /* 丢弃让绘制一侧按有副作用处理（提前深度与提前剔除都推迟到着色器之后）。 */
   nir->info.fs.uses_discard = true;
   nir_metadata_invalidate(nir);
   return true;
}

/* 只有序言的空片元着色器：管线打开了深度范围测试而没有像素着色器时用它。
 * 调用方接着调 panvk_d3d12_depth_bounds_apply 加序言。 */
static nir_shader *
depth_bounds_empty_fragment(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "d3d12 depth bounds pixel");

   return b.shader;
}

/* 一次图形编译接受的拓扑：点列表到三角形扇（没有外壳与域两段的编译），加上
 * 细分管线的补丁列表（补丁列表只在两段都给出时接受，核对在编译入口）。 */
static bool
panvk_d3d12_gfx_supported_topology(VkPrimitiveTopology topology)
{
   return (unsigned)topology >= (unsigned)VK_PRIMITIVE_TOPOLOGY_POINT_LIST &&
          (unsigned)topology <= (unsigned)VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
}

static bool
panvk_d3d12_gfx_supported_samples(VkSampleCountFlagBits samples)
{
   return samples == VK_SAMPLE_COUNT_1_BIT ||
          samples == VK_SAMPLE_COUNT_2_BIT ||
          samples == VK_SAMPLE_COUNT_4_BIT ||
          samples == VK_SAMPLE_COUNT_8_BIT ||
          samples == VK_SAMPLE_COUNT_16_BIT;
}

/* ---- 网格管线的像素段按图元输入（D12-ADV） ---------------------------------
 *
 * 网格段的图元输出组与像素段的输入按寄存器号与掩码对位：DDI 签名条目没有语义名
 * 字段（d3d12umddi.h 的 D3D12DDIARG_SIGNATURE_ENTRY_0012），前端沿用五段链接的
 * 寄存器直连规则；翻译库不装阶段输入输出回调（d3d12_shader_dxil.c 的
 * dxil_spv_converter_set_vertex_input_remapper 一处），位置号与分量号由 DXIL
 * 元数据的起始行与起始列决定，与本入口按位置号对位是同一口径。阶段链接的像素键
 * 里已把与网格段图元输出组对上的项标出来（d3d12_shader_link 的 primitive_inputs
 * 位图），前端按位置号与掩码交给本入口。两个输出组的寄存器各自从 0 起编、先查
 * 图元组的局限见 d3d12_shader_link.c 的 link_mesh_pixel_inputs 上方的注释。
 *
 * 不声明为 static：单测直接调用它，核对像素段 NIR 的输入在位置号与掩码都相符时
 * 置上 data.per_primitive。
 *
 * NIR 里通用 varying 的位置号带 VARYING_SLOT_VAR0 的偏移（mesa 的通用槽从 32 起，
 * 位置号 1 的输入记作 33），前端交来的是 DXIL 起始行即 Vulkan 的位置号，减去偏移
 * 再比。固定槽的输入（SV_PrimitiveID 一类系统值）不进每图元输入表，跳过。
 *
 * 标上之后 PanVK 的片元段把这些输入当普通输入读（见 panvk_vX_shader.c 的
 * panvk_lower_fs_per_primitive_input）：网格段把每图元输出写成平直的 varying，
 * 一个图元的各个角上的值相同，读到的值与规范的每图元输入相同。
 */
unsigned
panvk_d3d12_gfx_mark_primitive_inputs(
   struct nir_shader *frag,
   const struct panvk_d3d12_gfx_primitive_input *inputs, uint32_t count)
{
   unsigned marked = 0;

   if (frag == NULL || inputs == NULL || count == 0)
      return 0;

   nir_foreach_variable_with_modes(var, frag, nir_var_shader_in) {
      const unsigned components = glsl_get_components(var->type);
      const uint32_t mask = components >= 4 ? 0xfu : (1u << components) - 1u;
      uint32_t location;
      uint32_t i;

      if (var->data.location < VARYING_SLOT_VAR0)
         continue;
      location = (uint32_t)var->data.location - VARYING_SLOT_VAR0;

      for (i = 0; i < count; i++) {
         if (location != inputs[i].location)
            continue;
         if ((inputs[i].mask & mask) != mask)
            continue;
         var->data.per_primitive = true;
         marked++;
         break;
      }
   }

   return marked;
}

VkResult
panvk_d3d12_internal_gfx_shader_compile(
   struct panvk_device *device, const void *vertex_spirv,
   size_t vertex_spirv_size, const char *vertex_entry_point,
   const void *task_spirv, size_t task_spirv_size,
   const char *task_entry_point, const void *mesh_spirv, size_t mesh_spirv_size,
   const char *mesh_entry_point, const void *hull_spirv, size_t hull_spirv_size,
   const char *hull_entry_point, const void *domain_spirv,
   size_t domain_spirv_size, const char *domain_entry_point,
   const void *geometry_spirv, size_t geometry_spirv_size,
   const char *geometry_entry_point,
   const void *fragment_spirv, size_t fragment_spirv_size,
   const char *fragment_entry_point,
   const struct panvk_d3d12_binding_layouts *binding_layouts,
   uint32_t push_constant_size, const struct panvk_d3d12_gfx_state *state,
   const struct panvk_d3d12_xfb_plan *xfb, uint32_t view_mask,
   const struct panvk_d3d12_gfx_primitive_input *primitive_inputs,
   uint32_t primitive_input_count, const VkSpecializationInfo *spec_info,
   struct panvk_shader **out_vertex_shader,
   struct panvk_shader **out_task_shader,
   struct panvk_shader **out_mesh_shader,
   struct panvk_shader **out_hull_shader,
   struct panvk_shader **out_domain_shader,
   struct panvk_shader **out_geometry_shader,
   struct panvk_shader **out_fragment_shader,
   struct panvk_d3d12_gfx_shader_info *out_info)
{
   const bool has_task = task_entry_point != NULL;
   const bool has_mesh = mesh_entry_point != NULL;
   const bool has_hull = hull_entry_point != NULL;
   const bool has_domain = domain_entry_point != NULL;
   const bool has_tessellation = has_hull && has_domain;
   const bool has_geometry = geometry_entry_point != NULL;
   /* 片元段：给出的入口名为空时没有应用像素着色器；管线打开了深度范围测试时
    * 后端补一份只有序言的空片元着色器（见下面的 fragment_nir）。 */
   bool has_fragment = fragment_entry_point != NULL;
   bool early_dropped = false;
   const bool layouts_ready = panvk_d3d12_binding_layouts_ready(binding_layouts);

   /* 外壳与域两段成对（都给或都不给），几何段与片元段各自的两项同时给出或
    * 同时为空：只给一项时无法判断调用方要编几段，按参数不合法拒绝。外壳与
    * 域不成对在下一个核对处单独写原因。 */
   const bool tess_pair = has_hull == has_domain;
   const bool hull_pair =
      has_hull ? hull_spirv != NULL : (hull_spirv == NULL && hull_spirv_size == 0);
   const bool domain_pair = has_domain ? domain_spirv != NULL
                                       : (domain_spirv == NULL &&
                                          domain_spirv_size == 0);
   const bool geometry_pair =
      has_geometry ? geometry_spirv != NULL
                   : (geometry_spirv == NULL && geometry_spirv_size == 0);
   const bool fragment_pair =
      has_fragment ? fragment_spirv != NULL
                   : (fragment_spirv == NULL && fragment_spirv_size == 0);
   const bool task_pair =
      has_task ? task_spirv != NULL : (task_spirv == NULL && task_spirv_size == 0);
   const bool mesh_pair =
      has_mesh ? mesh_spirv != NULL : (mesh_spirv == NULL && mesh_spirv_size == 0);
   /* 顶点管线与网格管线互斥：顶点管线的中线顶点段必须有，网格管线的中线顶点段
    * 必须为空（网格段的输出决定光栅化的拓扑）。 */
   const bool vertex_pair =
      has_mesh ? (vertex_spirv == NULL && vertex_entry_point == NULL)
               : (vertex_spirv != NULL && vertex_entry_point != NULL);

   if (device == NULL || !vertex_pair ||
       !hull_pair || !domain_pair || !geometry_pair ||
       !fragment_pair || !task_pair || !mesh_pair || !layouts_ready ||
       state == NULL || out_vertex_shader == NULL ||
       out_hull_shader == NULL || out_domain_shader == NULL ||
       out_geometry_shader == NULL ||
       out_fragment_shader == NULL || out_info == NULL) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_PARAMS))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: device is "
                   "%s, vertex spirv is %s, vertex entry_point is %s, task "
                   "spirv is %s, task entry_point is %s, mesh spirv is %s, mesh "
                   "entry_point is %s, hull "
                   "spirv is %s, hull entry_point is %s, domain spirv is %s, "
                   "domain entry_point is %s, geometry spirv is %s, geometry "
                   "entry_point is %s, fragment spirv is %s, fragment "
                   "entry_point is %s, binding_layouts is %s (set layouts %s), "
                   "state is %s, out_vertex_shader is %s, out_task_shader is "
                   "%s, out_mesh_shader is %s, out_hull_shader is "
                   "%s, out_domain_shader is %s, out_geometry_shader is %s, "
                   "out_fragment_shader is %s, out_info is %s; the call needs "
                   "non-null objects, %u built set layouts, a non-null state "
                   "and a vertex SPIR-V stream for a vertex pipeline or a mesh "
                   "SPIR-V stream for a mesh pipeline (the other one absent), "
                   "and each optional stage needs "
                   "both of its SPIR-V stream and entry point or neither; the "
                   "task and mesh shader outputs may be NULL when the caller "
                   "does not want those objects",
                   device == NULL ? "NULL" : "valid",
                   vertex_spirv == NULL ? "NULL" : "valid",
                   vertex_entry_point == NULL ? "NULL" : "valid",
                   task_spirv == NULL ? "NULL" : "valid",
                   task_entry_point == NULL ? "NULL" : "valid",
                   mesh_spirv == NULL ? "NULL" : "valid",
                   mesh_entry_point == NULL ? "NULL" : "valid",
                   hull_spirv == NULL ? "NULL" : "valid",
                   hull_entry_point == NULL ? "NULL" : "valid",
                   domain_spirv == NULL ? "NULL" : "valid",
                   domain_entry_point == NULL ? "NULL" : "valid",
                   geometry_spirv == NULL ? "NULL" : "valid",
                   geometry_entry_point == NULL ? "NULL" : "valid",
                   fragment_spirv == NULL ? "NULL" : "valid",
                   fragment_entry_point == NULL ? "NULL" : "valid",
                   binding_layouts == NULL ? "NULL" : "valid",
                   layouts_ready ? "valid" : "incomplete",
                   state == NULL ? "NULL" : "valid",
                   out_vertex_shader == NULL ? "NULL" : "valid",
                   out_task_shader == NULL ? "NULL" : "valid",
                   out_mesh_shader == NULL ? "NULL" : "valid",
                   out_hull_shader == NULL ? "NULL" : "valid",
                   out_domain_shader == NULL ? "NULL" : "valid",
                   out_geometry_shader == NULL ? "NULL" : "valid",
                   out_fragment_shader == NULL ? "NULL" : "valid",
                   out_info == NULL ? "NULL" : "valid",
                   (unsigned)PANVK_D3D12_BINDING_LAYOUT_COUNT);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 网格管线的组成（MeshShader.md 的管线状态一节）：有网格段时不得有顶点、
    * 外壳、域、几何段，任务段可有可无；没有网格段时不得有任务段。写原因时逐个
    * 列出各段的入口名。 */
   if ((has_task && !has_mesh) ||
       (has_mesh && (has_hull || has_domain || has_geometry))) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_MESH_STAGES))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: mesh "
                   "entry_point is %s, task entry_point is %s, hull "
                   "entry_point is %s, domain entry_point is %s, geometry "
                   "entry_point is %s; a mesh pipeline takes a mesh stage with "
                   "an optional task stage and no hull, domain or geometry "
                   "stage, and a task stage is not accepted without the mesh "
                   "stage",
                   has_mesh ? mesh_entry_point : "(none)",
                   has_task ? task_entry_point : "(none)",
                   has_hull ? hull_entry_point : "(none)",
                   has_domain ? domain_entry_point : "(none)",
                   has_geometry ? geometry_entry_point : "(none)");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 只给外壳或只给域一段（另一半为空）：D3D12 只在外壳与域同时存在时启用
    * 细分，只出现一段的管线不交进来，写明两段的现状拒绝。 */
   if (!tess_pair) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_TESS_PAIR))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: the hull "
                   "stage entry_point \"%s\" is given and the domain stage "
                   "entry_point is %s (hull spirv %s, domain spirv %s); the "
                   "hull and domain stages come in pairs, and a pipeline with "
                   "only one of them is not accepted",
                   hull_entry_point,
                   domain_entry_point != NULL ? "given" : "NULL",
                   hull_spirv != NULL ? "given" : "NULL",
                   domain_spirv != NULL ? "given" : "NULL");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 拓扑：点列表到三角形扇在没有外壳与域两段时接受，补丁列表在两段都给出时
    * 接受（细分管线的输入装配是补丁拓扑）。两段为空时补丁列表只在未细分的补丁
    * 用法下接受（D3D11.3 功能规范 11.8.1.1～11.8.1.2）：几何段以补丁为输入，或
    * 没有几何段而最后一个光栅化前的阶段（顶点段）带流输出。几何段输入补丁的控制
    * 点数只在这种管线里非 0，且不超过 32。网格管线的拓扑由网格段的输出决定
    * （MeshShader.md 的管线状态一节：输入布局、IBStripCutValue 与
    * PrimitiveTopologyType 不读），前端交来的拓扑不参与核对。 */
   const uint32_t gs_patch_vertices = state->geometry_input_patch_vertices;
   const bool patch_allowed =
      has_tessellation ||
      (has_geometry ? gs_patch_vertices != 0 : (xfb != NULL && xfb->count > 0));
   const bool patch_required = has_tessellation || gs_patch_vertices != 0;
   const bool is_patch_list =
      state->topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;

   if (!has_mesh &&
       (!panvk_d3d12_gfx_supported_topology(state->topology) ||
        (is_patch_list ? !patch_allowed : patch_required) ||
        gs_patch_vertices > 32 ||
        (gs_patch_vertices != 0 && (!has_geometry || has_tessellation)))) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_TOPOLOGY))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: state "
                   "topology 0x%x, geometry_input_patch_vertices %u, the hull "
                   "and domain stages are %s, the geometry stage is %s, the "
                   "stream output plan has %u items; without the hull and "
                   "domain stages the accepted topologies are "
                   "VK_PRIMITIVE_TOPOLOGY_POINT_LIST (0x0) through "
                   "VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY (0x9), "
                   "plus VK_PRIMITIVE_TOPOLOGY_PATCH_LIST (0xa) for a geometry "
                   "stage "
                   "with a patch input of 1 to 32 control points or a vertex "
                   "stage with stream output; with them only "
                   "VK_PRIMITIVE_TOPOLOGY_PATCH_LIST is accepted and the "
                   "geometry input is not a patch",
                   (unsigned)state->topology, gs_patch_vertices,
                   has_tessellation ? "given" : "absent",
                   has_geometry ? "given" : "absent",
                   xfb != NULL ? xfb->count : 0u);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (state->render_target_count > PANVK_D3D12_GFX_RENDER_TARGET_COUNT) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_RENDER_TARGETS))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: state "
                   "render_target_count %u; at most %u render targets are "
                   "accepted", state->render_target_count,
                   PANVK_D3D12_GFX_RENDER_TARGET_COUNT);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!panvk_d3d12_gfx_supported_samples(state->rasterization_samples)) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_SAMPLES))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: state "
                   "rasterization_samples 0x%x; only 1, 2, 4, 8 and 16 samples are "
                   "accepted", (unsigned)state->rasterization_samples);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 外壳与域两段非空而内部设备没有启用 tessellationShader：编译器在能力没
    * 打开时不认识细分阶段，本入口在译成 NIR 之前按能力拒绝，写明阶段、入口
    * 名、字段与取值。这时 PanVK 一次也不调。 */
   if (has_tessellation && !device->vk.enabled_features.tessellationShader) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_TESS_FEATURE))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: the hull "
                   "stage entry_point \"%s\" and the domain stage entry_point "
                   "\"%s\" are given, device->vk.enabled_features."
                   "tessellationShader is 0 (the physical device reported "
                   "tessellationShader=%d and the internal device enabled it "
                   "%s), PanVK is not called",
                   hull_entry_point, domain_entry_point,
                   (int)device->vk.physical->supported_features
                      .tessellationShader,
                   device->vk.enabled_features.tessellationShader ? "yes"
                                                                  : "no");
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   /* 几何段非空而内部设备没有启用 geometryShader：编译器在能力没打开时不认识
    * 几何阶段，本入口在译成 NIR 之前按能力拒绝，写明阶段、入口名、字段与取值。
    * 这时 PanVK 一次也不调。 */
   if (has_geometry && !device->vk.enabled_features.geometryShader) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_GEOMETRY_FEATURE))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: the geometry "
                   "stage entry_point \"%s\" is given, device->vk.enabled_"
                   "features.geometryShader is 0 (the physical device reported "
                   "geometryShader=%d and the internal device enabled it %s), "
                   "PanVK is not called",
                   geometry_entry_point,
                   (int)device->vk.physical->supported_features.geometryShader,
                   device->vk.enabled_features.geometryShader ? "yes" : "no");
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   /* 网格段与任务段非空而内部设备没有启用 meshShader 与 taskShader：编译器在
    * 能力没打开时不认识这两个阶段，本入口在译成 NIR 之前按能力拒绝，写明阶段、
    * 入口名、字段与取值。这时 PanVK 一次也不调。 */
   if ((has_mesh && !device->vk.enabled_features.meshShader) ||
       (has_task && !device->vk.enabled_features.taskShader)) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_MESH_FEATURE))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: mesh "
                   "entry_point \"%s\", task entry_point \"%s\", device->vk."
                   "enabled_features.meshShader is %d, .taskShader is %d (the "
                   "physical device reported meshShader=%d and taskShader=%d, "
                   "and the internal device enabled meshShader %s and taskShader "
                   "%s), PanVK is not called",
                   has_mesh ? mesh_entry_point : "(none)",
                   has_task ? task_entry_point : "(none)",
                   (int)device->vk.enabled_features.meshShader,
                   (int)device->vk.enabled_features.taskShader,
                   (int)device->vk.physical->supported_features.meshShader,
                   (int)device->vk.physical->supported_features.taskShader,
                   device->vk.enabled_features.meshShader ? "yes" : "no",
                   device->vk.enabled_features.taskShader ? "yes" : "no");
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   /* 网格管线不带流输出（MeshShader.md 的管线状态一节：流输出不得与网格段同用），
    * 也不做逐视图展开的一份（层号由网格段按顶点写，本入口不改网格段的 NIR）。
    * 两种情况都在译成 NIR 之前按参数不合法拒绝，写明对象、字段与取值。 */
   if (has_mesh && xfb != NULL && xfb->count > 0) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_MESH_XFB))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: mesh "
                   "entry_point \"%s\", the stream output plan has %u items; "
                   "stream output is not used with a mesh stage",
                   mesh_entry_point, xfb->count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (has_mesh && state->layer != 0) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_MESH_LAYER))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: mesh "
                   "entry_point \"%s\", state layer %u; a mesh pipeline is "
                   "compiled once per view without the fixed layer write "
                   "(view instancing of a mesh pipeline runs through the "
                   "multiview path)",
                   mesh_entry_point, state->layer);
      return VK_ERROR_INITIALIZATION_FAILED;
   }


   /* 视图实例化：多视图通道的编译要求内部设备启用了 multiview；带几何段要求物理
    * 设备报告 multiviewGeometryShader、带外壳与域段要求报告
    * multiviewTessellationShader（PanVK 在 v10 上两项都报假，多视图通道里的几何
    * 与细分段表达不了），带网格段要求启用 multiviewMeshShader。各项都在译成 NIR
    * 之前按能力拒绝，写明字段与取值，不调编译器。 */
   if (view_mask != 0 && !device->vk.enabled_features.multiview) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_VIEW_MASK_FEATURE))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: view mask "
                   "0x%x is given, device->vk.enabled_features.multiview is 0 "
                   "(the physical device reported multiview=%d and the internal "
                   "device enabled it %s), PanVK is not called",
                   view_mask,
                   (int)device->vk.physical->supported_features.multiview,
                   device->vk.enabled_features.multiview ? "yes" : "no");
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   if (has_geometry && view_mask != 0 &&
       !device->vk.physical->supported_features.multiviewGeometryShader) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_MULTIVIEW_GEOMETRY))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: view mask "
                   "0x%x with the geometry stage entry_point \"%s\", the "
                   "physical device reports multiviewGeometryShader=0; PanVK "
                   "cannot run the geometry stage in a multiview channel, "
                   "PanVK is not called",
                   view_mask, geometry_entry_point);
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   if (has_tessellation && view_mask != 0 &&
       !device->vk.physical->supported_features.multiviewTessellationShader) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_MULTIVIEW_TESS))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: view mask "
                   "0x%x with the hull entry_point \"%s\" and the domain "
                   "entry_point \"%s\", the physical device reports "
                   "multiviewTessellationShader=0; PanVK cannot run the "
                   "tessellation stages in a multiview channel, PanVK is not "
                   "called",
                   view_mask, hull_entry_point, domain_entry_point);
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   if (has_mesh && view_mask != 0 &&
       !device->vk.enabled_features.multiviewMeshShader) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_MULTIVIEW_TESS))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: view mask "
                   "0x%x with the mesh entry_point \"%s\", device->vk.enabled_"
                   "features.multiviewMeshShader is 0 (the physical device "
                   "reported multiviewMeshShader=%d); PanVK is not called",
                   view_mask, mesh_entry_point,
                   (int)device->vk.physical->supported_features
                      .multiviewMeshShader);
      return VK_ERROR_FEATURE_NOT_PRESENT;
   }

   /* 各段经共用的前半段（码流头检查、译成 NIR、预处理），按任务、网格、顶点、
    * 外壳、域、几何、片元的次序各按自己的阶段取 NIR 与 SPIR-V 选项。后一段失败
    * 时前面各段的 NIR 还没有交给编译器，由本入口释放。 */
   nir_shader *task_nir = NULL;
   VkResult result = VK_SUCCESS;

   if (has_task) {
      result = panvk_d3d12_shader_spirv_to_nir(
         device, VK_SHADER_STAGE_TASK_BIT_EXT, task_spirv, task_spirv_size,
         task_entry_point, spec_info, &task_nir);
      if (result != VK_SUCCESS)
         return result;
   }

   nir_shader *mesh_nir = NULL;
   if (has_mesh) {
      result = panvk_d3d12_shader_spirv_to_nir(
         device, VK_SHADER_STAGE_MESH_BIT_EXT, mesh_spirv, mesh_spirv_size,
         mesh_entry_point, spec_info, &mesh_nir);
      if (result != VK_SUCCESS) {
         ralloc_free(task_nir);
         return result;
      }
   }

   nir_shader *vertex_nir = NULL;
   if (!has_mesh) {
      result = panvk_d3d12_shader_spirv_to_nir(
         device, VK_SHADER_STAGE_VERTEX_BIT, vertex_spirv, vertex_spirv_size,
         vertex_entry_point, spec_info, &vertex_nir);
      if (result != VK_SUCCESS) {
         ralloc_free(mesh_nir);
         ralloc_free(task_nir);
         return result;
      }
   }

   /* 顶点段写内存而 vertexPipelineStoresAndAtomics 没有启用时，PanVK 的多视图
    * 降低会走到断言（panvk_vX_shader.c 的按视图循环：`if (!vs_sidefx)
    * assert(nir_can_lower_multiview(...))`，而 vs_sidefx =
    * vertexPipelineStoresAndAtomics && writes_memory）。能力启用时有不断言的路径
    * （写内存的顶点段走软件变体），此时不拒绝。
    * nir->info.writes_memory 只有 nir_shader_gather_info 之后才有效（spirv_to_nir
    * 不收集它，panvk_lower_nir 末尾才收集），这里先收集一次；只在要判的这一支
    * 收集，其余路径的 NIR 不变。 */
   if (!has_mesh && view_mask != 0 &&
       !device->vk.enabled_features.vertexPipelineStoresAndAtomics) {
      nir_shader_gather_info(vertex_nir, nir_shader_get_entrypoint(vertex_nir));
      if (vertex_nir->info.writes_memory) {
         if (panvk_d3d12_gfx_shader_log_once(
                PANVK_D3D12_GFX_LOG_VS_VIEW_MASK_MEMORY))
            mesa_loge("panvk_d3d12: graphics shader compile rejected: view mask "
                      "0x%x with a vertex stage entry_point \"%s\" that writes "
                      "memory (writes_memory=1) while device->vk.enabled_"
                      "features.vertexPipelineStoresAndAtomics is 0; PanVK's "
                      "multiview lowering has no path without its assertion "
                      "for this shader, PanVK is not called",
                      view_mask, vertex_entry_point);
         ralloc_free(vertex_nir);
         return VK_ERROR_FEATURE_NOT_PRESENT;
      }
   }

   nir_shader *hull_nir = NULL;
   if (has_hull) {
      result = panvk_d3d12_shader_spirv_to_nir(
         device, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, hull_spirv,
         hull_spirv_size, hull_entry_point, spec_info, &hull_nir);
      if (result != VK_SUCCESS) {
         ralloc_free(vertex_nir);
         return result;
      }

      /* 外壳输出 0 个控制点按 1 个编（Vulkan 的 OutputVertices 大于 0）：控制
       * 点阶段不写输出，外壳计算程序的工作组宽度取 1，域段的输入控制点数也是
       * 1 且这种管线里不读控制点。写一行详细档日志。 */
      if (hull_nir->info.tess.tcs_vertices_out == 0) {
         hull_nir->info.tess.tcs_vertices_out = 1;
         mesa_logd("panvk_d3d12: graphics shader compile: the hull stage "
                   "entry_point \"%s\" declares 0 output control points, "
                   "compiling 1 (the control-point phase writes no output)",
                   hull_entry_point);
      }
   }

   nir_shader *domain_nir = NULL;
   if (has_domain) {
      result = panvk_d3d12_shader_spirv_to_nir(
         device, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT, domain_spirv,
         domain_spirv_size, domain_entry_point, spec_info, &domain_nir);
      if (result != VK_SUCCESS) {
         ralloc_free(hull_nir);
         ralloc_free(vertex_nir);
         return result;
      }
   }

   nir_shader *geometry_nir = NULL;
   if (has_geometry) {
      result = panvk_d3d12_shader_spirv_to_nir(
         device, VK_SHADER_STAGE_GEOMETRY_BIT, geometry_spirv,
         geometry_spirv_size, geometry_entry_point, spec_info, &geometry_nir);
      if (result != VK_SUCCESS) {
         ralloc_free(domain_nir);
         ralloc_free(hull_nir);
         ralloc_free(vertex_nir);
         return result;
      }

      /* 补丁输入的几何段：翻译库不写输入图元的执行模式（SPIR-V 没有补丁输入），
       * spirv_to_nir 之后 vertices_in 为 0。按调用方给的控制点数改成补丁输入，
       * PanVK 的几何模拟（poly 的 lower_gs_inputs）按它每个图元取 N 个顶点。两边
       * 对不上（有执行模式却给了控制点数，或没有执行模式又没给）按参数不合法
       * 拒绝：前者会按错的个数取顶点，后者没有每图元的顶点数。 */
      const bool no_input_mode = geometry_nir->info.gs.vertices_in == 0;

      if (no_input_mode != (gs_patch_vertices != 0)) {
         if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_TOPOLOGY))
            mesa_loge("panvk_d3d12: graphics shader compile rejected: the "
                      "geometry stage entry_point \"%s\" has vertices_in %u "
                      "after spirv_to_nir (0 means no input primitive "
                      "execution mode, the patch-input form) and "
                      "geometry_input_patch_vertices is %u; a patch input "
                      "needs both, any other input needs neither",
                      geometry_entry_point, geometry_nir->info.gs.vertices_in,
                      gs_patch_vertices);
         ralloc_free(geometry_nir);
         ralloc_free(domain_nir);
         ralloc_free(hull_nir);
         ralloc_free(vertex_nir);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      if (gs_patch_vertices != 0) {
         geometry_nir->info.gs.input_primitive = MESA_PRIM_PATCHES;
         geometry_nir->info.gs.vertices_in = gs_patch_vertices;
      }
   }

   nir_shader *fragment_nir = NULL;
   if (has_fragment) {
      result = panvk_d3d12_shader_spirv_to_nir(
         device, VK_SHADER_STAGE_FRAGMENT_BIT, fragment_spirv,
         fragment_spirv_size, fragment_entry_point, spec_info, &fragment_nir);
      if (result != VK_SUCCESS) {
         ralloc_free(mesh_nir);
         ralloc_free(task_nir);
         ralloc_free(geometry_nir);
         ralloc_free(domain_nir);
         ralloc_free(hull_nir);
         ralloc_free(vertex_nir);
         return result;
      }
   }

   /* 网格管线的像素段按图元取值的输入：前端从阶段链接的像素键里交出位置号与
    * 掩码，对上的输入标成 per_primitive（见 panvk_d3d12_gfx_mark_primitive_inputs）。
    * 一项都没对上是前端与 NIR 的位置号规则不一致或半条管线的签名对不上：写一行
    * 原因（项数与标上的项数），仍然编译（这些输入按普通输入读，取值与规范的每
    * 图元输入相同）。项数超过上限按参数不合法拒绝。 */
   if (primitive_input_count > PANVK_D3D12_GFX_PRIMITIVE_INPUT_COUNT) {
      if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_PRIMITIVE_INPUTS))
         mesa_loge("panvk_d3d12: graphics shader compile rejected: mesh "
                   "entry_point \"%s\", primitive_input_count %u exceeds %u "
                   "(the input register limit of one stage)",
                   has_mesh ? mesh_entry_point : "(none)", primitive_input_count,
                   (unsigned)PANVK_D3D12_GFX_PRIMITIVE_INPUT_COUNT);
      ralloc_free(fragment_nir);
      ralloc_free(mesh_nir);
      ralloc_free(task_nir);
      ralloc_free(geometry_nir);
      ralloc_free(domain_nir);
      ralloc_free(hull_nir);
      ralloc_free(vertex_nir);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (primitive_input_count != 0) {
      const unsigned marked = panvk_d3d12_gfx_mark_primitive_inputs(
         fragment_nir, primitive_inputs, primitive_input_count);

      if (marked != primitive_input_count &&
          panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_PRIMITIVE_INPUTS))
         mesa_loge("panvk_d3d12: graphics shader compile: mesh entry_point "
                   "\"%s\", the %u per-primitive pixel inputs from the stage "
                   "link, %u of them match a pixel shader input variable at the "
                   "same location and mask; the unmatched ones are read as "
                   "ordinary inputs (the mesh stage writes every per-primitive "
                   "output flat across the primitive's vertices)",
                   has_mesh ? mesh_entry_point : "(none)",
                   primitive_input_count, marked);
   }

   /* 流输出加在最后一个光栅化前的阶段：有几何段时是几何段，没有几何段而有域段时
    * 是域段，否则是顶点段。表为空或项数为 0 时 apply 什么也不做；失败时按参数不
    * 合法拒绝，各段 NIR 都没有交给编译器，由本入口释放。 */
   nir_shader *xfb_nir =
      has_geometry ? geometry_nir : has_domain ? domain_nir : vertex_nir;
   unsigned xfb_items = 0;
   /* 视图实例化逐视图展开的一份：同一个阶段写这个视图的层号（state->layer 为 0
    * 时什么也不做）。写入加在 spirv_to_nir 的预处理之后：PanVK 在 PAN_ARCH < 9 上
    * 由预处理里的 lower_layer_writes 收集层号写入，晚加的写入在那些架构上不生效；
    * D3D12 驱动只在架构 10、12、13 上建设备（d3d12_device.c 按架构选函数表，选不到
    * 时建设备失败），Valhall 起 Layer 是普通的输出写入，这个次序不影响结果。 */
   if ((xfb != NULL && !panvk_d3d12_xfb_apply(xfb_nir, xfb, &xfb_items)) ||
       !panvk_d3d12_fixed_layer_apply(xfb_nir, state->layer)) {
      ralloc_free(fragment_nir);
      ralloc_free(mesh_nir);
      ralloc_free(task_nir);
      ralloc_free(geometry_nir);
      ralloc_free(domain_nir);
      ralloc_free(hull_nir);
      ralloc_free(vertex_nir);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* rk3588gpu-win：深度范围测试的序言。键（state->depth_bounds）为假时什么也
    * 不做：片元段的 NIR 逐条不变。为真时：没有应用的片元段先补一份只有
    * 序言的空片元着色器；然后按状态加序言（单采样 demote，多重采样合成覆盖掩码），
    * 深度写打开而着色器声明了提前深度测试时去掉那一位。失败时各段 NIR 由本入口
    * 释放。 */
   if (state->depth_bounds) {
      if (!has_fragment) {
         fragment_nir = depth_bounds_empty_fragment();
         if (fragment_nir == NULL) {
            ralloc_free(mesh_nir);
            ralloc_free(task_nir);
            ralloc_free(geometry_nir);
            ralloc_free(domain_nir);
            ralloc_free(hull_nir);
            ralloc_free(vertex_nir);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
         }
         has_fragment = true;
      }
      if (!panvk_d3d12_depth_bounds_apply(
             fragment_nir, (unsigned)state->rasterization_samples,
             state->depth_write_enable, &early_dropped)) {
         ralloc_free(fragment_nir);
         ralloc_free(mesh_nir);
         ralloc_free(task_nir);
         ralloc_free(geometry_nir);
         ralloc_free(domain_nir);
         ralloc_free(hull_nir);
         ralloc_free(vertex_nir);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   const struct vk_pipeline_robustness_state *robustness =
      panvk_d3d12_shader_robustness();

   struct vk_descriptor_set_layout *layouts[PANVK_D3D12_BINDING_LAYOUT_COUNT];
   for (uint32_t i = 0; i < PANVK_D3D12_BINDING_LAYOUT_COUNT; i++)
      layouts[i] = vk_descriptor_set_layout_from_handle(
         binding_layouts->set_layouts[i]);

   /* 推送常量按一段范围交给每一段：阶段各不同、偏移 0、长度即调用方给的字节
    * 数；为 0 表示没有推送常量，编译器按零长处理。 */
   const VkPushConstantRange vertex_push_range = {
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
      .offset = 0,
      .size = push_constant_size,
   };
   const VkPushConstantRange task_push_range = {
      .stageFlags = VK_SHADER_STAGE_TASK_BIT_EXT,
      .offset = 0,
      .size = push_constant_size,
   };
   const VkPushConstantRange mesh_push_range = {
      .stageFlags = VK_SHADER_STAGE_MESH_BIT_EXT,
      .offset = 0,
      .size = push_constant_size,
   };
   const VkPushConstantRange hull_push_range = {
      .stageFlags = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
      .offset = 0,
      .size = push_constant_size,
   };
   const VkPushConstantRange domain_push_range = {
      .stageFlags = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
      .offset = 0,
      .size = push_constant_size,
   };
   const VkPushConstantRange geometry_push_range = {
      .stageFlags = VK_SHADER_STAGE_GEOMETRY_BIT,
      .offset = 0,
      .size = push_constant_size,
   };
   const VkPushConstantRange fragment_push_range = {
      .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
      .offset = 0,
      .size = push_constant_size,
   };

   /* 强制采样数大于 1 且有颜色渲染目标（panvk_d3d12.h 的 forced_sample_count
    * 一项）：片元段要把写渲染目标用的默认覆盖掩码加宽到全部采样。空渲染目标槽
    * 由 VK_FORMAT_UNDEFINED 表示（RTVFormats 为 UNKNOWN，或格式不能作颜色附件），
    * 不写入颜色，不算"有颜色渲染目标"。着色器自己写覆盖（SV_Coverage，NIR 的
    * 输出位置 FRAG_RESULT_SAMPLE_MASK）时不加宽：lowering 走客户端覆盖那一支，
    * 这里只决定要不要把请求交给编译器。 */
   uint32_t color_attachment_count = 0;
   for (uint32_t i = 0; i < state->render_target_count; i++) {
      if (state->render_target_formats[i] != VK_FORMAT_UNDEFINED)
         color_attachment_count++;
   }
   const bool widen_fs_coverage =
      has_fragment && state->forced_sample_count > 1 &&
      color_attachment_count > 0;

   /* nir->info.outputs_written 只有 nir_shader_gather_info 之后才有效（spirv_to_nir
    * 不收集它，panvk_lower_nir 末尾才收集），这里先收集一次，再判片元段有没有
    * 写覆盖；只在要加宽时收集，其余路径的 NIR 不变。 */
   if (widen_fs_coverage)
      nir_shader_gather_info(fragment_nir,
                             nir_shader_get_entrypoint(fragment_nir));

   const bool fragment_writes_coverage =
      has_fragment &&
      (fragment_nir->info.outputs_written &
       BITFIELD64_BIT(FRAG_RESULT_SAMPLE_MASK)) != 0;

   /* 编译所需的最小子集：渲染通道状态与多重采样状态各一份零值，另填视图掩码、
    * 颜色附件个数与强制采样数。视图掩码 0 表示单视图，顶点段的按视图循环与视图
    * 号降低因此与单视图编译逐条相同；sample_shading_enable 为假。零值不
    * 表示片元段不按采样编：那一位由 spirv_to_nir 按 SampleId 与 Sample 修饰自动
    * 置位（见文件头）。rasterization_samples 填强制采样数本身（0 与 1 都填 1），
    * PanVK 的片元编译按它大于 1、颜色附件个数大于 0 与下面的判别位决定加宽；
    * 填渲染目标的采样数会让多重采样被当成强制采样数。attachments 标成"附件
    * 信息无效"（MESA_VK_RP_ATTACHMENT_INFO_INVALID）：这是本入口的判别位，
    * PanVK 的片元编译只在它为这一取值时加宽。原生 Vulkan 管线的这一项由运行时
    * 按渲染通道或渲染信息填成有效值（0 加各附件的位），不会等于它；只有编译时
    * 还不知道附件的图形管线库状态是这一取值，而那种状态的附件个数是 0，不满足
    * 加宽的另两条。其余子状态指针为空，编译器不读。 */
   const struct vk_render_pass_state render_pass = {
      .view_mask = view_mask,
      .color_attachment_count = (uint8_t)color_attachment_count,
      .attachments = MESA_VK_RP_ATTACHMENT_INFO_INVALID,
   };
   const struct vk_multisample_state multisample = {
      .rasterization_samples = state->forced_sample_count > 1
                                  ? (VkSampleCountFlagBits)state->forced_sample_count
                                  : VK_SAMPLE_COUNT_1_BIT,
   };
   struct vk_graphics_pipeline_state pipeline_state = {
      .rp = &render_pass,
      .ms = &multisample,
   };
   /* 深度范围测试的序言读不带下标的深度输入附件：给出对应的输入附件状态
    * （深度与模板都没有 InputAttachmentIndex，着色器按下标 0 读，PanVK 把它映射
    * 到深度附件）。只在打开深度范围测试时给：其余编译的状态逐条不变
    * （这一项参与每份变体的摘要）。 */
   struct vk_input_attachment_location_state ial = {
      .color_map = { 0, 1, 2, 3, 4, 5, 6, 7 },
      .color_attachment_count = MESA_VK_COLOR_ATTACHMENT_COUNT_UNKNOWN,
      .depth_att = MESA_VK_ATTACHMENT_NO_INDEX,
      .stencil_att = MESA_VK_ATTACHMENT_NO_INDEX,
   };

   if (state->depth_bounds)
      pipeline_state.ial = &ial;

   /* 给出的各段按 Vulkan 的阶段次序排：任务、网格、顶点、外壳、域、几何、片元
    * （vk_shader_cmp_graphics_stages 的次序，片元段总在最后）。给出的每份都带
    * 连接位，编译器据此把它们当作一组；只有一段时不带。缺席的阶段不占数组项：
    * 上一条的 next_stage_mask 指向实际给出的下一段。 */
   struct vk_shader_compile_info infos[7];
   uint32_t shader_count = 0;

   if (has_task) {
      infos[shader_count++] = (struct vk_shader_compile_info){
         .stage = MESA_SHADER_TASK,
         .flags = VK_SHADER_CREATE_INDEPENDENT_SETS_BIT_MESA,
         .next_stage_mask = VK_SHADER_STAGE_MESH_BIT_EXT,
         .nir = task_nir,
         .robustness = robustness,
         .set_layout_count = PANVK_D3D12_BINDING_LAYOUT_COUNT,
         .set_layouts = layouts,
         .push_constant_range_count = 1,
         .push_constant_ranges = &task_push_range,
      };
   }

   if (has_mesh) {
      /* 没有任务段时网格主段带 VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT：PanVK
       * 按这一位决定网格主段的编法（两种编成不同的二进制，见
       * panvk_vX_shader.c 的 MESA_SHADER_MESH 一支）。 */
      infos[shader_count++] = (struct vk_shader_compile_info){
         .stage = MESA_SHADER_MESH,
         .flags = VK_SHADER_CREATE_INDEPENDENT_SETS_BIT_MESA |
                  (has_task ? 0u : VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT),
         .next_stage_mask =
            has_fragment ? VK_SHADER_STAGE_FRAGMENT_BIT : 0,
         .nir = mesh_nir,
         .robustness = robustness,
         .set_layout_count = PANVK_D3D12_BINDING_LAYOUT_COUNT,
         .set_layouts = layouts,
         .push_constant_range_count = 1,
         .push_constant_ranges = &mesh_push_range,
      };
   }

   if (!has_mesh) {
      infos[shader_count++] = (struct vk_shader_compile_info){
         .stage = MESA_SHADER_VERTEX,
         /* 与 vk_shader_compile_info_init 相同：集合布局各自独立，不要求与管线
          * 布局兼容。 */
         .flags = VK_SHADER_CREATE_INDEPENDENT_SETS_BIT_MESA,
         .next_stage_mask =
            has_tessellation ? VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT
            : has_geometry   ? VK_SHADER_STAGE_GEOMETRY_BIT
            : has_fragment   ? VK_SHADER_STAGE_FRAGMENT_BIT
                             : 0,
         .nir = vertex_nir,
         .robustness = robustness,
         .set_layout_count = PANVK_D3D12_BINDING_LAYOUT_COUNT,
         .set_layouts = layouts,
         .push_constant_range_count = 1,
         .push_constant_ranges = &vertex_push_range,
      };
   }

   if (has_hull) {
      infos[shader_count++] = (struct vk_shader_compile_info){
         .stage = MESA_SHADER_TESS_CTRL,
         .flags = VK_SHADER_CREATE_INDEPENDENT_SETS_BIT_MESA,
         .next_stage_mask = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
         .nir = hull_nir,
         .robustness = robustness,
         .set_layout_count = PANVK_D3D12_BINDING_LAYOUT_COUNT,
         .set_layouts = layouts,
         .push_constant_range_count = 1,
         .push_constant_ranges = &hull_push_range,
      };
   }

   if (has_domain) {
      infos[shader_count++] = (struct vk_shader_compile_info){
         .stage = MESA_SHADER_TESS_EVAL,
         .flags = VK_SHADER_CREATE_INDEPENDENT_SETS_BIT_MESA,
         .next_stage_mask = has_geometry ? VK_SHADER_STAGE_GEOMETRY_BIT
                                         : has_fragment
                                              ? VK_SHADER_STAGE_FRAGMENT_BIT
                                              : 0,
         .nir = domain_nir,
         .robustness = robustness,
         .set_layout_count = PANVK_D3D12_BINDING_LAYOUT_COUNT,
         .set_layouts = layouts,
         .push_constant_range_count = 1,
         .push_constant_ranges = &domain_push_range,
      };
   }

   if (has_geometry) {
      infos[shader_count++] = (struct vk_shader_compile_info){
         .stage = MESA_SHADER_GEOMETRY,
         .flags = VK_SHADER_CREATE_INDEPENDENT_SETS_BIT_MESA,
         .next_stage_mask =
            has_fragment ? VK_SHADER_STAGE_FRAGMENT_BIT : 0,
         .nir = geometry_nir,
         .robustness = robustness,
         .set_layout_count = PANVK_D3D12_BINDING_LAYOUT_COUNT,
         .set_layouts = layouts,
         .push_constant_range_count = 1,
         .push_constant_ranges = &geometry_push_range,
      };
   }

   if (has_fragment) {
      infos[shader_count++] = (struct vk_shader_compile_info){
         .stage = MESA_SHADER_FRAGMENT,
         .flags = VK_SHADER_CREATE_INDEPENDENT_SETS_BIT_MESA,
         .next_stage_mask = 0,
         .nir = fragment_nir,
         .robustness = robustness,
         .set_layout_count = PANVK_D3D12_BINDING_LAYOUT_COUNT,
         .set_layouts = layouts,
         .push_constant_range_count = 1,
         .push_constant_ranges = &fragment_push_range,
      };
   }

   if (shader_count > 1) {
      for (uint32_t i = 0; i < shader_count; i++)
         infos[i].flags |= VK_SHADER_CREATE_LINK_STAGE_BIT_EXT;
   }

   /* 着色器注释的反汇编（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）：
    * 建管线状态之前把 RK_D3D12_SHADER_ASM 设成 "1" 时各段多留一份文本，PanVK
    * 生成 asm_str 并在反序列化时读回。快照在 OpenAdapter12 里读过一次。 */
   if (d3d12_shader_comment_asm_capture_enabled()) {
      for (uint32_t i = 0; i < shader_count; i++)
         infos[i].flags |=
            VK_SHADER_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_MESA;
   }

   /* state 交给编译器的是上面这份零值最小子集；启用特性传设备的启用特性表
    * （理由见文件头）。填充模式按管线状态交下去：实心时多边形模式恒为 FILL，
    * 顶点段不为它多编软件变体。编译按设备的架构分派，与 compile 回调相同。
    * 编译无论成败都消耗各段 NIR，此后不再读它们。 */
   struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->vk.physical);
   const unsigned arch = pan_arch(phys_dev->kmod.dev->props.gpu_id);
   struct vk_shader *shaders[7] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL };
   panvk_arch_dispatch_ret(arch, compile_shaders_polygon_mode, result,
                           &device->vk, shader_count, infos, &pipeline_state,
                           &device->vk.enabled_features, state->wireframe, NULL,
                           shaders);
   if (result != VK_SUCCESS) {
      /* PanVK 没有单独的链接入口：各段在同一编译调用里链接，调用失败时无法
       * 区分是链接还是编译。两段以上时按链接失败写，只有一段时按编译失败写，
       * 返回码原样交出。 */
      if (shader_count > 1) {
         if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_LINK))
            mesa_loge("panvk_d3d12: graphics shader link failed: vertex "
                      "entry_point \"%s\", task entry_point \"%s\", mesh "
                      "entry_point \"%s\", hull entry_point \"%s\", domain "
                      "entry_point \"%s\", geometry entry_point \"%s\", "
                      "fragment entry_point \"%s\", compiler returned %d",
                      has_mesh ? "(none)" : vertex_entry_point,
                      has_task ? task_entry_point : "(none)",
                      has_mesh ? mesh_entry_point : "(none)",
                      has_hull ? hull_entry_point : "(none)",
                      has_domain ? domain_entry_point : "(none)",
                      has_geometry ? geometry_entry_point : "(none)",
                      has_fragment ? fragment_entry_point : "(none)",
                      (int)result);
      } else {
         if (panvk_d3d12_gfx_shader_log_once(PANVK_D3D12_GFX_LOG_COMPILE))
            mesa_loge("panvk_d3d12: graphics shader compile failed: %s stage, "
                      "entry_point \"%s\", compiler returned %d",
                      has_mesh ? "mesh" : "vertex",
                      has_mesh ? mesh_entry_point : vertex_entry_point,
                      (int)result);
      }
      return result;
   }

   /* 各段按编译信息里的次序从 shaders[] 取回：任务段与网格段在 0（依次），
    * 顶点段在 0（网格管线没有它），外壳与域两段成对地接在它后面，几何段与片元
    * 段按是否给出接在最后。顶点段的硬件变体是 variants[0]，实际绘制用它。点
    * 大小一位取编译结果的 info.vs.writes_point_size，绘制点图元时 PanVK 按它判
    * 缺省点大小。写内存一位取 info.writes_global：它由编译末尾的
    * nir_shader_gather_info 收集，与启用特性无关，特性没启用时也照实给出。
    * 软件变体一位看变体 1 的二进制：没有多编时那一份的 bin_size 为 0。网格管线
    * 没有顶点段，顶点的两项字节数与共享内存、写点大小、写内存与软件变体几项都
    * 交 0 与假。 */
   struct panvk_shader *vertex_shader = NULL;
   struct panvk_shader *task_shader = NULL;
   struct panvk_shader *mesh_shader = NULL;
   struct panvk_shader *hull_shader = NULL;
   struct panvk_shader *domain_shader = NULL;
   struct panvk_shader *geometry_shader = NULL;
   struct panvk_shader *fragment_shader = NULL;
   const struct panvk_shader_variant *vertex_variant = NULL;
   const struct panvk_shader_variant *fragment_variant = NULL;

   {
      uint32_t i = 0;

      if (has_task)
         task_shader = container_of(shaders[i++], struct panvk_shader, vk);
      if (has_mesh)
         mesh_shader = container_of(shaders[i++], struct panvk_shader, vk);
      if (!has_mesh) {
         vertex_shader = container_of(shaders[i++], struct panvk_shader, vk);
         vertex_variant = panvk_shader_hw_variant(vertex_shader);
      }
      if (has_hull)
         hull_shader = container_of(shaders[i++], struct panvk_shader, vk);
      if (has_domain)
         domain_shader = container_of(shaders[i++], struct panvk_shader, vk);
      if (has_geometry)
         geometry_shader = container_of(shaders[i++], struct panvk_shader, vk);
      if (has_fragment) {
         fragment_shader = container_of(shaders[i], struct panvk_shader, vk);
         fragment_variant = panvk_shader_hw_variant(fragment_shader);
      }
   }

   if (widen_fs_coverage) {
      /* 加宽的变体改了写渲染目标用的覆盖掩码，按"着色器改写覆盖"处理：绘制
       * 描述符的 shader_modifies_coverage、早期深度与前向像素淘汰的判定都按这一
       * 位走，二进制不变。panvk_shader_hw_variant 取的是 variants[0]。
       * 着色器自己写覆盖时 lowering 不加宽，这一行只是重复编译结果里已有的位。 */
      fragment_shader->variants[0].info.fs.writes_coverage = true;

      if (!fragment_writes_coverage) {
         if (panvk_d3d12_gfx_shader_log_once(
                PANVK_D3D12_GFX_LOG_WIDEN_COVERAGE))
            mesa_logi("panvk: ForcedSampleCount>1 with a render target: fragment "
                      "coverage widened to all samples");
      } else {
         /* 加宽没有做：着色器自己写 SV_Coverage，lowering 保留客户端的覆盖语义。
          * 写出对象、字段与取值。 */
         if (panvk_d3d12_gfx_shader_log_once(
                PANVK_D3D12_GFX_LOG_WIDEN_COVERAGE_OWN))
            mesa_logi("panvk_d3d12: graphics shader compile: fragment entry_point "
                      "\"%s\" writes SV_Coverage (NIR output FRAG_RESULT_SAMPLE_"
                      "MASK), ForcedSampleCount=%u with %u color render targets "
                      "does not widen the coverage mask; the shader's own "
                      "coverage output is kept",
                      fragment_entry_point, state->forced_sample_count,
                      color_attachment_count);
      }
   }

   *out_vertex_shader = vertex_shader;
   /* 任务段与网格段的两项输出可以为空：顶点管线的调用方不必关心这两段。 */
   if (out_task_shader != NULL)
      *out_task_shader = task_shader;
   if (out_mesh_shader != NULL)
      *out_mesh_shader = mesh_shader;
   *out_hull_shader = hull_shader;
   *out_domain_shader = domain_shader;
   *out_geometry_shader = geometry_shader;
   *out_fragment_shader = fragment_shader;
   *out_info = (struct panvk_d3d12_gfx_shader_info){
      .vertex_binary_size =
         vertex_variant != NULL ? vertex_variant->bin_size : 0,
      .fragment_binary_size =
         fragment_variant != NULL ? fragment_variant->bin_size : 0,
      .vertex_shared_size =
         vertex_variant != NULL ? vertex_variant->info.wls_size : 0,
      .fragment_shared_size =
         fragment_variant != NULL ? fragment_variant->info.wls_size : 0,
      .has_fragment = has_fragment,
      /* 描述符集与推送常量的阶段掩码：网格管线另含任务与网格两位。 */
      .stage_mask = has_mesh ? (VK_SHADER_STAGE_ALL_GRAPHICS |
                                VK_SHADER_STAGE_TASK_BIT_EXT |
                                VK_SHADER_STAGE_MESH_BIT_EXT)
                             : VK_SHADER_STAGE_ALL_GRAPHICS,
      .vertex_writes_point_size =
         vertex_variant != NULL && vertex_variant->info.vs.writes_point_size,
      .vertex_writes_memory =
         vertex_variant != NULL && vertex_variant->info.writes_global,
      .vertex_software_variant =
         vertex_shader != NULL &&
         vertex_shader->variants[PANVK_VS_VARIANT_SW].bin_size != 0,
      /* 实际挂上的流输出表项数：跨槽拆开的一项算两项，全部丢完时为 0。 */
      .stream_output_items = xfb_items,
      .vertex_stores_and_atomics =
         device->vk.enabled_features.vertexPipelineStoresAndAtomics,
      .fragment_writes_depth =
         fragment_variant != NULL && fragment_variant->info.fs.writes_depth,
      .fragment_writes_stencil =
         fragment_variant != NULL && fragment_variant->info.fs.writes_stencil,
      .fragment_writes_coverage =
         fragment_variant != NULL && fragment_variant->info.fs.writes_coverage,
      .fragment_sample_shading =
         fragment_variant != NULL && fragment_variant->info.fs.sample_shading,
      .fragment_early_fragment_tests =
         fragment_variant != NULL &&
         fragment_variant->info.fs.early_fragment_tests,
      .fragment_early_fragment_tests_dropped = early_dropped,
      .fragment_writes_memory =
         fragment_variant != NULL && fragment_variant->info.writes_global,
   };

   return VK_SUCCESS;
}

void
panvk_d3d12_internal_gfx_shader_destroy(struct panvk_device *device,
                                        struct panvk_shader *vertex_shader,
                                        struct panvk_shader *task_shader,
                                        struct panvk_shader *mesh_shader,
                                        struct panvk_shader *hull_shader,
                                        struct panvk_shader *domain_shader,
                                        struct panvk_shader *geometry_shader,
                                        struct panvk_shader *fragment_shader)
{
   if (device == NULL)
      return;

   /* 销毁次序是片元、几何、域、外壳、网格、任务、顶点。各段互不引用，次序不
    * 影响结果。 */
   if (fragment_shader != NULL)
      panvk_d3d12_internal_shader_destroy(device, fragment_shader);
   if (geometry_shader != NULL)
      panvk_d3d12_internal_shader_destroy(device, geometry_shader);
   if (domain_shader != NULL)
      panvk_d3d12_internal_shader_destroy(device, domain_shader);
   if (hull_shader != NULL)
      panvk_d3d12_internal_shader_destroy(device, hull_shader);
   if (mesh_shader != NULL)
      panvk_d3d12_internal_shader_destroy(device, mesh_shader);
   if (task_shader != NULL)
      panvk_d3d12_internal_shader_destroy(device, task_shader);
   if (vertex_shader != NULL)
      panvk_d3d12_internal_shader_destroy(device, vertex_shader);
}

#endif /* PAN_WDDM */
