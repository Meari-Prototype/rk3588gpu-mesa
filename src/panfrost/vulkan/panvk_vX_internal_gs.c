/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-GTS-GEOM、VK-RAST-FILL、VK-GTS-MESH
 */

/* panvk_vX_device.c 里的内部几何着色器与网格准备内核的设备级缓存（W3-9 第二期）：
 * 直通几何着色器、多边形模式几何着色器与网格准备内核的建表、取用与拆表；编译经
 * panvk_per_arch(compile_internal_gs)（panvk_vX_shader.c），多边形模式的 sysval
 * 布局在 panvk_vX_shader_variants.c。建表与拆表由 panvk_vX_device.c 在建设备与销毁设备时调用
 * （原型在 panvk_device.h）。
 *
 * include 照抄 panvk_vX_device.c，去掉它 _WIN32 与 PAN_WDDM 的两块（搬来的代码都不用），
 * 所以本文件不写平台条件。 */

#include "drm-uapi/panthor_drm.h"

#include "vk_cmd_enqueue_entrypoints.h"
#include "vk_common_entrypoints.h"
#include "vk_drm_syncobj.h"

#include "panvk_acceleration_structure.h"
#include "panvk_buffer.h"
#include "panvk_cmd_alloc.h"
#include "panvk_cmd_buffer.h"
#include "panvk_device.h"
#include "panvk_cmd_draw.h"
#include "panvk_entrypoints.h"
#include "panvk_instance.h"
#include "panvk_macros.h"
#include "panvk_nir_mesh_setup.h"
#include "panvk_passthrough_gs.h"
#include "panvk_physical_device.h"
#include "panvk_polygon_mode_gs.h"
#include "panvk_precomp_cache.h"
#include "panvk_priv_bo.h"
#include "panvk_queue.h"
#include "panvk_shader.h"
#include "panvk_sparse.h"
#include "panvk_utrace.h"
#include "panvk_utrace_perfetto.h"
#include "panvk_video_queue.h"

#include "panvk_viewport_array.h"

#include "genxml/decode.h"
#include "genxml/gen_macros.h"

#include "kmod/pan_kmod.h"
#include "util/hash_table.h"
#include "util/log.h"
#include "util/os_file.h"
#include "util/os_misc.h"
#include "util/u_atomic.h"
#include "util/u_printf.h"
#include "nir_builder.h"
#include "vk_graphics_state.h"
#include "vk_pipeline.h"
#include "vk_shader.h"
#include "pan_props.h"
#include "pan_samples.h"
#include "poly/geometry.h"

/* rk3588gpu-win：直通几何着色器的设备级缓存。表与锁在建设备时建；销毁顺序与
 * 其它着色器相同（先释放命令缓冲用的显存池再销毁表里的着色器不行，所以调用方
 * 要在 panvk_device_cleanup_mempools 之前调这里）。 */
void
panvk_per_arch(device_destroy_passthrough_gs)(struct panvk_device *dev)
{
   if (dev->passthrough_gs.ht != NULL) {
      hash_table_foreach(dev->passthrough_gs.ht, ent)
         vk_shader_destroy(&dev->vk, ent->data, &dev->vk.alloc);

      _mesa_hash_table_destroy(dev->passthrough_gs.ht, NULL);
      dev->passthrough_gs.ht = NULL;
   }

   simple_mtx_destroy(&dev->passthrough_gs.lock);
}

VkResult
panvk_per_arch(device_init_passthrough_gs)(struct panvk_device *dev)
{
   /* 锁先建：表无法创建时错误路径会无条件销毁锁。 */
   simple_mtx_init(&dev->passthrough_gs.lock, mtx_plain);

   dev->passthrough_gs.ht = _mesa_hash_table_create(
      NULL, panvk_passthrough_gs_key_hash, panvk_passthrough_gs_key_equal);
   if (dev->passthrough_gs.ht == NULL)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   return VK_SUCCESS;
}

/* rk3588gpu-win：多边形模式几何着色器的设备级缓存，用法与直通几何着色器
 * 的同一套（表与锁在建设备时建，销毁顺序同上）。 */
