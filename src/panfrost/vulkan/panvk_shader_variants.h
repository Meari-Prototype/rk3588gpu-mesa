/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-CMD-SPV、VK-GTS-TESS、VK-GTS-MESH、VK-GTS-VSSE、VK-RAST-FILL、VK-RAST-CLIP、VK-RAST-VPORT
 */

/* panvk_vX_shader.c 与 panvk_vX_shader_variants.c 之间的声明（W3-9 第二期）：变体编译的
 * 入口 compile_shader_variants_kind、panvk_vX_shader.c 去了 static 的两个 fork 函数、
 * panvk_vX_shader.c 末尾给上游 static 的 6 个垫片。两边都按架构编，导出名经
 * panvk_per_arch 带架构后缀；前三个调用点照旧写原名，由本头的别名宏改写。
 *
 * 只被这两个 .c 包含，而且必须是它们最后一条 include：别名宏才不会改写到别的头里的
 * 同名标识符。垫片的别名不在这里：放进 panvk_vX_shader.c 会把上游原名的定义一起改掉，
 * 只写在 panvk_vX_shader_variants.c 里。 */

#ifndef PANVK_SHADER_VARIANTS_H
#define PANVK_SHADER_VARIANTS_H

#ifndef PAN_ARCH
#error "panvk_shader_variants.h is per-arch"
#endif

#include <stdbool.h>
#include <stdint.h>

#include "vulkan/vulkan_core.h"

#include "panvk_macros.h"
#include "panvk_shader.h"

#include "vk_shader_module.h"

struct panvk_device;
struct panvk_physical_device;
struct panvk_shader_compile_env;
struct vk_descriptor_set_layout;
struct vk_device;
struct vk_features;
struct vk_graphics_pipeline_state;
struct vk_physical_device;
struct vk_pipeline_robustness_state;
struct vk_shader;
struct vk_shader_compile_info;
struct vk_shader_ops;

/* 降低并编出一个阶段的各变体（说明见 panvk_vX_shader_variants.c 的定义处）。
 * panvk_compile_shader 与包装 panvk_per_arch(compile_shader_variants) 调用。 */
VkResult panvk_per_arch(compile_shader_variants_kind)(
   struct panvk_device *dev, struct vk_shader_compile_info *info,
   const struct vk_graphics_pipeline_state *state,
   const uint32_t *noperspective_varyings,
   const bool *fs_reads_primitive_id,
   const struct panvk_bary_fs_info *bary_fs, const void *internal_gs_key,
   const struct vk_features *enabled_features,
   bool polygon_mode_may_be_non_fill, enum panvk_internal_gs internal_gs,
   uint64_t mediump_vary16, const VkAllocationCallbacks *pAllocator,
   struct panvk_shader **shader_out);

/* panvk_vX_shader.c 去了 static 的两个 fork 函数：编译环境的取法、网格段的 I/O 降低。 */
void panvk_per_arch(shader_get_compile_env)(
   const struct panvk_physical_device *pdev,
   const struct vk_features *enabled_features,
   struct panvk_shader_compile_env *env);
void panvk_per_arch(shader_lower_nir_io_mesh)(nir_shader *nir);

/* panvk_vX_shader.c 末尾的上游 static 垫片，各自只转调同名上游函数。 */
const nir_shader_compiler_options *panvk_per_arch(shader_get_nir_options_shim)(
   struct vk_physical_device *vk_pdev, mesa_shader_stage stage,
   const struct vk_pipeline_robustness_state *rs);
void panvk_per_arch(shader_lower_nir_shim)(
   struct panvk_device *dev, nir_shader *nir, uint32_t set_layout_count,
   struct vk_descriptor_set_layout *const *set_layouts,
   const struct vk_pipeline_robustness_state *rs,
   const struct vk_graphics_pipeline_state *state,
   struct panvk_shader_desc_info *desc_info);
void panvk_per_arch(shader_lower_nir_io_shim)(nir_shader *nir);
VkResult panvk_per_arch(shader_compile_nir_shim)(
   struct panvk_device *dev, nir_shader *nir,
   VkShaderCreateFlagsEXT shader_flags,
   const struct pan_compile_inputs *compile_input,
   const struct vk_graphics_pipeline_state *state,
   const uint32_t *noperspective_varyings,
   struct panvk_shader_variant *shader, bool sw_vs);
void panvk_per_arch(shader_destroy_shim)(struct vk_device *vk_dev,
                                         struct vk_shader *vk_shader,
                                         const VkAllocationCallbacks *pAllocator);
const struct vk_shader_ops *panvk_per_arch(shader_ops_shim)(void);

#define compile_shader_variants_kind panvk_per_arch(compile_shader_variants_kind)
#define panvk_shader_get_compile_env panvk_per_arch(shader_get_compile_env)
#define panvk_lower_nir_io_mesh panvk_per_arch(shader_lower_nir_io_mesh)

#endif /* PANVK_SHADER_VARIANTS_H */
