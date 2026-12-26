/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PVK-API
 *
 * 内部接口头单独包含的检查（C++）。本文件除 <cstddef> 与 <cstdio> 之外仅包含
 * panvk_d3d12.h，不包含别的头：头文件若缺了它自己要用的头，这里就无法编译，因此编译
 * 本身就是判据。D3D12 前端里包含它的两个文件用 C++ 写（放行判定的外壳与函数表的桩），
 * 头文件因此要在 C++ 下也编得过。和 C 版一样核对三项：
 *   1. 每个入口按 D3D12 前端期望的签名装进函数指针。extern "C" 使链接名不被改坏，
 *      取不到就链接失败：声明了却没有实现的函数由此查出。
 *   2. struct panvk_d3d12_gpu_info 的布局与 struct panvk_d3d12_shader_info 的
 *      长度，与 C 版取值相同。
 *   3. 着色器能力的入口对空设备回假。
 *
 * 末行 RESULT PASS，退出码非 0 表示失败。
 */

#include "panvk_d3d12.h"

#include <cstddef>
#include <cstdio>

namespace {

int failures;

void
check(bool cond, const char *what)
{
   if (cond) {
      std::printf("  ok   %s\n", what);
   } else {
      std::printf("  FAIL %s\n", what);
      failures++;
   }
}

/* 各入口的函数指针。类型写在这里，不取头文件的写法。没有装进本结构的入口与
 * 原因列在 d3d12_panvk_api_coverage.py 的 NOT_IN_API 里。 */
const struct {
   VkResult (*instance_create)(struct panvk_instance **out_instance);
   void (*instance_destroy)(struct panvk_instance *instance);
   VkResult (*physical_device_create)(
      struct panvk_instance *instance, struct pan_kmod_dev *preset_kmod_dev,
      struct panvk_physical_device **out_device);
   VkResult (*physical_device_create_owned)(
      struct panvk_instance *instance, struct pan_kmod_dev *preset_kmod_dev,
      struct panvk_physical_device **out_device, bool *out_adopted);
   void (*physical_device_destroy)(struct panvk_physical_device *device);
   VkResult (*logical_device_create)(
      struct panvk_physical_device *physical_device,
      struct panvk_device **out_device);
   void (*logical_device_destroy)(struct panvk_device *device);
   VkResult (*zero_vertex_buffer_create)(struct panvk_device *device,
                                         VkBuffer *out_buffer);
   void (*zero_vertex_buffer_destroy)(struct panvk_device *device,
                                      VkBuffer buffer);
   bool (*address_reserve)(struct panvk_device *device, uint64_t address,
                           uint64_t size);
   bool (*address_range)(struct panvk_device *device, uint64_t *out_start,
                         uint64_t *out_size);
   bool (*gpu_info)(struct panvk_physical_device *device,
                    struct panvk_d3d12_gpu_info *out_info);
   bool (*shader_caps)(struct panvk_device *device,
                       struct panvk_d3d12_shader_caps *out);
   VkResult (*memory_import)(struct panvk_device *device, uint32_t h_allocation,
                             void *h_rt_resource, uint64_t size,
                             uint64_t va_alignment,
                             uint32_t vk_memory_properties,
                             bool runtime_residency,
                             VkDeviceMemory *out_memory,
                             uint64_t *out_address,
                             bool *out_allocation_owned);
   void (*memory_free)(struct panvk_device *device, VkDeviceMemory memory);
   VkResult (*memory_map)(struct panvk_device *device, VkDeviceMemory memory,
                          void **out_ptr);
   VkResult (*memory_unmap)(struct panvk_device *device, VkDeviceMemory memory);
   VkResult (*memory_open)(struct panvk_device *device, uint32_t h_allocation,
                           uint64_t size, uint64_t va_alignment,
                           uint32_t vk_memory_properties, bool no_mmap,
                           VkDeviceMemory *out_memory, uint64_t *out_address);
   VkResult (*buffer_create)(struct panvk_device *device,
                             VkDeviceMemory memory, uint64_t offset,
                             uint64_t size, VkBuffer *out_buffer,
                             uint64_t *out_address);
   void (*buffer_destroy)(struct panvk_device *device, VkBuffer buffer);
   VkResult (*binding_layouts_create)(
      struct panvk_device *device,
      struct panvk_d3d12_binding_layouts *out_layouts);
   void (*binding_layouts_destroy)(
      struct panvk_device *device, struct panvk_d3d12_binding_layouts *layouts);
   VkResult (*shader_compile)(struct panvk_device *device,
                              VkShaderStageFlagBits stage, const void *spirv,
                              size_t spirv_size, const char *entry_point,
                              const struct panvk_d3d12_binding_layouts *layouts,
                              uint32_t push_constant_size, bool capture_ir,
                              struct panvk_shader **out_shader,
                              struct panvk_d3d12_shader_info *out_info);
   void (*shader_destroy)(struct panvk_device *device,
                          struct panvk_shader *shader);
   VkResult (*queue_create)(struct panvk_device *device,
                            VkQueueGlobalPriorityKHR priority,
                            struct panvk_d3d12_queue **out_queue);
   VkResult (*queue_submit)(struct panvk_d3d12_queue *queue,
                            void *const *init_query_pools,
                            uint32_t init_query_pool_count,
                            const VkCommandBuffer *cmdbufs, uint32_t count,
                            uint64_t *out_point);
   VkResult (*queue_submit_markers)(struct panvk_d3d12_queue *queue,
                                    void *const *init_query_pools,
                                    uint32_t init_query_pool_count,
                                    const VkCommandBuffer *cmdbufs, uint32_t count,
                                    const struct pan_wddm_submit_markers *markers,
                                    uint64_t *out_point);
   uint32_t (*queue_markers_dropped_for_test)(struct panvk_d3d12_queue *queue);
   VkResult (*queue_wait)(struct panvk_d3d12_queue *queue, uint64_t point,
                          uint64_t timeout_ns);
   VkResult (*queue_destroy)(struct panvk_d3d12_queue *queue, bool skip_wait);
   bool (*timestamp_info)(struct panvk_device *device, uint64_t *out_frequency,
                          uint64_t *out_counter);
   bool (*queue_present_handles)(struct panvk_d3d12_queue *queue,
                                 void **out_rt_context,
                                 uint64_t *out_hw_queue,
                                 bool *out_has_hw_queue);
   uint32_t (*queue_group)(const struct vk_queue *vk_queue);
   VkResult (*heap_set_create)(struct panvk_device *device,
                               VkDescriptorSetLayout layout,
                               uint64_t gpu_address, void *host_address,
                               uint32_t desc_count, VkDescriptorSet *out);
   void (*heap_set_destroy)(struct panvk_device *device, VkDescriptorSet set);
   bool (*heap_set_query)(VkDescriptorSet set,
                          struct panvk_d3d12_heap_set_info *out);
   VkResult (*cmd_bind_heap_sets)(struct panvk_device *device,
                                  VkCommandBuffer cmdbuf,
                                  VkShaderStageFlags stages,
                                  const VkDescriptorSet sets[4]);
   VkResult (*cmd_push_root)(struct panvk_device *device, VkCommandBuffer cmdbuf,
                             VkShaderStageFlags stages, const void *data,
                             uint32_t size);
   bool (*cmd_compute_bindings_for_test)(struct panvk_device *device,
                                         VkCommandBuffer cmdbuf,
                                         VkDescriptorSet out_sets[4],
                                         void *out_push, uint32_t push_bytes);
   bool (*cmd_gfx_bindings_for_test)(struct panvk_device *device,
                                     VkCommandBuffer cmdbuf,
                                     VkDescriptorSet out_sets[4],
                                     void *out_push, uint32_t push_bytes);
   VkResult (*cmd_pool_create)(struct panvk_device *device, void **out_pool);
   VkResult (*cmd_pool_reset)(struct panvk_device *device, void *pool);
   void (*cmd_pool_destroy)(struct panvk_device *device, void *pool);
   VkResult (*cmdbuf_acquire)(struct panvk_device *device, void *pool,
                              void *reuse, void **out_cmdbuf);
   VkResult (*cmdbuf_end)(struct panvk_device *device, void *cmdbuf);
   VkResult (*cmd_barrier)(struct panvk_device *device, void *cmdbuf,
                           uint64_t src_stages, uint64_t src_access,
                           uint64_t dst_stages, uint64_t dst_access);
   VkResult (*cmd_copy_buffer)(struct panvk_device *device, void *cmdbuf,
                               VkBuffer dst_buffer, uint64_t dst_offset,
                               VkBuffer src_buffer, uint64_t src_offset,
                               uint64_t size);
   VkResult (*cmd_update_buffer)(struct panvk_device *device, void *cmdbuf,
                                 VkBuffer buffer, uint64_t offset,
                                 uint64_t size, const void *data);
   VkResult (*cmd_fill_buffer)(struct panvk_device *device, void *cmdbuf,
                               VkBuffer buffer, uint64_t offset, uint64_t size,
                               uint32_t value);
   VkResult (*query_pool_create)(struct panvk_device *device,
                                 VkQueryType query_type, uint32_t count,
                                 VkQueryPipelineStatisticFlags statistics,
                                 void **out_pool);
   void (*query_pool_destroy)(struct panvk_device *device, void *pool);
   VkResult (*query_pool_reset)(struct panvk_device *device, void *pool,
                                uint32_t first, uint32_t count);
   VkResult (*cmd_init_query_pool)(struct panvk_device *device, void *cmdbuf,
                                   void *pool);
   VkResult (*cmd_write_timestamp)(struct panvk_device *device, void *cmdbuf,
                                   void *pool, uint32_t index);
   VkResult (*cmd_begin_query)(struct panvk_device *device, void *cmdbuf,
                               void *pool, uint32_t index, bool precise,
                               bool reset, uint32_t stream);
   VkResult (*cmd_end_query)(struct panvk_device *device, void *cmdbuf,
                             void *pool, uint32_t index, uint32_t stream);
   VkResult (*cmd_copy_query_results)(struct panvk_device *device,
                                      void *cmdbuf, void *pool,
                                      uint32_t first, uint32_t count,
                                      VkBuffer buffer, uint64_t offset,
                                      uint64_t stride);
   VkResult (*cmd_bind_compute_shader)(struct panvk_device *device,
                                       void *cmdbuf,
                                       struct panvk_shader *shader);
   VkResult (*cmd_dispatch)(struct panvk_device *device, void *cmdbuf,
                            uint32_t x, uint32_t y, uint32_t z);
   VkResult (*cmd_dispatch_indirect)(struct panvk_device *device,
                                     void *cmdbuf, VkBuffer buffer,
                                     uint64_t offset);
   VkResult (*cmd_set_predicate)(struct panvk_device *device, void *cmdbuf,
                                 VkBuffer buffer, uint64_t offset,
                                 bool cover_meta);
   bool (*cmd_predicate_for_test)(VkCommandBuffer cmdbuf, bool *out_enabled,
                                  uint64_t *out_addr, bool *out_cover_meta);
   VkResult (*cmd_set_forced_sample_count)(struct panvk_device *device,
                                           void *cmdbuf, uint32_t count);
   VkResult (*cmd_present_order)(struct panvk_device *device, void *cmdbuf);
   VkResult (*cmd_begin_rendering)(struct panvk_device *device, void *cmdbuf,
                                   const VkRenderingInfo *info);
   VkResult (*cmd_end_rendering)(struct panvk_device *device, void *cmdbuf);
   VkResult (*cmd_clear_attachments)(struct panvk_device *device,
                                     void *cmdbuf, uint32_t count,
                                     const VkClearAttachment *attachments,
                                     uint32_t rect_count,
                                     const VkClearRect *rects);
   VkResult (*cmd_clear_color_image)(struct panvk_device *device, void *cmdbuf,
                                     VkImage image, VkImageLayout layout,
                                     const VkClearColorValue *color,
                                     uint32_t range_count,
                                     const VkImageSubresourceRange *ranges);
   VkResult (*cmd_copy_image_to_buffer)(struct panvk_device *device,
                                       void *cmdbuf,
                                       const VkCopyImageToBufferInfo2 *info);
   VkResult (*cmd_copy_buffer_to_image)(struct panvk_device *device,
                                        void *cmdbuf,
                                        const VkCopyBufferToImageInfo2 *info);
   VkResult (*cmd_copy_image)(struct panvk_device *device, void *cmdbuf,
                              const VkCopyImageInfo2 *info);
   VkResult (*cmd_blit_image)(struct panvk_device *device, void *cmdbuf,
                              const VkBlitImageInfo2 *info);
   VkResult (*cmd_resolve_image)(struct panvk_device *device, void *cmdbuf,
                                 const VkResolveImageInfo2 *info);
   VkResult (*cmd_bind_gfx_shaders)(struct panvk_device *device, void *cmdbuf,
                                    struct panvk_shader *vertex,
                                    struct panvk_shader *task,
                                    struct panvk_shader *mesh,
                                    struct panvk_shader *hull,
                                    struct panvk_shader *domain,
                                    struct panvk_shader *geometry,
                                    struct panvk_shader *fragment);
   VkResult (*cmd_set_gfx_state)(struct panvk_device *device, void *cmdbuf,
                                 const VkGraphicsPipelineCreateInfo *info);
   bool (*cmd_gfx_state_for_test)(struct panvk_device *device, void *cmdbuf,
                                  struct panvk_d3d12_gfx_state_info *out);
   VkResult (*cmd_set_vertex_attribute_formats)(struct panvk_device *device,
                                                void *cmdbuf,
                                                uint32_t location_mask,
                                                const VkFormat *formats,
                                                const uint32_t *offsets);
   VkResult (*cmd_bind_vertex_buffers)(struct panvk_device *device,
                                       void *cmdbuf, uint32_t first,
                                       uint32_t count, const VkBuffer *buffers,
                                       const VkDeviceSize *offsets,
                                       const VkDeviceSize *sizes,
                                       const VkDeviceSize *strides);
   VkResult (*cmd_bind_index_buffer)(struct panvk_device *device,
                                     void *cmdbuf, VkBuffer buffer,
                                     VkDeviceSize offset, VkDeviceSize size,
                                     VkIndexType index_type);
   VkResult (*cmd_set_topology)(struct panvk_device *device, void *cmdbuf,
                                VkPrimitiveTopology topology,
                                VkBool32 restart_enable);
   VkResult (*cmd_set_patch_control_points)(struct panvk_device *device,
                                            void *cmdbuf, uint32_t count);
   VkResult (*cmd_set_viewports)(struct panvk_device *device, void *cmdbuf,
                                 uint32_t count, const VkViewport *viewports);
   VkResult (*cmd_set_scissors)(struct panvk_device *device, void *cmdbuf,
                                uint32_t count, const VkRect2D *scissors);
   VkResult (*cmd_set_blend_constants)(struct panvk_device *device,
                                       void *cmdbuf,
                                       const float blend_constants[4]);
   VkResult (*cmd_set_depth_bounds)(struct panvk_device *device,
                                    void *cmdbuf,
                                    float min_depth_bounds,
                                    float max_depth_bounds);
   VkResult (*cmd_set_stencil_reference)(struct panvk_device *device,
                                         void *cmdbuf, uint32_t front,
                                         uint32_t back);
   VkResult (*cmd_set_depth_bias)(struct panvk_device *device, void *cmdbuf,
                                  VkBool32 enable, float constant, float clamp,
                                  float slope);
   VkResult (*cmd_set_depth_stencil_write)(struct panvk_device *device,
                                           void *cmdbuf,
                                           VkBool32 depth_write_enable,
                                           uint32_t stencil_write_mask);
   VkResult (*cmd_draw)(struct panvk_device *device, void *cmdbuf,
                        uint32_t vertex_count, uint32_t instance_count,
                        uint32_t first_vertex, uint32_t first_instance);
   VkResult (*cmd_draw_indexed)(struct panvk_device *device, void *cmdbuf,
                                uint32_t index_count, uint32_t instance_count,
                                uint32_t first_index, int32_t vertex_offset,
                                uint32_t first_instance);
   VkResult (*cmd_draw_indirect)(struct panvk_device *device, void *cmdbuf,
                                 bool indexed, VkBuffer buffer, uint64_t offset,
                                 VkBuffer count_buffer, uint64_t count_offset,
                                 uint32_t max_count, uint32_t stride);
   VkResult (*cmd_draw_mesh)(struct panvk_device *device, void *cmdbuf,
                             uint32_t group_count_x, uint32_t group_count_y,
                             uint32_t group_count_z);
   VkResult (*cmd_draw_mesh_indirect)(
      struct panvk_device *device, void *cmdbuf, VkBuffer buffer,
      uint64_t offset, uint32_t max_count, uint32_t stride);
   VkResult (*cmd_draw_mesh_indirect_count)(
      struct panvk_device *device, void *cmdbuf, VkBuffer buffer,
      uint64_t offset, VkBuffer count_buffer, uint64_t count_offset,
      uint32_t max_count, uint32_t stride);
   VkResult (*cmd_bind_xfb_buffers)(struct panvk_device *device, void *cmdbuf,
                                    const VkBuffer buffers[4],
                                    const uint64_t offsets[4],
                                    const uint64_t sizes[4]);
   VkResult (*cmd_begin_xfb)(struct panvk_device *device, void *cmdbuf,
                             const VkBuffer counters[4],
                             const uint64_t counter_offsets[4]);
   VkResult (*cmd_end_xfb)(struct panvk_device *device, void *cmdbuf,
                           const VkBuffer counters[4],
                           const uint64_t counter_offsets[4]);
   VkBuffer (*xfb_null_buffer)(struct panvk_device *device);
   VkResult (*image_query)(struct panvk_device *device,
                           const VkImageCreateInfo *create_info,
                           unsigned layout_mask,
                           struct panvk_d3d12_image_info *out_info);
   VkResult (*image_create)(struct panvk_device *device,
                            const VkImageCreateInfo *create_info,
                            unsigned layout_mask, VkDeviceMemory memory,
                            uint64_t offset, VkImage *out_image,
                            uint64_t *out_address);
   VkResult (*image_explicit_usable)(struct panvk_device *device,
                                     const VkImageCreateInfo *create_info,
                                     const char **out_reason);
   void (*image_destroy)(struct panvk_device *device, VkImage image);
   VkResult (*present_kit_create)(struct panvk_device *device,
                                  struct panvk_d3d12_present_kit **out_kit);
   void (*present_kit_destroy)(struct panvk_d3d12_present_kit *kit);
   VkResult (*present_kit_register)(struct panvk_d3d12_present_kit *kit,
                                    uint32_t group, uint32_t *out_nt);
   VkResult (*image_subresource)(struct panvk_device *device, VkImage image,
                                 unsigned plane, unsigned mip_level,
                                 unsigned array_layer,
                                 struct panvk_d3d12_subresource_info *out_info);
   VkResult (*format_features)(struct panvk_device *device, VkFormat format,
                               struct panvk_d3d12_format_features *out_info);
   VkResult (*image_view_create)(
      struct panvk_device *device,
      const struct panvk_d3d12_image_view_params *params,
      VkImageView *out_view,
      struct panvk_d3d12_image_view_descs *out_descs);
   void (*image_view_destroy)(struct panvk_device *device, VkImageView view);
   /* 下面几项此前没有装进本结构：启用特性的交集、图形能力、设备移除标志、
    * 内存的让出与收回、图形着色器的编译与销毁、按队列对象取组号。 */
   VkResult (*enabled_features)(const struct vk_features *supported,
                                struct panvk_d3d12_enabled_features *out);
   bool (*gfx_caps)(struct panvk_device *device,
                    struct panvk_d3d12_gfx_caps *out);
   bool (*device_lost)(struct panvk_device *device);
   VkResult (*memory_offer)(struct panvk_device *device, VkDeviceMemory memory,
                            bool *out_newly_offered);
   VkResult (*memory_reclaim)(struct panvk_device *device,
                              VkDeviceMemory memory);
   VkResult (*gfx_shader_compile)(
      struct panvk_device *device, const void *vertex_spirv,
      size_t vertex_spirv_size, const char *vertex_entry_point,
      const void *task_spirv, size_t task_spirv_size,
      const char *task_entry_point, const void *mesh_spirv,
      size_t mesh_spirv_size, const char *mesh_entry_point,
      const void *hull_spirv, size_t hull_spirv_size,
      const char *hull_entry_point, const void *domain_spirv,
      size_t domain_spirv_size, const char *domain_entry_point,
      const void *geometry_spirv, size_t geometry_spirv_size,
      const char *geometry_entry_point, const void *fragment_spirv,
      size_t fragment_spirv_size, const char *fragment_entry_point,
      const struct panvk_d3d12_binding_layouts *binding_layouts,
      uint32_t push_constant_size, const struct panvk_d3d12_gfx_state *state,
      const struct panvk_d3d12_xfb_plan *xfb, uint32_t view_mask,
      const struct panvk_d3d12_gfx_primitive_input *primitive_inputs,
      uint32_t primitive_input_count,
      const VkSpecializationInfo *spec_info, bool capture_ir,
      struct panvk_shader **out_vertex_shader,
      struct panvk_shader **out_task_shader,
      struct panvk_shader **out_mesh_shader,
      struct panvk_shader **out_hull_shader,
      struct panvk_shader **out_domain_shader,
      struct panvk_shader **out_geometry_shader,
      struct panvk_shader **out_fragment_shader,
      struct panvk_d3d12_gfx_shader_info *out_info);
   void (*gfx_shader_destroy)(struct panvk_device *device,
                              struct panvk_shader *vertex_shader,
                              struct panvk_shader *task_shader,
                              struct panvk_shader *mesh_shader,
                              struct panvk_shader *hull_shader,
                              struct panvk_shader *domain_shader,
                              struct panvk_shader *geometry_shader,
                              struct panvk_shader *fragment_shader);
   uint32_t (*queue_group_handle)(struct panvk_d3d12_queue *queue);
   /* 间接执行的三项：签名带状态参数时逐条展开的命令走这里（第三项是网格派发）。
    * 声明在 panvk_d3d12.h 的命令一节与绘制一节。 */
   VkResult (*cmd_dispatch_indirect_state)(
      struct panvk_device *device, void *cmdbuf, VkBuffer args_buffer,
      uint64_t args_offset, uint32_t args_stride, VkBuffer buffer,
      uint64_t offset, uint32_t stride, uint32_t max_count,
      const struct panvk_d3d12_istat_desc *desc);
   VkResult (*cmd_draw_indirect_state)(
      struct panvk_device *device, void *cmdbuf, bool indexed, VkBuffer buffer,
      uint64_t offset, uint32_t stride, uint32_t action_offset,
      uint32_t max_count, VkBuffer count_buffer, uint64_t count_offset,
      const struct panvk_d3d12_istat_desc *desc);
   VkResult (*cmd_draw_mesh_indirect_state)(
      struct panvk_device *device, void *cmdbuf, VkBuffer buffer,
      uint64_t offset, uint32_t stride, uint32_t action_offset,
      uint32_t max_count, VkBuffer count_buffer, uint64_t count_offset,
      const struct panvk_d3d12_istat_desc *desc);
   /* 分配日志的属主（内存一节）与着色器注释的管线描述（管线一节）。 */
   void (*memory_set_log_owner)(struct panvk_device *device,
                                VkDeviceMemory memory, uint64_t owner);
   VkResult (*memory_import_at)(
      struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
      uint64_t size, uint64_t address, uint64_t va_alignment,
      uint32_t vk_memory_properties, bool runtime_residency,
      VkDeviceMemory *out_memory, uint64_t *out_address,
      bool *out_allocation_owned);
   VkResult (*pipeline_describe)(
      struct panvk_device *device,
      const struct panvk_d3d12_comment_pipeline *pipeline,
      struct panvk_d3d12_comment_sink *sink);
   /* 稀疏一节：保留资源的稀疏对象、布局与格式属性、特性，以及排在队列完成点
    * 之后的绑定；末两项是队列完成时间线与下一个信号点的取法。 */
   VkResult (*sparse_buffer_create)(
      struct panvk_device *device, uint32_t usage, uint64_t size,
      VkBuffer *out_buffer, struct panvk_d3d12_sparse_buffer_info *out_info);
   void (*sparse_buffer_destroy)(struct panvk_device *device, VkBuffer buffer);
   VkResult (*sparse_image_create)(
      struct panvk_device *device, const VkImageCreateInfo *create_info,
      VkImage *out_image, uint64_t *out_address);
   void (*sparse_image_destroy)(struct panvk_device *device, VkImage image);
   VkResult (*sparse_image_layout)(
      struct panvk_device *device, VkImage image,
      struct panvk_d3d12_sparse_image_layout *out);
   VkResult (*sparse_format_props)(
      struct panvk_device *device, VkFormat format, uint32_t samples,
      uint32_t usage, struct panvk_d3d12_sparse_format_props *out);
   bool (*sparse_features)(struct panvk_device *device,
                           struct panvk_d3d12_sparse_features *out);
   VkResult (*sparse_bind)(struct panvk_device *device,
                           struct panvk_d3d12_queue *queue, uint64_t after_value,
                           const struct panvk_d3d12_sparse_bind *batch,
                           uint64_t *out_done);
   VkResult (*sparse_bind_repeat)(
      struct panvk_device *device, struct panvk_d3d12_queue *queue,
      uint64_t after_value, VkBuffer buffer, VkImage image,
      VkDeviceMemory memory, uint64_t memory_offset, uint64_t range,
      uint64_t *out_done);
   VkSemaphore (*queue_completion)(struct panvk_d3d12_queue *queue);
   void (*queue_note_sparse_done)(struct panvk_d3d12_queue *queue,
                                  uint64_t done);
   bool (*rt_build_sizes)(
      struct panvk_device *device,
      const struct panvk_d3d12_rt_build_desc *desc,
      struct panvk_d3d12_rt_build_sizes *out_sizes);
   VkResult (*cmd_rt_build)(struct panvk_device *device, void *cmdbuf,
                            uint32_t info_count,
                            const struct panvk_d3d12_rt_build_args *infos);
   VkResult (*cmd_rt_copy)(struct panvk_device *device, void *cmdbuf,
                           const struct panvk_d3d12_rt_copy_args *info);
   VkResult (*cmd_rt_postbuild_info)(
      struct panvk_device *device, void *cmdbuf,
      const struct panvk_d3d12_rt_postbuild_args *info);
   bool (*rt_driver_identifier)(struct panvk_device *device,
                                unsigned char out[32]);
   bool (*rt_omm_build_sizes)(
      struct panvk_device *device,
      const struct panvk_d3d12_rt_omm_build_desc *desc,
      struct panvk_d3d12_rt_build_sizes *out_sizes);
   VkResult (*cmd_rt_omm_build)(
      struct panvk_device *device, void *cmdbuf,
      const struct panvk_d3d12_rt_omm_build_args *info);
   bool (*rt_omm_driver_identifier)(struct panvk_device *device,
                                    unsigned char out[32]);
   VkResult (*rt_pipeline_create)(
      struct panvk_device *device,
      const struct panvk_d3d12_rt_pipeline_desc *desc,
      VkPipeline *out_pipeline);
   VkResult (*rt_pipeline_group_handles)(
      struct panvk_device *device, VkPipeline pipeline, uint32_t first_group,
      uint32_t group_count, size_t data_size, void *data);
   VkDeviceSize (*rt_pipeline_group_stack_size)(
      struct panvk_device *device, VkPipeline pipeline, uint32_t group,
      VkShaderGroupShaderKHR group_shader);
   void (*rt_pipeline_destroy)(struct panvk_device *device,
                               VkPipeline pipeline);
   VkResult (*cmd_bind_rt_pipeline)(struct panvk_device *device,
                                    VkCommandBuffer cmdbuf,
                                    VkPipeline pipeline);
   VkResult (*cmd_set_rt_stack_size)(struct panvk_device *device,
                                     VkCommandBuffer cmdbuf,
                                     uint32_t stack_size);
   VkResult (*cmd_trace_rays)(
      struct panvk_device *device, VkCommandBuffer cmdbuf,
      const struct panvk_d3d12_rt_trace_rays *desc);
   VkResult (*cmd_trace_rays_indirect2)(struct panvk_device *device,
                                        VkCommandBuffer cmdbuf,
                                        VkBuffer buffer, uint64_t offset);
   VkResult (*cmd_trace_rays_indirect_state)(
      struct panvk_device *device, VkCommandBuffer cmdbuf,
      VkBuffer args_buffer, uint64_t args_offset, uint32_t args_stride,
      VkBuffer buffer, uint64_t offset, uint32_t stride, uint32_t max_count,
      const struct panvk_d3d12_istat_desc *desc);
   bool (*cmd_rt_bindings_for_test)(struct panvk_device *device,
                                    VkCommandBuffer cmdbuf,
                                    VkDescriptorSet out_sets[4],
                                    void *out_push, uint32_t push_bytes);
   /* 设备一节的 kmod 两项、启用特性一项与内部 BO 两项，着色器一节的摘要：
    * D3D12 前端不再包含 panvk_device.h、panvk_priv_bo.h 与 panvk_shader.h。 */
   void (*device_kmod)(struct panvk_device *device,
                       struct pan_kmod_dev **out_dev,
                       struct pan_kmod_vm **out_vm);
   bool (*vertex_stores_and_atomics)(struct panvk_device *device);
   VkResult (*priv_bo_create)(struct panvk_device *device, uint64_t size,
                              uint32_t flags, VkSystemAllocationScope scope,
                              const char *label, void **out_bo,
                              void **out_host, uint64_t *out_gpu_va);
   void (*priv_bo_unref)(void *bo);
   void (*shader_summary)(const struct panvk_shader *shader,
                          struct panvk_d3d12_shader_summary *out);
   /* 内存一节的导入（交回取址来源与失败原因、水位）与设备一节的地址统计
    * （模块文档 memory/gpu-va/）。 */
   VkResult (*memory_import_ex)(
      struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
      uint64_t size, uint64_t address, uint64_t va_alignment,
      uint32_t vk_memory_properties, bool runtime_residency,
      enum panvk_d3d12_va_kind kind, VkDeviceMemory *out_memory,
      uint64_t *out_address, bool *out_allocation_owned,
      struct panvk_d3d12_import_info *out_info);
   bool (*address_stats)(struct panvk_device *device, bool with_largest_free,
                         struct panvk_d3d12_address_stats *out);
} api = {
   /* 按声明次序写，C++17 没有指定初始化式。 */
   panvk_d3d12_internal_instance_create,
   panvk_d3d12_internal_instance_destroy,
   panvk_d3d12_internal_physical_device_create,
   panvk_d3d12_internal_physical_device_create_owned,
   panvk_d3d12_internal_physical_device_destroy,
   panvk_d3d12_internal_logical_device_create,
   panvk_d3d12_internal_logical_device_destroy,
   panvk_d3d12_internal_zero_vertex_buffer_create,
   panvk_d3d12_internal_zero_vertex_buffer_destroy,
   panvk_d3d12_internal_address_reserve,
   panvk_d3d12_internal_address_range,
   panvk_d3d12_internal_gpu_info,
   panvk_d3d12_internal_shader_caps,
   panvk_d3d12_internal_memory_import,
   panvk_d3d12_internal_memory_free,
   panvk_d3d12_internal_memory_map,
   panvk_d3d12_internal_memory_unmap,
   panvk_d3d12_internal_memory_open,
   panvk_d3d12_internal_buffer_create,
   panvk_d3d12_internal_buffer_destroy,
   panvk_d3d12_internal_binding_layouts_create,
   panvk_d3d12_internal_binding_layouts_destroy,
   panvk_d3d12_internal_shader_compile,
   panvk_d3d12_internal_shader_destroy,
   panvk_d3d12_internal_queue_create,
   panvk_d3d12_internal_queue_submit,
   panvk_d3d12_internal_queue_submit_markers,
   panvk_d3d12_internal_queue_markers_dropped_for_test,
   panvk_d3d12_internal_queue_wait,
   panvk_d3d12_internal_queue_destroy,
   panvk_d3d12_internal_timestamp_info,
   panvk_d3d12_internal_queue_present_handles,
   panvk_d3d12_internal_queue_group,
   panvk_d3d12_internal_heap_set_create,
   panvk_d3d12_internal_heap_set_destroy,
   panvk_d3d12_internal_heap_set_query,
   panvk_d3d12_internal_cmd_bind_heap_sets,
   panvk_d3d12_internal_cmd_push_root,
   panvk_d3d12_internal_cmd_compute_bindings_for_test,
   panvk_d3d12_internal_cmd_gfx_bindings_for_test,
   panvk_d3d12_internal_cmd_pool_create,
   panvk_d3d12_internal_cmd_pool_reset,
   panvk_d3d12_internal_cmd_pool_destroy,
   panvk_d3d12_internal_cmdbuf_acquire,
   panvk_d3d12_internal_cmdbuf_end,
   panvk_d3d12_internal_cmd_barrier,
   panvk_d3d12_internal_cmd_copy_buffer,
   panvk_d3d12_internal_cmd_update_buffer,
   panvk_d3d12_internal_cmd_fill_buffer,
   panvk_d3d12_internal_query_pool_create,
   panvk_d3d12_internal_query_pool_destroy,
   panvk_d3d12_internal_query_pool_reset,
   panvk_d3d12_internal_cmd_init_query_pool,
   panvk_d3d12_internal_cmd_write_timestamp,
   panvk_d3d12_internal_cmd_begin_query,
   panvk_d3d12_internal_cmd_end_query,
   panvk_d3d12_internal_cmd_copy_query_results,
   panvk_d3d12_internal_cmd_bind_compute_shader,
   panvk_d3d12_internal_cmd_dispatch,
   panvk_d3d12_internal_cmd_dispatch_indirect,
   panvk_d3d12_internal_cmd_set_predicate,
   panvk_d3d12_internal_cmd_predicate_for_test,
   panvk_d3d12_internal_cmd_set_forced_sample_count,
   panvk_d3d12_internal_cmd_present_order,
   panvk_d3d12_internal_cmd_begin_rendering,
   panvk_d3d12_internal_cmd_end_rendering,
   panvk_d3d12_internal_cmd_clear_attachments,
   panvk_d3d12_internal_cmd_clear_color_image,
   panvk_d3d12_internal_cmd_copy_image_to_buffer,
   panvk_d3d12_internal_cmd_copy_buffer_to_image,
   panvk_d3d12_internal_cmd_copy_image,
   panvk_d3d12_internal_cmd_blit_image,
   panvk_d3d12_internal_cmd_resolve_image,
   panvk_d3d12_internal_cmd_bind_gfx_shaders,
   panvk_d3d12_internal_cmd_set_gfx_state,
   panvk_d3d12_internal_cmd_gfx_state_for_test,
   panvk_d3d12_internal_cmd_set_vertex_attribute_formats,
   panvk_d3d12_internal_cmd_bind_vertex_buffers,
   panvk_d3d12_internal_cmd_bind_index_buffer,
   panvk_d3d12_internal_cmd_set_topology,
   panvk_d3d12_internal_cmd_set_patch_control_points,
   panvk_d3d12_internal_cmd_set_viewports,
   panvk_d3d12_internal_cmd_set_scissors,
   panvk_d3d12_internal_cmd_set_blend_constants,
   panvk_d3d12_internal_cmd_set_depth_bounds,
   panvk_d3d12_internal_cmd_set_stencil_reference,
   panvk_d3d12_internal_cmd_set_depth_bias,
   panvk_d3d12_internal_cmd_set_depth_stencil_write,
   panvk_d3d12_internal_cmd_draw,
   panvk_d3d12_internal_cmd_draw_indexed,
   panvk_d3d12_internal_cmd_draw_indirect,
   panvk_d3d12_internal_cmd_draw_mesh,
   panvk_d3d12_internal_cmd_draw_mesh_indirect,
   panvk_d3d12_internal_cmd_draw_mesh_indirect_count,
   panvk_d3d12_internal_cmd_bind_xfb_buffers,
   panvk_d3d12_internal_cmd_begin_xfb,
   panvk_d3d12_internal_cmd_end_xfb,
   panvk_d3d12_internal_xfb_null_buffer,
   panvk_d3d12_internal_image_query,
   panvk_d3d12_internal_image_create,
   panvk_d3d12_internal_image_explicit_usable,
   panvk_d3d12_internal_image_destroy,
   panvk_d3d12_internal_present_kit_create,
   panvk_d3d12_internal_present_kit_destroy,
   panvk_d3d12_internal_present_kit_register,
   panvk_d3d12_internal_image_subresource,
   panvk_d3d12_internal_format_features,
   panvk_d3d12_internal_image_view_create,
   panvk_d3d12_internal_image_view_destroy,
   panvk_d3d12_internal_enabled_features,
   panvk_d3d12_internal_gfx_caps,
   panvk_d3d12_internal_device_lost,
   panvk_d3d12_internal_memory_offer,
   panvk_d3d12_internal_memory_reclaim,
   panvk_d3d12_internal_gfx_shader_compile,
   panvk_d3d12_internal_gfx_shader_destroy,
   panvk_d3d12_internal_queue_group_handle,
   panvk_d3d12_internal_cmd_dispatch_indirect_state,
   panvk_d3d12_internal_cmd_draw_indirect_state,
   panvk_d3d12_internal_cmd_draw_mesh_indirect_state,
   panvk_d3d12_internal_memory_set_log_owner,
   panvk_d3d12_internal_memory_import_at,
   panvk_d3d12_internal_pipeline_describe,
   panvk_d3d12_internal_sparse_buffer_create,
   panvk_d3d12_internal_sparse_buffer_destroy,
   panvk_d3d12_internal_sparse_image_create,
   panvk_d3d12_internal_sparse_image_destroy,
   panvk_d3d12_internal_sparse_image_layout,
   panvk_d3d12_internal_sparse_format_props,
   panvk_d3d12_internal_sparse_features,
   panvk_d3d12_internal_sparse_bind,
   panvk_d3d12_internal_sparse_bind_repeat,
   panvk_d3d12_internal_queue_completion,
   panvk_d3d12_internal_queue_note_sparse_done,
   panvk_d3d12_internal_rt_build_sizes,
   panvk_d3d12_internal_cmd_rt_build,
   panvk_d3d12_internal_cmd_rt_copy,
   panvk_d3d12_internal_cmd_rt_postbuild_info,
   panvk_d3d12_internal_rt_driver_identifier,
   panvk_d3d12_internal_rt_omm_build_sizes,
   panvk_d3d12_internal_cmd_rt_omm_build,
   panvk_d3d12_internal_rt_omm_driver_identifier,
   panvk_d3d12_internal_rt_pipeline_create,
   panvk_d3d12_internal_rt_pipeline_group_handles,
   panvk_d3d12_internal_rt_pipeline_group_stack_size,
   panvk_d3d12_internal_rt_pipeline_destroy,
   panvk_d3d12_internal_cmd_bind_rt_pipeline,
   panvk_d3d12_internal_cmd_set_rt_stack_size,
   panvk_d3d12_internal_cmd_trace_rays,
   panvk_d3d12_internal_cmd_trace_rays_indirect2,
   panvk_d3d12_internal_cmd_trace_rays_indirect_state,
   panvk_d3d12_internal_cmd_rt_bindings_for_test,
   panvk_d3d12_internal_device_kmod,
   panvk_d3d12_internal_vertex_stores_and_atomics,
   panvk_d3d12_internal_priv_bo_create,
   panvk_d3d12_internal_priv_bo_unref,
   panvk_d3d12_internal_shader_summary,
   panvk_d3d12_internal_memory_import_ex,
   panvk_d3d12_internal_address_stats,
};

} /* namespace */