void
panvk_per_arch(device_destroy_polygon_mode_gs)(struct panvk_device *dev)
{
   if (dev->polygon_mode_gs.ht != NULL) {
      hash_table_foreach(dev->polygon_mode_gs.ht, ent)
         vk_shader_destroy(&dev->vk, ent->data, &dev->vk.alloc);

      _mesa_hash_table_destroy(dev->polygon_mode_gs.ht, NULL);
      dev->polygon_mode_gs.ht = NULL;
   }

   simple_mtx_destroy(&dev->polygon_mode_gs.lock);
}

VkResult
panvk_per_arch(device_init_polygon_mode_gs)(struct panvk_device *dev)
{
   simple_mtx_init(&dev->polygon_mode_gs.lock, mtx_plain);

   dev->polygon_mode_gs.ht = _mesa_hash_table_create(
      NULL, panvk_polygon_mode_gs_key_hash, panvk_polygon_mode_gs_key_equal);
   if (dev->polygon_mode_gs.ht == NULL)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   return VK_SUCCESS;
}

/* rk3588gpu-win：网格准备内核的缓存（生成见 panvk_nir_mesh_setup.h）。没有要分配的东西，
 * 锁与两个字段在这里初始化，内核第一次用到时才生成并编译。销毁时机与其它内部着色
 * 器的缓存相同：在清显存池之前（二进制在 exec 池里）。 */
void
panvk_per_arch(device_destroy_mesh_setup)(struct panvk_device *dev)
{
   if (dev->mesh_setup.setup != NULL) {
      vk_shader_destroy(&dev->vk, &dev->mesh_setup.setup->vk, &dev->vk.alloc);
      dev->mesh_setup.setup = NULL;
   }

   simple_mtx_destroy(&dev->mesh_setup.lock);
}

void
panvk_per_arch(device_init_mesh_setup)(struct panvk_device *dev)
{
   simple_mtx_init(&dev->mesh_setup.lock, mtx_plain);
   dev->mesh_setup.setup = NULL;
   dev->mesh_setup.result = VK_SUCCESS;
}

VkResult
panvk_per_arch(get_passthrough_gs)(
   struct panvk_device *dev, const struct panvk_passthrough_gs_key *key,
   struct panvk_shader **shader_out)
{
   struct hash_entry *ent;
   VkResult result;

   simple_mtx_lock(&dev->passthrough_gs.lock);

   ent = _mesa_hash_table_search(dev->passthrough_gs.ht, key);
   if (ent != NULL) {
      *shader_out = ent->data;
      simple_mtx_unlock(&dev->passthrough_gs.lock);
      return VK_SUCCESS;
   }

   /* 第一次遇到：生成 NIR，走与应用几何着色器相同的编译路径
    * （panvk_vX_shader_variants.c 的 GEOMETRY 分支：描述符降低、poly 拆四段、各段编译）。
    * 直通几何着色器不碰描述符，所以鲁棒性全关、没有集合布局。 */
   const struct vk_pipeline_robustness_state rs = {
      .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT,
      .storage_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .uniform_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .vertex_inputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
   };
   const struct nir_shader_compiler_options *nir_options =
      dev->vk.shader_ops->get_nir_options(dev->vk.physical,
                                         MESA_SHADER_GEOMETRY, &rs);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, nir_options, PANVK_PASSTHROUGH_GS_NAME);
   panvk_nir_passthrough_gs(&b, key);

   /* vk_shader 的编译入口默认调用方已经预处理过 NIR（管道建立时由
    * vk_shader_to_nir 做），这里自己补一次。 */
   dev->vk.shader_ops->preprocess_nir(dev->vk.physical, b.shader, &rs);

   /* 直通几何着色器不读视图号；给一个空的渲染通道状态，避免降视图号的那条
    * 解引用 state->rp。 */
   const struct vk_render_pass_state rp = {0};
   const struct vk_graphics_pipeline_state state = {.rp = &rp};
   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_GEOMETRY,
      .nir = b.shader,
      .robustness = &rs,
   };
   struct vk_shader *shader = NULL;

   result = panvk_per_arch(compile_internal_gs)(
      dev, &info, &state, PANVK_INTERNAL_GS_PASSTHROUGH, key, &shader);
   if (result != VK_SUCCESS) {
      simple_mtx_unlock(&dev->passthrough_gs.lock);
      return result;
   }

   struct panvk_shader *gs = container_of(shader, struct panvk_shader, vk);

   /* 绑的时候按这个标志把内部生成的与应用的几何着色器分开：内部的不算应用
    * 几何着色器，几何统计不累加（照 hk 的 api_gs）。 */
   gs->is_passthrough = true;

   /* 键是栈上的，拷一份放进表里；表按自己的 ralloc 上下文释放它。重心坐标两项
    * 不为缺省时键带尾部，拷的字节数按 total_size 算（见 panvk_passthrough_gs.h）。 */
   void *key_copy = ralloc_memdup(
      dev->passthrough_gs.ht, key, panvk_passthrough_gs_key_total_size(key));

   if (key_copy == NULL ||
       _mesa_hash_table_insert(dev->passthrough_gs.ht, key_copy, gs) == NULL) {
      vk_shader_destroy(&dev->vk, shader, &dev->vk.alloc);
      simple_mtx_unlock(&dev->passthrough_gs.lock);
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   *shader_out = gs;
   simple_mtx_unlock(&dev->passthrough_gs.lock);
   return VK_SUCCESS;
}

