/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假后端的着色器族：着色器四项里的编译与销毁、图形着色器两项、着色器注释的描述
 * 一项与着色器序列化两项（转给真后端表），着色器子表对象
 * d3d12_fake_shader_backend 与本族的状态、访问器、reset。
 *
 * 从 d3d12_fake_backend.c 按原次序搬出；判据与用具见 d3d12_fake_backend.h，各族 .c
 * 之间的接口见 d3d12_fake_backend_priv.h。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_backend.h"
#include "d3d12_fake_backend_priv.h"

#include "d3d12_device.h"
#include "d3d12_shader_backend.h"
#include "d3d12_shader_comment.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

/* 着色器四项的记录（编译与销毁着色器各一条）。上限之外的调用只把条数加一。 */
static struct d3d12_fake_backend_shader_call
   shader_calls[D3D12_FAKE_BACKEND_SHADER_CALLS];
static int shader_call_count;

/* 图形着色器两项的记录（两段一起编译与成对销毁各一条）。上限之外的调用只把条数
 * 加一。 */
static struct d3d12_fake_backend_gfx_shader_call
   gfx_shader_calls[D3D12_FAKE_BACKEND_GFX_SHADER_CALLS];
static int gfx_shader_call_count;

/* 编译的失败注入：非 S_OK 时编译返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_shader_compile_hr = S_OK;
static void (*shader_compile_hook)(void *arg);
static void *shader_compile_hook_arg;

/* 编译交回的着色器对象。用例据此判断销毁时传回的是不是编译交出的那一个。 */
static char fake_shader_object;

/* 图形编译交回的五个哨兵。用例据此判断销毁时成对传回的是不是编译交出的那五个。 */
static char fake_gfx_vertex_object;
static char fake_gfx_task_object;
static char fake_gfx_mesh_object;
static char fake_gfx_hull_object;
static char fake_gfx_domain_object;
static char fake_gfx_geometry_object;
static char fake_gfx_fragment_object;

/* 图形编译成功时交回的顶点与片元两段字节数、共享内存与顶点段是否写点大小。缺省取
 * 上面的常量，用例可换掉。 */
static uint32_t gfx_vertex_binary_size = D3D12_FAKE_BACKEND_GFX_VERTEX_BINARY_SIZE;
static uint32_t gfx_fragment_binary_size =
   D3D12_FAKE_BACKEND_GFX_FRAGMENT_BINARY_SIZE;
static uint32_t gfx_vertex_shared_size = D3D12_FAKE_BACKEND_GFX_VERTEX_SHARED_SIZE;
static uint32_t gfx_fragment_shared_size =
   D3D12_FAKE_BACKEND_GFX_FRAGMENT_SHARED_SIZE;
static bool gfx_vertex_writes_point_size;

/* 片元段五项摘要的缺省值：全假，用例按需换掉。 */
static bool gfx_fragment_writes_depth;
static bool gfx_fragment_writes_stencil;
static bool gfx_fragment_writes_coverage;
static bool gfx_fragment_sample_shading;
static bool gfx_fragment_early_fragment_tests;

/* 写内存三项的缺省值：两个阶段都不写内存、顶点段没有软件变体；设备特性缺省为真
 * （正常设备上 PanVK 报这一项），用例可换成假来验拒绝。 */
static bool gfx_vertex_writes_memory;
static bool gfx_vertex_software_variant;
static bool gfx_vertex_stores_and_atomics = true;
static bool gfx_fragment_writes_memory;

/* 图形编译的失败注入：非 S_OK 时返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_gfx_shader_compile_hr = S_OK;

/* 编译成功时交回的量：二进制字节数、工作组三维与共享内存字节数。缺省取值由假
 * 后端自己定，用例按同一组数核对；工作组与共享内存可由用例换掉，用于触发上限
 * 判定。 */
