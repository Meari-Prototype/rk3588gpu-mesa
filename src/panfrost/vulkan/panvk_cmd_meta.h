/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_CMD_META_H
#define PANVK_CMD_META_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "panvk_cmd_buffer.h"
#include "panvk_cmd_desc_state.h"
#include "panvk_cmd_push_constant.h"
#include "panvk_descriptor_set.h"

struct panvk_shader;

/* meta 开始时要关掉、结束时恢复的条件渲染状态。JM 架构（v9 及以前）没有条件渲染，
 * 结构只留一个字段让两边的调用都能编译，函数体里不读它。 */
struct panvk_cmd_meta_cond_render_save {
#if PAN_ARCH >= 10
   struct panvk_cond_render_state state;
#else
   uint32_t unused;
#endif
};

struct panvk_cmd_meta_compute_save_ctx {
   struct {
      const struct panvk_shader *shader;
      struct panvk_shader_desc_state desc;
   } cs;
   const struct panvk_descriptor_set *set0;
   struct {
      struct panvk_opaque_desc desc_storage[MAX_PUSH_DESCS];
      uint64_t descs_dev_addr;
      uint32_t desc_count;
   } push_set0;
   struct panvk_push_constant_state push_constants;
};

struct panvk_cmd_meta_graphics_save_ctx {
   const struct panvk_graphics_pipeline *pipeline;
   const struct panvk_descriptor_set *set0;
   struct {
      struct panvk_opaque_desc desc_storage[MAX_PUSH_DESCS];
      uint64_t descs_dev_addr;
      uint32_t desc_count;
   } push_set0;
   struct panvk_push_constant_state push_constants;
   struct panvk_attrib_buf vb0;

   struct {
      struct vk_dynamic_graphics_state all;
      struct vk_vertex_input_state vi;
      struct vk_sample_locations_state sl;
   } dyn_state;

   struct {
      const struct panvk_shader *shader;
      struct panvk_shader_desc_state desc;
   } fs;

   struct {
      const struct panvk_shader *shader;
      struct panvk_shader_desc_state desc;
   } vs;

   struct panvk_occlusion_query_state occlusion_query;
};

void panvk_per_arch(cmd_meta_resolve_attachments)(
   struct panvk_cmd_buffer *cmdbuf);

/* 计算状态的保存与恢复，按架构导出给录制内部计算作业的文件用（加速结构的构建）。
 * 两者成对调用，中间可以录任何计算命令；恢复后计算管线、描述符集与推常量回到保存
 * 前的样子。cond_save 由调用方按同一个结构持有，保存与恢复各给一次。 */
void panvk_per_arch(cmd_meta_compute_save)(
   struct panvk_cmd_buffer *cmdbuf,
   struct panvk_cmd_meta_compute_save_ctx *save_ctx,
   struct panvk_cmd_meta_cond_render_save *cond_save);
void panvk_per_arch(cmd_meta_compute_restore)(
   struct panvk_cmd_buffer *cmdbuf,
   const struct panvk_cmd_meta_compute_save_ctx *save_ctx,
   const struct panvk_cmd_meta_cond_render_save *cond_save);

#endif
