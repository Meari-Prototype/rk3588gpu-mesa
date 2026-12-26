/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV、D12-LOAD-DEV
 *
 * D3D12 设备的 PanVK 一侧：pfnCreateDevice 与 pfnDestroyDevice 按次序调的各步与
 * 它们的逆操作，运行时要求预留的 GPU 地址（pReserveRanges）怎么落到内部逻辑
 * 设备的地址分配器上，以及建成之后写进日志的 GPU 参数。次序、失败收尾与日志在
 * d3d12_device.c，本文件只管每一步怎么建、怎么拆。
 *
 * 五步：
 *   1. kmod 设备：pan_wddm_kmod_dev_create_from_d3d12，运行时的设备回调 →
 *      D3D12 回调传输 → 内核设备（模块文档 rk3588gpu-win/docs/d3d12/backend/transport/）。
 *      *out_xctx 给出传输上下文，与 kmod 设备一起在本设备的销毁路径释放。
 *   2. 内部 PanVK 实例：panvk_d3d12_internal_instance_create。
 *   3. 内部物理设备：panvk_d3d12_internal_physical_device_create_owned，采用第 1 步
 *      的 kmod 设备。采用之后本设备不再持有该 kmod 设备（置空），由物理设备的销毁
 *      路径删除；建结构本身失败时没有采用，它仍归本设备。
 *   4. 内部逻辑设备：panvk_d3d12_internal_logical_device_create。不开窗口系统接口，
 *      按 0 个队列建；D3D12 的命令队列在建成之后经后端表的队列一项另建。本步不建
 *      零顶点缓冲。
 *   5. 零顶点缓冲：panvk_d3d12_internal_zero_vertex_buffer_create，从第 4 步的地址
 *      分配器取一块 64 字节的缓冲。步表把它排在运行时要求的预留之后（
 *      d3d12_device.c 的 steps[]），因此它取到的地址不会落进要求留空的窗口；它的
 *      逆操作合并在第 4 步的销毁入口里，按 present kit → 零顶点缓冲 → 逻辑设备的
 *      次序拆。
 *
 * 第六步的内部绑定布局在 d3d12_shader_panvk.c（与本文件同一份静态库），本文件只把
 * 那一份的四个入口填进后端表。
 *
 * 本文件与 panvk_d3d12_device.c 一起编成 libd3d12_panvk_dev，只给 D3D12 驱动用
 * （src/panfrost/d3d12/meson.build）：Vulkan 驱动那一档的编译单元不因本文件增加。
 */

#include "d3d12_panvk_backend.h"

/* 后端表按域的五个子表与视频子表：本文件装 PanVK 的六份子表实例。 */
#include "d3d12_cmd_backend.h"
#include "d3d12_present_backend.h"
#include "d3d12_rt_backend.h"
#include "d3d12_shader_backend.h"
#include "d3d12_sparse_backend.h"
#include "d3d12_video_backend.h"

/* 光线追踪一节（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）的中立结构：后端表
 * 的五项把它换成 PanVK 一侧的同形结构（panvk_d3d12.h）再转交。 */
#include "d3d12_rt_rules.h"

/* 管线一节的着色器注释：前端的段表与 sink（struct d3d12_shader_comment_*）与段数
 * 上限 D3D12_SHADER_COMMENT_STAGES。桥把它们换成 PanVK 一侧的同形结构
 * （panvk_d3d12.h 的 struct panvk_d3d12_comment_*）再转交。 */
#include "d3d12_shader_comment.h"

/* 顶点输入翻译（后端表的 vertex_input_translate 直接装它）。 */
#include "d3d12_vertex_input_vk.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "lib/kmod/pan_wddm_fence.h"
#include "lib/kmod/pan_wddm_kmod.h"
#include "lib/kmod/pan_wddm_xport.h"

#include "panvk_device.h"
#include "vk_semaphore.h"
#include "vk_wddm_sync.h"

/* 后端表各项的原型、VkResult 的折算 d3d12_panvk_hr 与 PanVK 一侧的接口头
 * （panvk_d3d12.h，模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）都经
 * d3d12_panvk_backend.h 引入。各项的定义文件同样包含它：后端表的初始化、原型与
 * 定义三者的签名不一致时编译失败。
 *
 * PanVK 的对象类型在 d3d12_device.h 里前置声明，建拆各步仅把指针装进设备对象与
 * 传给下一步，不解引用。唯一的例外是队列一节的跨队列 GPU 等待
 * （d3d12_panvk_queue_gpu_wait_queue，定义在本文件、只经后端表调用）：它要从
 * 完成时间线取 WDDM 监视栅栏、从内部逻辑设备取 kmod 设备，因此引 PanVK 的设备头与
 * Vulkan 运行时的信号量头，取法与 panvk_d3d12_sparse.c 的
 * sparse_queue_sync_point 相同。 */

/* ---- 1. kmod 设备 ---------------------------------------------------------- */

static HRESULT
d3d12_panvk_kmod_device_create(struct d3d12_device *dev)
{
   void *xport_ctx = NULL;

   dev->kmod_device = pan_wddm_kmod_dev_create_from_d3d12(
      d3d12_adapter_rt_handle(dev->adapter), dev->hRTDevice.handle,
      &dev->kt_callbacks, d3d12_adapter_callbacks(dev->adapter),
      &dev->um_callbacks, PAN_WDDM_D3D12_CORE_CB_0062, &xport_ctx, 0, NULL);
   if (dev->kmod_device == NULL) {
      /* 原因由传输写出（缺哪个回调、版本不认识、哪一次回调失败）。这里写不出来的
       * 是运行时句柄与适配器对象，供对上日志里的其它行。 */
      d3d12_log_error("pfnCreateDevice: cannot create the WDDM kmod device from "
                      "the runtime callbacks, hRTDevice=%p adapter=%p, the "
                      "transport wrote the reason",
                      dev->hRTDevice.handle, dev->adapter);
      return E_FAIL;
   }
   dev->xport_ctx = xport_ctx;

   /* 应用特定驱动状态的数据块经同一份适配器回调表取：回放工具在建设备之前交给
    * 运行时，运行时在建设备期间按适配器交出（d3d12_device_fetch_app_state）。
    * 取不到不使建设备失败，状态按"没有交来"回答。 */
   {
      const D3DDDI_ADAPTERCALLBACKS *cbs = d3d12_adapter_callbacks(dev->adapter);

      d3d12_device_fetch_app_state(dev, d3d12_adapter_rt_handle(dev->adapter),
                                   cbs != NULL ? cbs->pfnQueryAdapterInfoCb2
                                               : NULL);
   }
   return S_OK;
}

static void
d3d12_panvk_kmod_device_destroy(struct d3d12_device *dev)
{
   /* 次序：先 kmod 设备，再它的传输上下文。kmod 设备已经交进物理设备时
    * dev->kmod_device 为 NULL，由物理设备的销毁路径删除。 */
   if (dev->kmod_device != NULL) {
      pan_kmod_dev_destroy(dev->kmod_device);
      dev->kmod_device = NULL;
   }
   if (dev->xport_ctx != NULL) {
      pan_wddm_xport_d3d12_ctx_free(dev->xport_ctx);
      dev->xport_ctx = NULL;
   }
}

/* ---- 2. 内部实例 ----------------------------------------------------------- */

static HRESULT
d3d12_panvk_instance_create(struct d3d12_device *dev)
{
   VkResult result = panvk_d3d12_internal_instance_create(&dev->instance);

   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateDevice: cannot create the internal PanVK "
                      "instance (VkResult %d)",
                      (int)result);
      dev->instance = NULL;
      return d3d12_panvk_hr(result);
   }
   return S_OK;
}

static void
d3d12_panvk_instance_destroy(struct d3d12_device *dev)
{
   panvk_d3d12_internal_instance_destroy(dev->instance);
   dev->instance = NULL;
}

/* ---- 3. 内部物理设备 ------------------------------------------------------- */

static HRESULT
d3d12_panvk_physical_device_create(struct d3d12_device *dev)
{
   bool adopted = false;
   VkResult result = panvk_d3d12_internal_physical_device_create_owned(
      dev->instance, dev->kmod_device, &dev->physical_device, &adopted);

   if (adopted) {
      /* 交出去了：物理设备持有并会在自己的销毁路径删除它，本设备不再单独删。 */
      dev->kmod_device = NULL;
   }
   if (result != VK_SUCCESS) {
      /* 建结构本身失败（adopted 为假）时 kmod 设备仍归本设备，拆除时由第 1 步的
       * 逆操作删除。 */
      d3d12_log_error("pfnCreateDevice: cannot create the internal PanVK "
                      "physical device (VkResult %d), the kmod device is %s",
                      (int)result,
                      adopted ? "taken over and destroyed by the physical device"
                              : "still owned by the D3D12 device");
      dev->physical_device = NULL;
      return d3d12_panvk_hr(result);
   }
   return S_OK;
}

static void
d3d12_panvk_physical_device_destroy(struct d3d12_device *dev)
{
   /* 32 位视频映射的命令缓冲要用 kmod 设备，而 kmod 设备归物理设备、随它
    * 删除：先释放命令缓冲，再拆物理设备。没建过时什么也不做。 */
   d3d12_panvk_video_cmdbuf_destroy(dev);
   panvk_d3d12_internal_physical_device_destroy(dev->physical_device);
   dev->physical_device = NULL;
}

/* ---- 4. 内部逻辑设备 ------------------------------------------------------- */

static HRESULT
d3d12_panvk_logical_device_create(struct d3d12_device *dev)
{
   VkResult result = panvk_d3d12_internal_logical_device_create(
      dev->physical_device, &dev->logical_device);

   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateDevice: cannot create the internal PanVK "
                      "logical device (VkResult %d)",
                      (int)result);
      dev->logical_device = NULL;
      dev->zero_vertex_buffer = NULL;
      return d3d12_panvk_hr(result);
   }

   /* 零顶点缓冲不在这一步：它从地址分配器取地址，必须排在运行时要求的预留
    * 之后（步表的下一项是预留、再下一项才是它），见
    * d3d12_panvk_zero_vertex_buffer_create。 */
   dev->zero_vertex_buffer = NULL;
   return S_OK;
}

/* ---- 4b. 设备级全零顶点缓冲 ------------------------------------------------ */

static_assert(D3D12_ZERO_VERTEX_BUFFER_SIZE ==
                 PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE,
              "zero vertex buffer size matches PanVK");

/* 只建零顶点缓冲，逻辑设备这一步建出的东西一概不碰。排在预留地址范围之后，
 * 因此它取到的地址不会落进运行时要求留空的窗口；分配失败时拆掉已建成的部分由
 * 步表的统一失败路径按相反次序做（logical_device_destroy 的零缓冲逆操作在缓冲不
 * 存在时什么也不做），这里只写原因并返回。 */