#define D3D12_FAKE_BACKEND_BINARY_SIZE 4096u
#define D3D12_FAKE_BACKEND_WORKGROUP_X 8u
#define D3D12_FAKE_BACKEND_WORKGROUP_Y 8u
#define D3D12_FAKE_BACKEND_WORKGROUP_Z 1u
#define D3D12_FAKE_BACKEND_SHARED_SIZE 1024u

/* 编译交回的工作组三维与共享内存：reset 恢复缺省值。 */
static uint32_t shader_workgroup[3] = {D3D12_FAKE_BACKEND_WORKGROUP_X,
                                       D3D12_FAKE_BACKEND_WORKGROUP_Y,
                                       D3D12_FAKE_BACKEND_WORKGROUP_Z};
static uint32_t shader_shared_size = D3D12_FAKE_BACKEND_SHARED_SIZE;

/* 记一条着色器四项的调用：先按调用次序记进 steps，再装进着色器调用记录。上限
 * 之外的调用只计数。 */
static struct d3d12_fake_backend_shader_call *
fake_shader_record(const char *name)
{
   struct d3d12_fake_backend_shader_call *rec = NULL;

   if (shader_call_count < D3D12_FAKE_BACKEND_SHADER_CALLS) {
      rec = &shader_calls[shader_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   shader_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 编译与销毁着色器只记调用与交回的取值，不碰 PanVK。编译成功时按 d3d12_device_live_add
 * 记一笔着色器计数，销毁时减一笔：用例据此核对五类计数在销毁设备之后归零。 */
static HRESULT
fake_shader_compile(struct d3d12_device *dev, const void *spirv,
                    size_t spirv_size, const char *entry_point,
                    uint32_t push_constant_size, void **out_shader,
                    struct d3d12_device_shader_info *out_info)
{
   struct d3d12_fake_backend_shader_call *rec = fake_shader_record(
      "shader:compile");

   /* 一次性的钩子：先清掉再调，钩子里再编译不会再进钩子。 */
   if (shader_compile_hook != NULL) {
      void (*hook)(void *arg) = shader_compile_hook;

      shader_compile_hook = NULL;
      hook(shader_compile_hook_arg);
   }
   if (rec != NULL) {
      rec->spirv = spirv;
      rec->spirv_size = spirv_size;
      rec->entry_point = entry_point;
      rec->push_constant_size = push_constant_size;
   }
   /* 注入的失败按真实编译的做法不写输出。 */
   if (fail_shader_compile_hr != S_OK) {
      if (out_shader != NULL)
         *out_shader = NULL;
      if (out_info != NULL)
         memset(out_info, 0, sizeof(*out_info));
      return fail_shader_compile_hr;
   }
   if (out_shader != NULL) {
      *out_shader = &fake_shader_object;
      if (rec != NULL)
         rec->handle = *out_shader;
   }
   if (out_info != NULL) {
      *out_info = (struct d3d12_device_shader_info){
         .binary_size = D3D12_FAKE_BACKEND_BINARY_SIZE,
         .workgroup_x = shader_workgroup[0],
         .workgroup_y = shader_workgroup[1],
         .workgroup_z = shader_workgroup[2],
         .shared_size = shader_shared_size,
      };
      if (rec != NULL) {
         rec->binary_size = out_info->binary_size;
         rec->workgroup[0] = out_info->workgroup_x;
         rec->workgroup[1] = out_info->workgroup_y;
         rec->workgroup[2] = out_info->workgroup_z;
         rec->shared_size = out_info->shared_size;
      }
   }
   if (out_shader != NULL)
      d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SHADER, 1);
   return S_OK;
}

static void
fake_shader_destroy(struct d3d12_device *dev, void *shader)
{
   struct d3d12_fake_backend_shader_call *rec = fake_shader_record(
      "shader:destroy");

   if (rec != NULL)
      rec->handle = shader;
   if (shader != NULL)
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_SHADER, 1);
}

/* ---- 图形着色器两项 -------------------------------------------------------- */

/* 记一条图形着色器两项的调用。上限之外的调用只计数。 */
static struct d3d12_fake_backend_gfx_shader_call *
fake_gfx_shader_record(const char *name)
{
   struct d3d12_fake_backend_gfx_shader_call *rec = NULL;

   if (gfx_shader_call_count < D3D12_FAKE_BACKEND_GFX_SHADER_CALLS) {
      rec = &gfx_shader_calls[gfx_shader_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   gfx_shader_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 各段一起编译：记全部入参，成功时交回五个哨兵与摘要。交出对象时按计算路径的
 * 口径记一笔着色器计数（各段合记一笔），销毁时减一笔。 */
static HRESULT
fake_gfx_shader_compile(struct d3d12_device *dev, const void *vertex_spirv,
                        size_t vertex_spirv_size,
                        const char *vertex_entry_point,
                        const void *task_spirv, size_t task_spirv_size,
                        const char *task_entry_point,
                        const void *mesh_spirv, size_t mesh_spirv_size,
                        const char *mesh_entry_point,
                        const void *hull_spirv, size_t hull_spirv_size,
                        const char *hull_entry_point,
                        const void *domain_spirv, size_t domain_spirv_size,
                        const char *domain_entry_point,
                        const void *geometry_spirv,
                        size_t geometry_spirv_size,
                        const char *geometry_entry_point,
                        const void *fragment_spirv,
                        size_t fragment_spirv_size,
                        const char *fragment_entry_point,
                        uint32_t push_constant_size, uint32_t topology_type,
                        uint32_t geometry_patch_vertices,
                        const uint32_t *render_target_formats,
                        uint32_t render_target_count, uint32_t sample_count,
                        uint32_t forced_sample_count,
                        bool alpha_to_coverage_enable, bool wireframe,
                        const struct d3d12_so_plan *so,
                        const struct d3d12_gfx_view_instancing *vi,
                        bool depth_bounds, bool depth_write_enable,
                        uint32_t depth_format,
                        const struct panvk_d3d12_gfx_primitive_input *
                           primitive_inputs,
                        uint32_t primitive_input_count,
                        void **out_vertex_shader, void **out_task_shader,
                        void **out_mesh_shader, void **out_hull_shader,
                        void **out_domain_shader, void **out_geometry_shader,
                        void **out_fragment_shader,
                        struct d3d12_device_gfx_shader_info *out_info)
{
   struct d3d12_fake_backend_gfx_shader_call *rec = fake_gfx_shader_record(
      "gfx_shader:compile");
   uint32_t i;
   /* 深度范围测试而没有像素着色器时，真的实现补一份只有序言的空片元着色器：
    * 这里按同一口径记为有片元段，交回片元对象。 */
   const bool pixel_stage = fragment_entry_point != NULL || depth_bounds;
   const bool early_requested =
      fragment_entry_point != NULL && gfx_fragment_early_fragment_tests;
   const bool early_dropped =
      early_requested && depth_bounds && depth_write_enable;

   if (rec != NULL) {
      rec->vertex_spirv = vertex_spirv;
      rec->vertex_spirv_size = vertex_spirv_size;
      rec->vertex_entry_point = vertex_entry_point;
      rec->task_spirv = task_spirv;
      rec->task_spirv_size = task_spirv_size;
      rec->task_entry_point = task_entry_point;
      rec->mesh_spirv = mesh_spirv;
      rec->mesh_spirv_size = mesh_spirv_size;
      rec->mesh_entry_point = mesh_entry_point;
      rec->hull_spirv = hull_spirv;
      rec->hull_spirv_size = hull_spirv_size;
      rec->hull_entry_point = hull_entry_point;
      rec->domain_spirv = domain_spirv;
      rec->domain_spirv_size = domain_spirv_size;
      rec->domain_entry_point = domain_entry_point;
      rec->geometry_spirv = geometry_spirv;
      rec->geometry_spirv_size = geometry_spirv_size;
      rec->geometry_entry_point = geometry_entry_point;
      rec->fragment_spirv = fragment_spirv;
      rec->fragment_spirv_size = fragment_spirv_size;
      rec->fragment_entry_point = fragment_entry_point;
      rec->push_constant_size = push_constant_size;
      rec->topology_type = topology_type;
      rec->geometry_patch_vertices = geometry_patch_vertices;
      rec->render_target_count = render_target_count;
      for (i = 0; i < render_target_count && i < 8; i++)
         rec->render_target_formats[i] = render_target_formats[i];
      rec->sample_count = sample_count;
      rec->forced_sample_count = forced_sample_count;
      rec->alpha_to_coverage_enable = alpha_to_coverage_enable;
      rec->wireframe = wireframe;
      rec->depth_bounds = depth_bounds;
      rec->depth_write_enable = depth_write_enable;
      rec->depth_format = depth_format;
      /* 流输出表只在调用期间有效，记录里按项复制（项数、各项、四个步长、裁剪与
       * 剔除个数），用例据此核对前端换算出的表。 */
      if (so != NULL && so->count > 0) {
         rec->has_so_plan = true;
         rec->so_item_count = so->count;
         for (i = 0; i < so->count && i < D3D12_SO_MAX_ENTRIES; i++)
            rec->so_items[i] = so->items[i];
         memcpy(rec->so_strides, so->strides, sizeof(rec->so_strides));
         rec->so_clip_count = so->clip_count;
         rec->so_cull_count = so->cull_count;
      }
      /* 每图元像素输入的数组只在调用期间有效，记录里只记项数（各项的内容由
       * 真的后端按位置号与掩码在 NIR 上使用，本假后端不解析它）。 */
      rec->primitive_input_count = primitive_input_count;
      rec->has_primitive_inputs = primitive_inputs != NULL;
      /* 视图实例化参数只在调用期间有效，记录里按五项复制。 */
      if (vi != NULL) {
         rec->has_view_instancing = true;
         rec->vi_view_mask = vi->view_mask;
         rec->vi_view_index_to_view_id = vi->view_index_to_view_id;
         rec->vi_view_id_to_viewport = vi->view_id_to_viewport;
         rec->vi_viewport_output = vi->viewport_output;
         rec->vi_layer = vi->layer;
      }
   }
   if (fail_gfx_shader_compile_hr != S_OK) {
      if (out_vertex_shader != NULL)
         *out_vertex_shader = NULL;
      if (out_task_shader != NULL)
         *out_task_shader = NULL;
      if (out_mesh_shader != NULL)
         *out_mesh_shader = NULL;
      if (out_hull_shader != NULL)
         *out_hull_shader = NULL;
      if (out_domain_shader != NULL)
         *out_domain_shader = NULL;
      if (out_geometry_shader != NULL)
         *out_geometry_shader = NULL;
      if (out_fragment_shader != NULL)
         *out_fragment_shader = NULL;
      if (out_info != NULL)
         memset(out_info, 0, sizeof(*out_info));
      return fail_gfx_shader_compile_hr;
   }

   if (out_vertex_shader != NULL) {
      /* 网格管线没有顶点段：真的实现交回空指针。 */
      *out_vertex_shader =
         vertex_entry_point != NULL ? &fake_gfx_vertex_object : NULL;
      if (rec != NULL)
         rec->vertex_handle = *out_vertex_shader;
   }
   if (out_task_shader != NULL) {
      /* 没有任务段的管线不交任务对象，与真的实现一致。 */
      *out_task_shader =
         task_entry_point != NULL ? &fake_gfx_task_object : NULL;
      if (rec != NULL)
         rec->task_handle = *out_task_shader;
   }
   if (out_mesh_shader != NULL) {
      /* 顶点管线没有网格段：真的实现交回空指针。 */
      *out_mesh_shader =
         mesh_entry_point != NULL ? &fake_gfx_mesh_object : NULL;
      if (rec != NULL)
         rec->mesh_handle = *out_mesh_shader;
   }
   if (out_hull_shader != NULL) {
      /* 没有外壳段的管线不交外壳对象，与真的实现一致。 */
      *out_hull_shader = hull_entry_point != NULL ? &fake_gfx_hull_object : NULL;
      if (rec != NULL)
         rec->hull_handle = *out_hull_shader;
   }
   if (out_domain_shader != NULL) {
      /* 没有域段的管线不交域对象，与真的实现一致。 */
      *out_domain_shader =
         domain_entry_point != NULL ? &fake_gfx_domain_object : NULL;
      if (rec != NULL)
         rec->domain_handle = *out_domain_shader;
   }
   if (out_geometry_shader != NULL) {
      /* 没有几何段的管线不交几何对象，与真的实现一致。 */
      *out_geometry_shader =
         geometry_entry_point != NULL ? &fake_gfx_geometry_object : NULL;
      if (rec != NULL)
         rec->geometry_handle = *out_geometry_shader;
   }
   if (out_fragment_shader != NULL) {
      /* 没有片元段的管线不交片段对象，与真的实现一致；深度范围测试而没有像素
       * 着色器时真的实现补一份空片元着色器，这里同样交回片段对象。 */
      *out_fragment_shader =
         pixel_stage ? &fake_gfx_fragment_object : NULL;
      if (rec != NULL)
         rec->fragment_handle = *out_fragment_shader;
   }
   if (out_info != NULL) {
      *out_info = (struct d3d12_device_gfx_shader_info){
         .vertex_binary_size = gfx_vertex_binary_size,
         .fragment_binary_size =
            pixel_stage ? gfx_fragment_binary_size : 0,
         .vertex_shared_size = gfx_vertex_shared_size,
         .fragment_shared_size =
            pixel_stage ? gfx_fragment_shared_size : 0,
         .stage_mask = mesh_entry_point != NULL
                          ? (0x1fu | 0x40u | 0x80u)
                          : 0x1fu,
         .has_fragment = pixel_stage,
         .vertex_writes_point_size = gfx_vertex_writes_point_size,
         .vertex_writes_memory = gfx_vertex_writes_memory,
         .vertex_software_variant = gfx_vertex_software_variant,
         .vertex_stores_and_atomics = gfx_vertex_stores_and_atomics,
         .fragment_writes_depth =
            fragment_entry_point != NULL && gfx_fragment_writes_depth,
         .fragment_writes_stencil =
            fragment_entry_point != NULL && gfx_fragment_writes_stencil,
         .fragment_writes_coverage =
            fragment_entry_point != NULL && gfx_fragment_writes_coverage,
         .fragment_sample_shading =
            fragment_entry_point != NULL && gfx_fragment_sample_shading,
         .fragment_early_fragment_tests = early_requested && !early_dropped,
         .fragment_early_fragment_tests_dropped = early_dropped,
         .fragment_writes_memory =
            fragment_entry_point != NULL && gfx_fragment_writes_memory,
      };
      if (rec != NULL) {
         rec->vertex_binary_size = out_info->vertex_binary_size;
         rec->fragment_binary_size = out_info->fragment_binary_size;
         rec->vertex_shared_size = out_info->vertex_shared_size;
         rec->fragment_shared_size = out_info->fragment_shared_size;
         rec->has_fragment = out_info->has_fragment;
         rec->stage_mask = out_info->stage_mask;
         rec->vertex_writes_point_size = out_info->vertex_writes_point_size;
      }
   }
   if (vertex_entry_point != NULL || mesh_entry_point != NULL)
      d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SHADER, 1);
   return S_OK;
}

static void
fake_gfx_shader_destroy(struct d3d12_device *dev, void *vertex_shader,
                        void *task_shader, void *mesh_shader,
                        void *hull_shader, void *domain_shader,
                        void *geometry_shader, void *fragment_shader)
{
   struct d3d12_fake_backend_gfx_shader_call *rec = fake_gfx_shader_record(
      "gfx_shader:destroy");

   if (rec != NULL) {
      rec->vertex_handle = vertex_shader;
      rec->task_handle = task_shader;
      rec->mesh_handle = mesh_shader;
      rec->hull_handle = hull_shader;
      rec->domain_handle = domain_shader;
      rec->geometry_handle = geometry_shader;
      rec->fragment_handle = fragment_shader;
   }
   if (vertex_shader != NULL || mesh_shader != NULL)
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_SHADER, 1);
}

/* ---- 着色器注释的描述一项 -------------------------------------------------- */

static struct d3d12_fake_backend_comment_stage
   comment_stages[D3D12_FAKE_BACKEND_COMMENT_STAGES];
static unsigned comment_stage_config_count;
static struct d3d12_fake_backend_comment_call
   comment_calls[D3D12_FAKE_BACKEND_COMMENT_CALLS];
static int comment_call_count;

/* 按段散列找配置的一段；没有时返回 NULL（这一段只交回段名与散列）。 */
static const struct d3d12_fake_backend_comment_stage *
fake_comment_stage_for(uint64_t hash)
{
   unsigned i;

   for (i = 0; i < comment_stage_config_count; i++) {
      if (comment_stages[i].hash == hash)
         return &comment_stages[i];
   }
   return NULL;
}

/* 后端表的 pipeline_describe 一项：逐段把段名与散列交给 sink，再按配置交回统计
 * 与反汇编。不碰 PanVK，只模拟已编好的着色器对象。 */
static HRESULT
fake_pipeline_describe(struct d3d12_device *dev,
                       void *pipeline,
                       struct d3d12_shader_comment_sink *sink)
{
   const struct d3d12_shader_comment_pipeline *p =
      (const struct d3d12_shader_comment_pipeline *)pipeline;
   struct d3d12_fake_backend_comment_call *rec = NULL;
   unsigned i;

   (void)dev;
   d3d12_fake_record("pipeline:describe");
   if (comment_call_count < D3D12_FAKE_BACKEND_COMMENT_CALLS) {
      rec = &comment_calls[comment_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = "pipeline:describe";
      rec->pipeline = pipeline;
   }
   comment_call_count++;

   if (p == NULL || sink == NULL || p->stages == NULL || p->stage_count == 0 ||
       sink->stage == NULL || sink->stat == NULL || sink->assembly == NULL)
      return E_INVALIDARG;
   if (rec != NULL)
      rec->stage_count = p->stage_count;

   for (i = 0; i < p->stage_count; i++) {
      const struct d3d12_shader_comment_stage *stage = &p->stages[i];
      const struct d3d12_fake_backend_comment_stage *config;
      unsigned j;

      if (rec != NULL && i < D3D12_FAKE_BACKEND_COMMENT_STAGES) {
         snprintf(rec->stage_names[i], sizeof(rec->stage_names[i]), "%s",
                  stage->name != NULL ? stage->name : "(unnamed)");
         rec->stage_hashes[i] = stage->hash;
      }
      sink->stage(sink->context, stage->name, stage->hash);
      config = fake_comment_stage_for(stage->hash);
      if (config != NULL) {
         for (j = 0; j < config->stat_count; j++) {
            sink->stat(sink->context, config->stats[j].name,
                       config->stats[j].value);
            if (rec != NULL)
               rec->stat_count++;
         }
      }
      sink->assembly(sink->context, config != NULL ? config->assembly : NULL);
      if (rec != NULL)
         rec->assembly_count++;
   }
   return S_OK;
}

/* 真的后端表（d3d12_device_panvk.c 定义；单测本来就链接两份 dev 库）。着色器序列化
 * 两项转给它的同名两项：薄包装的原型在 d3d12_panvk_backend.h，本文件包含不了
 * （那个头引 panvk_d3d12.h 与 Vulkan 头，71 个目标的包含目录看不到）。 */
extern const struct d3d12_device_backend d3d12_device_backend_panvk;

static HRESULT
fake_shader_serialize(struct d3d12_device *dev, void *shader, struct blob *out)
{
   /* 真表这一项为空时回 E_FAIL（不调空指针），用例按失败的序列化核对。 */
   if (d3d12_device_backend_panvk.shader->shader_serialize == NULL)
      return E_FAIL;
   return d3d12_device_backend_panvk.shader->shader_serialize(dev, shader, out);
}

static HRESULT
fake_shader_deserialize(struct d3d12_device *dev, const void *data,
                        size_t size, void **out_shader)
{
   if (out_shader != NULL)
      *out_shader = NULL;
   if (d3d12_device_backend_panvk.shader->shader_deserialize == NULL)
      return E_FAIL;
   return d3d12_device_backend_panvk.shader->shader_deserialize(dev, data, size,
                                                        out_shader);
}

const struct d3d12_shader_backend d3d12_fake_shader_backend = {
   .shader_compile = fake_shader_compile,
   .shader_destroy = fake_shader_destroy,
   .gfx_shader_compile = fake_gfx_shader_compile,
   .gfx_shader_destroy = fake_gfx_shader_destroy,
   .pipeline_describe = fake_pipeline_describe,
   /* 前端库只经表调用的五项里的序列化两项（另三项在主表末尾）：转给真后端表
    * shader 子表的同名两项。 */
   .shader_serialize = fake_shader_serialize,
   .shader_deserialize = fake_shader_deserialize,
};

void
d3d12_fake_backend_fail_shader_compile(long hr)
{
   fail_shader_compile_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_shader_compile_hook(void (*hook)(void *arg), void *arg)
{
   shader_compile_hook = hook;
   shader_compile_hook_arg = arg;
}

void
d3d12_fake_backend_set_shader_compile_result(uint32_t workgroup_x,
                                             uint32_t workgroup_y,
                                             uint32_t workgroup_z,
                                             uint32_t shared_size)
{
   shader_workgroup[0] = workgroup_x;
   shader_workgroup[1] = workgroup_y;
   shader_workgroup[2] = workgroup_z;
   shader_shared_size = shared_size;
}

void
d3d12_fake_backend_fail_gfx_shader_compile(long hr)
{
   fail_gfx_shader_compile_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_gfx_shader_compile_result(uint32_t vertex_binary_size,
                                                 uint32_t fragment_binary_size,
                                                 uint32_t vertex_shared_size,
                                                 uint32_t fragment_shared_size,
                                                 bool vertex_writes_point_size)
{
   gfx_vertex_binary_size = vertex_binary_size;
   gfx_fragment_binary_size = fragment_binary_size;
   gfx_vertex_shared_size = vertex_shared_size;
   gfx_fragment_shared_size = fragment_shared_size;
   gfx_vertex_writes_point_size = vertex_writes_point_size;
}

void
d3d12_fake_backend_set_gfx_fragment_summary(bool writes_depth,
                                           bool writes_stencil,
                                           bool writes_coverage,
                                           bool sample_shading,
                                           bool early_fragment_tests)
{
   gfx_fragment_writes_depth = writes_depth;
   gfx_fragment_writes_stencil = writes_stencil;
   gfx_fragment_writes_coverage = writes_coverage;
   gfx_fragment_sample_shading = sample_shading;
   gfx_fragment_early_fragment_tests = early_fragment_tests;
}

void
d3d12_fake_backend_set_gfx_vertex_summary(bool writes_memory,
                                          bool software_variant,
                                          bool stores_and_atomics,
                                          bool fragment_writes_memory)
{
   gfx_vertex_writes_memory = writes_memory;
   gfx_vertex_software_variant = software_variant;
   gfx_vertex_stores_and_atomics = stores_and_atomics;
   gfx_fragment_writes_memory = fragment_writes_memory;
}

int
d3d12_fake_backend_shader_call_count(void)
{
   return shader_call_count;
}

const struct d3d12_fake_backend_shader_call *
d3d12_fake_backend_shader_call(int i)
{
   if (i < 0 || i >= shader_call_count || i >= D3D12_FAKE_BACKEND_SHADER_CALLS)
      return NULL;
   return &shader_calls[i];
}

int
d3d12_fake_backend_gfx_shader_call_count(void)
{
   return gfx_shader_call_count;
}

const struct d3d12_fake_backend_gfx_shader_call *
d3d12_fake_backend_gfx_shader_call(int i)
{
   if (i < 0 || i >= gfx_shader_call_count ||
       i >= D3D12_FAKE_BACKEND_GFX_SHADER_CALLS)
      return NULL;
   return &gfx_shader_calls[i];
}

void
d3d12_fake_backend_set_shader_comment(
   const struct d3d12_fake_backend_comment_stage *stages, unsigned count)
{
   unsigned i;

   comment_stage_config_count = 0;
   if (stages == NULL || count == 0)
      return;
   if (count > D3D12_FAKE_BACKEND_COMMENT_STAGES)
      count = D3D12_FAKE_BACKEND_COMMENT_STAGES;
   for (i = 0; i < count; i++)
      comment_stages[i] = stages[i];
   comment_stage_config_count = count;
}

int
d3d12_fake_backend_comment_call_count(void)
{
   return comment_call_count;
}

const struct d3d12_fake_backend_comment_call *
d3d12_fake_backend_comment_call(int i)
{
   if (i < 0 || i >= comment_call_count ||
       i >= D3D12_FAKE_BACKEND_COMMENT_CALLS)
      return NULL;
   return &comment_calls[i];
}

/* d3d12_fake_backend_reset 里清本族状态的两段，原样搬来、次序不变；核心的 reset
 * 在末尾调它。 */
void
d3d12_fake_shader_reset(void)
{
   shader_call_count = 0;
   gfx_shader_call_count = 0;
   comment_call_count = 0;
   comment_stage_config_count = 0;
   fail_shader_compile_hr = S_OK;
   shader_compile_hook = NULL;
   shader_compile_hook_arg = NULL;
   shader_workgroup[0] = D3D12_FAKE_BACKEND_WORKGROUP_X;
   shader_workgroup[1] = D3D12_FAKE_BACKEND_WORKGROUP_Y;
   shader_workgroup[2] = D3D12_FAKE_BACKEND_WORKGROUP_Z;
   shader_shared_size = D3D12_FAKE_BACKEND_SHARED_SIZE;
   fail_gfx_shader_compile_hr = S_OK;
   gfx_vertex_binary_size = D3D12_FAKE_BACKEND_GFX_VERTEX_BINARY_SIZE;
   gfx_fragment_binary_size = D3D12_FAKE_BACKEND_GFX_FRAGMENT_BINARY_SIZE;
   gfx_vertex_shared_size = D3D12_FAKE_BACKEND_GFX_VERTEX_SHARED_SIZE;
   gfx_fragment_shared_size = D3D12_FAKE_BACKEND_GFX_FRAGMENT_SHARED_SIZE;
   gfx_vertex_writes_point_size = false;
   gfx_fragment_writes_depth = false;
   gfx_fragment_writes_stencil = false;
   gfx_fragment_writes_coverage = false;
   gfx_fragment_sample_shading = false;
   gfx_fragment_early_fragment_tests = false;
   gfx_vertex_writes_memory = false;
   gfx_vertex_software_variant = false;
   gfx_vertex_stores_and_atomics = true;
   gfx_fragment_writes_memory = false;
}
