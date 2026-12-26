/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_resource.c 与 pan_resource_wddm.c 之间的声明，pan_resource.c 无条件包含（只有声明，
 * 不写平台条件）；pan_resource_wddm.c 本身只在 with_panthor_win 档编。内容：搬到
 * pan_resource_wddm.c 的三个导入辅助（WDDM 分配、NT 句柄、全局句柄）与映射等待的读数，
 * pan_resource.c 去掉 static 的三个自有函数，以及 pan_resource.c 末尾给搬来的代码用的上游
 * static 垫片（_shim）；panfrost_resource_from_handle、panfrost_ptr_map 收成一行调用的
 * 钩子函数与 from_handle 的钩子之间传的状态结构。
 * 按值传或返回的结构与枚举包含对应的头，其余结构一律前向声明。
 *
 * 拒绝日志三个函数照旧声明在 pan_resource_ext_mem_win32.h，其余导出函数照旧在
 * pan_wddm_frontend.h。
 */
// 文档：D3D-RES-SHR、D11-OPT-TGVA、D3D-GAL-FLUSH

#ifndef PAN_RESOURCE_WDDM_H
#define PAN_RESOURCE_WDDM_H

#include <stdbool.h>
#include <stdint.h>

/* 垫片 panfrost_resource_setup_shim 按值的 enum pipe_format */
#include "util/format/u_formats.h"
/* panfrost_resource_level_layout 按值返回的 struct pan_resource_level_layout */
#include "pan_resource_layout.h"
/* enum pan_map_fail_reason、enum pan_map_busy_why、struct pan_map_wait_note */
#include "pan_resource_map_fail.h"
/* 状态结构按值的成员：struct pan_image_layout（同时给出 F5 形参要的完整
 * enum mali_texture_dimension）、struct pan_resource_ext_mem_win32_vk_plan */
#include "pan_layout.h"
#include "pan_resource_ext_mem_win32.h"

struct panfrost_resource;
struct panfrost_device;
struct winsys_handle;
struct pan_wddm_shared_import;
struct pan_wddm_shared_surf;
struct pan_image_layout_constraints;
struct pan_image_props;
struct panfrost_bo;
struct panfrost_context;
struct panfrost_transfer;
struct pipe_box;
struct pipe_resource;
struct pipe_screen;
struct pipe_transfer;

/* winsys_handle.type == WINSYS_HANDLE_TYPE_WDDM_ALLOCATION 的导入（d3d10umd 共享资源） */
int
panfrost_resource_import_bo_wddm(struct panfrost_resource *rsc,
                                 struct panfrost_device *dev,
                                 const struct winsys_handle *whandle);

/* 按 NT 句柄打开共享资源（D3D12、Vulkan 或 D3D11 建的），import 回填核对过的表面描述 */
int
panfrost_resource_import_bo_shared_nt(struct panfrost_resource *rsc,
                                      struct panfrost_device *dev,
                                      const struct winsys_handle *whandle,
                                      struct pan_wddm_shared_import *import);

/* 按全局（KMT）句柄打开共享资源，surf 回填核对过的表面描述 */
int
panfrost_resource_import_bo_shared_global(struct panfrost_resource *rsc,
                                          struct panfrost_device *dev,
                                          const struct winsys_handle *whandle,
                                          struct pan_wddm_shared_surf *surf);

/* 读回分段等待的日志口（panfrost_set_map_wait_sink 设置，进程级） */
extern void (*panfrost_map_wait_sink)(const char *line);

/* 映射要等 GPU 时的读数（pan_resource_map_fail.h 的 struct pan_map_wait_note） */
void
panfrost_map_wait_note_fill(struct panfrost_context *ctx,
                            const struct panfrost_bo *bo,
                            enum pan_map_busy_why why, bool wait_readers,
                            struct pan_map_wait_note *n);

/* pan_resource.c 去掉 static 的自有函数 */
struct pan_resource_level_layout
panfrost_resource_level_layout(const struct panfrost_resource *rsrc,
                               unsigned plane, unsigned level);

bool
panfrost_map_busy_record(struct panfrost_context *ctx,
                         const struct panfrost_bo *bo,
                         enum pan_map_busy_why why, bool wait_readers);

void *
panfrost_ptr_map_fail(struct panfrost_context *ctx,
                      struct panfrost_resource *rsrc,
                      struct panfrost_transfer *transfer,
                      struct pipe_transfer **out_transfer, unsigned level,
                      const struct pipe_box *box,
                      enum pan_map_fail_reason reason, uint64_t bytes, int ret);

/* pan_resource.c 末尾的上游 static 垫片（上游函数不去 static、不改名） */
bool
panfrost_resource_init_image_shim(struct pipe_screen *screen,
                                  struct panfrost_resource *rsc,
                                  const struct pan_image_props *iprops,
                                  unsigned plane_idx,
                                  const struct pan_image_layout_constraints *explicit_layout);

