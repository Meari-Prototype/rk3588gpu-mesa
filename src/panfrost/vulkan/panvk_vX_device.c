/*
 * Copyright © 2021 Collabora Ltd.
 * Copyright © 2024 Arm Ltd.
 *
 * Derived from tu_image.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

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

#ifdef _WIN32
#include "panvk_video_cmd.h"
#endif
#include "panvk_viewport_array.h"

#include "genxml/decode.h"
#include "genxml/gen_macros.h"

#include "kmod/pan_kmod.h"
#ifdef PAN_WDDM
/* rk3588gpu-win：逻辑设备直建绑物理设备的适配器 LUID（见下面 PAN_WDDM 分支） */
#include "kmod/pan_wddm_kmod.h"
#endif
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

static void *
panvk_kmod_zalloc(const struct pan_kmod_allocator *allocator, size_t size,
                  bool transient)
{
   const VkAllocationCallbacks *vkalloc = allocator->priv;

   void *obj = vk_zalloc(vkalloc, size, 8,
                         transient ? VK_SYSTEM_ALLOCATION_SCOPE_COMMAND
                                   : VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);

   /* We force errno to -ENOMEM on host allocation failures so we can properly
    * report it back as VK_ERROR_OUT_OF_HOST_MEMORY. */
   if (!obj)
      errno = -ENOMEM;

   return obj;
}

static void
panvk_kmod_free(const struct pan_kmod_allocator *allocator, void *data)
{
   const VkAllocationCallbacks *vkalloc = allocator->priv;

   return vk_free(vkalloc, data);
}

static void
panvk_device_init_mempools(struct panvk_device *dev)
{
   struct panvk_pool_properties rw_pool_props = {
      .create_flags =
         panvk_device_adjust_internal_bo_flags(dev, PAN_KMOD_BO_FLAG_WB_MMAP),
      .slab_size = 16 * 1024,
      .label = "Device RW cached memory pool",
      .owns_bos = false,
      .needs_locking = true,
      .prealloc = false,
   };

   panvk_pool_init(&dev->mempools.rw, dev, NULL, NULL, &rw_pool_props);

   struct panvk_pool_properties rw_nc_pool_props = {
      .create_flags =
         panvk_device_adjust_internal_bo_flags(dev, PAN_KMOD_BO_FLAG_GPU_UNCACHED),
      .slab_size = 16 * 1024,
      .label = "Device RW uncached memory pool",
      .owns_bos = false,
      .needs_locking = true,
      .prealloc = false,
   };

   panvk_pool_init(&dev->mempools.rw_nc, dev, NULL, NULL, &rw_nc_pool_props);

   struct panvk_pool_properties exec_pool_props = {
      .create_flags = panvk_device_adjust_internal_bo_flags(
         dev, PAN_KMOD_BO_FLAG_EXECUTABLE | PAN_KMOD_BO_FLAG_WB_MMAP),
      .slab_size = 16 * 1024,
      .label = "Device executable memory pool (shaders)",
      .owns_bos = false,
      .needs_locking = true,
      .prealloc = false,
   };

   panvk_pool_init(&dev->mempools.exec, dev, NULL, NULL, &exec_pool_props);
}

static void
panvk_device_cleanup_mempools(struct panvk_device *dev)
{
   panvk_pool_cleanup(&dev->mempools.rw);
   panvk_pool_cleanup(&dev->mempools.rw_nc);
   panvk_pool_cleanup(&dev->mempools.exec);
}

/* rk3588gpu-win：设备级 poly heap 已删。每条 GPU 队列各持一块
 * （csf/panvk_vX_gpu_queue.c 的 init_queue_poly_heap，建队列时分配），多条队列
 * 并发画几何、细分或多边形模式时互不覆盖；原因写进
 * rk3588gpu-win/docs/vulkan/gs-tess-so/geometry/design.md 的"设计选择"。 */

/* rk3588gpu-win：直通几何着色器的设备级缓存。表与锁在建设备时建；销毁顺序与
 * 其它着色器相同（先释放命令缓冲用的显存池再销毁表里的着色器不行，所以调用方
 * 要在 panvk_device_cleanup_mempools 之前调这里）。 */
static void
panvk_device_destroy_passthrough_gs(struct panvk_device *dev)
{
   if (dev->passthrough_gs.ht != NULL) {
      hash_table_foreach(dev->passthrough_gs.ht, ent)
         vk_shader_destroy(&dev->vk, ent->data, &dev->vk.alloc);

      _mesa_hash_table_destroy(dev->passthrough_gs.ht, NULL);
      dev->passthrough_gs.ht = NULL;
   }

   simple_mtx_destroy(&dev->passthrough_gs.lock);
}

static VkResult
panvk_device_init_passthrough_gs(struct panvk_device *dev)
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
static void
panvk_device_destroy_polygon_mode_gs(struct panvk_device *dev)
{
   if (dev->polygon_mode_gs.ht != NULL) {
      hash_table_foreach(dev->polygon_mode_gs.ht, ent)
         vk_shader_destroy(&dev->vk, ent->data, &dev->vk.alloc);

      _mesa_hash_table_destroy(dev->polygon_mode_gs.ht, NULL);
      dev->polygon_mode_gs.ht = NULL;
   }

   simple_mtx_destroy(&dev->polygon_mode_gs.lock);
}

static VkResult
panvk_device_init_polygon_mode_gs(struct panvk_device *dev)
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
static void
panvk_device_destroy_mesh_setup(struct panvk_device *dev)
{
   if (dev->mesh_setup.setup != NULL) {
      vk_shader_destroy(&dev->vk, &dev->mesh_setup.setup->vk, &dev->vk.alloc);
      dev->mesh_setup.setup = NULL;
   }

   simple_mtx_destroy(&dev->mesh_setup.lock);
}

static void
panvk_device_init_mesh_setup(struct panvk_device *dev)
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
    * （panvk_compile_shader 的 GEOMETRY 分支：描述符降低、poly 拆四段、各段编译）。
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

