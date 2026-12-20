/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-DRAW-DRAW
 *
 * "绘制"一节的绑定图形各段着色器入口。它与设状态的入口分开编：往命令缓冲
 * 记图形着色器要读 struct panvk_shader 的布局（取 vk 成员交给设备的
 * shader_ops），而 panvk_shader.h 不定义 PAN_ARCH 就报错，因此本文件与
 * panvk_d3d12_cmd_shader.c 同一份静态库（-DPAN_ARCH=10 的
 * d3d12_panvk_dev_shader）编译；设状态与单测读回在 panvk_d3d12_draw.c（不经
 * 着色器对象，不读 struct panvk_shader）。
 *
 * 绑定的写法照 Vulkan 运行时绑图形管线的那条路（vk_pipeline.c 的
 * vk_graphics_pipeline_cmd_bind）：对设备支持的全部图形阶段调一次
 * shader_ops->cmd_bind_shaders，没有的阶段传空（绑空解除该阶段上一份着色
 * 器），置命令缓冲的 pipeline_shader_stages。支持哪个阶段按物理设备报告的
 * 特性判，与运行时同一判法。本驱动不报 VK_EXT_shader_object，分发表里没有
 * CmdBindShadersEXT，因此直接调 ops。
 *
 * 声明、调用规则与所有权在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/）。本文件只被 D3D12 驱动编译
 * （src/panfrost/d3d12/meson.build 的一份静态库），Vulkan 驱动那一档的编译
 * 单元与产物不因本文件改变。
 */

#include <inttypes.h>

#include "util/u_atomic.h"
#include "util/macros.h"

#include "vk_alloc.h"
#include "vk_command_buffer.h"
#include "vk_log.h"
#include "vk_shader.h"
#include "vk_util.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_macros.h"
#include "panvk_shader.h"

#ifdef PAN_WDDM

/* 拒绝的原因只写第一次，之后只计数（与本节其余入口同一规则）。 */
enum panvk_d3d12_draw_shader_log_reason {
   PANVK_D3D12_DRAW_SHADER_LOG_BIND_PARAMS = 0,
   PANVK_D3D12_DRAW_SHADER_LOG_BIND_VERTEX_OR_MESH,
   PANVK_D3D12_DRAW_SHADER_LOG_BIND_MESH_EXCLUSIVE,
   PANVK_D3D12_DRAW_SHADER_LOG_BIND_TASK_WITHOUT_MESH,
   PANVK_D3D12_DRAW_SHADER_LOG_BIND_TESS_PAIR,
   PANVK_D3D12_DRAW_SHADER_LOG_COUNT,
};

static uint32_t
   panvk_d3d12_draw_shader_log_counts[PANVK_D3D12_DRAW_SHADER_LOG_COUNT];

static uint32_t
panvk_d3d12_draw_shader_log_once(enum panvk_d3d12_draw_shader_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_draw_shader_log_counts[reason]) == 1;
}

/* 设备支持的图形阶段，与 vk_pipeline.c 的 vk_device_supports_stage 同一判法：
 * 顶点与片元恒支持，其余按物理设备报告的特性。 */
static bool
draw_shader_stage_supported(const struct vk_features *features,
                            mesa_shader_stage stage)
{
   switch (stage) {
   case MESA_SHADER_VERTEX:
   case MESA_SHADER_FRAGMENT:
      return true;
   case MESA_SHADER_TESS_CTRL:
   case MESA_SHADER_TESS_EVAL:
      return features->tessellationShader;
   case MESA_SHADER_GEOMETRY:
      return features->geometryShader;
   case MESA_SHADER_TASK:
      return features->taskShader;
   case MESA_SHADER_MESH:
      return features->meshShader;
   default:
      return false;
   }
}

/* 与 vk_pipeline.c 的 all_gfx_stages 同一份清单。 */
static const mesa_shader_stage draw_shader_gfx_stages[] = {
   MESA_SHADER_VERTEX,
   MESA_SHADER_TESS_CTRL,
   MESA_SHADER_TESS_EVAL,
   MESA_SHADER_GEOMETRY,
   MESA_SHADER_TASK,
   MESA_SHADER_MESH,
   MESA_SHADER_FRAGMENT,
};

/* 着色器句柄的日志用词：空指针与非空指针。 */
static const char *
panvk_d3d12_draw_shader_ptr(const struct panvk_shader *shader)
{
   return shader == NULL ? "NULL" : "given";
}

VkResult
panvk_d3d12_internal_cmd_bind_gfx_shaders(struct panvk_device *device,
                                          void *cmdbuf,
                                          struct panvk_shader *vertex,
                                          struct panvk_shader *task,
                                          struct panvk_shader *mesh,
                                          struct panvk_shader *hull,
                                          struct panvk_shader *domain,
                                          struct panvk_shader *geometry,
                                          struct panvk_shader *fragment)
{
   VK_FROM_HANDLE(vk_command_buffer, vk_cmd, (VkCommandBuffer)cmdbuf);

