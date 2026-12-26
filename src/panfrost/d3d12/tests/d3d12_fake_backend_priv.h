/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假后端各族 .c 之间的私有接口：核心（d3d12_fake_backend.c）导出的记步，各族导出
 * 的子表对象、主表项、跨族协作函数与 reset。只给 d3d12_fake_backend*.c 包含；用例
 * 只包含 d3d12_fake_backend.h。
 */
// 文档：D12-TEST-UNIT

#ifndef D3D12_FAKE_BACKEND_PRIV_H
#define D3D12_FAKE_BACKEND_PRIV_H

#include "d3d12_cmd_backend.h"
#include "d3d12_device.h"
#include "d3d12_present_backend.h"
#include "d3d12_rt_backend.h"
#include "d3d12_shader_backend.h"
#include "d3d12_sparse_backend.h"
#include "d3d12_video_backend.h"

#include <stdint.h>

/* d3d12_fake_backend.c（核心）：按调用次序记一步（步骤表与各族共用）。 */
void
d3d12_fake_record(const char *name);

/* d3d12_fake_backend_video.c：视频子表不是 const，用例经 VDPU121 计数的注入摘掉或
 * 装回其中一项，reset 时恢复。 */
extern struct d3d12_video_backend d3d12_fake_video_backend;

void
d3d12_fake_video_reset(void);

/* d3d12_fake_backend_sparse.c */
extern const struct d3d12_sparse_backend d3d12_fake_sparse_backend;

void
d3d12_fake_sparse_reset(void);

/* d3d12_fake_backend_raytrace.c（光追族一律叫 d3d12_fake_raytrace_*：d3d12_fake_rt_*
 * 是模拟运行时 d3d12_fake_rt.c 的名字） */
extern const struct d3d12_rt_backend d3d12_fake_raytrace_backend;

void
d3d12_fake_raytrace_reset(void);

/* d3d12_fake_backend_shader.c：着色器子表（主表的 .shader 指向它）。 */
extern const struct d3d12_shader_backend d3d12_fake_shader_backend;

void
d3d12_fake_shader_reset(void);

/* d3d12_fake_backend_image.c：主表里图像五项、格式能力、图形能力、着色器能力、
 * 适配器硬件事实与视图两项共 11 项装的函数（主表在核心）。 */
HRESULT
d3d12_fake_image_query(struct d3d12_device *dev,
                       const struct d3d12_image_params *params,
                       struct d3d12_texture_info *out_info);

bool
d3d12_fake_image_explicit_usable(struct d3d12_device *dev,
                                 const struct d3d12_image_params *params,
                                 const char **out_reason);

HRESULT
d3d12_fake_image_create(struct d3d12_device *dev,
                        const struct d3d12_image_params *params, void *memory,
                        uint64_t offset, void **out_image,
                        uint64_t *out_address);

void
d3d12_fake_image_destroy(struct d3d12_device *dev, void *image);

HRESULT
d3d12_fake_image_subresource(struct d3d12_device *dev, void *image,
                             unsigned plane, unsigned mip_level,
                             unsigned array_layer,
                             struct d3d12_texture_subresource_info *out_info);

HRESULT
d3d12_fake_format_features(struct d3d12_device *dev, uint32_t pipe_format,
                           struct d3d12_format_features *out_info);

bool
d3d12_fake_gfx_caps(struct d3d12_device *dev, struct d3d12_gfx_caps *out);

bool
d3d12_fake_shader_caps(struct d3d12_device *dev, struct d3d12_shader_caps *out);

bool
d3d12_fake_adapter_hw(struct d3d12_device *dev,
                      struct d3d12_caps_adapter_hw *out);

HRESULT
d3d12_fake_image_view_create(struct d3d12_device *dev,
                             const struct d3d12_image_view_params *params,
                             void **out_view,
                             struct d3d12_image_view_descs *out_descs);

void
d3d12_fake_image_view_destroy(struct d3d12_device *dev, void *view);

void
d3d12_fake_image_reset(void);

/* d3d12_fake_backend_queue.c：主表里队列、时间戳、设备丢失、提交点完成与跨队列 GPU
 * 等待共 8 项，呈现子表，提交点推进与 reset。 */
HRESULT
d3d12_fake_queue_create(struct d3d12_device *dev, void *h_rt_command_queue,
                        uint32_t priority, void **out_queue);

HRESULT
d3d12_fake_queue_destroy(struct d3d12_device *dev, void *queue, bool skip_wait);

HRESULT
d3d12_fake_queue_submit(struct d3d12_device *dev, void *queue,
                        void *const *init_query_pools,
                        uint32_t init_query_pool_count, void *const *cmdbufs,
                        uint32_t count, uint64_t *out_point);

HRESULT
d3d12_fake_queue_submit_markers(
   struct d3d12_device *dev, void *queue, void *const *init_query_pools,
   uint32_t init_query_pool_count, void *const *cmdbufs, uint32_t count,
   const struct pan_wddm_submit_markers *markers, uint64_t *out_point);

bool
d3d12_fake_timestamp_info(struct d3d12_device *dev, uint64_t *out_frequency,
                          uint64_t *out_counter);

bool
d3d12_fake_device_lost(struct d3d12_device *dev);

HRESULT
d3d12_fake_queue_point_done(struct d3d12_device *dev, void *queue,
                            uint64_t point);

HRESULT
d3d12_fake_queue_gpu_wait_queue(struct d3d12_device *dev, void *queue,
                                void *other, uint64_t point,
                                uint64_t *inout_point);

extern const struct d3d12_present_backend d3d12_fake_present_backend;

void
d3d12_fake_queue_raise_point(uint64_t point);

void
d3d12_fake_queue_reset(void);

/* d3d12_fake_backend_cmd.c：主表里堆集与查询池共 5 项，命令子表，供呈现子表引用
 * 的呈现次序、供光追子表引用的改状态间接光追派发，跨族记提交、清计数与 reset。 */
HRESULT
d3d12_fake_heap_set_create(struct d3d12_device *dev, uint32_t set_index,
                           uint64_t gpu_address, void *cpu_address,
                           uint32_t desc_count, void **out);

void
d3d12_fake_heap_set_destroy(struct d3d12_device *dev, void *set);

HRESULT
d3d12_fake_query_pool_create(struct d3d12_device *dev, uint32_t kind,
                             uint32_t count, uint32_t statistics,
                             void **out_pool);

void
d3d12_fake_query_pool_destroy(struct d3d12_device *dev, void *pool);

HRESULT
d3d12_fake_query_pool_reset(struct d3d12_device *dev, void *pool,
                            uint32_t first, uint32_t count);

extern const struct d3d12_cmd_backend d3d12_fake_cmd_backend;

HRESULT
d3d12_fake_cmd_present_order(struct d3d12_device *dev, void *cmdbuf);

HRESULT
d3d12_fake_cmd_trace_rays_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
   uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count, const struct d3d12_istat_desc *desc);

void
d3d12_fake_cmd_mark_submitted(void *queue, void *const *cmdbufs,
                              uint32_t count);

void
d3d12_fake_cmd_clear_calls(void);

void
d3d12_fake_cmd_reset(void);

#endif /* D3D12_FAKE_BACKEND_PRIV_H */