/* 多边形模式的换法读的图形 sysval 偏移，说明见 panvk_device.h。 */
void
panvk_per_arch(polygon_mode_gs_layout)(
   struct panvk_polygon_mode_gs_layout *layout)
{
#if PAN_ARCH >= 10
   /* 生成器读的图形 sysval 偏移：与绘制准备写的是同一处（结构体的 offsetof）。
    * v6/v7 没有这些字段也没有多边形模式选路（能力不报），layout 给全 0 让代码
    * 编得过，走不到这里。 */
   *layout = (struct panvk_polygon_mode_gs_layout){
      .sysval_base = SYSVALS_PUSH_CONST_BASE,
      .cull_mode_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                             polygon_mode.cull_mode),
      .front_ccw_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                             polygon_mode.front_ccw),
      .viewport_addr_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                                 viewport_array.addr),
      .viewport_count_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                                  viewport_array.count),
      .viewport_scale_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                                  viewport.scale.x),
      .viewport_offset_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                                   viewport.offset.x),
      .viewport_entry_stride = PANVK_VIEWPORT_ARRAY_ENTRY_SIZE,
      .depth_bias_offset = (uint32_t)offsetof(struct panvk_graphics_sysvals,
                                              polygon_mode_depth_bias.constant),
      .depth_ndc_min_offset = (uint32_t)offsetof(
         struct panvk_graphics_sysvals, polygon_mode_depth_bias.ndc_min),
      .swapped_flags_offset = (uint32_t)offsetof(
         struct panvk_graphics_sysvals, polygon_mode_restart.swapped_flags),
   };

   /* 生成器按 struct panvk_polygon_mode_depth_bias 的次序、每字 4 字节读这四个
    * 字，sysval 里的四个字段要排成同一次序。 */
   static_assert(offsetof(struct panvk_graphics_sysvals,
                          polygon_mode_depth_bias.slope) ==
                    offsetof(struct panvk_graphics_sysvals,
                             polygon_mode_depth_bias.constant) +
                       offsetof(struct panvk_polygon_mode_depth_bias, slope),
                 "depth bias sysval: slope");
   static_assert(offsetof(struct panvk_graphics_sysvals,
                          polygon_mode_depth_bias.clamp) ==
                    offsetof(struct panvk_graphics_sysvals,
                             polygon_mode_depth_bias.constant) +
                       offsetof(struct panvk_polygon_mode_depth_bias, clamp),
                 "depth bias sysval: clamp");
   static_assert(offsetof(struct panvk_graphics_sysvals,
                          polygon_mode_depth_bias.float_r) ==
                    offsetof(struct panvk_graphics_sysvals,
                             polygon_mode_depth_bias.constant) +
                       offsetof(struct panvk_polygon_mode_depth_bias, float_r),
                 "depth bias sysval: float_r");
#else
   *layout = (struct panvk_polygon_mode_gs_layout){0};
#endif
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
 * 主段、光栅段同一处（panvk_vX_shader.c 的 panvk_mesh_load_sysval）：图形 sysval 的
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

static VkResult
panvk_meta_cmd_bind_map_buffer(struct vk_command_buffer *cmd,
                               struct vk_meta_device *meta, VkBuffer buf,
                               void **map_out)
{
   VK_FROM_HANDLE(panvk_buffer, buffer, buf);
   struct panvk_cmd_buffer *cmdbuf =
      container_of(cmd, struct panvk_cmd_buffer, vk);
   struct pan_ptr mem =
      panvk_cmd_alloc_dev_mem(cmdbuf, desc, buffer->vk.size, 64);

   if (!mem.gpu)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   assert(buffer->vk.device_address == 0);
   buffer->vk.device_address = mem.gpu;
   *map_out = mem.cpu;
   return VK_SUCCESS;
}

static VkResult
panvk_meta_init(struct panvk_device *device)
{
   const struct vk_physical_device *pdev = device->vk.physical;

   VkResult result = vk_meta_device_init(&device->vk, &device->meta);
   if (result != VK_SUCCESS)
      return result;

   device->meta.use_stencil_export = true;
   device->meta.use_rect_list_pipeline = true;
   device->meta.max_bind_map_buffer_size_B = 64 * 1024;
   device->meta.cmd_bind_map_buffer = panvk_meta_cmd_bind_map_buffer;

   /* Assume a maximum of 1024 bytes per worgroup and choose the workgroup size
    * accordingly. */
   for (uint32_t i = 0;
        i < ARRAY_SIZE(device->meta.buffer_access.optimal_wg_size); i++) {
      device->meta.buffer_access.optimal_wg_size[i] =
         MIN2(1024 >> i, pdev->properties.maxComputeWorkGroupSize[0]);
   }

   return VK_SUCCESS;
}

static void
panvk_meta_cleanup(struct panvk_device *device)
{
   vk_meta_device_finish(&device->vk, &device->meta);
}

static VkResult
panvk_precomp_init(struct panvk_device *device)
{
   device->precomp_cache = panvk_per_arch(precomp_cache_init)(device);

   if (device->precomp_cache == NULL)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   return VK_SUCCESS;
}

static void
panvk_precomp_cleanup(struct panvk_device *device)
{
   panvk_per_arch(precomp_cache_cleanup)(device->precomp_cache);
}

/* Always reserve the lower 32MB. */
#define PANVK_VA_RESERVE_BOTTOM 0x2000000ull

static enum pan_kmod_group_allow_priority_flags
global_priority_to_group_allow_priority_flag(
   VkQueueGlobalPriorityKHR priority)
{
   switch (priority) {
   case VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR:
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW;
   case VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR:
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;
   case VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR:
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_HIGH;
   case VK_QUEUE_GLOBAL_PRIORITY_REALTIME_KHR:
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME;
   default:
      UNREACHABLE("Invalid global priority");
   }
}

/* 非 MEDIUM 优先级的拒绝：写一行原因（同一个种类只在第一次写全文，此后只计数），
 * 再回 VK_ERROR_NOT_PERMITTED_KHR。行里写对象（物理设备、应用给的族号、换算出的
 * 种类）、字段 globalPriority、应用给的取值、create info 的 flags 与原因。
 * 返回值与判定由调用方给。 */
static VkResult
refuse_global_priority(const struct panvk_physical_device *phys_dev,
                       enum panvk_queue_family kind,
                       const VkDeviceQueueCreateInfo *create_info,
                       VkQueueGlobalPriorityKHR priority, const char *reason)
{
   static uint32_t refusals[PANVK_QUEUE_FAMILY_COUNT];
   const char *kind_name;

   switch (kind) {
   case PANVK_QUEUE_FAMILY_GPU:
      kind_name = "GPU";
      break;
   case PANVK_QUEUE_FAMILY_BIND:
      kind_name = "BIND";
      break;
   case PANVK_QUEUE_FAMILY_VIDEO_DECODE:
      kind_name = "VIDEO_DECODE";
      break;
   case PANVK_QUEUE_FAMILY_VIDEO_ENCODE:
      kind_name = "VIDEO_ENCODE";
      break;
   default:
      kind_name = "(unknown)";
      break;
   }

   if (p_atomic_inc_return(&refusals[kind]) == 1) {
      mesa_logw("panvk: vkCreateDevice: refused queue family (object=physical "
                "device 0x%p, queueFamilyIndex=%u, kind=%s, "
                "field=globalPriority, value=0x%x, flags=0x%x, reason=%s); "
                "later refusals of this kind are counted",
                (void *)phys_dev, create_info->queueFamilyIndex, kind_name,
                (unsigned)priority, (unsigned)create_info->flags, reason);
   }

   return VK_ERROR_NOT_PERMITTED_KHR;
}