static HRESULT
d3d12_panvk_zero_vertex_buffer_create(struct d3d12_device *dev)
{
   VkBuffer zero_vb = VK_NULL_HANDLE;
   VkResult result = panvk_d3d12_internal_zero_vertex_buffer_create(
      dev->logical_device, &zero_vb);

   if (result != VK_SUCCESS) {
      HRESULT hr = d3d12_panvk_hr(result);

      D3D12_LOG_ONCE("zero vertex buffer",
                     "pfnCreateDevice: cannot create the %u-byte zero vertex "
                     "buffer on device %p (VkResult %d, return HRESULT "
                     "0x%08lx)",
                     (unsigned)D3D12_ZERO_VERTEX_BUFFER_SIZE, (void *)dev,
                     (int)result, (unsigned long)hr);
      dev->zero_vertex_buffer = NULL;
      return hr;
   }
   dev->zero_vertex_buffer = D3D12_PANVK_FROM_VK(zero_vb);
   return S_OK;
}

static void
d3d12_panvk_logical_device_destroy(struct d3d12_device *dev)
{
   /* 这一步是"内部逻辑设备"与"零顶点缓冲"两步共用的逆操作（步表把两步拆开是
    * 为了让零顶点缓冲排在预留之后，拆的时候仍按建立的反序）：present kit → 零
    * 顶点缓冲 → 逻辑设备。零顶点缓冲的逆操作在缓冲没建过或逻辑设备为空时什么
    * 也不做，因此失败路径与正常销毁可以共用本函数。
    *
    * Blt 类呈现的拷贝程序在逻辑设备上：先拆它。队列都已拆掉，内核不会再 CALL
    * 进这段地址。 */
   d3d12_panvk_present_kit_destroy(dev);
   panvk_d3d12_internal_zero_vertex_buffer_destroy(
      dev->logical_device,
      D3D12_PANVK_TO_VK(VkBuffer, dev->zero_vertex_buffer));
   dev->zero_vertex_buffer = NULL;
   panvk_d3d12_internal_logical_device_destroy(dev->logical_device);
   dev->logical_device = NULL;
}

/* ---- 保留地址范围的预留 ----------------------------------------------------- */

static bool
d3d12_panvk_address_reserve(struct d3d12_device *dev, uint64_t address,
                            uint64_t size)
{
   return panvk_d3d12_internal_address_reserve(dev->logical_device, address,
                                               size);
}

/* 逻辑设备的地址堆区间：建堆前判定堆放不放得下（模块文档 memory/gpu-va/）。 */
static bool
d3d12_panvk_address_range(struct d3d12_device *dev, uint64_t *out_start,
                          uint64_t *out_size)
{
   return panvk_d3d12_internal_address_range(dev->logical_device, out_start,
                                             out_size);
}

/* ---- GPU 参数 -------------------------------------------------------------- */

static bool
d3d12_panvk_gpu_info(struct d3d12_device *dev,
                     struct d3d12_device_gpu_info *info)
{
   struct panvk_d3d12_gpu_info panvk_info;

   if (info == NULL)
      return false;
   if (!panvk_d3d12_internal_gpu_info(dev->physical_device, &panvk_info))
      return false;

   *info = (struct d3d12_device_gpu_info){
      .gpu_id = panvk_info.gpu_id,
      .variant = panvk_info.variant,
      .core_mask = panvk_info.core_mask,
      .l2_slices = panvk_info.l2_slices,
      .address_bits = panvk_info.address_bits,
   };
   return true;
}

/* 图形能力：内部逻辑设备启用的、图形管线状态翻译与纹理拷贝用到的特性、几何段
 * 与多视口、多视图、细分、变换反馈与顶点输入能力。启用名单只在 panvk_d3d12_device.c
 * 一处，这里只做结构换算。逻辑设备不在时写一行原因（入口名与两个指针）并返回假。 */
static bool
d3d12_panvk_gfx_caps(struct d3d12_device *dev, struct d3d12_gfx_caps *out)
{
   struct panvk_d3d12_gfx_caps caps;

   if (out == NULL || !D3D12_PANVK_HAS_DEVICE(dev))
      return false;
   if (!panvk_d3d12_internal_gfx_caps(dev->logical_device, &caps))
      return false;

   *out = (struct d3d12_gfx_caps){
      .fill_mode_non_solid = caps.fill_mode_non_solid,
      .depth_clamp = caps.depth_clamp,
      .depth_clip_enable = caps.depth_clip_enable,
      .logic_op = caps.logic_op,
      .independent_blend = caps.independent_blend,
      .dual_src_blend = caps.dual_src_blend,
      .rectangular_lines = caps.rectangular_lines,
      .bresenham_lines = caps.bresenham_lines,
      .smooth_lines = caps.smooth_lines,
      .wide_lines = caps.wide_lines,
      .maintenance8 = caps.maintenance8,
      .fragment_shader_barycentric = caps.fragment_shader_barycentric,
      .geometry_shader = caps.geometry_shader,
      .multi_viewport = caps.multi_viewport,
      .max_viewports = caps.max_viewports,
      .shader_output_viewport_index = caps.shader_output_viewport_index,
      .shader_output_layer = caps.shader_output_layer,
      .multiview = caps.multiview,
      .max_multiview_view_count = caps.max_multiview_view_count,
      .multiview_geometry_shader = caps.multiview_geometry_shader,
      .multiview_tessellation_shader = caps.multiview_tessellation_shader,
      .tessellation_shader = caps.tessellation_shader,
      .max_tess_patch_size = caps.max_tess_patch_size,
      .max_tess_generation_level = caps.max_tess_generation_level,
      .transform_feedback = caps.transform_feedback,
      .geometry_streams = caps.geometry_streams,
      .xfb_queries = caps.xfb_queries,
      .xfb_rasterization_stream_select = caps.xfb_rasterization_stream_select,
      .xfb_streams_lines_triangles = caps.xfb_streams_lines_triangles,
      .max_xfb_streams = caps.max_xfb_streams,
      .max_xfb_buffers = caps.max_xfb_buffers,
      .max_xfb_buffer_size = caps.max_xfb_buffer_size,
      .max_xfb_stream_data_size = caps.max_xfb_stream_data_size,
      .max_xfb_buffer_data_size = caps.max_xfb_buffer_data_size,
      .max_xfb_buffer_data_stride = caps.max_xfb_buffer_data_stride,
      .vertex_input = {
         .max_bindings = caps.max_vertex_input_bindings,
         .max_attributes = caps.max_vertex_input_attributes,
         .max_binding_stride = caps.max_vertex_input_binding_stride,
         .max_divisor = caps.vertex_attribute_divisor
                           ? caps.max_vertex_attrib_divisor
                           : 0u,
         .zero_divisor = caps.vertex_attribute_zero_divisor,
      },
   };
   return true;
}

/* 子组阶段与子组操作的位由 PanVK 一侧原样交来、前端按 d3d12_sm_rules.h 的常量判，
 * 不经换算，因此两组常量必须逐位相等。PANVK_D3D12_* 与 Vulkan 的位相等由
 * panvk_d3d12_device.c 的断言核对；前端常量与 PANVK_D3D12_* 相等在这里核对：换算
 * 在本文件，本文件同时包含两边的头。 */
static_assert(D3D12_SM_STAGE_FRAGMENT == PANVK_D3D12_SHADER_STAGE_FRAGMENT_BIT,
              "fragment stage bit matches PanVK");
static_assert(D3D12_SM_STAGE_COMPUTE == PANVK_D3D12_SHADER_STAGE_COMPUTE_BIT,
              "compute stage bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_BASIC ==
                 PANVK_D3D12_SUBGROUP_FEATURE_BASIC_BIT,
              "basic subgroup operation bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_VOTE == PANVK_D3D12_SUBGROUP_FEATURE_VOTE_BIT,
              "vote subgroup operation bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_ARITHMETIC ==
                 PANVK_D3D12_SUBGROUP_FEATURE_ARITHMETIC_BIT,
              "arithmetic subgroup operation bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_BALLOT ==
                 PANVK_D3D12_SUBGROUP_FEATURE_BALLOT_BIT,
              "ballot subgroup operation bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_SHUFFLE ==
                 PANVK_D3D12_SUBGROUP_FEATURE_SHUFFLE_BIT,
              "shuffle subgroup operation bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_SHUFFLE_RELATIVE ==
                 PANVK_D3D12_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT,
              "relative shuffle subgroup operation bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_CLUSTERED ==
                 PANVK_D3D12_SUBGROUP_FEATURE_CLUSTERED_BIT,
              "clustered subgroup operation bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_QUAD == PANVK_D3D12_SUBGROUP_FEATURE_QUAD_BIT,
              "quad subgroup operation bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_ROTATE ==
                 PANVK_D3D12_SUBGROUP_FEATURE_ROTATE_BIT,
              "rotate subgroup operation bit matches PanVK");
static_assert(D3D12_SM_SUBGROUP_ROTATE_CLUSTERED ==
                 PANVK_D3D12_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT,
              "clustered rotate subgroup operation bit matches PanVK");

/* 着色器能力：内部逻辑设备启用的着色器特性与子组、反规格化属性（模块文档
 * rk3588gpu-win/docs/d3d12/sm6/sm-caps/）。启用名单只在 panvk_d3d12_device.c 一处，这里只做
 * 结构换算；子组阶段与子组操作的位原样拷贝，两组常量相等由上面的断言核对。逻辑
 * 设备不在时写一行原因（入口名与两个指针）并返回假。 */
static bool
d3d12_panvk_shader_caps(struct d3d12_device *dev,
                        struct d3d12_shader_caps *out)
{
   struct panvk_d3d12_shader_caps caps;

   if (out == NULL || !D3D12_PANVK_HAS_DEVICE(dev))
      return false;
   if (!panvk_d3d12_internal_shader_caps(dev->logical_device, &caps))
      return false;

   *out = (struct d3d12_shader_caps){
      .shader_int64 = caps.shader_int64,
      .shader_int16 = caps.shader_int16,
      .shader_float16 = caps.shader_float16,
      .shader_int8 = caps.shader_int8,
      .storage_buffer_16bit_access = caps.storage_buffer_16bit_access,
      .uniform_and_storage_buffer_16bit_access =
         caps.uniform_and_storage_buffer_16bit_access,
      .storage_buffer_8bit_access = caps.storage_buffer_8bit_access,
      .uniform_and_storage_buffer_8bit_access =
         caps.uniform_and_storage_buffer_8bit_access,
      .shader_buffer_int64_atomics = caps.shader_buffer_int64_atomics,
      .shader_shared_int64_atomics = caps.shader_shared_int64_atomics,
      .scalar_block_layout = caps.scalar_block_layout,
      .uniform_buffer_standard_layout = caps.uniform_buffer_standard_layout,
      .shader_subgroup_extended_types = caps.shader_subgroup_extended_types,
      .subgroup_size_control = caps.subgroup_size_control,
      .compute_full_subgroups = caps.compute_full_subgroups,
      .shader_integer_dot_product = caps.shader_integer_dot_product,
      .shader_demote_to_helper_invocation =
         caps.shader_demote_to_helper_invocation,
      .compute_derivative_group_linear = caps.compute_derivative_group_linear,
      .compute_derivative_group_quads = caps.compute_derivative_group_quads,
      .shader_image_int64_atomics = caps.shader_image_int64_atomics,
      .shader_maximal_reconvergence = caps.shader_maximal_reconvergence,
      .shader_quad_control = caps.shader_quad_control,
      .shader_storage_image_multisample = caps.shader_storage_image_multisample,
      .shader_draw_parameters = caps.shader_draw_parameters,
      .maintenance8 = caps.maintenance8,
      .maintenance9 = caps.maintenance9,
      .fragment_shader_barycentric = caps.fragment_shader_barycentric,
      .long_vector = caps.long_vector,
      .max_vector_components = caps.max_vector_components,
      .storage_image_sample_counts = caps.storage_image_sample_counts,
      .sampled_image_color_sample_counts =
         caps.sampled_image_color_sample_counts,
      .min_subgroup_size = caps.min_subgroup_size,
      .max_subgroup_size = caps.max_subgroup_size,
      .required_subgroup_size_in_compute =
         caps.required_subgroup_size_in_compute,
      .subgroup_supported_stages = caps.subgroup_supported_stages,
      .subgroup_supported_operations = caps.subgroup_supported_operations,
      .denorm_behavior_independence = caps.denorm_behavior_independence,
      .shader_denorm_preserve_float32 =
         caps.shader_denorm_preserve_float32,
      .shader_denorm_flush_to_zero_float32 =
         caps.shader_denorm_flush_to_zero_float32,
   };
   return true;
}