/* rk3588gpu-win：按 key 取多边形模式几何着色器，第一次遇到时编译并放进
 * 设备级缓存。流程与 get_passthrough_gs 相同，差别四处：生成函数换成
 * panvk_nir_polygon_mode_gs（它读图形 sysval，偏移由这里的 layout 传入）；
 * 编译入参的种类是 PANVK_INTERNAL_GS_POLYGON_MODE（编译入口按它选拆段选项）；
 * 标志多一个 is_polygon_mode（选路与朝向开关按它认）；键随流输出信息变长，按
 * panvk_polygon_mode_gs_key_alloc_size 拷。 */
VkResult
panvk_per_arch(get_polygon_mode_gs)(
   struct panvk_device *dev, const struct panvk_polygon_mode_gs_key *key,
   struct panvk_shader **shader_out)
{
   struct hash_entry *ent;
   VkResult result;

   simple_mtx_lock(&dev->polygon_mode_gs.lock);

   ent = _mesa_hash_table_search(dev->polygon_mode_gs.ht, key);
   if (ent != NULL) {
      *shader_out = ent->data;
      simple_mtx_unlock(&dev->polygon_mode_gs.lock);
      return VK_SUCCESS;
   }

   const struct vk_pipeline_robustness_state rs = {
      .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT,
      .storage_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .uniform_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .vertex_inputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
   };
   const struct nir_shader_compiler_options *nir_options =
      dev->vk.shader_ops->get_nir_options(dev->vk.physical,
                                         MESA_SHADER_GEOMETRY, &rs);

   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, nir_options, PANVK_POLYGON_MODE_GS_NAME);

   struct panvk_polygon_mode_gs_layout layout;

   panvk_per_arch(polygon_mode_gs_layout)(&layout);

   panvk_nir_polygon_mode_gs(&b, key, &layout);

   /* vk_shader 的编译入口默认调用方已经预处理过 NIR（管道建立时由
    * vk_shader_to_nir 做），这里自己补一次。 */
   dev->vk.shader_ops->preprocess_nir(dev->vk.physical, b.shader, &rs);

   /* 不读视图号；给一个空的渲染通道状态，避免降视图号的那条解引用 state->rp。 */
   const struct vk_render_pass_state rp = {0};
   const struct vk_graphics_pipeline_state state = {.rp = &rp};
   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_GEOMETRY,
      .nir = b.shader,
      .robustness = &rs,
   };
   struct vk_shader *shader = NULL;

   result = panvk_per_arch(compile_internal_gs)(
      dev, &info, &state, PANVK_INTERNAL_GS_POLYGON_MODE, NULL, &shader);
   if (result != VK_SUCCESS) {
      simple_mtx_unlock(&dev->polygon_mode_gs.lock);
      return result;
   }

   struct panvk_shader *gs = container_of(shader, struct panvk_shader, vk);

   /* 内部生成的几何着色器不算应用几何着色器（几何统计不累加，照 hk 的
    * api_gs）；is_polygon_mode 让选路与朝向开关认出它。 */
   gs->is_passthrough = true;
   gs->is_polygon_mode = true;

   /* 键是栈上的，拷一份放进表里；表按自己的 ralloc 上下文释放它。 */
   void *key_copy = ralloc_memdup(
      dev->polygon_mode_gs.ht, key,
      panvk_polygon_mode_gs_key_alloc_size(key->xfb_info.output_count));

   if (key_copy == NULL ||
       _mesa_hash_table_insert(dev->polygon_mode_gs.ht, key_copy, gs) == NULL) {
      vk_shader_destroy(&dev->vk, shader, &dev->vk.alloc);
      simple_mtx_unlock(&dev->polygon_mode_gs.lock);
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   *shader_out = gs;
   simple_mtx_unlock(&dev->polygon_mode_gs.lock);
   return VK_SUCCESS;
}

