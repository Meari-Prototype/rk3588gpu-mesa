/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假后端的光追族：加速结构五项与不透明微图三项（光线追踪一节）、光追管线与派发
 * 八项（光追管线一节），光追子表对象 d3d12_fake_raytrace_backend 与本族的访问器、reset。
 *
 * 从 d3d12_fake_backend.c 按原次序搬出；判据与用具见 d3d12_fake_backend.h，各族 .c
 * 之间的接口见 d3d12_fake_backend_priv.h。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_backend.h"
#include "d3d12_fake_backend_priv.h"

#include "d3d12_device.h"
#include "d3d12_rt_backend.h"
#include "d3d12_rt_rules.h"

#include "util/macros.h"

#include <stdint.h>
#include <string.h>
#include <windows.h>

/* ---- 光线追踪一节（D12-ADV-RT） -------------------------------------------- */

/* 五项只记调用与参数：中立描述的几何数组不复制（记录描述的要点），驱动匹配
 * 标识交回逐字节递增的固定模式，取构建大小交回三项固定的非 0 取值。真实现把
 * 构建与拷贝录进 PanVK 的命令缓冲，假后端不改命令缓冲。 */
static struct d3d12_fake_backend_rt_call rt_calls[D3D12_FAKE_BACKEND_RT_CALLS];
static uint32_t rt_call_count;