/* 适配器的硬件事实：经设备上的适配器指针读打开适配器时的快照（d3d12_adapter.h
 * 的 d3d12_adapter_hw），与 pfnGetCaps 回答着色器模型用的是同一份。 */
static bool
d3d12_panvk_adapter_hw(struct d3d12_device *dev,
                       struct d3d12_caps_adapter_hw *out)
{
   return d3d12_adapter_hw(dev->adapter, out);
}

/* 管线一节的着色器注释一项：把前端的段表与 sink 转给 PanVK 一侧，返回码按
 * d3d12_panvk_hr 折算。原型的签名与定义、装表三处由编译期核对（定义在本文件，
 * 装表在下面的 d3d12_panvk_shader_backend，成员类型在 d3d12_shader_backend.h）。
 *
 * 两侧不共用头文件：pipeline 指向前端的 struct d3d12_shader_comment_pipeline
 * （d3d12_shader_comment.h），PanVK 收它自己的同形结构 struct
 * panvk_d3d12_comment_pipeline 与 struct panvk_d3d12_comment_sink（panvk_d3d12.h）。
 * 这里把段表逐字段换算到栈上的数组（长度 D3D12_SHADER_COMMENT_STAGES），sink 的
 * context 与三个回调直接赋值：回调签名不一致时赋值编译失败，起核对作用。
 *
 * pipeline、sink、段表为空或段数为 0 时原样（空的仍是空）转给 PanVK，由它写现有的
 * 参数拒绝行。只有段数超过 D3D12_SHADER_COMMENT_STAGES（栈上的数组放不下）时在
 * 这里拒绝：写一行原因、返回 E_FAIL。 */
HRESULT
d3d12_panvk_pipeline_describe(struct d3d12_device *dev, void *pipeline,
                              struct d3d12_shader_comment_sink *sink);

HRESULT
d3d12_panvk_pipeline_describe(struct d3d12_device *dev, void *pipeline,
                              struct d3d12_shader_comment_sink *sink)
{
   const struct d3d12_shader_comment_pipeline *src = pipeline;
   struct panvk_d3d12_comment_stage stages[D3D12_SHADER_COMMENT_STAGES];
   struct panvk_d3d12_comment_pipeline pvk_pipeline;
   struct panvk_d3d12_comment_sink pvk_sink;
   unsigned i;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (src != NULL && src->stage_count > D3D12_SHADER_COMMENT_STAGES) {
      D3D12_LOG_ONCE("too many comment stages",
                     "%s: pipeline %p has %u stages, the stage table holds at "
                     "most %u, return E_FAIL (0x80004005)",
                     __func__, pipeline, src->stage_count,
                     (unsigned)D3D12_SHADER_COMMENT_STAGES);
      return E_FAIL;
   }

   memset(&pvk_pipeline, 0, sizeof(pvk_pipeline));
   if (src != NULL) {
      pvk_pipeline.stage_count = src->stage_count;
      if (src->stages != NULL) {
         for (i = 0; i < src->stage_count; i++) {
            stages[i].name = src->stages[i].name;
            stages[i].hash = src->stages[i].hash;
            stages[i].shader = src->stages[i].shader;
         }
         pvk_pipeline.stages = stages;
      }
   }

   memset(&pvk_sink, 0, sizeof(pvk_sink));
   if (sink != NULL) {
      pvk_sink.context = sink->context;
      pvk_sink.stage = sink->stage;
      pvk_sink.stat = sink->stat;
      pvk_sink.assembly = sink->assembly;
   }

   return d3d12_panvk_hr(panvk_d3d12_internal_pipeline_describe(
      dev->logical_device, src != NULL ? &pvk_pipeline : NULL,
      sink != NULL ? &pvk_sink : NULL));
}

/* 命令一节的强制采样数一项：把这一次绘制用的取值录进 PanVK 的命令缓冲。入口定义
 * 在 PanVK 一侧的 panvk_d3d12_cmd_shader.c（按 v10 的命令缓冲布局写），本函数只
 * 判设备在不在、把 VkResult 折算成 HRESULT，与其他命令项的写法相同。 */
static HRESULT
d3d12_panvk_cmd_set_forced_sample_count(struct d3d12_device *dev, void *cmdbuf,
                                        uint32_t count)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_forced_sample_count(
      dev->logical_device, cmdbuf, count));
}

/* 命令一节的呈现次序一项：把命令缓冲切到三流模式（Blt 呈现的次序契约，见
 * d3d12_present_backend.h 的 cmd_present_order）。入口定义在 PanVK 一侧的
 * panvk_d3d12_cmd_shader.c（按 v10 的命令缓冲布局写），本函数只判设备在不在、
 * 把 VkResult 折算成 HRESULT。 */
static HRESULT
d3d12_panvk_cmd_present_order(struct d3d12_device *dev, void *cmdbuf)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(
      panvk_d3d12_internal_cmd_present_order(dev->logical_device, cmdbuf));
}

/* 一条 PanVK 队列的完成时间线在 value_in 处的 WDDM 监视栅栏与点。取法与
 * panvk_d3d12_sparse.c 的 sparse_queue_sync_point 相同：页表更新等的、提交信号的
 * 都是这块栅栏。取不到时回假。 */
static bool
d3d12_panvk_queue_timeline(struct panvk_d3d12_queue *queue, uint64_t value_in,
                           struct pan_wddm_fence *out_fence,
                           uint64_t *out_value)
{
   const VkSemaphore completion = panvk_d3d12_internal_queue_completion(queue);
   struct vk_wddm_sync *wsync = NULL;
   VkResult result;

   if (completion == VK_NULL_HANDLE)
      return false;

   VK_FROM_HANDLE(vk_semaphore, sem, completion);

   result = vk_wddm_sync_resolve(vk_semaphore_get_active_sync(sem), value_in,
                                 &wsync, out_value);
   if (result != VK_SUCCESS || wsync == NULL)
      return false;
   *out_fence = wsync->fence;
   return true;
}

/* 对外的取栅栏入口（声明在 d3d12_video_backend.h）：视频一侧 GPU 等 3D 队列的完成
 * 时间线时用，取法与本文件的跨队列等待相同，不另写一份。 */
bool
d3d12_panvk_queue_completion_fence(void *backend_queue, uint64_t point,
                                   struct pan_wddm_fence *out_fence,
                                   uint64_t *out_value)
{
   if (backend_queue == NULL || out_fence == NULL || out_value == NULL)
      return false;
   return d3d12_panvk_queue_timeline(backend_queue, point, out_fence,
                                     out_value);
}

/* 后端表队列一节的 queue_gpu_wait_queue（说明见 d3d12_device_backend.h 的同名成员）：在
 * queue 的内核上下文上 GPU 等 other 的完成时间线到达 point，再在同一上下文上 GPU
 * 信号 queue 自己的完成时间线到 *inout_point + 1。
 *
 * 依据：页表更新"executed on the GPU only after the associated rendering context
 * signaled FenceValue for the specified monitored fence object"
 * [参考: ext-src/ms-ddi-updategpuva/nc-d3dumddi-pfnd3dddi_updategpuvirtualaddresscb.md:53]。
 * 页表更新由分页上下文执行，不经过渲染上下文里的 GPU 等待；渲染上下文在等待之后
 * 信号的点作 queue 此后页表更新的 FenceValue，页表更新才排在等待之后。信号的值
 * 写回 PanVK 队列的下一个信号点（panvk_d3d12_internal_queue_note_sparse_done：
 * 只增不减地推进 queue->point），下一次提交从它加一。
 *
 * D3D12 传输上 GPU 等待与 GPU 信号不要求在队列的建立区段内（只有建上下文要求，
 * pan_wddm_xport_d3d12.c 的 d12_create_context_virtual）。 */
static HRESULT
d3d12_panvk_queue_gpu_wait_queue(struct d3d12_device *dev, void *queue,
                                 void *other, uint64_t point,
                                 uint64_t *inout_point)
{
   struct panvk_d3d12_queue *self = queue;
   struct panvk_d3d12_queue *peer = other;
   struct pan_wddm_fence peer_fence;
   struct pan_wddm_fence self_fence;
   struct pan_kmod_dev *kmod;
   uint64_t peer_value = 0;
   uint64_t self_value = 0;
   uint32_t group;
   VkResult result;
   int ret;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (self == NULL || peer == NULL || inout_point == NULL || self == peer) {
      d3d12_log_once(__func__, "args",
                     "queue GPU wait refused: queue %p, other queue %p, point "
                     "%llu, inout_point is %s: both queues must be given and "
                     "differ, return E_INVALIDARG (0x80070057)", queue, other,
                     (unsigned long long)point,
                     inout_point == NULL ? "NULL" : "valid");
      return E_INVALIDARG;
   }
   if (point == 0)
      return S_OK;
   /* 已到点时不发等待与信号。 */
   result = panvk_d3d12_internal_queue_wait(peer, point, 0);
   if (result == VK_SUCCESS)
      return S_OK;
   if (result == VK_ERROR_DEVICE_LOST)
      return DXGI_ERROR_DEVICE_REMOVED;

   group = panvk_d3d12_internal_queue_group_handle(self);
   if (group == 0 ||
       !d3d12_panvk_queue_timeline(peer, point, &peer_fence, &peer_value) ||
       !d3d12_panvk_queue_timeline(self, *inout_point + 1, &self_fence,
                                   &self_value)) {
      d3d12_log_once(__func__, "timeline",
                     "queue GPU wait refused: queue %p (kernel context %u) "
                     "waits for point %llu of queue %p: a kernel context or a "
                     "completion timeline cannot be resolved, return E_FAIL "
                     "(0x80004005)", queue, group, (unsigned long long)point,
                     other);
      return E_FAIL;
   }

   kmod = dev->logical_device->kmod.dev;
   ret = pan_wddm_fence_wait_from_gpu(kmod, group, 1, &peer_fence, &peer_value);
   if (ret != 0) {
      d3d12_log_once(__func__, "wait",
                     "queue GPU wait failed: queue %p (kernel context %u) waits "
                     "for fence 0x%x of queue %p to reach %llu: return %d, "
                     "HRESULT 0x%08lx", queue, group, peer_fence.handle, other,
                     (unsigned long long)peer_value, ret,
                     (unsigned long)(ret == -ENODEV ? DXGI_ERROR_DEVICE_REMOVED
                                                    : E_FAIL));
      return ret == -ENODEV ? DXGI_ERROR_DEVICE_REMOVED : E_FAIL;
   }
   ret = pan_wddm_fence_signal_from_gpu(kmod, group, &self_fence, self_value);
   if (ret != 0) {
      d3d12_log_once(__func__, "signal",
                     "queue GPU wait: the wait of queue %p (kernel context %u) "
                     "for point %llu of queue %p is queued, but signalling its "
                     "own fence 0x%x to %llu failed: return %d, HRESULT "
                     "0x%08lx; later page table updates of this queue are not "
                     "ordered after the wait", queue, group,
                     (unsigned long long)point, other, self_fence.handle,
                     (unsigned long long)self_value, ret,
                     (unsigned long)(ret == -ENODEV ? DXGI_ERROR_DEVICE_REMOVED
                                                    : E_FAIL));
      return ret == -ENODEV ? DXGI_ERROR_DEVICE_REMOVED : E_FAIL;
   }
   panvk_d3d12_internal_queue_note_sparse_done(self, *inout_point + 1);
   *inout_point += 1;
   return S_OK;
}