   if (device == NULL || vk_cmd == NULL) {
      if (panvk_d3d12_draw_shader_log_once(
             PANVK_D3D12_DRAW_SHADER_LOG_BIND_PARAMS))
         mesa_loge("panvk_d3d12: bind gfx shaders rejected: logical device is "
                   "%s, command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   vk_cmd == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 顶点段与网格段至少给一个：两者都没有的绑定不成立（既不是顶点管线，也
    * 不是网格管线）。 */
   if (vertex == NULL && mesh == NULL) {
      if (panvk_d3d12_draw_shader_log_once(
             PANVK_D3D12_DRAW_SHADER_LOG_BIND_VERTEX_OR_MESH))
         mesa_loge("panvk_d3d12: bind gfx shaders rejected: the vertex shader "
                   "and the mesh shader are both NULL; a graphics pipeline "
                   "has either a vertex shader or a mesh shader");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 网格管线与顶点、外壳、域、几何段不得同用（与管线状态的拒绝同一规则）。
    * 走到这里说明前端把两种管线的段混在一次绑定里，写明给了哪几段。 */
   if (mesh != NULL &&
       (vertex != NULL || hull != NULL || domain != NULL || geometry != NULL)) {
      if (panvk_d3d12_draw_shader_log_once(
             PANVK_D3D12_DRAW_SHADER_LOG_BIND_MESH_EXCLUSIVE))
         mesa_loge("panvk_d3d12: bind gfx shaders rejected: the mesh shader is "
                   "%s and the vertex shader is %s, the hull shader is %s, the "
                   "domain shader is %s, the geometry shader is %s; a mesh "
                   "pipeline has no vertex, hull, domain or geometry stage",
                   panvk_d3d12_draw_shader_ptr(mesh),
                   panvk_d3d12_draw_shader_ptr(vertex),
                   panvk_d3d12_draw_shader_ptr(hull),
                   panvk_d3d12_draw_shader_ptr(domain),
                   panvk_d3d12_draw_shader_ptr(geometry));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 任务段只在网格管线里有位置（放大段与网格段成对使用）。 */
   if (task != NULL && mesh == NULL) {
      if (panvk_d3d12_draw_shader_log_once(
             PANVK_D3D12_DRAW_SHADER_LOG_BIND_TASK_WITHOUT_MESH))
         mesa_loge("panvk_d3d12: bind gfx shaders rejected: the task shader is "
                   "given but the mesh shader is NULL; a task shader is only "
                   "used together with a mesh shader");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 外壳与域两段成对（都给或都不给）：只给一段的绑定不成立，写明两段的现状
    * 拒绝。 */
   if ((hull != NULL) != (domain != NULL)) {
      if (panvk_d3d12_draw_shader_log_once(
             PANVK_D3D12_DRAW_SHADER_LOG_BIND_TESS_PAIR))
         mesa_loge("panvk_d3d12: bind gfx shaders rejected: the hull shader "
                   "is %s and the domain shader is %s; the hull and domain "
                   "shaders come in pairs, and a bind with only one of them "
                   "is not accepted",
                   hull != NULL ? "given" : "NULL",
                   domain != NULL ? "given" : "NULL");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 着色器对象由图形编译入口交出，vk 成员是它的首字段；shader_ops 的绑定
    * 入口按 vk 指针反取 panvk_shader。一次调用交全部支持的阶段：顶点管线交
    * 顶点段（外壳、域、几何段与片元段可为空），网格管线交任务、网格与片元段
    * （任务段可空），其余阶段传空解除旧绑定。绑定只改命令缓冲的图形着色器状态，
    * 不增减引用。 */
   mesa_shader_stage stages[ARRAY_SIZE(draw_shader_gfx_stages)];
   struct vk_shader *shaders[ARRAY_SIZE(draw_shader_gfx_stages)];
   const struct vk_features *features =
      &device->vk.physical->supported_features;
   uint32_t stage_count = 0;
   VkShaderStageFlags vk_stages = 0;

   for (uint32_t i = 0; i < ARRAY_SIZE(draw_shader_gfx_stages); i++) {
      const mesa_shader_stage stage = draw_shader_gfx_stages[i];

      if (!draw_shader_stage_supported(features, stage))
         continue;

      stages[stage_count] = stage;
      if (stage == MESA_SHADER_VERTEX && vertex != NULL)
         shaders[stage_count] = &vertex->vk;
      else if (stage == MESA_SHADER_TASK && task != NULL)
         shaders[stage_count] = &task->vk;
      else if (stage == MESA_SHADER_MESH && mesh != NULL)
         shaders[stage_count] = &mesh->vk;
      else if (stage == MESA_SHADER_TESS_CTRL && hull != NULL)
         shaders[stage_count] = &hull->vk;
      else if (stage == MESA_SHADER_TESS_EVAL && domain != NULL)
         shaders[stage_count] = &domain->vk;
      else if (stage == MESA_SHADER_GEOMETRY && geometry != NULL)
         shaders[stage_count] = &geometry->vk;
      else if (stage == MESA_SHADER_FRAGMENT && fragment != NULL)
         shaders[stage_count] = &fragment->vk;
      else
         shaders[stage_count] = NULL;
      stage_count++;
      vk_stages |= mesa_to_vk_shader_stage(stage);
   }

   device->vk.shader_ops->cmd_bind_shaders(vk_cmd, stage_count, stages,
                                           shaders);
   vk_cmd->pipeline_shader_stages |= vk_stages;
   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