void
panfrost_resource_destroy_shim(struct pipe_screen *screen,
                               struct pipe_resource *pt);

char *
panfrost_resource_new_label_shim(struct panfrost_resource *rsrc,
                                 uint64_t modifier, const char *user_label);

void
panfrost_resource_setup_shim(struct pipe_screen *screen,
                             struct panfrost_resource *pres, uint64_t modifier,
                             enum pipe_format fmt, unsigned plane_idx);

int
panfrost_resource_import_bo_shim(struct panfrost_resource *rsc,
                                 struct panfrost_device *dev, int fd);

/* panfrost_resource_from_handle 的钩子之间传的 WDDM 局部：宿主在 F2 处整体零初始化，
 * 按指针交给 F3、F5（写）与 F7、F8（读） */
struct panfrost_from_handle_wddm {
   /* GL 一路（没有表面描述）由共用布局函数算出的布局（F3 算，F7 核） */
   struct pan_image_layout gl_layout;
   /* 按描述块（PanVK 导出的分配）还原：是不是二维图像（缓冲没有布局可核）、重算的布局
    * 与还原计划（F3 定，F7 核） */
   bool vk_desc_image;
   struct pan_image_layout vk_desc_layout;
   struct pan_resource_ext_mem_win32_vk_plan vk_plan;
   /* NT 句柄、32 位全局共享句柄两种共享导入（F3 定，F8 用） */
   bool shared_nt;
   bool shared_global;
   /* 带描述块的 WDDM 分配按创建方同一份 pan_wddm_shared_layout 重算的布局（F5 算，F7 核） */
   bool wddm_shared_layout;
   struct pan_image_layout shared_layout;
};

/* panfrost_resource_from_handle 的钩子（pan_resource_wddm.c；返回 bool 的 true = 宿主照原出口走） */
bool
panfrost_from_handle_wddm_open(struct pipe_screen *pscreen,
                               const struct pipe_resource *templat,
                               struct winsys_handle *whandle,
                               struct panfrost_device *dev,
                               struct panfrost_resource *rsc, uint64_t *mod,
                               uint32_t *wsi_row_pitch, uint64_t *wsi_offset,
                               bool *gl_layout_import, bool *vk_desc_import,
                               struct panfrost_from_handle_wddm *wst);

bool
panfrost_from_handle_wddm_shared_layout(struct pipe_screen *pscreen,
                                        const struct pipe_resource *templat,
                                        struct winsys_handle *whandle,
                                        struct panfrost_device *dev,
                                        struct panfrost_resource *rsc,
                                        enum mali_texture_dimension dim,
                                        uint64_t mod,
                                        struct pan_image_layout_constraints *explicit_layout,
                                        struct panfrost_from_handle_wddm *wst);

void
panfrost_from_handle_wddm_check_layout(const struct pipe_resource *templat,
                                       struct winsys_handle *whandle,
                                       struct panfrost_resource *rsc,
                                       uint64_t mod, bool gl_layout_import,
                                       bool *valid,
                                       const struct panfrost_from_handle_wddm *wst);

int
panfrost_from_handle_wddm_import_bo(struct panfrost_resource *rsc,
                                    struct panfrost_device *dev,
                                    struct winsys_handle *whandle,
                                    const struct panfrost_from_handle_wddm *wst);

/* panfrost_ptr_map 的钩子（pan_resource_wddm.c；返回 bool 的 true = 宿主照原出口走） */
bool
panfrost_ptr_map_wddm_server_wait(struct panfrost_context *ctx,
                                  struct panfrost_device *dev,
                                  struct panfrost_resource *rsrc,
                                  unsigned level, unsigned usage,
                                  const struct pipe_box *box,
                                  struct pipe_transfer **out_transfer);

bool
panfrost_ptr_map_wddm_staged_readback(struct panfrost_context *ctx,
                                      struct panfrost_resource *rsrc,
                                      struct panfrost_resource *staging,
                                      struct panfrost_transfer *transfer,
                                      struct pipe_transfer **out_transfer,
                                      unsigned level,
                                      const struct pipe_box *box);

bool
panfrost_ptr_map_wddm_direct_readback(struct panfrost_context *ctx,
                                      struct panfrost_resource *rsrc,
                                      struct panfrost_bo *bo,
                                      struct panfrost_transfer *transfer,
                                      struct pipe_transfer **out_transfer,
                                      unsigned level,
                                      const struct pipe_box *box);

void
panfrost_ptr_map_wddm_trace_read(struct panfrost_context *ctx,
                                 struct panfrost_bo *bo, unsigned usage,
                                 const struct pipe_box *box);

#endif /* PAN_RESOURCE_WDDM_H */