static struct d3d12_fake_backend_rt_call *
fake_rt_record(const char *name)
{
   struct d3d12_fake_backend_rt_call *rec = NULL;

   if (rt_call_count < D3D12_FAKE_BACKEND_RT_CALLS) {
      rec = &rt_calls[rt_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   rt_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 中立描述的要点记进一条记录（构建大小与构建两项共用）：描述的几个字段，加前
 * D3D12_FAKE_BACKEND_RT_GEOMETRIES 份几何的逐字段内容（有几何数组时）。 */
static void
fake_rt_record_desc(struct d3d12_fake_backend_rt_call *rec,
                    const struct d3d12_rt_build_desc *desc)
{
   rec->type = desc->type;
   rec->flags = desc->flags;
   rec->update = desc->update;
   rec->geometry_count = desc->geometry_count;
   rec->instance_count = desc->instance_count;
   rec->instance_address = desc->instance_address;
   rec->instance_array_of_pointers = desc->instance_array_of_pointers;
   rec->geometry_recorded = 0;
   if (desc->geometry_count == 0 || desc->geometries == NULL)
      return;
   for (uint32_t i = 0; i < desc->geometry_count; i++) {
      const struct d3d12_rt_geometry *g = &desc->geometries[i];
      struct d3d12_fake_backend_rt_geometry *out;

      if (i >= D3D12_FAKE_BACKEND_RT_GEOMETRIES)
         break;
      out = &rec->geometries[i];
      out->type = (unsigned)g->type;
      out->flags = g->flags;
      out->vertex_format = (unsigned)g->vertex_format;
      out->vertex_stride = g->vertex_stride;
      out->vertex_count = g->vertex_count;
      out->vertex_address = g->vertex_address;
      out->index_type = (unsigned)g->index_type;
      out->index_address = g->index_address;
      out->transform_address = g->transform_address;
      out->aabb_stride = g->aabb_stride;
      out->aabb_address = g->aabb_address;
      out->primitive_count = g->primitive_count;
      out->max_vertex = g->max_vertex;
      out->omm_linked = g->omm_linked;
      out->omm_array_address = g->omm_array_address;
      out->omm_index_address = g->omm_index_address;
      out->omm_index_stride = g->omm_index_stride;
      out->omm_index_type = (unsigned)g->omm_index_type;
      out->omm_base_location = g->omm_base_location;
      rec->geometry_recorded++;
   }
}

/* 一份位置按字段复制进镜像结构（记录用）。 */
static struct d3d12_fake_backend_rt_loc
fake_rt_record_loc(const struct d3d12_rt_build_loc *loc)
{
   return (struct d3d12_fake_backend_rt_loc){
      .buffer = loc->buffer,
      .offset = loc->offset,
      .size = loc->size,
   };
}

/* 一项构建后信息按字段复制进镜像结构（记录用）。 */
static struct d3d12_fake_backend_rt_postbuild
fake_rt_record_postbuild(const struct d3d12_rt_postbuild_info *pb)
{
   return (struct d3d12_fake_backend_rt_postbuild){
      .info_type = pb->info_type,
      .dest_buffer = pb->dest_buffer,
      .dest_offset = pb->dest_offset,
   };
}

/* 内联构建后信息按上限复制（构建与 OMM 数组构建两项）。 */
static void
fake_rt_record_postbuilds(struct d3d12_fake_backend_rt_call *rec,
                          uint32_t postbuild_count,
                          const struct d3d12_rt_postbuild_info *postbuilds)
{
   rec->postbuild_count = postbuild_count;
   for (uint32_t i = 0; i < postbuild_count; i++) {
      if (i >= D3D12_FAKE_BACKEND_RT_POSTBUILDS)
         break;
      rec->postbuilds[i] = fake_rt_record_postbuild(&postbuilds[i]);
   }
}

static HRESULT
fake_rt_build_sizes(struct d3d12_device *dev,
                    const struct d3d12_rt_build_desc *desc,
                    struct d3d12_rt_build_sizes *out_sizes)
{
   struct d3d12_fake_backend_rt_call *rec = fake_rt_record("rt:build_sizes");

   (void)dev;
   if (rec != NULL && desc != NULL)
      fake_rt_record_desc(rec, desc);
   if (out_sizes != NULL) {
      out_sizes->result_size = D3D12_FAKE_BACKEND_RT_RESULT_SIZE;
      out_sizes->build_scratch_size = D3D12_FAKE_BACKEND_RT_BUILD_SCRATCH_SIZE;
      out_sizes->update_scratch_size =
         D3D12_FAKE_BACKEND_RT_UPDATE_SCRATCH_SIZE;
   }
   if (rec != NULL) {
      rec->result_size = D3D12_FAKE_BACKEND_RT_RESULT_SIZE;
      rec->build_scratch_size = D3D12_FAKE_BACKEND_RT_BUILD_SCRATCH_SIZE;
      rec->update_scratch_size = D3D12_FAKE_BACKEND_RT_UPDATE_SCRATCH_SIZE;
      rec->hr = S_OK;
   }
   return S_OK;
}

static HRESULT
fake_cmd_rt_build(struct d3d12_device *dev, void *cmdbuf, uint32_t info_count,
                  const struct d3d12_rt_build_args *infos)
{
   (void)dev;

   /* 一次构建一批一至多项；项数与各项都记（上限之外的项只计数）。 */
   for (uint32_t i = 0; i < info_count; i++) {
      struct d3d12_fake_backend_rt_call *rec = fake_rt_record("cmd:rt_build");

      if (rec == NULL || infos == NULL || infos[i].desc == NULL)
         continue;
      rec->cmdbuf = cmdbuf;
      rec->info_count = info_count;
      rec->info_index = i;
      fake_rt_record_desc(rec, infos[i].desc);
      rec->dest = fake_rt_record_loc(&infos[i].dest);
      rec->scratch = fake_rt_record_loc(&infos[i].scratch);
      rec->src = fake_rt_record_loc(&infos[i].src);
      fake_rt_record_postbuilds(rec, infos[i].postbuild_count,
                                infos[i].postbuilds);
      rec->hr = S_OK;
   }
   return S_OK;
}

static HRESULT
fake_cmd_rt_copy(struct d3d12_device *dev, void *cmdbuf,
                 const struct d3d12_rt_copy_args *info)
{
   struct d3d12_fake_backend_rt_call *rec = fake_rt_record("cmd:rt_copy");

   (void)dev;
   if (rec != NULL && info != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->mode = info->mode;
      rec->src_as = fake_rt_record_loc(&info->src_as);
      rec->dst_as = fake_rt_record_loc(&info->dst_as);
      rec->src_address = info->src_address;
      rec->dst_address = info->dst_address;
      rec->hr = S_OK;
   }
   return S_OK;
}

static HRESULT
fake_cmd_rt_postbuild_info(struct d3d12_device *dev, void *cmdbuf,
                           const struct d3d12_rt_postbuild_args *info)
{
   struct d3d12_fake_backend_rt_call *rec =
      fake_rt_record("cmd:rt_postbuild_info");

   (void)dev;
   if (rec != NULL && info != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->info_type = info->info_type;
      rec->dest_buffer = info->dest_buffer;
      rec->dest_offset = info->dest_offset;
      rec->source_count = info->source_count;
      for (uint32_t i = 0; i < info->source_count; i++) {
         if (i >= D3D12_FAKE_BACKEND_RT_SOURCES)
            break;
         rec->sources[i] = fake_rt_record_loc(&info->sources[i]);
      }
      rec->hr = S_OK;
   }
   return S_OK;
}

static bool
fake_rt_driver_identifier(struct d3d12_device *dev,
                          unsigned char out[D3D12_RT_IDENTIFIER_BYTES])
{
   struct d3d12_fake_backend_rt_call *rec =
      fake_rt_record("rt:driver_identifier");

   (void)dev;
   if (out != NULL) {
      for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES; i++)
         out[i] = (unsigned char)(0x40u + i);
   }
   if (rec != NULL) {
      rec->identifier_ok = out != NULL;
      if (out != NULL) {
         for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES; i++)
            rec->identifier[i] = out[i];
      }
   }
   return out != NULL;
}

/* OMM 数组的两项：取大小交回一组与加速结构不同的固定值，构建记下描述要点与
 * 目标、草稿与内联构建后信息。 */
static HRESULT
fake_rt_omm_build_sizes(struct d3d12_device *dev,
                        const struct d3d12_rt_omm_build_desc *desc,
                        struct d3d12_rt_build_sizes *out_sizes)
{
   struct d3d12_fake_backend_rt_call *rec = fake_rt_record("rt:omm_build_sizes");

   (void)dev;
   if (rec != NULL && desc != NULL) {
      rec->type = (unsigned)D3D12_RT_STRUCTURE_OPACITY_MICROMAP_ARRAY;
      rec->omm_triangle_count = desc->triangle_count;
      rec->omm_input_buffer = desc->input_buffer;
      rec->omm_desc_address = desc->desc_address;
      rec->omm_desc_stride = desc->desc_stride;
   }
   if (out_sizes != NULL) {
      out_sizes->result_size = D3D12_FAKE_BACKEND_RT_OMM_RESULT_SIZE;
      out_sizes->build_scratch_size =
         D3D12_FAKE_BACKEND_RT_OMM_BUILD_SCRATCH_SIZE;
      out_sizes->update_scratch_size = 0;
   }
   if (rec != NULL) {
      rec->result_size = D3D12_FAKE_BACKEND_RT_OMM_RESULT_SIZE;
      rec->build_scratch_size = D3D12_FAKE_BACKEND_RT_OMM_BUILD_SCRATCH_SIZE;
      rec->update_scratch_size = 0;
      rec->hr = S_OK;
   }
   return S_OK;
}

static HRESULT
fake_cmd_rt_omm_build(struct d3d12_device *dev, void *cmdbuf,
                      const struct d3d12_rt_omm_build_args *info)
{
   struct d3d12_fake_backend_rt_call *rec = fake_rt_record("cmd:rt_omm_build");

   (void)dev;
   if (rec != NULL && info != NULL && info->desc != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->type = (unsigned)D3D12_RT_STRUCTURE_OPACITY_MICROMAP_ARRAY;
      rec->omm_triangle_count = info->desc->triangle_count;
      rec->omm_input_buffer = info->desc->input_buffer;
      rec->omm_desc_address = info->desc->desc_address;
      rec->omm_desc_stride = info->desc->desc_stride;
      rec->dest = fake_rt_record_loc(&info->dest);
      rec->scratch = fake_rt_record_loc(&info->scratch);
      fake_rt_record_postbuilds(rec, info->postbuild_count,
                                info->postbuilds);
      rec->hr = S_OK;
   }
   return S_OK;
}

static bool
fake_rt_omm_driver_identifier(struct d3d12_device *dev,
                              unsigned char out[D3D12_RT_IDENTIFIER_BYTES])
{
   struct d3d12_fake_backend_rt_call *rec =
      fake_rt_record("rt:omm_driver_identifier");

   (void)dev;
   if (out != NULL) {
      /* 前 16 字节与加速结构的标识相同（同一个 driverUUID），后 16 字节换成另一组
       * 固定模式（OMM 格式的兼容 UUID）。 */
      for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_OMM_IDENTIFIER_BYTES; i++)
         out[i] = (unsigned char)(i < 16 ? 0x40u + i : 0x80u + i);
   }
   if (rec != NULL) {
      rec->identifier_ok = out != NULL;
      if (out != NULL) {
         for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_OMM_IDENTIFIER_BYTES; i++)
            rec->identifier[i] = out[i];
      }
   }
   return out != NULL;
}