/* ---- 光线追踪一节（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）--------------- */

/* 中立编号与 Vulkan 枚举的同值核对：取值表见 expect.txt 的 flags、vertex formats
 * 与 index formats 几节（d3d12_rt_rules.h 的文件头写明两边同值的依据），PanVK 一
 * 侧的同值核对在 panvk_d3d12_rt.c。两侧是无关联的枚举，比较按无符号整数断言
 * （直接比较两种枚举会被 -Wenum-compare 记为警告）。 */
#define D3D12_RT_ASSERT_EQ(a, b)                                               \
   _Static_assert((unsigned long long)(a) == (unsigned long long)(b),          \
                  #a " == " #b)

D3D12_RT_ASSERT_EQ(D3D12_RT_STRUCTURE_TOP_LEVEL,
                   VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                   VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_GEOMETRY_TRIANGLES, VK_GEOMETRY_TYPE_TRIANGLES_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_GEOMETRY_PROCEDURAL_PRIMITIVE_AABBS,
                   VK_GEOMETRY_TYPE_AABBS_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_VERTEX_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED);
D3D12_RT_ASSERT_EQ(D3D12_RT_VERTEX_FORMAT_R32G32_FLOAT, VK_FORMAT_R32G32_SFLOAT);
D3D12_RT_ASSERT_EQ(D3D12_RT_VERTEX_FORMAT_R32G32B32_FLOAT,
                   VK_FORMAT_R32G32B32_SFLOAT);
D3D12_RT_ASSERT_EQ(D3D12_RT_VERTEX_FORMAT_A2B10G10R10_UNORM_PACK32,
                   VK_FORMAT_A2B10G10R10_UNORM_PACK32);
D3D12_RT_ASSERT_EQ(D3D12_RT_INDEX_TYPE_NONE, VK_INDEX_TYPE_NONE_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_INDEX_TYPE_UINT16, VK_INDEX_TYPE_UINT16);
D3D12_RT_ASSERT_EQ(D3D12_RT_INDEX_TYPE_UINT32, VK_INDEX_TYPE_UINT32);
D3D12_RT_ASSERT_EQ(D3D12_RT_BUILD_FLAG_ALLOW_UPDATE,
                   VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_BUILD_FLAG_ALLOW_COMPACTION,
                   VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_BUILD_FLAG_PREFER_FAST_TRACE,
                   VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_BUILD_FLAG_PREFER_FAST_BUILD,
                   VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_BUILD_FLAG_MINIMIZE_MEMORY,
                   VK_BUILD_ACCELERATION_STRUCTURE_LOW_MEMORY_BIT_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_GEOMETRY_FLAG_OPAQUE, VK_GEOMETRY_OPAQUE_BIT_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION,
                   VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR);
/* OMM 的两个构建标志与实例标志的两个位（T89）：D3D12 与 Vulkan 同位，取值原值
 * 下传。构建标志 0x100（ALLOW_DATA_ACCESS）不在这里：它不是 Vulkan 的第 8 位，
 * 前端直接拒绝（d3d12_rt_rules.h 的标志表）。 */
D3D12_RT_ASSERT_EQ(D3D12_RT_BUILD_FLAG_ALLOW_OMM_UPDATE,
                   VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_OPACITY_MICROMAP_UPDATE_BIT_EXT);
D3D12_RT_ASSERT_EQ(D3D12_RT_BUILD_FLAG_ALLOW_DISABLE_OMMS,
                   VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_DISABLE_OPACITY_MICROMAPS_BIT_EXT);
D3D12_RT_ASSERT_EQ(D3D12_RT_INSTANCE_FLAG_FORCE_OMM_2_STATE,
                   VK_GEOMETRY_INSTANCE_FORCE_OPACITY_MICROMAP_2_STATE_BIT_EXT);
D3D12_RT_ASSERT_EQ(D3D12_RT_INSTANCE_FLAG_DISABLE_OMMS,
                   VK_GEOMETRY_INSTANCE_DISABLE_OPACITY_MICROMAPS_BIT_EXT);
D3D12_RT_ASSERT_EQ(D3D12_RT_COPY_MODE_CLONE,
                   VK_COPY_ACCELERATION_STRUCTURE_MODE_CLONE_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_COPY_MODE_COMPACT,
                   VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_COPY_MODE_SERIALIZE,
                   VK_COPY_ACCELERATION_STRUCTURE_MODE_SERIALIZE_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_COPY_MODE_DESERIALIZE,
                   VK_COPY_ACCELERATION_STRUCTURE_MODE_DESERIALIZE_KHR);
D3D12_RT_ASSERT_EQ(D3D12_RT_DRIVER_IDENTIFIER_SIZE,
                   D3D12_RT_IDENTIFIER_BYTES);

/* 一份中立几何换出 PanVK 一侧的同形结构：编号原值取，逐字段换算。OMM 链接的六个
 * 字段按地址原值交（D3D12 一侧按地址交 OMM 数组，PanVK 内部不为它建
 * VkMicromapEXT 对象，设计第 8 条）。 */
static struct panvk_d3d12_rt_geometry
d3d12_panvk_rt_geometry(const struct d3d12_rt_geometry *g)
{
   return (struct panvk_d3d12_rt_geometry){
      .type = g->type,
      .flags = g->flags,
      .vertex_format = g->vertex_format,
      .vertex_stride = g->vertex_stride,
      .vertex_count = g->vertex_count,
      .vertex_address = g->vertex_address,
      .index_type = g->index_type,
      .index_address = g->index_address,
      .transform_address = g->transform_address,
      .aabb_stride = g->aabb_stride,
      .aabb_address = g->aabb_address,
      .primitive_count = g->primitive_count,
      .max_vertex = g->max_vertex,
      .omm_linked = g->omm_linked,
      .omm_array_address = g->omm_array_address,
      .omm_index_address = g->omm_index_address,
      .omm_index_stride = g->omm_index_stride,
      .omm_index_type = (unsigned)g->omm_index_type,
      .omm_base_location = g->omm_base_location,
   };
}

/* 中立构建描述换出 PanVK 一侧的同形结构。几何数组由调用方提供（个数按换出
 * 描述的 geometry_count，只在调用期间读取）。 */
static struct panvk_d3d12_rt_build_desc
d3d12_panvk_rt_build_desc(const struct d3d12_rt_build_desc *desc,
                          struct panvk_d3d12_rt_geometry *geoms)
{
   struct panvk_d3d12_rt_build_desc out = {
      .type = desc->type,
      .flags = desc->flags,
      .update = desc->update,
      .geometry_count = desc->geometry_count,
      .instance_count = desc->instance_count,
      .instance_address = desc->instance_address,
      .instance_array_of_pointers = desc->instance_array_of_pointers,
   };

   for (uint32_t i = 0; i < desc->geometry_count; i++)
      geoms[i] = d3d12_panvk_rt_geometry(&desc->geometries[i]);
   out.geometries = desc->geometry_count > 0 ? geoms : NULL;

   return out;
}

/* 前端加速结构的位置换出 PanVK 一侧的：缓冲句柄经不透明指针的换算宏。 */
static struct panvk_d3d12_rt_as_location
d3d12_panvk_rt_loc(const struct d3d12_rt_build_loc *loc)
{
   return (struct panvk_d3d12_rt_as_location){
      .buffer = D3D12_PANVK_TO_VK(VkBuffer, loc->buffer),
      .offset = loc->offset,
      .size = loc->size,
   };
}

static HRESULT
d3d12_panvk_rt_build_sizes(struct d3d12_device *dev,
                           const struct d3d12_rt_build_desc *desc,
                           struct d3d12_rt_build_sizes *out_sizes)
{
   struct panvk_d3d12_rt_geometry *geoms;
   struct panvk_d3d12_rt_build_desc vk_desc;
   struct panvk_d3d12_rt_build_sizes vk_sizes;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (desc == NULL || out_sizes == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the raytracing build sizes query refused: desc is "
                     "%s, out_sizes is %s, return E_FAIL (0x80004005)",
                     __func__, desc == NULL ? "NULL" : "given",
                     out_sizes == NULL ? "NULL" : "given");
      return E_FAIL;
   }

   /* 几何数组在中立描述换出时逐份换算（个数是这份描述的几何个数，只在调用
    * 期间读取）。 */
   geoms = malloc(sizeof(*geoms) * (desc->geometry_count > 0
                                       ? desc->geometry_count
                                       : 1u));
   if (geoms == NULL)
      return E_OUTOFMEMORY;

   vk_desc = d3d12_panvk_rt_build_desc(desc, geoms);
   if (!panvk_d3d12_internal_rt_build_sizes(dev->logical_device, &vk_desc,
                                            &vk_sizes)) {
      /* 原因由 PanVK 一侧写出；本表只回答返回码，三项照 PanVK 一侧写回的取值
       * （失败时是三个 0）。 */
      out_sizes->result_size = vk_sizes.result_size;
      out_sizes->build_scratch_size = vk_sizes.build_scratch_size;
      out_sizes->update_scratch_size = vk_sizes.update_scratch_size;
      free(geoms);
      return E_FAIL;
   }

   out_sizes->result_size = vk_sizes.result_size;
   out_sizes->build_scratch_size = vk_sizes.build_scratch_size;
   out_sizes->update_scratch_size = vk_sizes.update_scratch_size;
   free(geoms);
   return S_OK;
}