static VkResult
check_global_priority(const struct panvk_physical_device *phys_dev,
                      enum panvk_queue_family kind,
                      const VkDeviceQueueCreateInfo *create_info)
{
   const unsigned arch = pan_arch(phys_dev->kmod.dev->props.gpu_id);
   const VkDeviceQueueGlobalPriorityCreateInfoKHR *priority_info =
      vk_find_struct_const(create_info->pNext,
                           DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR);
   const VkQueueGlobalPriorityKHR priority =
      priority_info ? priority_info->globalPriority
                    : VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR;

   switch (kind) {
   case PANVK_QUEUE_FAMILY_GPU: {
      enum pan_kmod_group_allow_priority_flags requested_prio =
         global_priority_to_group_allow_priority_flag(priority);
      enum pan_kmod_group_allow_priority_flags allowed_prio_mask =
         phys_dev->kmod.dev->props.allowed_group_priorities_mask;

      /* Non-medium priority context is not hooked-up in the JM backend, even
       * though the panfrost kmod advertize it. Manually filter non-medium
       * priority for now.
       */
      if (arch < 10)
         allowed_prio_mask &= PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;

      if (requested_prio & allowed_prio_mask)
         return VK_SUCCESS;

      if (arch < 10)
         return refuse_global_priority(phys_dev, kind, create_info, priority,
                                       "only MEDIUM is allowed below gen 10");

      return refuse_global_priority(
         phys_dev, kind, create_info, priority,
         "the requested priority is not in the allowed group priority mask");
   }

   case PANVK_QUEUE_FAMILY_BIND: {
      if (priority == VK_QUEUE_GLOBAL_PRIORITY_MEDIUM)
         return VK_SUCCESS;

      return refuse_global_priority(phys_dev, kind, create_info, priority,
                                    "the BIND family only allows MEDIUM");
   }

   /* 视频解码队列只报 MEDIUM（panvk_fill_global_priority 同一口径）：影子上下文不经
    * 应用的全局优先级，作业在内部的队列上串行执行。视频编码队列同一条口径。 */
   case PANVK_QUEUE_FAMILY_VIDEO_DECODE:
   case PANVK_QUEUE_FAMILY_VIDEO_ENCODE: {
      if (priority == VK_QUEUE_GLOBAL_PRIORITY_MEDIUM)
         return VK_SUCCESS;

      return refuse_global_priority(
         phys_dev, kind, create_info, priority,
         "video queues only allow MEDIUM; the shadow context is serialized on "
         "internal queues and does not use the application priority");
   }

   case PANVK_QUEUE_FAMILY_COUNT:
      /* 族号在调用之前已经换过种类，换不出来时不走到这里 */
      UNREACHABLE("queue family index was checked before this call");
   }

   /* 不可达：调用方已拒绝换不出种类的族号并写出原因。gcc 不把对枚举的 switch
    * 视为穷尽，此处仍须有返回值；取本函数唯一的失败结果 VK_ERROR_NOT_PERMITTED_KHR，
    * 调用方对它的处理与优先级被拒相同（创建设备失败）。 */
   return VK_ERROR_NOT_PERMITTED_KHR;
}

static VkResult
panvk_queue_check_status(struct vk_queue *queue)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(queue->base.device->physical);

   switch (panvk_queue_family_kind(phys_dev, queue->queue_family_index)) {
   case PANVK_QUEUE_FAMILY_GPU:
      return panvk_per_arch(gpu_queue_check_status)(queue);
   case PANVK_QUEUE_FAMILY_BIND:
      return panvk_per_arch(bind_queue_check_status)(queue);
   /* 编码队列与解码队列是同一个对象：两条组栅栏 P、X 的饱和值与 kmod 设备的移除
    * 按队列自己的栅栏判。 */
   case PANVK_QUEUE_FAMILY_VIDEO_DECODE:
   case PANVK_QUEUE_FAMILY_VIDEO_ENCODE:
#ifdef _WIN32
      return panvk_video_queue_check_status(queue);
#else
      return VK_SUCCESS;
#endif
   default:
      UNREACHABLE("Unknown queue family kind");
   }
}

static VkResult
panvk_device_check_status(struct vk_device *vk_dev)
{
   struct panvk_device *dev = to_panvk_device(vk_dev);
   VkResult result = vk_check_printf_status(&dev->vk, &dev->printf.ctx);

   /* 内核与 GPU 一侧的状态只在"这一次可能已经变坏"时才查：CPU 等待返回过非成功
    * （超时、设备丢失；panvk_wddm_sync_glue.c 的等待回调在那里记一笔），或者已经
    * 有错误标记（上面的 printf 缓冲读出故障，运行时在进入本钩子之前判过设备丢失）。
    * 等待成功之后每帧都读 3 条子队列的上下文、每队列各一次组状态 Escape，是实测
    * 帧开销的来源（每帧 12 次同步 Escape + 8 次状态 Escape，见
    * docs/vulkan/wsi/hw-present/board-checks.psd1 的 sw.cpu 判据），而等待成功说明
    * 不了任何新事实：GPU 侧的真故障会先让等待失败或 printf 缓冲出错。
    *
    * 失败路径仍然查：TDR 之后 vkWaitForFences 必须报设备丢失（vk_wddm_sync_fence_test
    * 的用例），所以内核查询保留，只是收紧入口。计数只增不减：等待失败的次数比
    * "查过的次数"新才查，查完一次写成已查过；多线程同时记与查时最多多查一次。
    *
    * 只对 WDDM 档收紧：DRM 一侧的组状态 ioctl 便宜且那条路径没有本文件的等待记账
    * （panvk_wddm_sync_glue.c 只在 PAN_WDDM 档登记），保持原行为。 */
#ifdef PAN_WDDM
   const uint32_t wait_failures =
      p_atomic_read(&dev->status_check.wait_failures);
   const bool query_kernel =
      wait_failures != dev->status_check.checked_wait_failures ||
      result != VK_SUCCESS;

   if (!query_kernel)
      return result;
#endif

   for (uint32_t qfi = 0; qfi < PANVK_QUEUE_FAMILY_COUNT; qfi++) {
      struct panvk_device_queue_family *qf = &dev->queue_families[qfi];

      for (uint32_t q = 0; q < qf->queue_count; q++) {
         struct vk_queue *queue = qf->queues[q];

         if (panvk_queue_check_status(queue) != VK_SUCCESS)
            result = VK_ERROR_DEVICE_LOST;
      }
   }

   if (pan_kmod_vm_query_state(dev->kmod.vm) != PAN_KMOD_VM_USABLE) {
      vk_device_set_lost(&dev->vk, "vm state: not usable");
      result = VK_ERROR_DEVICE_LOST;
   }

#ifdef PAN_WDDM
   dev->status_check.checked_wait_failures = wait_failures;
#endif

   return result;
}

static VkResult
panvk_device_get_timestamp(struct vk_device *vk_dev, uint64_t *timestamp)
{
   struct panvk_physical_device *pdev =
      to_panvk_physical_device(vk_dev->physical);

   *timestamp = pan_kmod_query_timestamp(pdev->kmod.dev);

   return VK_SUCCESS;
}