int
d3d12_fake_backend_rt_call_count(void)
{
   return (int)rt_call_count;
}

const struct d3d12_fake_backend_rt_call *
d3d12_fake_backend_rt_call(int i)
{
   if (i < 0 || (uint32_t)i >= rt_call_count)
      return NULL;
   return &rt_calls[i];
}

/* ---- 光追管线一节 ---------------------------------------------------------- */

/* 四次调用的记录。与光线追踪一节一样，记录之外只做一件真实的后端会做的事：建一项交
 * 出一个两两不同的管线句柄、取组句柄一项按 32 字节一组写进 data、取栈大小一项交回
 * 配置的字节数。 */
static struct d3d12_fake_backend_rt_pipeline_call
   rt_pipeline_calls[D3D12_FAKE_BACKEND_RT_PIPELINE_CALLS];
static uint32_t rt_pipeline_call_count;
static long rt_pipeline_create_hr = S_OK;
static long rt_pipeline_handles_hr = S_OK;
static uint64_t rt_pipeline_stack_size =
   D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE;

/* 交回的管线句柄：一批哑对象，按建立的次序各给一个。句柄两两不同、都不为空，用例据
 * 此核对标识与管线一一对应；超过一批时从头再给（用例重置后再建）。 */
static struct {
   unsigned char padding;
} rt_pipeline_objects[D3D12_FAKE_BACKEND_RT_PIPELINE_LIBRARIES * 2];
static uint32_t rt_pipeline_next_object;