static HRESULT
d3d12_panvk_cmd_rt_build(struct d3d12_device *dev, void *cmdbuf,
                         uint32_t info_count,
                         const struct d3d12_rt_build_args *infos)
{
   struct panvk_d3d12_rt_build_args *vk_infos;
   struct panvk_d3d12_rt_build_desc *vk_descs;
   struct panvk_d3d12_rt_geometry *geoms;
   struct panvk_d3d12_rt_postbuild_info *vk_pbs;
   uint32_t total_geoms = 0;
   uint32_t total_pbs = 0;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (info_count == 0 || infos == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the raytracing build refused: info count %u, infos "
                     "is %s, return E_FAIL (0x80004005)",
                     __func__, info_count,
                     infos == NULL ? "NULL" : "given");
      return E_FAIL;
   }

   /* 批次数组一次分配：换出的构建参数、每项的换出描述、逐份换算的几何与逐项
    * 换算的内联构建后信息。换出的数组只在调用期间读取。 */
   for (uint32_t i = 0; i < info_count; i++) {
      total_geoms += infos[i].desc != NULL ? infos[i].desc->geometry_count : 0u;
      total_pbs += infos[i].postbuild_count;
   }
   vk_infos = malloc(sizeof(*vk_infos) * info_count +
                     sizeof(*vk_descs) * info_count +
                     sizeof(*geoms) * (total_geoms > 0 ? total_geoms : 1u) +
                     sizeof(*vk_pbs) * (total_pbs > 0 ? total_pbs : 1u));
   if (vk_infos == NULL)
      return E_OUTOFMEMORY;
   vk_descs = (struct panvk_d3d12_rt_build_desc *)(vk_infos + info_count);
   geoms = (struct panvk_d3d12_rt_geometry *)(vk_descs + info_count);
   vk_pbs = (struct panvk_d3d12_rt_postbuild_info *)(geoms +
                                                     (total_geoms > 0
                                                         ? total_geoms
                                                         : 1u));

   for (uint32_t i = 0; i < info_count; i++) {
      uint32_t geom_base = 0;
      uint32_t pb_base = 0;

      for (uint32_t j = 0; j < i; j++) {
         geom_base += infos[j].desc != NULL ? infos[j].desc->geometry_count
                                            : 0u;
         pb_base += infos[j].postbuild_count;
      }
      vk_infos[i] = (struct panvk_d3d12_rt_build_args){
         .dest = d3d12_panvk_rt_loc(&infos[i].dest),
         .scratch = d3d12_panvk_rt_loc(&infos[i].scratch),
         .src = d3d12_panvk_rt_loc(&infos[i].src),
         .postbuild_count = infos[i].postbuild_count,
         .postbuilds = vk_pbs + pb_base,
      };
      for (uint32_t j = 0; j < infos[i].postbuild_count; j++) {
         vk_pbs[pb_base + j] = (struct panvk_d3d12_rt_postbuild_info){
            .info_type = infos[i].postbuilds[j].info_type,
            .dest_buffer =
               D3D12_PANVK_TO_VK(VkBuffer, infos[i].postbuilds[j].dest_buffer),
            .dest_offset = infos[i].postbuilds[j].dest_offset,
         };
      }
      if (infos[i].desc != NULL) {
         vk_descs[i] =
            d3d12_panvk_rt_build_desc(infos[i].desc, geoms + geom_base);
         vk_infos[i].desc = &vk_descs[i];
      }
   }

   hr = d3d12_panvk_hr(panvk_d3d12_internal_cmd_rt_build(
      dev->logical_device, cmdbuf, info_count, vk_infos));
   free(vk_infos);
   return hr;
}

static HRESULT
d3d12_panvk_cmd_rt_copy(struct d3d12_device *dev, void *cmdbuf,
                        const struct d3d12_rt_copy_args *info)
{
   struct panvk_d3d12_rt_copy_args vk_info;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (info == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the raytracing copy refused: info is NULL, return "
                     "E_FAIL (0x80004005)", __func__);
      return E_FAIL;
   }

   vk_info = (struct panvk_d3d12_rt_copy_args){
      .mode = info->mode,
      .src_as = d3d12_panvk_rt_loc(&info->src_as),
      .dst_as = d3d12_panvk_rt_loc(&info->dst_as),
      .src_address = info->src_address,
      .dst_address = info->dst_address,
   };
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_rt_copy(dev->logical_device,
                                                          cmdbuf, &vk_info));
}

static HRESULT
d3d12_panvk_cmd_rt_postbuild_info(struct d3d12_device *dev, void *cmdbuf,
                                  const struct d3d12_rt_postbuild_args *info)
{
   struct panvk_d3d12_rt_as_location *vk_sources = NULL;
   struct panvk_d3d12_rt_postbuild_args vk_info;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (info == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the raytracing postbuild info refused: info is "
                     "NULL, return E_FAIL (0x80004005)", __func__);
      return E_FAIL;
   }

   if (info->source_count > 0) {
      vk_sources = malloc(sizeof(*vk_sources) * info->source_count);
      if (vk_sources == NULL)
         return E_OUTOFMEMORY;
      for (uint32_t i = 0; i < info->source_count; i++)
         vk_sources[i] = d3d12_panvk_rt_loc(&info->sources[i]);
   }

   vk_info = (struct panvk_d3d12_rt_postbuild_args){
      .info_type = info->info_type,
      .dest_buffer = D3D12_PANVK_TO_VK(VkBuffer, info->dest_buffer),
      .dest_offset = info->dest_offset,
      .source_count = info->source_count,
      .sources = vk_sources,
   };
   hr = d3d12_panvk_hr(panvk_d3d12_internal_cmd_rt_postbuild_info(
      dev->logical_device, cmdbuf, &vk_info));
   free(vk_sources);
   return hr;
}

static bool
d3d12_panvk_rt_driver_identifier(struct d3d12_device *dev,
                                 unsigned char out[D3D12_RT_IDENTIFIER_BYTES])
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return false;
   /* 原因由 PanVK 一侧写出；本表只回答真假。 */
   return panvk_d3d12_internal_rt_driver_identifier(dev->logical_device, out);
}

/* OMM 数组的中立描述换出 PanVK 一侧的同形结构：26 个组的项数逐个复制（两侧的
 * 组数由编译期断言核对）。 */
static struct panvk_d3d12_rt_omm_build_desc
d3d12_panvk_rt_omm_build_desc(const struct d3d12_rt_omm_build_desc *desc)
{
   struct panvk_d3d12_rt_omm_build_desc out = {
      .triangle_count = desc->triangle_count,
      .input_buffer = desc->input_buffer,
      .desc_address = desc->desc_address,
      .desc_stride = desc->desc_stride,
   };

   for (uint32_t i = 0; i < PANVK_D3D12_RT_OMM_GROUP_COUNT; i++)
      out.counts[i] = desc->counts[i];
   return out;
}

static HRESULT
d3d12_panvk_rt_omm_build_sizes(struct d3d12_device *dev,
                               const struct d3d12_rt_omm_build_desc *desc,
                               struct d3d12_rt_build_sizes *out_sizes)
{
   struct panvk_d3d12_rt_omm_build_desc vk_desc;
   struct panvk_d3d12_rt_build_sizes vk_sizes;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (desc == NULL || out_sizes == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the opacity micromap build sizes query refused: desc "
                     "is %s, out_sizes is %s, return E_FAIL (0x80004005)",
                     __func__, desc == NULL ? "NULL" : "given",
                     out_sizes == NULL ? "NULL" : "given");
      return E_FAIL;
   }

   vk_desc = d3d12_panvk_rt_omm_build_desc(desc);
   if (!panvk_d3d12_internal_rt_omm_build_sizes(dev->logical_device, &vk_desc,
                                                &vk_sizes)) {
      out_sizes->result_size = vk_sizes.result_size;
      out_sizes->build_scratch_size = vk_sizes.build_scratch_size;
      out_sizes->update_scratch_size = vk_sizes.update_scratch_size;
      return E_FAIL;
   }

   out_sizes->result_size = vk_sizes.result_size;
   out_sizes->build_scratch_size = vk_sizes.build_scratch_size;
   out_sizes->update_scratch_size = vk_sizes.update_scratch_size;
   return S_OK;
}

static HRESULT
d3d12_panvk_cmd_rt_omm_build(struct d3d12_device *dev, void *cmdbuf,
                             const struct d3d12_rt_omm_build_args *info)
{
   struct panvk_d3d12_rt_omm_build_args vk_info;
   struct panvk_d3d12_rt_omm_build_desc vk_desc;
   struct panvk_d3d12_rt_postbuild_info *vk_pbs = NULL;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (info == NULL || info->desc == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the opacity micromap build refused: info is %s, "
                     "desc is %s, return E_FAIL (0x80004005)", __func__,
                     info == NULL ? "NULL" : "given",
                     info == NULL || info->desc == NULL ? "NULL" : "given");
      return E_FAIL;
   }

   if (info->postbuild_count > 0) {
      vk_pbs = malloc(sizeof(*vk_pbs) * info->postbuild_count);
      if (vk_pbs == NULL)
         return E_OUTOFMEMORY;
      for (uint32_t i = 0; i < info->postbuild_count; i++) {
         vk_pbs[i] = (struct panvk_d3d12_rt_postbuild_info){
            .info_type = info->postbuilds[i].info_type,
            .dest_buffer =
               D3D12_PANVK_TO_VK(VkBuffer, info->postbuilds[i].dest_buffer),
            .dest_offset = info->postbuilds[i].dest_offset,
         };
      }
   }

   vk_desc = d3d12_panvk_rt_omm_build_desc(info->desc);
   vk_info = (struct panvk_d3d12_rt_omm_build_args){
      .desc = &vk_desc,
      .dest = d3d12_panvk_rt_loc(&info->dest),
      .scratch = d3d12_panvk_rt_loc(&info->scratch),
      .postbuild_count = info->postbuild_count,
      .postbuilds = vk_pbs,
   };
   hr = d3d12_panvk_hr(panvk_d3d12_internal_cmd_rt_omm_build(
      dev->logical_device, cmdbuf, &vk_info));
   free(vk_pbs);
   return hr;
}

static bool
d3d12_panvk_rt_omm_driver_identifier(
   struct d3d12_device *dev, unsigned char out[D3D12_RT_IDENTIFIER_BYTES])
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return false;
   return panvk_d3d12_internal_rt_omm_driver_identifier(dev->logical_device,
                                                        out);
}

/* ---- 光追管线一节 ---------------------------------------------------------- */

/* OMM 数组一侧的同值核对：组数、魔数与序列化头的字节数两侧各写一份（前端不引
 * bvh/pan_omm.h），取值在这里对上。 */
static_assert(D3D12_RT_OMM_GROUP_COUNT == PANVK_D3D12_RT_OMM_GROUP_COUNT,
              "the opacity micromap group count differs between the front end "
              "and PanVK");