/* rk3588gpu-win：准备内核的 sysval 回调。内核只读 heap 描述符单元的地址，取值与网格的
 * 主段、光栅段同一处（panvk_vX_shader_variants.c 的 panvk_mesh_load_sysval）：图形 sysval 的
 * mesh.heap_cell，编完之后着色器只读这一个推常量字。 */
static nir_def *
panvk_mesh_setup_sysval(nir_builder *b, enum panvk_mesh_sysval sysval,
                        unsigned bit_size, UNUSED void *data)
{
   assert(sysval == PANVK_MESH_SYSVAL_HEAP_CELL);

   return load_sysval(b, graphics, bit_size, mesh.heap_cell);
}

VkResult
panvk_per_arch(get_mesh_setup_shader)(struct panvk_device *dev,
                                      struct panvk_shader **shader_out)
{
   VkResult result;

   simple_mtx_lock(&dev->mesh_setup.lock);

   /* 编过一次就复用。失败的结果也留着：编译失败不随绘制变，每次绘制重编只会重复
    * 耗时与日志。第一次失败写一行原因（设备指针与返回值），之后直接返回同一个结果；
    * 每次绘制由调用方丢弃并写自己的原因。 */
   if (dev->mesh_setup.setup != NULL) {
      *shader_out = dev->mesh_setup.setup;
      simple_mtx_unlock(&dev->mesh_setup.lock);
      return VK_SUCCESS;
   }

   if (dev->mesh_setup.result != VK_SUCCESS) {
      result = dev->mesh_setup.result;
      simple_mtx_unlock(&dev->mesh_setup.lock);
      return result;
   }

   /* 准备内核不碰描述符与图形状态，鲁棒性全关、没有集合布局，照内部直通几何着色器
    * （get_passthrough_gs）。 */
   const struct vk_pipeline_robustness_state rs = {
      .images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT,
      .storage_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .uniform_buffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      .vertex_inputs = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
   };
   const struct nir_shader_compiler_options *nir_options =
      dev->vk.shader_ops->get_nir_options(dev->vk.physical, MESA_SHADER_COMPUTE,
                                         &rs);
   const struct panvk_mesh_sysval_loader loader = {
      .load = panvk_mesh_setup_sysval,
   };
   nir_shader *nir = panvk_nir_build_mesh_setup(nir_options, &loader);

   if (nir == NULL) {
      dev->mesh_setup.result = VK_ERROR_OUT_OF_HOST_MEMORY;
      simple_mtx_unlock(&dev->mesh_setup.lock);
      mesa_loge("panvk: mesh setup kernel: device %p: building the NIR ran out "
                "of host memory; mesh draws are discarded",
                (void *)dev);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   /* vk_shader 的编译入口默认调用方已经预处理过 NIR（管道建立时由
    * vk_shader_to_nir 做），这里自己补一次。 */
   dev->vk.shader_ops->preprocess_nir(dev->vk.physical, nir, &rs);

   struct vk_shader_compile_info info = {
      .stage = MESA_SHADER_COMPUTE,
      .nir = nir,
      .robustness = &rs,
   };
   struct vk_shader *shader = NULL;

   /* 没有图形管线的编译：state 为 NULL（内核不读图形状态），已启用的特性取设备的那
    * 一份。编译入口会接管并释放 NIR。 */
   result = dev->vk.shader_ops->compile(&dev->vk, 1, &info, NULL,
                                       &dev->vk.enabled_features,
                                       &dev->vk.alloc, &shader);
   if (result != VK_SUCCESS) {
      dev->mesh_setup.result = result;
      simple_mtx_unlock(&dev->mesh_setup.lock);
      mesa_loge("panvk: mesh setup kernel: device %p: compiling the compute "
                "variant failed with %" PRIi32 "; mesh draws are discarded",
                (void *)dev, (int32_t)result);
      return result;
   }

   dev->mesh_setup.setup = container_of(shader, struct panvk_shader, vk);
   *shader_out = dev->mesh_setup.setup;
   simple_mtx_unlock(&dev->mesh_setup.lock);
   return VK_SUCCESS;
}