static struct d3d12_fake_backend_rt_pipeline_call *
fake_rt_pipeline_record(const char *name)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec = NULL;

   if (rt_pipeline_call_count < D3D12_FAKE_BACKEND_RT_PIPELINE_CALLS) {
      rec = &rt_pipeline_calls[rt_pipeline_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   rt_pipeline_call_count++;
   d3d12_fake_record(name);
   return rec;
}

static HRESULT
fake_rt_pipeline_create(struct d3d12_device *dev,
                        const struct d3d12_rt_pipeline_desc *desc,
                        void **out_pipeline)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:rt_pipeline_create");

   (void)dev;
   if (rec != NULL && desc != NULL) {
      rec->stage_count = desc->stage_count;
      for (uint32_t i = 0; i < desc->stage_count; i++) {
         if (i >= D3D12_FAKE_BACKEND_RT_PIPELINE_STAGES)
            break;
         rec->stages[i] = (struct d3d12_fake_backend_rt_pipeline_stage){
            .stage = desc->stages[i].stage,
            .spirv = desc->stages[i].spirv,
            .spirv_size = desc->stages[i].spirv_size,
            .entry_point = desc->stages[i].entry_point,
         };
      }

      rec->group_count = desc->group_count;
      for (uint32_t i = 0; i < desc->group_count; i++) {
         if (i >= D3D12_FAKE_BACKEND_RT_PIPELINE_GROUPS)
            break;
         rec->groups[i] = (struct d3d12_fake_backend_rt_pipeline_group){
            .type = desc->groups[i].type,
            .general = desc->groups[i].general,
            .closest_hit = desc->groups[i].closest_hit,
            .any_hit = desc->groups[i].any_hit,
            .intersection = desc->groups[i].intersection,
         };
      }

      rec->max_recursion_depth = desc->max_recursion_depth;
      rec->is_library = desc->is_library;
      rec->library_count = desc->library_count;
      for (uint32_t i = 0; i < desc->library_count; i++) {
         if (i >= D3D12_FAKE_BACKEND_RT_PIPELINE_LIBRARIES)
            break;
         rec->libraries[i] = desc->libraries[i];
      }

      for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_PIPELINE_SETS; i++)
         rec->set_layouts[i] = desc->set_layouts[i];

      rec->push_constant_size = desc->push_constant_size;
      rec->max_payload_size = desc->max_payload_size;
      rec->max_hit_attribute_size = desc->max_hit_attribute_size;
      rec->create_flags = desc->create_flags;
   }

   /* 注入的失败按真实后端的做法不交管线。 */
   if (rt_pipeline_create_hr != S_OK) {
      if (out_pipeline != NULL)
         *out_pipeline = NULL;
      if (rec != NULL)
         rec->hr = rt_pipeline_create_hr;
      return rt_pipeline_create_hr;
   }

   if (out_pipeline != NULL) {
      *out_pipeline = (void *)&rt_pipeline_objects[rt_pipeline_next_object++ %
                                                   ARRAY_SIZE(rt_pipeline_objects)];
      if (rec != NULL)
         rec->pipeline = *out_pipeline;
   }

   if (rec != NULL)
      rec->hr = S_OK;

   return S_OK;
}