static_assert(D3D12_RT_OMM_INDEX_NONE == PANVK_D3D12_RT_OMM_INDEX_NONE &&
                 D3D12_RT_OMM_INDEX_U8 == PANVK_D3D12_RT_OMM_INDEX_U8 &&
                 D3D12_RT_OMM_INDEX_U16 == PANVK_D3D12_RT_OMM_INDEX_U16 &&
                 D3D12_RT_OMM_INDEX_U32 == PANVK_D3D12_RT_OMM_INDEX_U32,
              "the opacity micromap index types differ between the front end "
              "and the PanVK mirror (PAN_OMM_INDEX_* in bvh/pan_bvh.h is "
              "checked on the PanVK side)");
static_assert(D3D12_RT_OMM_MAGIC == 0x314d4d4fu,
              "the opacity micromap magic differs from bvh/pan_omm.h");
static_assert(D3D12_RT_OMM_SERIALIZATION_HEADER_SIZE == 56,
              "the D3D12 opacity micromap serialization header is 56 bytes");

/* 中立编号与 PanVK 一侧的同值核对：两侧不共用头文件（前端不引 Vulkan 头），取值的
 * 相等在这里成立，转接按原值复制。四套布局的个数、组句柄的字节数、没有该阶段的下标
 * 与组里着色器的四个编号各核一遍。组里着色器一项还要是 3：取栈大小一项按它判表项是
 * 否越界，两侧的范围同为 0～3。 */
static_assert(D3D12_RT_PIPELINE_SET_COUNT == PANVK_D3D12_BINDING_LAYOUT_COUNT,
              "the four descriptor set layouts match PanVK");
/* 状态对象按四个 8 字节句柄的镜像取这份结构（d3d12_rt_state_object.c 的
 * struct d3d12_rt_set_layouts）：非分派句柄在 64 位目标上是指针，在 32 位目标上是
 * uint64_t，两种目标上都是 8 字节。 */
static_assert(sizeof(VkDescriptorSetLayout) == sizeof(uint64_t),
              "a descriptor set layout handle is 8 bytes on every target");
static_assert(sizeof(struct panvk_d3d12_binding_layouts) ==
                 D3D12_RT_PIPELINE_SET_COUNT * sizeof(uint64_t),
              "the binding layouts are four 8-byte handles");
static_assert(D3D12_RT_IDENTIFIER_BYTES == PANVK_D3D12_RT_GROUP_HANDLE_BYTES,
              "the shader identifier is the PanVK shader group handle");
static_assert(D3D12_RT_SHADER_UNUSED == PANVK_D3D12_RT_SHADER_UNUSED,
              "the unused stage index matches PanVK");
static_assert((int)D3D12_RT_GROUP_SHADER_GENERAL ==
                 (int)VK_SHADER_GROUP_SHADER_GENERAL_KHR,
              "the group shader general matches Vulkan");
static_assert((int)D3D12_RT_GROUP_SHADER_ANY_HIT ==
                 (int)VK_SHADER_GROUP_SHADER_ANY_HIT_KHR,
              "the group shader any hit matches Vulkan");
static_assert((int)D3D12_RT_GROUP_SHADER_CLOSEST_HIT ==
                 (int)VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR,
              "the group shader closest hit matches Vulkan");
static_assert((int)D3D12_RT_GROUP_SHADER_INTERSECTION ==
                 (int)VK_SHADER_GROUP_SHADER_INTERSECTION_KHR,
              "the group shader intersection matches Vulkan");
static_assert((int)D3D12_RT_GROUP_SHADER_INTERSECTION == 3,
              "the group shader range is 0 to 3");
/* 建管线带的三位置取 Vulkan 的值：管线配置的两个跳过图元标志原样或进建管线的
 * flags，不经换算；不透明度微图一项在 D3D12 是 0x400、在 Vulkan 是 bit 24，前端按
 * 名字换成这里的 Vulkan 位（d3d12_rt_state_object.c 的 rtso_create_flags），所以
 * 这一条相等断言核对的是换算之后的中立编号与 Vulkan 位同值。 */
static_assert(D3D12_RT_CREATE_SKIP_TRIANGLES ==
                 VK_PIPELINE_CREATE_RAY_TRACING_SKIP_TRIANGLES_BIT_KHR,
              "the skip triangles bit matches Vulkan");
static_assert(D3D12_RT_CREATE_SKIP_AABBS ==
                 VK_PIPELINE_CREATE_RAY_TRACING_SKIP_AABBS_BIT_KHR,
              "the skip aabbs bit matches Vulkan");
static_assert(D3D12_RT_CREATE_OPACITY_MICROMAP ==
                 VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT,
              "the opacity micromap bit matches Vulkan");

/* 一个阶段按字段换出 PanVK 一侧的同形结构（码流与入口名按原指针交，只在调用期间
 * 读取）。 */
static struct panvk_d3d12_rt_stage
d3d12_panvk_rt_pipeline_stage(const struct d3d12_rt_stage *stage)
{
   return (struct panvk_d3d12_rt_stage){
      .stage = stage->stage,
      .spirv = stage->spirv,
      .spirv_size = (size_t)stage->spirv_size,
      .entry_point = stage->entry_point,
   };
}

/* 一个组按字段换出。 */
static struct panvk_d3d12_rt_group
d3d12_panvk_rt_pipeline_group(const struct d3d12_rt_group *group)
{
   return (struct panvk_d3d12_rt_group){
      .type = group->type,
      .general = group->general,
      .closest_hit = group->closest_hit,
      .any_hit = group->any_hit,
      .intersection = group->intersection,
   };
}

static HRESULT
d3d12_panvk_rt_pipeline_create(struct d3d12_device *dev,
                               const struct d3d12_rt_pipeline_desc *desc,
                               void **out_pipeline)
{
   struct panvk_d3d12_rt_pipeline_desc vk_desc;
   struct panvk_d3d12_rt_stage *stages = NULL;
   struct panvk_d3d12_rt_group *groups = NULL;
   VkPipeline *libraries = NULL;
   VkPipeline pipeline = VK_NULL_HANDLE;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (out_pipeline != NULL)
      *out_pipeline = NULL;
   if (desc == NULL || out_pipeline == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the ray tracing pipeline create refused: desc is "
                     "%s, out_pipeline is %s, return E_FAIL (0x80004005)",
                     __func__, desc == NULL ? "NULL" : "given",
                     out_pipeline == NULL ? "NULL" : "given");
      return E_FAIL;
   }

   /* 阶段、组与库一次分配，逐项按字段换出；数组只在转交期间读取。 */
   const size_t stage_bytes =
      desc->stage_count * sizeof(*stages);
   const size_t group_bytes =
      desc->group_count * sizeof(*groups);
   const size_t library_bytes =
      desc->library_count * sizeof(*libraries);
   const size_t alloc_size = stage_bytes + group_bytes + library_bytes;
   void *block = NULL;

   if (alloc_size > 0) {
      block = malloc(alloc_size);
      if (block == NULL) {
         d3d12_log_once(__func__, "alloc",
                        "%s: the ray tracing pipeline create refused: %zu "
                        "byte(s) for %u stage(s), %u group(s) and %u "
                        "library(ies) could not be allocated, return "
                        "E_OUTOFMEMORY (0x8007000e)",
                        __func__, alloc_size, desc->stage_count,
                        desc->group_count, desc->library_count);
         return E_OUTOFMEMORY;
      }

      stages = (struct panvk_d3d12_rt_stage *)block;
      groups = (struct panvk_d3d12_rt_group *)((char *)block + stage_bytes);
      libraries = (VkPipeline *)((char *)block + stage_bytes + group_bytes);

      for (uint32_t i = 0; i < desc->stage_count; i++)
         stages[i] = d3d12_panvk_rt_pipeline_stage(&desc->stages[i]);
      for (uint32_t i = 0; i < desc->group_count; i++)
         groups[i] = d3d12_panvk_rt_pipeline_group(&desc->groups[i]);
      for (uint32_t i = 0; i < desc->library_count; i++)
         libraries[i] = D3D12_PANVK_TO_VK(VkPipeline, desc->libraries[i]);
   }

   vk_desc = (struct panvk_d3d12_rt_pipeline_desc){
      .stage_count = desc->stage_count,
      .stages = stages,
      .group_count = desc->group_count,
      .groups = groups,
      .max_recursion_depth = desc->max_recursion_depth,
      .is_library = desc->is_library,
      .library_count = desc->library_count,
      .libraries = libraries,
      .push_constant_size = desc->push_constant_size,
      .max_payload_size = desc->max_payload_size,
      .max_hit_attribute_size = desc->max_hit_attribute_size,
      .create_flags = desc->create_flags,
   };

   for (unsigned i = 0; i < D3D12_RT_PIPELINE_SET_COUNT; i++)
      vk_desc.set_layouts[i] =
         D3D12_PANVK_TO_VK(VkDescriptorSetLayout, desc->set_layouts[i]);

   hr = d3d12_panvk_hr(panvk_d3d12_internal_rt_pipeline_create(
      dev->logical_device, &vk_desc, &pipeline));

   /* 转交成功时管线在 PanVK 一侧建好，句柄换成前端的不透明指针。 */
   if (SUCCEEDED(hr))
      *out_pipeline = D3D12_PANVK_FROM_VK(pipeline);

   free(block);
   return hr;
}

static HRESULT
d3d12_panvk_rt_pipeline_group_handles(struct d3d12_device *dev, void *pipeline,
                                      uint32_t first_group,
                                      uint32_t group_count, void *data,
                                      uint32_t data_size)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (pipeline == NULL || group_count == 0 || data == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the shader group handle query refused: pipeline is "
                     "%p, group count %u, data is %p, return E_FAIL "
                     "(0x80004005)",
                     __func__, pipeline, group_count, data);
      return E_FAIL;
   }

   /* 原因由 PanVK 一侧写出；本表只回答返回码。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_rt_pipeline_group_handles(
      dev->logical_device, D3D12_PANVK_TO_VK(VkPipeline, pipeline),
      first_group, group_count, (size_t)data_size, data));
}

static uint64_t
d3d12_panvk_rt_pipeline_group_stack_size(struct d3d12_device *dev,
                                         void *pipeline, uint32_t group,
                                         unsigned group_shader)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return 0;
   if (pipeline == NULL ||
       group_shader > (unsigned)D3D12_RT_GROUP_SHADER_INTERSECTION) {
      d3d12_log_once(__func__, "args",
                     "%s: the shader group stack size query answered 0: "
                     "pipeline is %p, group %u, shader kind %u (expected 0 to "
                     "%d)",
                     __func__, pipeline, group, group_shader,
                     (int)D3D12_RT_GROUP_SHADER_INTERSECTION);
      return 0;
   }

   /* 取不到的原因由 PanVK 一侧写出；本表只回答字节数。 */
   return (uint64_t)panvk_d3d12_internal_rt_pipeline_group_stack_size(
      dev->logical_device, D3D12_PANVK_TO_VK(VkPipeline, pipeline), group,
      (VkShaderGroupShaderKHR)group_shader);
}

static void
d3d12_panvk_rt_pipeline_destroy(struct d3d12_device *dev, void *pipeline)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return;

   panvk_d3d12_internal_rt_pipeline_destroy(
      dev->logical_device, D3D12_PANVK_TO_VK(VkPipeline, pipeline));
}