static VkResult
panvk_queue_create(struct panvk_device *dev,
                   const VkDeviceQueueCreateInfo *create_info,
                   uint32_t queue_idx,
                   struct vk_queue **out_queue)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);

   switch (panvk_queue_family_kind(phys_dev, create_info->queueFamilyIndex)) {
   case PANVK_QUEUE_FAMILY_GPU:
      return panvk_per_arch(create_gpu_queue)(
         dev, create_info, queue_idx, out_queue);
   case PANVK_QUEUE_FAMILY_BIND:
      return panvk_per_arch(create_bind_queue)(
         dev, create_info, queue_idx, out_queue);
   case PANVK_QUEUE_FAMILY_VIDEO_DECODE:
#ifdef _WIN32
      /* 视频解码队列：上下文组、两条组栅栏与工作线程都在建队列时建出（视频代码只
       * 在 Windows 档编，非 Windows 档这一族不报）。 */
      return panvk_video_queue_create(dev, create_info, queue_idx, out_queue);
#else
      return panvk_error(dev, VK_ERROR_INITIALIZATION_FAILED);
#endif
   case PANVK_QUEUE_FAMILY_VIDEO_ENCODE:
#ifdef _WIN32
      /* 视频编码队列：与解码队列是同一个对象（panvk_video_queue.c 按建队列时应用的
       * 族号换算出的种类选角色表，编码的主上下文与影子上下文都在 VEPU580 的节点
       * 上）。没有 VEPU580 的节点时编码族不报，应用拿不到这个族号；仍走到这里时
       * 建上下文的第 1 步就拒绝并写一行原因。 */
      return panvk_video_queue_create(dev, create_info, queue_idx, out_queue);
#else
      /* 视频代码只在 Windows 档编，非 Windows 档这一族不报。 */
      return panvk_error(dev, VK_ERROR_INITIALIZATION_FAILED);
#endif
   default:
      return panvk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,
                          "queue family index %u is out of the %u families the "
                          "device reports",
                          create_info->queueFamilyIndex,
                          phys_dev->queue_families.count);
   }
}

static void
panvk_queue_destroy(struct vk_queue *queue)
{
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(queue->base.device->physical);

   switch (panvk_queue_family_kind(phys_dev, queue->queue_family_index)) {
   case PANVK_QUEUE_FAMILY_GPU:
      panvk_per_arch(destroy_gpu_queue)(queue);
      break;
   case PANVK_QUEUE_FAMILY_BIND:
      panvk_per_arch(destroy_bind_queue)(queue);
      break;
   case PANVK_QUEUE_FAMILY_VIDEO_DECODE:
#ifdef _WIN32
      panvk_video_queue_destroy(queue);
      break;
#else
      UNREACHABLE("Video queues are not built on this target");
#endif
   case PANVK_QUEUE_FAMILY_VIDEO_ENCODE:
#ifdef _WIN32
      /* 编码队列与解码队列是同一个对象：拆的次序（停止接收、等工作线程、组栅栏、
       * 上下文逆序）按队列自己的角色表走。 */
      panvk_video_queue_destroy(queue);
      break;
#else
      UNREACHABLE("Video queues are not built on this target");
#endif
   default:
      UNREACHABLE("Unknown queue family kind");
   }
}