int
main()
{
   std::printf("D12-PVK-API: internal interface header alone (C++)\n");

   check(api.instance_create != nullptr,
         "panvk_d3d12_internal_instance_create is resolved");
   check(api.instance_destroy != nullptr,
         "panvk_d3d12_internal_instance_destroy is resolved");
   check(api.physical_device_create != nullptr,
         "panvk_d3d12_internal_physical_device_create is resolved");
   check(api.physical_device_create_owned != nullptr,
         "panvk_d3d12_internal_physical_device_create_owned is resolved");
   check(api.physical_device_destroy != nullptr,
         "panvk_d3d12_internal_physical_device_destroy is resolved");
   check(api.logical_device_create != nullptr,
         "panvk_d3d12_internal_logical_device_create is resolved");
   check(api.logical_device_destroy != nullptr,
         "panvk_d3d12_internal_logical_device_destroy is resolved");
   check(api.zero_vertex_buffer_create != nullptr,
         "panvk_d3d12_internal_zero_vertex_buffer_create is resolved");
   check(api.zero_vertex_buffer_destroy != nullptr,
         "panvk_d3d12_internal_zero_vertex_buffer_destroy is resolved");
   check(api.address_reserve != nullptr,
         "panvk_d3d12_internal_address_reserve is resolved");
   check(api.address_range != nullptr,
         "panvk_d3d12_internal_address_range is resolved");
   check(api.gpu_info != nullptr,
         "panvk_d3d12_internal_gpu_info is resolved");
   check(api.shader_caps != nullptr,
         "panvk_d3d12_internal_shader_caps is resolved");
   check(api.memory_import != nullptr,
         "panvk_d3d12_internal_memory_import is resolved");
   check(api.memory_free != nullptr,
         "panvk_d3d12_internal_memory_free is resolved");
   check(api.memory_map != nullptr,
         "panvk_d3d12_internal_memory_map is resolved");
   check(api.memory_unmap != nullptr,
         "panvk_d3d12_internal_memory_unmap is resolved");
   check(api.memory_open != nullptr,
         "panvk_d3d12_internal_memory_open is resolved");
   check(api.buffer_create != nullptr,
         "panvk_d3d12_internal_buffer_create is resolved");
   check(api.buffer_destroy != nullptr,
         "panvk_d3d12_internal_buffer_destroy is resolved");
   check(api.binding_layouts_create != nullptr,
         "panvk_d3d12_internal_binding_layouts_create is resolved");
   check(api.binding_layouts_destroy != nullptr,
         "panvk_d3d12_internal_binding_layouts_destroy is resolved");
   check(api.shader_compile != nullptr,
         "panvk_d3d12_internal_shader_compile is resolved");
   check(api.shader_destroy != nullptr,
         "panvk_d3d12_internal_shader_destroy is resolved");
   check(api.queue_create != nullptr,
         "panvk_d3d12_internal_queue_create is resolved");
   check(api.queue_submit != nullptr,
         "panvk_d3d12_internal_queue_submit is resolved");
   check(api.queue_submit_markers != nullptr,
         "panvk_d3d12_internal_queue_submit_markers is resolved");
   check(api.queue_markers_dropped_for_test != nullptr,
         "panvk_d3d12_internal_queue_markers_dropped_for_test is resolved");
   check(api.queue_wait != nullptr,
         "panvk_d3d12_internal_queue_wait is resolved");
   check(api.queue_destroy != nullptr,
         "panvk_d3d12_internal_queue_destroy is resolved");
   check(api.timestamp_info != nullptr,
         "panvk_d3d12_internal_timestamp_info is resolved");
   check(api.queue_present_handles != nullptr,
         "panvk_d3d12_internal_queue_present_handles is resolved");
   check(api.queue_group != nullptr,
         "panvk_d3d12_internal_queue_group is resolved");
   check(api.heap_set_create != nullptr,
         "panvk_d3d12_internal_heap_set_create is resolved");
   check(api.heap_set_destroy != nullptr,
         "panvk_d3d12_internal_heap_set_destroy is resolved");
   check(api.heap_set_query != nullptr,
         "panvk_d3d12_internal_heap_set_query is resolved");
   check(api.cmd_bind_heap_sets != nullptr,
         "panvk_d3d12_internal_cmd_bind_heap_sets is resolved");
   check(api.cmd_push_root != nullptr,
         "panvk_d3d12_internal_cmd_push_root is resolved");
   check(api.cmd_compute_bindings_for_test != nullptr,
         "panvk_d3d12_internal_cmd_compute_bindings_for_test is resolved");
   check(api.cmd_gfx_bindings_for_test != nullptr,
         "panvk_d3d12_internal_cmd_gfx_bindings_for_test is resolved");
   check(api.cmd_pool_create != nullptr,
         "panvk_d3d12_internal_cmd_pool_create is resolved");
   check(api.cmd_pool_reset != nullptr,
         "panvk_d3d12_internal_cmd_pool_reset is resolved");
   check(api.cmd_pool_destroy != nullptr,
         "panvk_d3d12_internal_cmd_pool_destroy is resolved");
   check(api.cmdbuf_acquire != nullptr,
         "panvk_d3d12_internal_cmdbuf_acquire is resolved");
   check(api.cmdbuf_end != nullptr,
         "panvk_d3d12_internal_cmdbuf_end is resolved");
   check(api.cmd_barrier != nullptr,
         "panvk_d3d12_internal_cmd_barrier is resolved");
   check(api.cmd_copy_buffer != nullptr,
         "panvk_d3d12_internal_cmd_copy_buffer is resolved");
   check(api.cmd_update_buffer != nullptr,
         "panvk_d3d12_internal_cmd_update_buffer is resolved");
   check(api.cmd_fill_buffer != nullptr,
         "panvk_d3d12_internal_cmd_fill_buffer is resolved");
   check(api.query_pool_create != nullptr,
         "panvk_d3d12_internal_query_pool_create is resolved");
   check(api.query_pool_destroy != nullptr,
         "panvk_d3d12_internal_query_pool_destroy is resolved");
   check(api.query_pool_reset != nullptr,
         "panvk_d3d12_internal_query_pool_reset is resolved");
   check(api.cmd_init_query_pool != nullptr,
         "panvk_d3d12_internal_cmd_init_query_pool is resolved");
   check(api.cmd_write_timestamp != nullptr,
         "panvk_d3d12_internal_cmd_write_timestamp is resolved");
   check(api.cmd_begin_query != nullptr,
         "panvk_d3d12_internal_cmd_begin_query is resolved");
   check(api.cmd_end_query != nullptr,
         "panvk_d3d12_internal_cmd_end_query is resolved");
   check(api.cmd_copy_query_results != nullptr,
         "panvk_d3d12_internal_cmd_copy_query_results is resolved");
   check(api.cmd_bind_compute_shader != nullptr,
         "panvk_d3d12_internal_cmd_bind_compute_shader is resolved");
   check(api.cmd_dispatch != nullptr,
         "panvk_d3d12_internal_cmd_dispatch is resolved");
   check(api.cmd_dispatch_indirect != nullptr,
         "panvk_d3d12_internal_cmd_dispatch_indirect is resolved");
   check(api.cmd_set_predicate != nullptr,
         "panvk_d3d12_internal_cmd_set_predicate is resolved");
   check(api.cmd_predicate_for_test != nullptr,
         "panvk_d3d12_internal_cmd_predicate_for_test is resolved");
   check(api.cmd_set_forced_sample_count != nullptr,
         "panvk_d3d12_internal_cmd_set_forced_sample_count is resolved");
   check(api.cmd_present_order != nullptr,
         "panvk_d3d12_internal_cmd_present_order is resolved");
   check(api.cmd_begin_rendering != nullptr,
         "panvk_d3d12_internal_cmd_begin_rendering is resolved");
   check(api.cmd_end_rendering != nullptr,
         "panvk_d3d12_internal_cmd_end_rendering is resolved");
   check(api.cmd_clear_attachments != nullptr,
         "panvk_d3d12_internal_cmd_clear_attachments is resolved");
   check(api.cmd_clear_color_image != nullptr,
         "panvk_d3d12_internal_cmd_clear_color_image is resolved");
   check(api.cmd_copy_image_to_buffer != nullptr,
         "panvk_d3d12_internal_cmd_copy_image_to_buffer is resolved");
   check(api.cmd_copy_buffer_to_image != nullptr,
         "panvk_d3d12_internal_cmd_copy_buffer_to_image is resolved");
   check(api.cmd_copy_image != nullptr,
         "panvk_d3d12_internal_cmd_copy_image is resolved");
   check(api.cmd_blit_image != nullptr,
         "panvk_d3d12_internal_cmd_blit_image is resolved");
   check(api.cmd_resolve_image != nullptr,
         "panvk_d3d12_internal_cmd_resolve_image is resolved");
   check(api.cmd_bind_gfx_shaders != nullptr,
         "panvk_d3d12_internal_cmd_bind_gfx_shaders is resolved");
   check(api.cmd_set_gfx_state != nullptr,
         "panvk_d3d12_internal_cmd_set_gfx_state is resolved");
   check(api.cmd_gfx_state_for_test != nullptr,
         "panvk_d3d12_internal_cmd_gfx_state_for_test is resolved");
   check(api.cmd_set_vertex_attribute_formats != nullptr,
         "panvk_d3d12_internal_cmd_set_vertex_attribute_formats is resolved");
   check(api.cmd_bind_vertex_buffers != nullptr,
         "panvk_d3d12_internal_cmd_bind_vertex_buffers is resolved");
   check(api.cmd_bind_index_buffer != nullptr,
         "panvk_d3d12_internal_cmd_bind_index_buffer is resolved");
   check(api.cmd_set_topology != nullptr,
         "panvk_d3d12_internal_cmd_set_topology is resolved");
   check(api.cmd_set_patch_control_points != nullptr,
         "panvk_d3d12_internal_cmd_set_patch_control_points is resolved");
   check(api.cmd_set_viewports != nullptr,
         "panvk_d3d12_internal_cmd_set_viewports is resolved");
   check(api.cmd_set_scissors != nullptr,
         "panvk_d3d12_internal_cmd_set_scissors is resolved");
   check(api.cmd_set_blend_constants != nullptr,
         "panvk_d3d12_internal_cmd_set_blend_constants is resolved");
   check(api.cmd_set_depth_bounds != nullptr,
         "panvk_d3d12_internal_cmd_set_depth_bounds is resolved");
   check(api.cmd_set_stencil_reference != nullptr,
         "panvk_d3d12_internal_cmd_set_stencil_reference is resolved");
   check(api.cmd_set_depth_bias != nullptr,
         "panvk_d3d12_internal_cmd_set_depth_bias is resolved");
   check(api.cmd_set_depth_stencil_write != nullptr,
         "panvk_d3d12_internal_cmd_set_depth_stencil_write is resolved");
   check(api.cmd_draw != nullptr,
         "panvk_d3d12_internal_cmd_draw is resolved");
   check(api.cmd_draw_indexed != nullptr,
         "panvk_d3d12_internal_cmd_draw_indexed is resolved");
   check(api.cmd_draw_indirect != nullptr,
         "panvk_d3d12_internal_cmd_draw_indirect is resolved");
   check(api.cmd_bind_xfb_buffers != nullptr,
         "panvk_d3d12_internal_cmd_bind_xfb_buffers is resolved");
   check(api.cmd_begin_xfb != nullptr,
         "panvk_d3d12_internal_cmd_begin_xfb is resolved");
   check(api.cmd_end_xfb != nullptr,
         "panvk_d3d12_internal_cmd_end_xfb is resolved");
   check(api.xfb_null_buffer != nullptr,
         "panvk_d3d12_internal_xfb_null_buffer is resolved");
   check(api.image_query != nullptr,
         "panvk_d3d12_internal_image_query is resolved");
   check(api.image_create != nullptr,
         "panvk_d3d12_internal_image_create is resolved");
   check(api.image_explicit_usable != nullptr,
         "panvk_d3d12_internal_image_explicit_usable is resolved");
   check(api.image_destroy != nullptr,
         "panvk_d3d12_internal_image_destroy is resolved");
   check(api.present_kit_create != nullptr,
         "panvk_d3d12_internal_present_kit_create is resolved");
   check(api.present_kit_destroy != nullptr,
         "panvk_d3d12_internal_present_kit_destroy is resolved");
   check(api.present_kit_register != nullptr,
         "panvk_d3d12_internal_present_kit_register is resolved");
   check(api.image_subresource != nullptr,
         "panvk_d3d12_internal_image_subresource is resolved");
   check(api.format_features != nullptr,
         "panvk_d3d12_internal_format_features is resolved");
   check(api.image_view_create != nullptr,
         "panvk_d3d12_internal_image_view_create is resolved");
   check(api.image_view_destroy != nullptr,
         "panvk_d3d12_internal_image_view_destroy is resolved");
   check(api.enabled_features != nullptr,
         "panvk_d3d12_internal_enabled_features is resolved");
   check(api.gfx_caps != nullptr,
         "panvk_d3d12_internal_gfx_caps is resolved");
   check(api.device_lost != nullptr,
         "panvk_d3d12_internal_device_lost is resolved");
   check(api.memory_offer != nullptr,
         "panvk_d3d12_internal_memory_offer is resolved");
   check(api.memory_reclaim != nullptr,
         "panvk_d3d12_internal_memory_reclaim is resolved");
   check(api.gfx_shader_compile != nullptr,
         "panvk_d3d12_internal_gfx_shader_compile is resolved");
   check(api.gfx_shader_destroy != nullptr,
         "panvk_d3d12_internal_gfx_shader_destroy is resolved");
   check(api.queue_group_handle != nullptr,
         "panvk_d3d12_internal_queue_group_handle is resolved");
   check(api.cmd_dispatch_indirect_state != nullptr,
         "panvk_d3d12_internal_cmd_dispatch_indirect_state is resolved");
   check(api.cmd_draw_indirect_state != nullptr,
         "panvk_d3d12_internal_cmd_draw_indirect_state is resolved");
   check(api.cmd_draw_mesh_indirect_state != nullptr,
         "panvk_d3d12_internal_cmd_draw_mesh_indirect_state is resolved");
   check(api.memory_set_log_owner != nullptr,
         "panvk_d3d12_internal_memory_set_log_owner is resolved");
   check(api.memory_import_at != nullptr,
         "panvk_d3d12_internal_memory_import_at is resolved");
   check(api.pipeline_describe != nullptr,
         "panvk_d3d12_internal_pipeline_describe is resolved");
   check(api.sparse_buffer_create != nullptr,
         "panvk_d3d12_internal_sparse_buffer_create is resolved");
   check(api.sparse_buffer_destroy != nullptr,
         "panvk_d3d12_internal_sparse_buffer_destroy is resolved");
   check(api.sparse_image_create != nullptr,
         "panvk_d3d12_internal_sparse_image_create is resolved");
   check(api.sparse_image_destroy != nullptr,
         "panvk_d3d12_internal_sparse_image_destroy is resolved");
   check(api.sparse_image_layout != nullptr,
         "panvk_d3d12_internal_sparse_image_layout is resolved");
   check(api.sparse_format_props != nullptr,
         "panvk_d3d12_internal_sparse_format_props is resolved");
   check(api.sparse_features != nullptr,
         "panvk_d3d12_internal_sparse_features is resolved");
   check(api.sparse_bind != nullptr,
         "panvk_d3d12_internal_sparse_bind is resolved");
   check(api.sparse_bind_repeat != nullptr,
         "panvk_d3d12_internal_sparse_bind_repeat is resolved");
   check(api.queue_completion != nullptr,
         "panvk_d3d12_internal_queue_completion is resolved");
   check(api.queue_note_sparse_done != nullptr,
         "panvk_d3d12_internal_queue_note_sparse_done is resolved");
   check(api.rt_build_sizes != nullptr,
         "panvk_d3d12_internal_rt_build_sizes is resolved");
   check(api.cmd_rt_build != nullptr,
         "panvk_d3d12_internal_cmd_rt_build is resolved");
   check(api.cmd_rt_copy != nullptr,
         "panvk_d3d12_internal_cmd_rt_copy is resolved");
   check(api.cmd_rt_postbuild_info != nullptr,
         "panvk_d3d12_internal_cmd_rt_postbuild_info is resolved");
   check(api.rt_driver_identifier != nullptr,
         "panvk_d3d12_internal_rt_driver_identifier is resolved");
   check(api.rt_omm_build_sizes != nullptr,
         "panvk_d3d12_internal_rt_omm_build_sizes is resolved");
   check(api.cmd_rt_omm_build != nullptr,
         "panvk_d3d12_internal_cmd_rt_omm_build is resolved");
   check(api.rt_omm_driver_identifier != nullptr,
         "panvk_d3d12_internal_rt_omm_driver_identifier is resolved");
   check(api.rt_pipeline_create != nullptr,
         "panvk_d3d12_internal_rt_pipeline_create is resolved");
   check(api.rt_pipeline_group_handles != nullptr,
         "panvk_d3d12_internal_rt_pipeline_group_handles is resolved");
   check(api.rt_pipeline_group_stack_size != nullptr,
         "panvk_d3d12_internal_rt_pipeline_group_stack_size is resolved");
   check(api.rt_pipeline_destroy != nullptr,
         "panvk_d3d12_internal_rt_pipeline_destroy is resolved");
   check(api.cmd_bind_rt_pipeline != nullptr,
         "panvk_d3d12_internal_cmd_bind_rt_pipeline is resolved");
   check(api.cmd_set_rt_stack_size != nullptr,
         "panvk_d3d12_internal_cmd_set_rt_stack_size is resolved");
   check(api.cmd_trace_rays != nullptr,
         "panvk_d3d12_internal_cmd_trace_rays is resolved");
   check(api.cmd_trace_rays_indirect2 != nullptr,
         "panvk_d3d12_internal_cmd_trace_rays_indirect2 is resolved");
   check(api.cmd_trace_rays_indirect_state != nullptr,
         "panvk_d3d12_internal_cmd_trace_rays_indirect_state is resolved");
   check(api.cmd_rt_bindings_for_test != nullptr,
         "panvk_d3d12_internal_cmd_rt_bindings_for_test is resolved");
   check(api.device_kmod != nullptr,
         "panvk_d3d12_internal_device_kmod is resolved");
   check(api.vertex_stores_and_atomics != nullptr,
         "panvk_d3d12_internal_vertex_stores_and_atomics is resolved");
   check(api.priv_bo_create != nullptr,
         "panvk_d3d12_internal_priv_bo_create is resolved");
   check(api.priv_bo_unref != nullptr,
         "panvk_d3d12_internal_priv_bo_unref is resolved");
   check(api.shader_summary != nullptr,
         "panvk_d3d12_internal_shader_summary is resolved");
   check(api.memory_import_ex != nullptr,
         "panvk_d3d12_internal_memory_import_ex is resolved");
   check(api.address_stats != nullptr,
         "panvk_d3d12_internal_address_stats is resolved");

   /* 空设备：回假并写一行原因（原因只写第一次，之后的调用只计数）。 */
   {
      struct panvk_d3d12_shader_caps caps;

      check(!api.shader_caps(nullptr, &caps),
            "shader capabilities reject a NULL device");
   }

   check(sizeof(struct panvk_d3d12_gpu_info) == 24,
         "struct panvk_d3d12_gpu_info is 24 bytes");
   check(offsetof(struct panvk_d3d12_gpu_info, gpu_id) == 0,
         "gpu_id is at offset 0");
   check(offsetof(struct panvk_d3d12_gpu_info, variant) == 4,
         "variant is at offset 4");
   check(offsetof(struct panvk_d3d12_gpu_info, core_mask) == 8,
         "core_mask is at offset 8");
   check(offsetof(struct panvk_d3d12_gpu_info, l2_slices) == 16,
         "l2_slices is at offset 16");
   check(offsetof(struct panvk_d3d12_gpu_info, address_bits) == 20,
         "address_bits is at offset 20");
   check(sizeof(struct panvk_d3d12_shader_info) == 20,
         "struct panvk_d3d12_shader_info is 20 bytes");
   /* 着色器摘要：与 C 一份用例核对同一布局。 */
   check(offsetof(struct panvk_d3d12_shader_summary, writes_global) == 36,
         "summary writes_global is at offset 36");
   check(offsetof(struct panvk_d3d12_shader_summary, varyings_input) == 44,
         "summary varyings_input is at offset 44");
   check(offsetof(struct panvk_d3d12_shader_summary, varyings_output) == 340,
         "summary varyings_output is at offset 340");
   check(sizeof(struct panvk_d3d12_shader_summary) == 636,
         "struct panvk_d3d12_shader_summary is 636 bytes");

   /* 图形编译描述的强制采样数：四个字节，偏移 56。编译入口按它大于 1 与颜色
    * 附件个数大于 0 决定片元段加宽覆盖掩码。其后是深度范围测试的三项（偏移 60
    * 与 61 的两个 bool、偏移 64 的格式号），结构体因此是 68 字节。 */
   check(sizeof(((struct panvk_d3d12_gfx_state *)0)->forced_sample_count) == 4,
         "forced_sample_count is 4 bytes");
   check(offsetof(struct panvk_d3d12_gfx_state, forced_sample_count) == 56,
         "forced_sample_count is at offset 56");
   check(offsetof(struct panvk_d3d12_gfx_state, depth_bounds) == 60,
         "depth_bounds is at offset 60");
   check(offsetof(struct panvk_d3d12_gfx_state, depth_write_enable) == 61,
         "depth_write_enable is at offset 61");
   check(offsetof(struct panvk_d3d12_gfx_state, depth_format) == 64,
         "depth_format is at offset 64");
   check(sizeof(struct panvk_d3d12_gfx_state) == 68,
         "struct panvk_d3d12_gfx_state is 68 bytes");

   /* 强制采样数在帧缓冲描述符、采样位置表与绘制描述符里的取法（panvk_d3d12.h 的
    * 四个纯函数）。输入与 C 档那份相同：五个合法值加四个入口不应收下的值，目标
    * 采样数 1 与 4，SampleMask 0x1、0xF、0xFFFF 与 0x2。 */
   {
      static const uint32_t accepted[5] = {0, 1, 4, 8, 16};
      static const uint32_t rejected[4] = {2, 3, 17, 0xFFFFFFFFu};
      static const unsigned samples[2] = {1, 4};
      static const unsigned descriptors[5] = {0, 1, 4, 8, 16};
      static const uint16_t masks[4] = {0x1, 0xF, 0xFFFF, 0x2};
      char what[192];
      unsigned i, j, k;

      for (i = 0; i < 5; i++) {
         std::snprintf(what, sizeof(what),
                       "ForcedSampleCount %u is recorded unchanged", accepted[i]);
         check(panvk_d3d12_forced_samples_record(accepted[i]) == accepted[i],
               what);
      }
      for (i = 0; i < 4; i++) {
         std::snprintf(what, sizeof(what),
                       "ForcedSampleCount 0x%08x is recorded as 0", rejected[i]);
         check(panvk_d3d12_forced_samples_record(rejected[i]) == 0, what);
      }

      /* 归一：1 配单采样目标归 0，其余原样（判据与 gallium 的 pan_job.c 相同）。 */
      for (i = 0; i < 9; i++) {
         const uint32_t count = i < 5 ? accepted[i] : rejected[i - 5];
         const uint32_t recorded = panvk_d3d12_forced_samples_record(count);

         for (j = 0; j < 2; j++) {
            const unsigned nr = samples[j];
            const unsigned want = (recorded == 1 && nr <= 1) ? 0 : recorded;

            std::snprintf(what, sizeof(what),
                          "descriptor for ForcedSampleCount 0x%08x with %u "
                          "samples is %u", count, nr, want);
            check(panvk_d3d12_forced_samples_descriptor(recorded, nr) == want,
                  what);
         }
      }

      /* 采样位置表：取值 0 用目标采样数（改动前的取法），取 1 用单采样，大于 1 用
       * 强制采样数。 */
      for (i = 0; i < 5; i++) {
         for (j = 0; j < 2; j++) {
            const unsigned nr = samples[j];
            const unsigned want =
               descriptors[i] > 1 ? descriptors[i]
                                  : (descriptors[i] == 1 ? 1 : nr);

            std::snprintf(what, sizeof(what),
                          "sample positions for descriptor %u with %u samples is "
                          "%u", descriptors[i], nr, want);
            check(panvk_d3d12_forced_samples_positions(descriptors[i], nr) ==
                     want, what);
         }
      }

      /* 取值 0 时四条路径与改动前逐项相同。 */
      for (j = 0; j < 2; j++) {
         const unsigned nr = samples[j];

         std::snprintf(what, sizeof(what),
                       "descriptor for value 0 with %u samples is 0", nr);
         check(panvk_d3d12_forced_samples_descriptor(0, nr) == 0, what);
         std::snprintf(what, sizeof(what),
                       "sample positions for value 0 with %u samples is %u "
                       "unchanged", nr, nr);
         check(panvk_d3d12_forced_samples_positions(0, nr) == nr, what);

         for (k = 0; k < 2; k++) {
            std::snprintf(what, sizeof(what),
                          "multisample enable for value 0 keeps %u", k);
            check(panvk_d3d12_forced_samples_multisample_enable(k != 0, 0) ==
                     (k != 0), what);
         }

         for (k = 0; k < 4; k++) {
            std::snprintf(what, sizeof(what),
                          "sample mask for value 0 and mask 0x%04x is 0x%04x "
                          "(multisample) and 0xffff (single sample)",
                          masks[k], masks[k]);
            check(panvk_d3d12_forced_samples_sample_mask(true, 0, true,
                                                        masks[k]) == masks[k],
                  what);
            check(panvk_d3d12_forced_samples_sample_mask(false, 0, true,
                                                        masks[k]) == 0xFFFF,
                  what);
         }
      }

      /* multisample_enable：带强制采样数时为 1，不带时取目标是否多采样。 */
      for (i = 0; i < 5; i++) {
         for (k = 0; k < 2; k++) {
            const bool want = (k != 0) || descriptors[i] > 0;

            std::snprintf(what, sizeof(what),
                          "multisample enable for descriptor %u with target "
                          "multisample %u is %u", descriptors[i], k, want);
            check(panvk_d3d12_forced_samples_multisample_enable(k != 0,
                                                               descriptors[i]) ==
                     want, what);
         }
      }

      /* SampleMask：取值 1 逐位作用在输出采样上，大于 1 只看 0 号位，没有颜色
       * 渲染目标时全 1。每格四个 SampleMask 取值的期望。 */
      {
         static const struct {
            unsigned desc;
            bool color_attachment;
            uint16_t want[4];
         } mask_cases[10] = {
            {0, false, {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF}},
            {0, true, {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF}},
            {1, false, {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF}},
            {1, true, {0x1, 0xF, 0xFFFF, 0x2}},
            {4, false, {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF}},
            {4, true, {0xFFFF, 0xFFFF, 0xFFFF, 0x0}},
            {8, false, {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF}},
            {8, true, {0xFFFF, 0xFFFF, 0xFFFF, 0x0}},
            {16, false, {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF}},
            {16, true, {0xFFFF, 0xFFFF, 0xFFFF, 0x0}},
         };

         for (i = 0; i < 10; i++) {
            const bool mult = mask_cases[i].desc > 0;

            for (k = 0; k < 4; k++) {
               std::snprintf(what, sizeof(what),
                             "sample mask for descriptor %u mask 0x%04x with "
                             "color attachment %u is 0x%04x",
                             mask_cases[i].desc, masks[k],
                             mask_cases[i].color_attachment,
                             mask_cases[i].want[k]);
               check(panvk_d3d12_forced_samples_sample_mask(
                        mult, mask_cases[i].desc,
                        mask_cases[i].color_attachment,
                        masks[k]) == mask_cases[i].want[k], what);
            }
         }
      }
   }

   std::printf("RESULT %s\n", failures == 0 ? "PASS" : "FAIL");
   return failures == 0 ? 0 : 1;
}