/* 一块着色器表按字段换出 PanVK 一侧的同形结构（三个字段一一对应）。 */
static struct panvk_d3d12_rt_region
d3d12_panvk_rt_region(const struct d3d12_rt_region *region)
{
   return (struct panvk_d3d12_rt_region){
      .address = region->address,
      .size = region->size,
      .stride = region->stride,
   };
}

static HRESULT
d3d12_panvk_cmd_bind_rt_pipeline(struct d3d12_device *dev, void *cmdbuf,
                                void *pipeline)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (cmdbuf == NULL || pipeline == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the ray tracing pipeline bind refused: command "
                     "buffer is %p, pipeline is %p, return E_FAIL "
                     "(0x80004005)",
                     __func__, cmdbuf, pipeline);
      return E_FAIL;
   }

   /* 原因由 PanVK 一侧写出；本表只回答返回码。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_bind_rt_pipeline(
      dev->logical_device, D3D12_PANVK_TO_VK(VkCommandBuffer, cmdbuf),
      D3D12_PANVK_TO_VK(VkPipeline, pipeline)));
}

static HRESULT
d3d12_panvk_cmd_set_rt_stack_size(struct d3d12_device *dev, void *cmdbuf,
                                 uint32_t stack_size)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (cmdbuf == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the ray tracing pipeline stack size set refused: "
                     "command buffer is NULL, stack size %u byte(s), return "
                     "E_FAIL (0x80004005)",
                     __func__, stack_size);
      return E_FAIL;
   }

   /* 原因由 PanVK 一侧写出；本表只回答返回码。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_rt_stack_size(
      dev->logical_device, D3D12_PANVK_TO_VK(VkCommandBuffer, cmdbuf),
      stack_size));
}

static HRESULT
d3d12_panvk_cmd_trace_rays(struct d3d12_device *dev, void *cmdbuf,
                          const struct d3d12_rt_trace_rays *desc)
{
   struct panvk_d3d12_rt_trace_rays vk_desc;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (cmdbuf == NULL || desc == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the ray tracing dispatch refused: command buffer is "
                     "%p, desc is %p, return E_FAIL (0x80004005)",
                     __func__, cmdbuf, (const void *)desc);
      return E_FAIL;
   }

   /* 四块着色器表与三维原样换出：光线生成区的步长由 PanVK 一侧取它的大小。 */
   vk_desc = (struct panvk_d3d12_rt_trace_rays){
      .raygen = d3d12_panvk_rt_region(&desc->raygen),
      .miss = d3d12_panvk_rt_region(&desc->miss),
      .hit = d3d12_panvk_rt_region(&desc->hit),
      .callable = d3d12_panvk_rt_region(&desc->callable),
      .width = desc->width,
      .height = desc->height,
      .depth = desc->depth,
   };

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_trace_rays(
      dev->logical_device, D3D12_PANVK_TO_VK(VkCommandBuffer, cmdbuf),
      &vk_desc));
}

static HRESULT
d3d12_panvk_cmd_trace_rays_indirect2(struct d3d12_device *dev, void *cmdbuf,
                                     void *buffer, uint64_t offset)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (cmdbuf == NULL || buffer == NULL) {
      d3d12_log_once(__func__, "args",
                     "%s: the indirect ray tracing dispatch refused: command "
                     "buffer is %p, buffer is %p, offset 0x%llx, return E_FAIL "
                     "(0x80004005)",
                     __func__, cmdbuf, buffer, (unsigned long long)offset);
      return E_FAIL;
   }

   /* 原因由 PanVK 一侧写出（缓冲的地址取不到、扩展或特性没有启用）；本表只回答
    * 返回码。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_trace_rays_indirect2(
      dev->logical_device, D3D12_PANVK_TO_VK(VkCommandBuffer, cmdbuf),
      D3D12_PANVK_TO_VK(VkBuffer, buffer), offset));
}

/* 间接执行改状态的光线追踪派发：补丁描述经 d3d12_panvk_istat_desc 换成 PanVK 一侧
 * 的一份（与计算、绘制、网格三项同一个函数），两个缓冲按 VkBuffer 转交。desc 与它
 * 指向的表只在本次调用期间读取；desc 为空时按空指针交下去，由 PanVK 一侧写原因
 * 拒绝。 */
static HRESULT
d3d12_panvk_cmd_trace_rays_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
   uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count, const struct d3d12_istat_desc *desc)
{
   struct panvk_d3d12_istat_desc vk_desc;
   const struct panvk_d3d12_istat_desc *vk_desc_ptr = NULL;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (desc != NULL) {
      vk_desc = d3d12_panvk_istat_desc(desc);
      vk_desc_ptr = &vk_desc;
   }

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_trace_rays_indirect_state(
      dev->logical_device, D3D12_PANVK_TO_VK(VkCommandBuffer, cmdbuf),
      D3D12_PANVK_TO_VK(VkBuffer, args_buffer), args_offset, args_stride,
      D3D12_PANVK_TO_VK(VkBuffer, buffer), offset, stride, max_count,
      vk_desc_ptr));
}

/* 后端表按域的五个子表（各自的头见 d3d12_device_backend.h 主表里五个子表指针前的
 * 说明）。各行从主表的初始化原样挪来；实例不给 extern，单测经
 * d3d12_device_backend_panvk.<域> 取。 */
static const struct d3d12_cmd_backend d3d12_panvk_cmd_backend = {
   .cmd_bind_heap_sets = d3d12_panvk_cmd_bind_heap_sets,
   .cmd_push_root = d3d12_panvk_cmd_push_root,
   .cmd_pool_create = d3d12_panvk_cmd_pool_create,
   .cmd_pool_reset = d3d12_panvk_cmd_pool_reset,
   .cmd_pool_destroy = d3d12_panvk_cmd_pool_destroy,
   .cmdbuf_acquire = d3d12_panvk_cmdbuf_acquire,
   .cmdbuf_end = d3d12_panvk_cmdbuf_end,
   .cmd_barrier = d3d12_panvk_cmd_barrier,
   .cmd_copy_buffer = d3d12_panvk_cmd_copy_buffer,
   .cmd_update_buffer = d3d12_panvk_cmd_update_buffer,
   .cmd_fill_buffer = d3d12_panvk_cmd_fill_buffer,
   .cmd_write_timestamp = d3d12_panvk_cmd_write_timestamp,
   .cmd_begin_query = d3d12_panvk_cmd_begin_query,
   .cmd_end_query = d3d12_panvk_cmd_end_query,
   .cmd_copy_query_results = d3d12_panvk_cmd_copy_query_results,
   .cmd_bind_compute_shader = d3d12_panvk_cmd_bind_compute_shader,
   .cmd_dispatch = d3d12_panvk_cmd_dispatch,
   .cmd_dispatch_indirect = d3d12_panvk_cmd_dispatch_indirect,
   .cmd_dispatch_indirect_state = d3d12_panvk_cmd_dispatch_indirect_state,
   .cmd_set_predicate = d3d12_panvk_cmd_set_predicate,
   .cmd_set_forced_sample_count = d3d12_panvk_cmd_set_forced_sample_count,
   .cmd_bind_xfb_buffers = d3d12_panvk_cmd_bind_xfb_buffers,
   .cmd_begin_xfb = d3d12_panvk_cmd_begin_xfb,
   .cmd_end_xfb = d3d12_panvk_cmd_end_xfb,
   .cmd_begin_rendering = d3d12_panvk_cmd_begin_rendering,
   .cmd_end_rendering = d3d12_panvk_cmd_end_rendering,
   .cmd_clear_attachments = d3d12_panvk_cmd_clear_attachments,
   .cmd_clear_color_image = d3d12_panvk_cmd_clear_color_image,
   .cmd_copy_image_to_buffer = d3d12_panvk_cmd_copy_image_to_buffer,
   .cmd_copy_buffer_to_image = d3d12_panvk_cmd_copy_buffer_to_image,
   .cmd_copy_image = d3d12_panvk_cmd_copy_image,
   .cmd_bind_vertex_buffers = d3d12_panvk_cmd_bind_vertex_buffers,
   .cmd_bind_index_buffer = d3d12_panvk_cmd_bind_index_buffer,
   .cmd_set_topology = d3d12_panvk_cmd_set_topology,
   .cmd_set_patch_control_points = d3d12_panvk_cmd_set_patch_control_points,
   .cmd_set_viewports = d3d12_panvk_cmd_set_viewports,
   .cmd_set_scissors = d3d12_panvk_cmd_set_scissors,
   .cmd_set_blend_constants = d3d12_panvk_cmd_set_blend_constants,
   .cmd_set_depth_bounds = d3d12_panvk_cmd_set_depth_bounds,
   .cmd_set_stencil_reference = d3d12_panvk_cmd_set_stencil_reference,
   .cmd_set_depth_bias = d3d12_panvk_cmd_set_depth_bias,
   .cmd_set_depth_stencil_write = d3d12_panvk_cmd_set_depth_stencil_write,
   .cmd_draw = d3d12_panvk_cmd_draw,
   .cmd_draw_indexed = d3d12_panvk_cmd_draw_indexed,
   .cmd_draw_mesh = d3d12_panvk_cmd_draw_mesh,
   .cmd_draw_mesh_indirect = d3d12_panvk_cmd_draw_mesh_indirect,
   .cmd_draw_mesh_indirect_count = d3d12_panvk_cmd_draw_mesh_indirect_count,
   .cmd_bind_gfx_shaders = d3d12_panvk_cmd_bind_gfx_shaders,
   .cmd_set_gfx_state = d3d12_panvk_cmd_set_gfx_state,
   .cmd_resolve_image = d3d12_panvk_cmd_resolve_image,
   .cmd_draw_indirect = d3d12_panvk_cmd_draw_indirect,
   .cmd_draw_indirect_state = d3d12_panvk_cmd_draw_indirect_state,
   .cmd_draw_mesh_indirect_state = d3d12_panvk_cmd_draw_mesh_indirect_state,
   .cmd_set_vertex_attribute_formats =
      d3d12_panvk_cmd_set_vertex_attribute_formats,
};

static const struct d3d12_shader_backend d3d12_panvk_shader_backend = {
   .shader_compile = d3d12_panvk_shader_compile,
   .shader_destroy = d3d12_panvk_shader_destroy,
   .gfx_shader_compile = d3d12_panvk_gfx_shader_compile,
   .gfx_shader_destroy = d3d12_panvk_gfx_shader_destroy,
   .shader_cache_info = d3d12_panvk_shader_cache_info,
   .gfx_shader_cache_info = d3d12_panvk_gfx_shader_cache_info,
   .pipeline_describe = d3d12_panvk_pipeline_describe,
   .gfx_shader_pair_interface = d3d12_panvk_gfx_shader_pair_interface,
   /* 前端库只经表调用的五项里的着色器序列化两项（另三项在主表末尾）：
    * d3d12_shader_panvk.c 的薄包装。 */
   .shader_serialize = d3d12_panvk_shader_serialize,
   .shader_deserialize = d3d12_panvk_shader_deserialize,
};