VkResult
panvk_per_arch(create_device)(struct panvk_physical_device *physical_device,
                              const VkDeviceCreateInfo *pCreateInfo,
                              const VkAllocationCallbacks *pAllocator,
                              VkDevice *pDevice)
{
   struct panvk_instance *instance =
      to_panvk_instance(physical_device->vk.instance);
   VkResult result;
   struct panvk_device *device;

   device = vk_zalloc2(&instance->vk.alloc, pAllocator, sizeof(*device), 8,
                       VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!device)
      return panvk_error(physical_device, VK_ERROR_OUT_OF_HOST_MEMORY);

   struct vk_device_dispatch_table dispatch_table;



   if (PAN_ARCH <= 9) {
      /* For secondary command buffer support, overwrite any command entrypoints
       * in the main device-level dispatch table with
       * vk_cmd_enqueue_unless_primary_Cmd*.
       */
      vk_device_dispatch_table_from_entrypoints(
         &dispatch_table, &vk_cmd_enqueue_unless_primary_device_entrypoints, true);

      /* Populate our primary cmd_dispatch table. */
      vk_device_dispatch_table_from_entrypoints(
         &device->cmd_dispatch, &panvk_per_arch(device_entrypoints), true);
      vk_device_dispatch_table_from_entrypoints(&device->cmd_dispatch,
                                                &panvk_device_entrypoints,
                                                false);
      vk_device_dispatch_table_from_entrypoints(&device->cmd_dispatch,
		                                &vk_common_device_entrypoints,
                                                false);
   }

   vk_device_dispatch_table_from_entrypoints(
      &dispatch_table, &panvk_per_arch(device_entrypoints), PAN_ARCH > 9);
   vk_device_dispatch_table_from_entrypoints(&dispatch_table,
                                             &panvk_device_entrypoints, false);
   vk_device_dispatch_table_from_entrypoints(&dispatch_table,
                                             &wsi_device_entrypoints, false);

   result = vk_device_init(&device->vk, &physical_device->vk, &dispatch_table,
                           pCreateInfo, pAllocator);
   if (result != VK_SUCCESS)
      goto err_free_dev;

   /* Must be done after vk_device_init() because this function memset(0) the
    * whole struct.
    */
   device->vk.command_dispatch_table = &device->cmd_dispatch;
   device->vk.command_buffer_ops = &panvk_per_arch(cmd_buffer_ops);
   device->vk.shader_ops = &panvk_per_arch(device_shader_ops);
   device->vk.check_status = panvk_device_check_status;
   device->vk.get_timestamp = panvk_device_get_timestamp;
#ifdef PAN_WDDM
   /* rk3588gpu-win：vk_drm_syncobj.c 在 Windows 不编（dep_libdrm 落 null_dep，
    * syncobj payload 拷贝没有实现。置 NULL——vk_device_copy_semaphore_
    * payloads 对 NULL 回 VK_ERROR_FEATURE_NOT_PRESENT（vk_device.c:642），其
    * 唯一调用方在 vk_android.c（Android 专属），Windows 不可达。 */
   device->vk.copy_sync_payloads = NULL;
#else
   device->vk.copy_sync_payloads = vk_drm_syncobj_copy_payloads;
#endif

   device->kmod.allocator = (struct pan_kmod_allocator){
      .zalloc = panvk_kmod_zalloc,
      .free = panvk_kmod_free,
      .priv = &device->vk.alloc,
   };
#ifdef PAN_WDDM
   /* rk3588gpu-win：逻辑设备绑定物理设备的适配器：走 pan_kmod_dev_create(fd=-1)
    * 的自枚举恒绑第一个，多适配器会错——
    * pan_wddm_kmod_dev_create(luid) 在同一适配器上另开一个 hDevice（一个
    * pan_kmod_dev = 一个 D3DKMT device）。WDDM 下 pan_kmod_dev
    * 没有 fd 对应物（base.fd 恒 -1）。
    *
    * 物理设备的 kmod 设备由调用方预设时（D3D12 前端），逻辑设备沿用同一个
    * 内核设备：D3D12 的堆在预设设备上导入，本设备的 VM 必须建在同一个设备上，
    * 否则同一适配器上有两个内核设备、两套运行时上下文。这个设备归物理设备，
    * 拆除时不销毁（下面两处 pan_kmod_dev_destroy 按 dev_owned 判）。不预设时
    * （Vulkan 程序）仍按 LUID 另开，归本逻辑设备，不变。 */
   if (physical_device->kmod.preset) {
      device->kmod.dev = physical_device->kmod.dev;
      device->kmod.dev_owned = false;
   } else {
      device->kmod.dev = pan_wddm_kmod_dev_create(
         physical_device->wddm_adapter_luid,
         physical_device->kmod.dev->flags & ~PAN_KMOD_DEV_FLAG_OWNS_FD,
         &device->kmod.allocator);
      device->kmod.dev_owned = true;
   }
#else
   device->kmod.dev = pan_kmod_dev_create(
      os_dupfd_cloexec(physical_device->kmod.dev->fd),
      physical_device->kmod.dev->flags, &device->kmod.allocator);
   device->kmod.dev_owned = true;
#endif

   if (!device->kmod.dev) {
      result = panvk_errorf(instance, VK_ERROR_OUT_OF_HOST_MEMORY,
                            "cannot create device");
      goto err_finish_dev;
   }

   if (PANVK_DEBUG(TRACE) || PANVK_DEBUG(SYNC) || PANVK_DEBUG(DUMP))
      device->debug.decode_ctx = pandecode_create_context(false);

   /* The lower 32MB of the heap are reserved, and the usable range is clamped
    * so it matches kmod VA range limitations.
    *
    * rk3588gpu-win：Windows 上 kmod 报的区间是 4 GiB 以上的整窗区
    * （[4 GiB, 4 GiB × (1 + 窗口上限))），实际分到哪一窗由 kmod 在建 VM 时定，
    * 建完再用 pan_wddm_kmod_vm_explicit_va_range 取回。上界因此不能再写死
    * 4 GiB：那样会把窗口 clamp 成空区间。Linux 与其它后端仍按 4 GiB 上界
    */
   uint64_t user_va_start = pan_clamp_to_usable_va_range(
      device->kmod.dev, PANVK_VA_RESERVE_BOTTOM);
#ifdef PAN_WDDM
   uint64_t user_va_end =
      pan_clamp_to_usable_va_range(device->kmod.dev, UINT64_MAX);
#else
   uint64_t user_va_end =
      pan_clamp_to_usable_va_range(device->kmod.dev, 1ull << 32);
#endif
   uint64_t user_va_size = user_va_end - user_va_start;
   uint32_t vm_flags = PAN_ARCH < 9 ? PAN_KMOD_VM_FLAG_AUTO_VA : 0;

   device->kmod.vm =
      pan_kmod_vm_create(device->kmod.dev, vm_flags,
                         user_va_start, user_va_size);

   if (!device->kmod.vm) {
      result = panvk_kmod_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
      goto err_destroy_kdev;
   }

#ifdef PAN_WDDM
   /* rk3588gpu-win：WDDM 的 GPU 地址空间每进程一张。不带 AUTO_VA 的 VM 在
    * kmod 里并进进程级的共用预留、分到互不重叠的子区间，VA 堆区间改从 VM
    * 取回：同一进程的多个逻辑设备（zink 建的与程序自建的）不再覆盖同一批
    * 地址。AUTO_VA（PAN_ARCH < 9）与预留失败的退路区间原样返回，行为不变 */
   if (!vm_flags)
      pan_wddm_kmod_vm_explicit_va_range(device->kmod.vm, &user_va_start,
                                         &user_va_size);
#endif

#if PAN_ARCH >= 10
   const struct drm_panthor_csif_info *csif_info =
      panthor_kmod_get_csif_props(device->kmod.dev);

   assert(csif_info->scoreboard_slot_count <= 16);
   device->csf.sb.count = csif_info->scoreboard_slot_count;
   device->csf.sb.all_mask = (uint16_t)BITFIELD_MASK(csif_info->scoreboard_slot_count);

   assert(device->csf.sb.count > PANVK_SB_ITER_START);
   device->csf.sb.iter_count = device->csf.sb.count - PANVK_SB_ITER_START;

#if PAN_ARCH == 10
   device->csf.sb.iter_count =
      MIN2(device->csf.sb.iter_count, PANVK_SB_ITER_COUNT);
#endif

   device->csf.sb.all_iters_mask =
      BITFIELD_RANGE(PANVK_SB_ITER_START, device->csf.sb.iter_count);
#endif

   simple_mtx_init(&device->as.lock, mtx_plain);
   util_vma_heap_init(&device->as.heap, user_va_start, user_va_size);
   /* 第二本账建成空堆、预留范围表为空：没有预留范围时取址与释放与加入之前相同。
    * 表只在建设备时增长（运行时在同一次建设备调用里逐条交下预留范围）。 */
   util_vma_heap_init(&device->as.pool, 0, 0);
   device->as.replay = (struct panvk_va_replay_table){0};
   device->as.start = user_va_start;
   device->as.size = user_va_size;
   /* rk3588gpu-win：独立数据 VA 堆（普通应用 vkAllocateMemory 用）建成空堆，
    * 首次分配时向 kmod 按需申请 4 GiB 数据窗（panvk_as_alloc_data）；首窗
    * as.heap 留给内部同窗对象。data_heap 与 as.heap 区间互不重叠 */
   util_vma_heap_init(&device->as.data_heap, 0, 0);
   device->as.data = (struct panvk_data_heap){0};

   /* rk3588gpu-win：长派发拆分的开关在这里读一次。进程内各设备共用同一份环境，读到的值
    * 写进设备，录制派发时只读设备。三种不生效的情形（RK_VK_SPLIT=0、v10 以外、
    * 非 PAN_WDDM 构建）由 enabled 为 false 表达，录制路径因此逐条照旧。
    *
    * 时间戳频率为 0 时无法实测耗时，速率只能取缺省值；这一项写进日志供上板核对。 */
   const struct panvk_split_env split_env = {
      .split = os_get_option("RK_VK_SPLIT"),
      .target_ms = os_get_option("RK_VK_SPLIT_TARGET_MS"),
      .default_us = os_get_option("RK_VK_SPLIT_DEFAULT_US"),
      .max_pieces = os_get_option("RK_VK_SPLIT_MAX_PIECES"),
      .shader_factor = os_get_option("RK_VK_SPLIT_SHADER_FACTOR"),
      .force_pieces = os_get_option("RK_VK_SPLIT_FORCE_PIECES"),
   };
   char split_line[512] = "";

   panvk_split_config_init(&device->split.cfg, &split_env, split_line,
                           sizeof(split_line));
   device->split.enabled =
      PANVK_DISPATCH_SPLIT_SUPPORTED && device->split.cfg.enabled;

   /* 时间戳频率为 0 的设备上写不出可用的时间戳，不实测：速率只能按缺省值估 */
   device->split.timing =
      device->split.enabled && device->kmod.dev->props.timestamp_frequency != 0;

   simple_mtx_init(&device->split.lock, mtx_plain);

   mesa_logi("panvk: dispatch split %s (arch=%u, PAN_WDDM=%u, "
             "timestamp_frequency=%" PRIu64 "%s); %s",
             device->split.enabled ? "enabled" : "disabled", PAN_ARCH,
             PANVK_DISPATCH_SPLIT_WDDM_BUILD,
             device->kmod.dev->props.timestamp_frequency,
             device->kmod.dev->props.timestamp_frequency
                ? ""
                : " (zero, no timing)",
             split_line);

   panvk_device_init_mempools(device);

   /* rk3588gpu-win：直通几何着色器的缓存表。放在这里，后面的错误路径都可以
    * 无条件销毁（在此之前出错时显存池还没建，不走 err_free_priv_bos）。 */
   result = panvk_device_init_passthrough_gs(device);
   if (result != VK_SUCCESS)
      goto err_free_priv_bos;

   /* rk3588gpu-win：多边形模式几何着色器的缓存表，同上。 */
   result = panvk_device_init_polygon_mode_gs(device);
   if (result != VK_SUCCESS)
      goto err_free_priv_bos;

   /* rk3588gpu-win：网格准备内核的缓存（只有一个着色器，第一次用到时才编）。 */
   panvk_device_init_mesh_setup(device);

#if PAN_ARCH >= 10
   /* The only reason this is a heap allocation is that PANVK_SUBQUEUE_COUNT
    * isn't available in the header */
   device->dump_region_size =
      vk_zalloc(&device->vk.alloc, PANVK_SUBQUEUE_COUNT * sizeof(uint32_t),
                alignof(uint32_t), VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!device->dump_region_size) {
      result = panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
      goto err_free_priv_bos;
   }
#endif

#if PAN_ARCH <= 9
   result = panvk_priv_bo_create(
      device, 128 * 1024 * 1024,
      PAN_KMOD_BO_FLAG_NO_MMAP | PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT,
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, &device->tiler_heap);
   if (result != VK_SUCCESS)
      goto err_free_priv_bos;

   result = panvk_priv_bo_create(
      device,
      PANVK_JM_MAX_VERTICES_INDIRECT * PANVK_JM_MAX_PER_VTX_ATTRIBUTES_INDIRECT_SIZE,
      PAN_KMOD_BO_FLAG_NO_MMAP | PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT,
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, &device->indirect_varying_buffer);
   if (result != VK_SUCCESS)
      goto err_free_priv_bos;
#endif

   result = panvk_priv_bo_create(
      device, pan_sample_positions_buffer_size(),
      panvk_device_adjust_internal_bo_flags(device, PAN_KMOD_BO_FLAG_WB_MMAP),
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, &device->sample_positions);
   if (result != VK_SUCCESS)
      goto err_free_priv_bos;

   pan_upload_sample_positions(device->sample_positions->addr.host);
   panvk_priv_bo_flush(device->sample_positions, 0,
                       pan_sample_positions_buffer_size());

   /* rk3588gpu-win：可写汇点一页。统计、流输出计数等只写不读的地址都指
    * 这里；清零后不再改动。 */
   result = panvk_priv_bo_create(
      device, panvk_get_gpu_page_size(device),
      panvk_device_adjust_internal_bo_flags(device, PAN_KMOD_BO_FLAG_WB_MMAP),
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, &device->poly_sink);
   if (result != VK_SUCCESS)
      goto err_free_priv_bos;

   memset(device->poly_sink->addr.host, 0, panvk_get_gpu_page_size(device));
   panvk_priv_bo_flush(device->poly_sink, 0, panvk_get_gpu_page_size(device));

#if PAN_ARCH >= 10
   result = panvk_per_arch(init_tiler_oom)(device);
   if (result != VK_SUCCESS)
      goto err_free_priv_bos;
#endif

   result = panvk_priv_bo_create(device, PAN_PRINTF_BUFFER_SIZE, 0,
                                 VK_SYSTEM_ALLOCATION_SCOPE_DEVICE,
                                 &device->printf.bo);
   if (result != VK_SUCCESS)
      goto err_free_priv_bos;

   u_printf_init(&device->printf.ctx, device->printf.bo,
                 device->printf.bo->addr.host);

   device->drm_fd = device->kmod.dev->fd;
#ifndef PAN_WDDM
   /* rk3588gpu-win：vk_device_set_drm_fd 经 inline 调 util_sync_provider_drm
    * （vk_device.h:351-353），u_sync_provider.c 只在 libdrm 可用时编；WDDM 后端
    * base.fd 恒 -1，同步类型由 wddm glue 提供（panvk_physical_device.c）。 */
   vk_device_set_drm_fd(&device->vk, device->kmod.dev->fd);
#endif


   result = panvk_precomp_init(device);
   if (result != VK_SUCCESS)
      goto err_free_priv_bos;

   struct vk_pipeline_cache_create_info cache_info = {
      .weak_ref = true,
   };
   device->vk.mem_cache = vk_pipeline_cache_create(&device->vk, &cache_info, NULL);
   if (device->vk.mem_cache == NULL) {
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto err_free_precomp;
   }

#if PAN_ARCH >= 10
   result = panvk_per_arch(device_draw_context_init)(device);
   if (result != VK_SUCCESS)
      goto err_free_mem_cache;
#endif

   result = panvk_meta_init(device);
   if (result != VK_SUCCESS)
      goto err_free_draw_ctx;

#if PAN_ARCH >= 10
   /* 加速结构的构建表与四个命令钩子。基数排序在第一次用到时才建，这里只清状态。 */
   panvk_per_arch(accel_struct_build_state_init)(device);
#endif

#ifdef _WIN32
   /* 设备报出视频扩展时建一台设备级的视频对象（kmod 设备、事实、按需建的映射
    * 命令缓冲、日志与设备丢失回调）；没有视频能力时不建。
    *
    * 建在队列族循环之前：视频解码队列一建立就要在这台设备上排三个角色的上下文组、
    * 两条组栅栏与工作线程（panvk_video_queue_create 取 device->video），队列族循环
    * 一运行到视频族就会申请，视频对象这时必须已经在。就绪位全 0、视频族不报时这一段
    * 不变：不建对象，队列族循环里也没有视频族。 */
   result = panvk_video_device_create(device, PANVK_VIDEO_CODECS_READY);
   if (result != VK_SUCCESS)
      goto err_finish_queues;

   /* 设备建了视频解码队列时，在分派表的最前面装一层视频入口：
    * 命令缓冲的 ops 指向视频的一份时按视频记录，否则原样转到下一层。装层在队列族
    * 循环之前，后面任一步失败时由 err_finish_queues 拆层。没有视频族的设备不装，
    * 分派表与起点逐项相同。 */
   result = panvk_video_layer_install(&device->vk, pCreateInfo);
   if (result != VK_SUCCESS)
      goto err_finish_queues;
#endif

   for (unsigned i = 0; i < pCreateInfo->queueCreateInfoCount; i++) {
      const VkDeviceQueueCreateInfo *queue_create =
         &pCreateInfo->pQueueCreateInfos[i];

      /* 应用给的是族号，设备内的队列族数组按种类下标。
       * 换不出种类（族号超出报出的族数）时在这里拒绝，并把族号与报出的族数写进
       * 原因行。 */
      const enum panvk_queue_family kind =
         panvk_queue_family_kind(physical_device, queue_create->queueFamilyIndex);

      if (kind == PANVK_QUEUE_FAMILY_COUNT) {
         result = panvk_errorf(device, VK_ERROR_INITIALIZATION_FAILED,
                               "queue create info %u names queue family index "
                               "%u, out of the %u families the device reports",
                               i, queue_create->queueFamilyIndex,
                               physical_device->queue_families.count);
         goto err_finish_queues;
      }

      result = check_global_priority(physical_device, kind, queue_create);
      if (result != VK_SUCCESS)
         goto err_finish_queues;

      struct panvk_device_queue_family *qf = &device->queue_families[kind];

      qf->queues =
         vk_zalloc(&device->vk.alloc,
                   queue_create->queueCount * sizeof(qf->queues[0]), 8,
                   VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
      if (!qf->queues) {
         result = panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
         goto err_finish_queues;
      }

      for (unsigned q = 0; q < queue_create->queueCount; q++) {
         result = panvk_queue_create(device, queue_create, q, &qf->queues[q]);
         if (result != VK_SUCCESS)
            goto err_finish_queues;

         qf->queue_count++;
      }
   }

   result = panvk_per_arch(utrace_context_init)(device);
   if (result != VK_SUCCESS)
      goto err_finish_queues;

#if PAN_ARCH >= 10
   panvk_utrace_perfetto_init(device, PANVK_SUBQUEUE_COUNT);
#else
   panvk_utrace_perfetto_init(device, 2);
#endif

   *pDevice = panvk_device_to_handle(device);
   return VK_SUCCESS;

err_finish_queues:
#ifdef _WIN32
   /* 装过层时先拆：下一层的表要放掉（没装过时什么都不做） */
   panvk_video_layer_uninstall(&device->vk);
#endif
   for (unsigned i = 0; i < PANVK_QUEUE_FAMILY_COUNT; i++) {
      struct panvk_device_queue_family *qf = &device->queue_families[i];

      for (unsigned q = 0; q < qf->queue_count; q++)
         panvk_queue_destroy(qf->queues[q]);

      if (qf->queues)
         vk_free(&device->vk.alloc, qf->queues);
   }

#ifdef _WIN32
   /* 视频对象在队列拆完之后、关 kmod 设备之前拆：拆视频队列要用它（它的 kmod
    * 设备、入口表与日志口），拆对象本身要用 kmod 设备。次序与 destroy_device
    * 相同。视频对象没建（没报出视频格式）时什么都不做。 */
   panvk_video_device_destroy(device);
#endif

#if PAN_ARCH >= 10
   /* 基数排序的管线经 device->meta 建，要在放掉 meta 之前拆。 */
   panvk_per_arch(accel_struct_build_state_cleanup)(device);
#endif
   panvk_meta_cleanup(device);

err_free_draw_ctx:
#if PAN_ARCH >= 10
   panvk_per_arch(device_draw_context_cleanup)(device);
err_free_mem_cache:
#endif
   vk_pipeline_cache_destroy(device->vk.mem_cache, NULL);
err_free_precomp:
   panvk_precomp_cleanup(device);
err_free_priv_bos:
   if (device->printf.bo)
      u_printf_destroy(&device->printf.ctx);
   panvk_priv_bo_unref(device->printf.bo);
   panvk_priv_bo_unref(device->tiler_oom.handlers_bo);
   panvk_priv_bo_unref(device->sample_positions);
   panvk_priv_bo_unref(device->indirect_varying_buffer);
   panvk_priv_bo_unref(device->tiler_heap);
   /* rk3588gpu-win：缓存里的着色器用的是显存池，要在清池之前销毁。 */
   panvk_device_destroy_passthrough_gs(device);
   panvk_device_destroy_polygon_mode_gs(device);
   panvk_device_destroy_mesh_setup(device);
   panvk_priv_bo_unref(device->poly_sink);
   panvk_device_cleanup_mempools(device);
   vk_free(&device->vk.alloc, device->dump_region_size);
   pan_kmod_vm_destroy(device->kmod.vm);
   util_vma_heap_finish(&device->as.heap);
   /* 第二本账：预留池里的空洞与表一起放掉 */
   util_vma_heap_finish(&device->as.pool);
   /* 独立数据堆：窗口已随 VM 销毁归还 kmod，这里只放空洞表 */
   util_vma_heap_finish(&device->as.data_heap);
   vk_free(&device->vk.alloc, device->as.replay.ranges);
   device->as.replay = (struct panvk_va_replay_table){0};
   simple_mtx_destroy(&device->as.lock);
   simple_mtx_destroy(&device->split.lock);

err_destroy_kdev:
   if (device->debug.decode_ctx)
      pandecode_destroy_context(device->debug.decode_ctx);

   if (device->kmod.dev_owned)
      pan_kmod_dev_destroy(device->kmod.dev);

err_finish_dev:
   vk_device_finish(&device->vk);

err_free_dev:
   vk_free(&device->vk.alloc, device);
   return result;
}

/* rk3588gpu-win：按着色器二进制的耗时前 10 名，接在汇总行之后。时间戳频率为 0 时没有实测
 * 值，表是空的，一条也不写。每条的字段见 panvk_split_format_shader_top。 */
static void
panvk_report_dispatch_split_shader_top(struct panvk_device *device)
{
   const struct panvk_split_shader_entry *top[PANVK_SPLIT_SHADER_TOP_COUNT];
   char line[192];

   if (!device->split.timing)
      return;

   simple_mtx_lock(&device->split.lock);
   const unsigned n = panvk_split_shader_top(&device->split.shader_top, top,
                                             PANVK_SPLIT_SHADER_TOP_COUNT);

   for (unsigned i = 0; i < n; i++) {
      panvk_split_format_shader_top(line, sizeof(line), i + 1, top[i]);
      mesa_logi("panvk: dispatch split top: %s", line);
   }
   simple_mtx_unlock(&device->split.lock);
}

/* rk3588gpu-win：长派发拆分的汇总行。只在生效并录制过派发时写一行——每个 Vulkan 程序退出
 * 都多一行没有必要。 */
static void
panvk_report_dispatch_split_totals(struct panvk_device *device)
{
   const uint32_t dispatches = p_atomic_read(&device->split.stats.dispatches);

   if (!device->split.enabled || dispatches == 0)
      return;

   mesa_logi("panvk: dispatch split totals: dispatches=%u split=%u pieces=%u "
             "cuts=%u below_wave=%u capped=%u indirect=%u secondary=%u "
             "measured=%u rates=%u measure_skipped=%u top_replaced=%u "
             "unmeasured=%u",
             dispatches,
             p_atomic_read(&device->split.stats.split_dispatches),
             p_atomic_read(&device->split.stats.pieces),
             p_atomic_read(&device->split.stats.cuts),
             p_atomic_read(&device->split.stats.below_wave),
             p_atomic_read(&device->split.stats.capped),
             p_atomic_read(&device->split.stats.indirect),
             p_atomic_read(&device->split.stats.secondary),
             p_atomic_read(&device->split.stats.measured),
             p_atomic_read(&device->split.stats.rates_learned),
             p_atomic_read(&device->split.stats.measure_skipped),
             p_atomic_read(&device->split.stats.top_replaced),
             p_atomic_read(&device->split.stats.unmeasured));

   panvk_report_dispatch_split_shader_top(device);
}

void
panvk_per_arch(destroy_device)(struct panvk_device *device,
                               const VkAllocationCallbacks *pAllocator)
{
   if (!device)
      return;

   /* rk3588gpu-win：峰值在释放之前就定了，先写汇总行 */
   panvk_report_alloc_totals(device);
   /* 独立数据 VA 堆的汇总行：只有真的申请过数据窗才写，与 as.heap 的汇总
    * 分开，读日志能分辨两个堆各用了多少、占了几窗 */
   {
      struct panvk_data_heap data;
      uint64_t as_start, as_size;

      simple_mtx_lock(&device->as.lock);
      data = device->as.data;
      as_start = device->as.start;
      as_size = device->as.size;
      simple_mtx_unlock(&device->as.lock);

      if (data.windows) {
         mesa_logi("panvk: data VA heap totals: windows %u, capacity 0x%" PRIx64
                   " bytes (0x%" PRIx64 " per window), peak 0x%" PRIx64
                   " bytes; as.heap (same-window internal heap) [0x%" PRIx64
                   ", 0x%" PRIx64 ") peak 0x%" PRIx64 " bytes",
                   data.windows, data.size, data.size / data.windows, data.peak,
                   as_start, as_start + as_size, device->as.peak);
      }
   }

   /* rk3588gpu-win：拆分的计数也在这里就定了 */
   panvk_report_dispatch_split_totals(device);

   panvk_per_arch(utrace_context_fini)(device);

   for (unsigned i = 0; i < PANVK_QUEUE_FAMILY_COUNT; i++) {
      struct panvk_device_queue_family *qf = &device->queue_families[i];

      for (unsigned q = 0; q < qf->queue_count; q++)
         panvk_queue_destroy(qf->queues[q]);

      if (qf->queues)
         vk_free(&device->vk.alloc, qf->queues);
   }

#ifdef _WIN32
   /* 视频对象在队列拆完之后、关 kmod 设备之前拆：它的映射命令缓冲要用 kmod 设备，
    * 而全部内存对象已由应用在拆设备之前释放。 */
   panvk_video_device_destroy(device);
#endif

   panvk_precomp_cleanup(device);
#if PAN_ARCH >= 10
   panvk_per_arch(device_draw_context_cleanup)(device);
   /* 基数排序的管线经 device->meta 建，要在放掉 meta 之前拆。 */
   panvk_per_arch(accel_struct_build_state_cleanup)(device);
#endif
   panvk_meta_cleanup(device);
   vk_pipeline_cache_destroy(device->vk.mem_cache, NULL);
#ifdef PAN_WDDM
   /* 稀疏上下文排在黑洞与 VM 之前拆：页表更新排在它上面，拆掉它之后不再有页表
    * 更新，放黑洞才安全。应用的内存对象已先于设备释放，页表也不再指向它们。 */
   panvk_sparse_device_cleanup(device);
#endif
   pan_kmod_bo_put(device->sparse_mem.blackhole);
   u_printf_destroy(&device->printf.ctx);
   panvk_priv_bo_unref(device->printf.bo);
   panvk_priv_bo_unref(device->tiler_oom.handlers_bo);
   panvk_priv_bo_unref(device->indirect_varying_buffer);
   panvk_priv_bo_unref(device->tiler_heap);
   panvk_priv_bo_unref(device->sample_positions);
   /* rk3588gpu-win：缓存里的着色器用的是显存池，要在清池之前销毁。 */
   panvk_device_destroy_passthrough_gs(device);
   panvk_device_destroy_polygon_mode_gs(device);
   panvk_device_destroy_mesh_setup(device);
   panvk_priv_bo_unref(device->poly_sink);
   panvk_device_cleanup_mempools(device);
   vk_free(&device->vk.alloc, device->dump_region_size);
   pan_kmod_vm_destroy(device->kmod.vm);
   util_vma_heap_finish(&device->as.heap);
   /* 第二本账：预留池里的空洞与表一起放掉 */
   util_vma_heap_finish(&device->as.pool);
   /* 独立数据堆：窗口已随 VM 销毁归还 kmod，这里只放空洞表 */
   util_vma_heap_finish(&device->as.data_heap);
   vk_free(&device->vk.alloc, device->as.replay.ranges);
   device->as.replay = (struct panvk_va_replay_table){0};
   simple_mtx_destroy(&device->as.lock);
   simple_mtx_destroy(&device->split.lock);

   if (device->debug.decode_ctx)
      pandecode_destroy_context(device->debug.decode_ctx);

   if (device->kmod.dev_owned)
      pan_kmod_dev_destroy(device->kmod.dev);
#ifdef _WIN32
   /* 拆装上的视频入口层（把它换掉的入口恢复、放掉存下的下一层表）。命令池与命令
    * 缓冲已在上面的队列拆除与应用的销毁里放掉，之后不再有分派。 */
   panvk_video_layer_uninstall(&device->vk);
#endif
   vk_device_finish(&device->vk);
   vk_free(&device->vk.alloc, device);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetRenderAreaGranularity)(VkDevice device,
                                         VkRenderPass renderPass,
                                         VkExtent2D *pGranularity)
{
   *pGranularity = (VkExtent2D){32, 32};
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetRenderingAreaGranularityKHR)(
   VkDevice _device, const VkRenderingAreaInfoKHR *pRenderingAreaInfo,
   VkExtent2D *pGranularity)
{
   *pGranularity = (VkExtent2D){32, 32};
}