static HRESULT
fake_rt_pipeline_group_handles(struct d3d12_device *dev, void *pipeline,
                               uint32_t first_group, uint32_t group_count,
                               void *data, uint32_t data_size)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:rt_pipeline_group_handles");

   (void)dev;
   if (rec != NULL) {
      rec->pipeline = pipeline;
      rec->first_group = first_group;
      rec->handle_groups = group_count;
      rec->data_size = data_size;
   }

   /* 注入的失败按真实后端的做法不写 data。 */
   if (rt_pipeline_handles_hr != S_OK) {
      if (rec != NULL)
         rec->hr = rt_pipeline_handles_hr;
      return rt_pipeline_handles_hr;
   }

   if (data != NULL) {
      unsigned char *bytes = data;
      const uint32_t groups =
         MIN2(group_count, data_size / D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES);

      for (uint32_t g = 0; g < groups; g++) {
         for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES; i++)
            bytes[g * D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES + i] =
               (unsigned char)(0x20u + first_group + g + i);

         if (rec != NULL && g < D3D12_FAKE_BACKEND_RT_PIPELINE_HANDLE_GROUPS) {
            for (unsigned i = 0;
                 i < D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES; i++)
               rec->handles[g][i] = bytes[g * D3D12_FAKE_BACKEND_RT_IDENTIFIER_BYTES +
                                          i];
         }
      }
   }

   if (rec != NULL)
      rec->hr = S_OK;

   return S_OK;
}

static uint64_t
fake_rt_pipeline_group_stack_size(struct d3d12_device *dev, void *pipeline,
                                  uint32_t group, unsigned group_shader)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:rt_pipeline_group_stack_size");

   (void)dev;
   if (rec != NULL) {
      rec->pipeline = pipeline;
      rec->group = group;
      rec->group_shader = group_shader;
      rec->stack_size = rt_pipeline_stack_size;
      rec->hr = S_OK;
   }

   return rt_pipeline_stack_size;
}

static void
fake_rt_pipeline_destroy(struct d3d12_device *dev, void *pipeline)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:rt_pipeline_destroy");

   (void)dev;
   if (rec != NULL) {
      rec->pipeline = pipeline;
      rec->hr = S_OK;
   }
}

/* 命令三项：只记参数并核对非空。真的后端在录制时把管线、栈大小与四块表交给 PanVK
 * 的命令缓冲，PC 上无法创建命令缓冲，判据是记录下来的参数。 */
static HRESULT
fake_cmd_bind_rt_pipeline(struct d3d12_device *dev, void *cmdbuf,
                          void *pipeline)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:cmd_bind_rt_pipeline");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->pipeline = pipeline;
      rec->hr = S_OK;
   }
   if (cmdbuf == NULL || pipeline == NULL)
      return E_FAIL;
   return S_OK;
}

static HRESULT
fake_cmd_set_rt_stack_size(struct d3d12_device *dev, void *cmdbuf,
                           uint32_t stack_size)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:cmd_set_rt_stack_size");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->stack_size_bytes = stack_size;
      rec->hr = S_OK;
   }
   if (cmdbuf == NULL)
      return E_FAIL;
   return S_OK;
}