static const struct d3d12_rt_backend d3d12_panvk_rt_backend = {
   .rt_build_sizes = d3d12_panvk_rt_build_sizes,
   .cmd_rt_build = d3d12_panvk_cmd_rt_build,
   .cmd_rt_copy = d3d12_panvk_cmd_rt_copy,
   .cmd_rt_postbuild_info = d3d12_panvk_cmd_rt_postbuild_info,
   .rt_driver_identifier = d3d12_panvk_rt_driver_identifier,
   .rt_omm_build_sizes = d3d12_panvk_rt_omm_build_sizes,
   .cmd_rt_omm_build = d3d12_panvk_cmd_rt_omm_build,
   .rt_omm_driver_identifier = d3d12_panvk_rt_omm_driver_identifier,
   .rt_pipeline_create = d3d12_panvk_rt_pipeline_create,
   .rt_pipeline_group_handles = d3d12_panvk_rt_pipeline_group_handles,
   .rt_pipeline_group_stack_size = d3d12_panvk_rt_pipeline_group_stack_size,
   .rt_pipeline_destroy = d3d12_panvk_rt_pipeline_destroy,
   .cmd_bind_rt_pipeline = d3d12_panvk_cmd_bind_rt_pipeline,
   .cmd_set_rt_stack_size = d3d12_panvk_cmd_set_rt_stack_size,
   .cmd_trace_rays = d3d12_panvk_cmd_trace_rays,
   .cmd_trace_rays_indirect2 = d3d12_panvk_cmd_trace_rays_indirect2,
   .cmd_trace_rays_indirect_state = d3d12_panvk_cmd_trace_rays_indirect_state,
};

static const struct d3d12_sparse_backend d3d12_panvk_sparse_backend = {
   .sparse_buffer_create = d3d12_panvk_sparse_buffer_create,
   .sparse_buffer_destroy = d3d12_panvk_sparse_buffer_destroy,
   .sparse_image_create = d3d12_panvk_sparse_image_create,
   .sparse_image_destroy = d3d12_panvk_sparse_image_destroy,
   .sparse_image_layout = d3d12_panvk_sparse_image_layout,
   .sparse_format_props = d3d12_panvk_sparse_format_props,
   .sparse_features = d3d12_panvk_sparse_features,
   .sparse_bind = d3d12_panvk_sparse_bind,
   .sparse_bind_repeat = d3d12_panvk_sparse_bind_repeat,
};

static const struct d3d12_present_backend d3d12_panvk_present_backend = {
   .cmd_present_order = d3d12_panvk_cmd_present_order,
   .queue_present_handles = d3d12_panvk_queue_present_handles,
   .present_blt_register = d3d12_panvk_present_blt_register,
   .cmd_blit_image = d3d12_panvk_cmd_blit_image,
   .display_adapter = d3d12_panvk_display_adapter,
};

const struct d3d12_device_backend d3d12_device_backend_panvk = {
   .kmod_device_create = d3d12_panvk_kmod_device_create,
   .kmod_device_destroy = d3d12_panvk_kmod_device_destroy,
   .instance_create = d3d12_panvk_instance_create,
   .instance_destroy = d3d12_panvk_instance_destroy,
   .physical_device_create = d3d12_panvk_physical_device_create,
   .physical_device_destroy = d3d12_panvk_physical_device_destroy,
   .logical_device_create = d3d12_panvk_logical_device_create,
   .logical_device_destroy = d3d12_panvk_logical_device_destroy,
   .zero_vertex_buffer_create = d3d12_panvk_zero_vertex_buffer_create,
   .address_reserve = d3d12_panvk_address_reserve,
   .address_range = d3d12_panvk_address_range,
   .gpu_info = d3d12_panvk_gpu_info,
   .memory_import = d3d12_panvk_memory_import,
   .memory_free = d3d12_panvk_memory_free,
   .memory_map = d3d12_panvk_memory_map,
   .memory_unmap = d3d12_panvk_memory_unmap,
   .buffer_create = d3d12_panvk_buffer_create,
   .buffer_destroy = d3d12_panvk_buffer_destroy,
   .memory_offer = d3d12_panvk_memory_offer,
   .memory_reclaim = d3d12_panvk_memory_reclaim,
   .memory_open = d3d12_panvk_memory_open,
   .memory_set_log_owner = d3d12_panvk_memory_set_log_owner,
   .memory_import_at = d3d12_panvk_memory_import_at,
   .binding_layouts_create = d3d12_panvk_binding_layouts_create,
   .binding_layouts_destroy = d3d12_panvk_binding_layouts_destroy,
   .gfx_caps = d3d12_panvk_gfx_caps,
   .shader_caps = d3d12_panvk_shader_caps,
   .adapter_hw = d3d12_panvk_adapter_hw,
   .queue_create = d3d12_panvk_queue_create,
   .queue_destroy = d3d12_panvk_queue_destroy,
   .queue_submit = d3d12_panvk_queue_submit,
   .queue_submit_markers = d3d12_panvk_queue_submit_markers,
   .timestamp_info = d3d12_panvk_timestamp_info,
   .device_lost = d3d12_panvk_device_lost,
   .heap_set_create = d3d12_panvk_heap_set_create,
   .heap_set_destroy = d3d12_panvk_heap_set_destroy,
   .query_pool_create = d3d12_panvk_query_pool_create,
   .query_pool_destroy = d3d12_panvk_query_pool_destroy,
   .query_pool_reset = d3d12_panvk_query_pool_reset,
   .image_query = d3d12_panvk_image_query,
   .image_create = d3d12_panvk_image_create,
   .image_destroy = d3d12_panvk_image_destroy,
   .image_subresource = d3d12_panvk_image_subresource,
   .format_features = d3d12_panvk_format_features,
   .image_view_create = d3d12_panvk_image_view_create,
   .image_view_destroy = d3d12_panvk_image_view_destroy,
   .queue_point_done = d3d12_panvk_queue_point_done,
   .queue_gpu_wait_queue = d3d12_panvk_queue_gpu_wait_queue,
   .video = &d3d12_panvk_video_backend,
   .cmd = &d3d12_panvk_cmd_backend,
   .shader = &d3d12_panvk_shader_backend,
   .rt = &d3d12_panvk_rt_backend,
   .sparse = &d3d12_panvk_sparse_backend,
   .present = &d3d12_panvk_present_backend,
   .image_explicit_usable = d3d12_panvk_image_explicit_usable,
   /* 前端库只经表调用的五项里留在主表的三项（主表末尾，d3d12_device_backend.h；
    * 着色器序列化两项在 shader 子表）：取内核设备、取四套布局与顶点输入翻译直接装
    * 同一份库里的函数。 */
   .kmod_device_get = d3d12_panvk_kmod_device,
   .binding_layouts_get = d3d12_panvk_layouts_get,
   .vertex_input_translate = d3d12_vertex_input_translate,
   /* 主表末尾两项（模块文档 memory/gpu-va/）：导入交回取址来源与失败原因，应用堆
    * 从数据窗取地址；两个地址堆的统计。都在 d3d12_memory_panvk.c。 */
   .memory_import_ex = d3d12_panvk_memory_import_ex,
   .address_stats = d3d12_panvk_address_stats,
};

/* ---- 用预设 kmod 设备建后端 ------------------------------------------------- */

/* 离线编译设备的后端建立入口（声明在 d3d12_panvk_backend.h，本文件与调用方
 * d3d12_compile_device.c 都包含它，原型与定义的签名由编译期核对）：与 d3d12_device.c 的 pfnCreateDevice 的后端各步相同，区别
 * 只在第 1 步——kmod 设备由调用方在离线传输上建好交进来，本入口不读运行时句柄与
 * 两张回调表。d3d12_device.c 的建法要求 pfnEscapeCb 等回调，这台机器上都没有。
 * 这里没有预留地址范围那一步（离线建后端没有运行时参数），因此零顶点缓冲紧跟逻辑
 * 设备，与被预留挡开的次序无关。
 *
 * 建成之后 dev->backend 指向 PanVK 后端表、dev->kmod_device 为 NULL（交进内部物理
 * 设备，由它的销毁路径删除）、dev->instance/physical_device/logical_device 三项
 * 非空、零顶点缓冲已分配，四套内部绑定布局登记在 d3d12_shader_panvk.c 的表里。
 *
 * 任一步失败时按建立的逆序拆掉已建成的部分并返回该步的 HRESULT；kmod 设备若还没
 * 交出去（物理设备的结构都无法创建来），仍归调用方，dev->kmod_device 保持非空。 */
HRESULT
d3d12_panvk_device_create_with_preset(struct d3d12_device *dev,
                                      struct pan_kmod_dev *preset_kmod_device)
{
   const struct {
      const char *name;
      HRESULT (*create)(struct d3d12_device *dev);
   } steps[] = {
      { "internal PanVK instance", d3d12_panvk_instance_create },
      { "internal physical device", d3d12_panvk_physical_device_create },
      { "internal logical device", d3d12_panvk_logical_device_create },
      { "internal zero vertex buffer",
        d3d12_panvk_zero_vertex_buffer_create },
      { "internal binding layouts", d3d12_panvk_binding_layouts_create },
   };
   char built[128];
   size_t used;
   HRESULT hr;
   UINT i;
   UINT j;
   int n;

   if (dev == NULL || preset_kmod_device == NULL) {
      d3d12_log_error("d3d12_panvk_device_create_with_preset: invalid "
                      "argument: device is %p, preset kmod device is %p, "
                      "return E_INVALIDARG (0x80070057)",
                      (void *)dev, (void *)preset_kmod_device);
      return E_INVALIDARG;
   }

   dev->backend = &d3d12_device_backend_panvk;
   dev->kmod_device = preset_kmod_device;

   for (i = 0; i < ARRAY_SIZE(steps); i++) {
      hr = steps[i].create(dev);
      if (SUCCEEDED(hr))
         continue;

      built[0] = '\0';
      if (i == 0) {
         snprintf(built, sizeof(built), "none");
      } else {
         used = 0;
         for (j = 0; j < i; j++) {
            n = snprintf(built + used, sizeof(built) - used, "%s%s",
                         j == 0 ? "" : ", ", steps[j].name);
            if (n < 0 || (size_t)n >= sizeof(built) - used)
               break;
            used += (size_t)n;
         }
      }
      d3d12_log_error("d3d12_panvk_device_create_with_preset: step %u of %u "
                      "(%s) failed (HRESULT 0x%08x), tearing down the %u "
                      "built step(s) in reverse order: %s",
                      (unsigned)i + 1, (unsigned)ARRAY_SIZE(steps),
                      steps[i].name, (unsigned)hr, (unsigned)i, built);

      /* 逆序拆已建成的部分。不含 kmod 设备：交进物理设备之后由物理设备的销毁
       * 路径删除，没交出去时仍归调用方。 */
      d3d12_device_backend_panvk.binding_layouts_destroy(dev);
      d3d12_panvk_logical_device_destroy(dev);
      d3d12_panvk_physical_device_destroy(dev);
      d3d12_panvk_instance_destroy(dev);
      return hr;
   }

   return S_OK;
}