static HRESULT
fake_cmd_trace_rays(struct d3d12_device *dev, void *cmdbuf,
                    const struct d3d12_rt_trace_rays *desc)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:cmd_trace_rays");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      if (desc != NULL) {
         const struct d3d12_rt_region *const in[D3D12_FAKE_BACKEND_RT_PIPELINE_REGIONS] = {
            &desc->raygen, &desc->miss, &desc->hit, &desc->callable,
         };

         for (unsigned i = 0; i < D3D12_FAKE_BACKEND_RT_PIPELINE_REGIONS; i++) {
            rec->regions[i] = (struct d3d12_fake_backend_rt_region){
               .address = in[i]->address,
               .size = in[i]->size,
               .stride = in[i]->stride,
            };
         }

         rec->width = desc->width;
         rec->height = desc->height;
         rec->depth = desc->depth;
      }
      rec->hr = S_OK;
   }
   if (cmdbuf == NULL || desc == NULL)
      return E_FAIL;
   return S_OK;
}

static HRESULT
fake_cmd_trace_rays_indirect2(struct d3d12_device *dev, void *cmdbuf,
                             void *buffer, uint64_t offset)
{
   struct d3d12_fake_backend_rt_pipeline_call *rec =
      fake_rt_pipeline_record("rt:cmd_trace_rays_indirect2");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->indirect_buffer = buffer;
      rec->indirect_offset = offset;
      rec->hr = S_OK;
   }
   if (cmdbuf == NULL || buffer == NULL)
      return E_FAIL;
   return S_OK;
}

int
d3d12_fake_backend_rt_pipeline_call_count(void)
{
   return (int)rt_pipeline_call_count;
}

const struct d3d12_fake_backend_rt_pipeline_call *
d3d12_fake_backend_rt_pipeline_call(int i)
{
   if (i < 0 || (uint32_t)i >= rt_pipeline_call_count)
      return NULL;
   return &rt_pipeline_calls[i];
}

void
d3d12_fake_backend_set_rt_pipeline_create_hr(long hr)
{
   rt_pipeline_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_rt_pipeline_handles_hr(long hr)
{
   rt_pipeline_handles_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_rt_pipeline_stack_size(uint64_t bytes)
{
   rt_pipeline_stack_size = bytes;
}

const struct d3d12_rt_backend d3d12_fake_raytrace_backend = {
   .rt_build_sizes = fake_rt_build_sizes,
   .cmd_rt_build = fake_cmd_rt_build,
   .cmd_rt_copy = fake_cmd_rt_copy,
   .cmd_rt_postbuild_info = fake_cmd_rt_postbuild_info,
   .rt_driver_identifier = fake_rt_driver_identifier,
   .rt_omm_build_sizes = fake_rt_omm_build_sizes,
   .cmd_rt_omm_build = fake_cmd_rt_omm_build,
   .rt_omm_driver_identifier = fake_rt_omm_driver_identifier,
   .rt_pipeline_create = fake_rt_pipeline_create,
   .rt_pipeline_group_handles = fake_rt_pipeline_group_handles,
   .rt_pipeline_group_stack_size = fake_rt_pipeline_group_stack_size,
   .rt_pipeline_destroy = fake_rt_pipeline_destroy,
   .cmd_bind_rt_pipeline = fake_cmd_bind_rt_pipeline,
   .cmd_set_rt_stack_size = fake_cmd_set_rt_stack_size,
   .cmd_trace_rays = fake_cmd_trace_rays,
   .cmd_trace_rays_indirect2 = fake_cmd_trace_rays_indirect2,
   .cmd_trace_rays_indirect_state = d3d12_fake_cmd_trace_rays_indirect_state,
};

/* d3d12_fake_backend_reset 里清本族状态的一段，原样搬来；核心的 reset 在末尾调它。 */
void
d3d12_fake_raytrace_reset(void)
{
   rt_call_count = 0;
   memset(rt_calls, 0, sizeof(rt_calls));
   rt_pipeline_call_count = 0;
   memset(rt_pipeline_calls, 0, sizeof(rt_pipeline_calls));
   rt_pipeline_next_object = 0;
   d3d12_fake_backend_set_rt_pipeline_create_hr(S_OK);
   d3d12_fake_backend_set_rt_pipeline_handles_hr(S_OK);
   d3d12_fake_backend_set_rt_pipeline_stack_size(
      D3D12_FAKE_BACKEND_RT_PIPELINE_STACK_SIZE);
}
