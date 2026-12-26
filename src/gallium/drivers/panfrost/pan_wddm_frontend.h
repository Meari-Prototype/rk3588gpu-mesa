/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * d3d10umd 前端直接调用的 panfrost 入口：资源、上下文与着色器三组。
 *
 * 声明只有这一份。定义方（pan_resource.c、pan_resource_wddm.c、
 * pan_resource_wddm_offer.c、pan_context.c、pan_shader.c、pan_disk_cache.c、
 * pan_gs.c）经 pan_context.h / pan_resource.h 包含本头，编译器
 * 按同一份原型核签名；前端的 C++ 文件直接包含本头。本头只含标准头与两个纯类型
 * 头（u_formats.h、shader_enums.h），其余类型前向声明，带 extern "C" 守卫。
 * 纯软件档（不链 panfrost）由前端 PanfrostStubs.c 包含本头、给同名空实现。
 *
 * 不加平台条件：前端只在 Windows 编，声明在别的平台上多出来也无害。视频取数口
 * （panfrost_wddm_video_*）在 pan_wddm_video.h，上下文同步口在 pan_wddm_sync.h。
 */
// 文档：D3D-GAL-PANF

#ifndef PAN_WDDM_FRONTEND_H
#define PAN_WDDM_FRONTEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util/format/u_formats.h"   /* enum pipe_format */
#include "compiler/shader_enums.h"   /* mesa_shader_stage */

struct pipe_screen;
struct pipe_context;
struct pipe_resource;
struct pipe_shader_state;
struct panfrost_resource;
struct panfrost_rasterizer;
struct panfrost_uncompiled_shader;

#ifdef __cplusplus
extern "C" {
#endif

/* ======================================================================== */
/* 资源（pan_resource.c、pan_resource_wddm.c、pan_resource_wddm_offer.c）    */
/* ======================================================================== */

/* D3D11 SetResourceMinLOD 的落点，不分平台：值记在资源上，纹理描述符的
 * Minimum LOD 在建描述符时从资源取（变了重建，pan_cmdstream.c / pan_texture.c）。 */
void
panfrost_resource_set_min_lod(struct pipe_resource *pres, float min_lod);

/* 映射要等 GPU 时的诊断口（pan_resource_map_fail.h）。
 * panfrost_set_map_wait_sink：阻塞读映射的分段等待写"还在等 / 到点"行的去处（行不
 *   含换行；NULL = 走 mesa_loge），进程级。
 * panfrost_map_busy_describe：本上下文最近一次 PIPE_MAP_DONTBLOCK 映射报忙的说明
 *   写进 buf（不含换行，截断到 size - 1），回写入的字符数；这次映射没有报忙（例如
 *   映射失败）时返回 0、buf 为空串。在映射返回 NULL 之后、同一上下文的下一次映射之前
 *   调。 */
void
panfrost_set_map_wait_sink(void (*sink)(const char *line));
unsigned
panfrost_map_busy_describe(struct pipe_context *pctx, char *buf, unsigned size);

/*
 * 设资源属主——分配日志（ETW，provider
 * Microsoft-Windows-D3DUmdLogging）负载里的 hD3DAllocation，由 D3D 用户态驱动
 * 前端在建设备、建 / 开 / 毁资源与轮换身份时给。属主非 0 时
 * Semantic 变 0（这条分配属于一个 D3D 资源），清 0 时回到标签对应的内部用途。
 * 资源换 BO（带丢弃的映射）时新 BO 自动继承属主并置 Renamed 位，不用再调。
 * 语义见 rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"用户态驱动的分配日志"。
 */
void
panfrost_resource_set_owner(struct panfrost_resource *rsrc, uint64_t h_d3d);

/* 改资源 BO 销毁时交给 Deallocate2 的运行时资源句柄。D3D 用户态驱动前端在
 * 交换链缓冲轮换身份之后，按身份所在槽的 hRTResource 给；只对带运行时资源
 * 句柄的自有导入 BO 生效，其余返回 false。 */
bool
panfrost_resource_set_rt_resource(struct panfrost_resource *rsrc,
                                  void *h_rt_resource);

/* 运行时即将回收运行时资源句柄：仍以它为销毁句柄的自有 BO 改为按句柄表销毁。
 * D3D 用户态驱动前端在自有共享槽的 DestroyResource 返回之前调。回改了的块数。 */
unsigned
panfrost_wddm_forget_rt_resource(struct pipe_screen *pscreen, void *h_rt_resource);

/* 读资源 BO 当前的销毁句柄，不是带句柄的自有导入时返回 NULL。 */
void *
panfrost_resource_get_rt_resource(struct panfrost_resource *rsrc);

/* 把资源的 BO 标为可显示分配：写它的批在提交时把分配句柄填进 WrittenPrimaries。
 * D3D10/11 前端建带 MISC_DISPLAYABLE_SURFACE 的资源时调一次。 */
void
panfrost_wddm_mark_displayable(struct pipe_resource *pres);

/* 平铺资源（Tier 1）的身份与固定布局。前端（d3d10umd）把下面两项约束原样
 * 传进来；本入口按约束排出 panfrost 自己的布局，预留长度取布局字节数向上取整
 * 到 64 KiB（建立后经 panfrost_wddm_tile_reservation_size 回给前端），再预留
 * GPU 地址、建身份分配。块号空间（标准块数、打包块数）由前端在建立之后按
 * 实际布局定（resource_get_param 与 panfrost_resource_gpu_va_sample_stride）。
 *
 *   row_align_B    固定 4096（一个 D3D 块拆成 4～16 段不连续地址，每段按
 *                  4096 对齐，见 tiled-objects/design.md）。平铺缓冲按线性
 *                  布局，不用这两个值，传 0。
 *   array_align_B  固定 64 KiB（数组每个切片的步长）。平铺缓冲传 0。
 *
 * 资源支持二维纹理（含数组、立方，1 与 4 个采样）与缓冲。缓冲按线性布局，
 * 一个 64 KiB 块是一段连续地址；纹理按固定的 U 形交错布局。返回的资源
 * rsrc->gpu_va_only 为真、rsrc->bo 为 NULL：没有 CPU 映射、不进缓存、不让出、
 * 不进批次的 BO 表（发射与批次跟踪的规则见 pan_gpu_va_only.h）；
 * uvec->gpu_va 是预留段的起点，块的映射由后续的页表更新路径做。
 * 失败返回 NULL 并写原因（对象、字段与取值）。 */
struct panfrost_gpu_va_layout {
   uint32_t row_align_B;
   uint32_t array_align_B;
};

struct pipe_resource *
panfrost_resource_create_gpu_va(struct pipe_screen *screen,
                                const struct pipe_resource *templ,
                                const struct panfrost_gpu_va_layout *layout,
                                uint64_t *out_va);

/* 平铺纹理第 level 级相邻两个采样平面的距离（pan_resource_level_layout 的
 * surface_stride_B）。gallium 的 resource_get_param 没有这一项；前端按它给
 * 4 个采样的块分段。不是平铺资源、级号越界或指针为空时返回 false。 */
bool panfrost_resource_gpu_va_sample_stride(struct pipe_resource *prsc,
                                            unsigned level,
                                            uint64_t *out_stride_B);

/* 资源级的让出与收回。offer 按运行时给的优先级让出资源的全部 BO，返回 false =
 * 有 BO 没让出，或者请求被拒（优先级越界、有共享 BO）。reclaim 回该资源要报给
 * 运行时的结果：true = 内容已丢弃。 */
bool
panfrost_resource_offer(struct pipe_context *pctx, struct panfrost_resource *rsrc,
                        unsigned priority);

bool
panfrost_resource_reclaim(struct panfrost_resource *rsrc);

/* DXGI 入口的让出日志按它报"让出了几块 BO"（六个槽位里非空的个数）。 */
unsigned
panfrost_resource_bo_count(struct panfrost_resource *rsrc);

/* AFBC 主表面的布局量。四个量都由 panfrost 自己的布局初始化给出，
 * 前端 CreateSharedResource 只取值，不另算尺寸。修饰符只认
 * DRM_FORMAT_MOD_ARM_AFBC(16x16 | YTR | SPARSE) 一种；软件档没有这份实现，
 * 前端 PanfrostStubs.c 的空实现回"没有 panfrost 屏"。status 给出第一条不满足
 * 的条件，供调用方按"拒绝要写原因"写日志；只有 OK 时 out 才写四个量。 */
struct panfrost_afbc_primary_layout {
   uint32_t wsi_row_pitch_B;
   uint32_t header_size_B;
   uint32_t body_offset_B;
   uint64_t total_size_B;
};

enum panfrost_afbc_primary_status {
   PANFROST_AFBC_PRIMARY_OK = 0,
   PANFROST_AFBC_PRIMARY_REJECT_SCREEN,
   PANFROST_AFBC_PRIMARY_REJECT_SIZE,
   PANFROST_AFBC_PRIMARY_REJECT_MODIFIER,
   PANFROST_AFBC_PRIMARY_REJECT_FORMAT,
   PANFROST_AFBC_PRIMARY_REJECT_LAYOUT,
};

const char *
panfrost_afbc_primary_status_name(enum panfrost_afbc_primary_status status);

enum panfrost_afbc_primary_status
panfrost_afbc_primary_layout(struct pipe_screen *screen,
                             enum pipe_format format,
                             unsigned width, unsigned height,
                             uint64_t modifier,
                             struct panfrost_afbc_primary_layout *out);

/* 共享资源的线性布局：总大小与第 0 级行距，创建方按它定分配大小。单 mip、单层按
 * "一行块的字节数向上取整到 row_pitch_align、行数按块行"给显式行距；多 mip、多层
 * 取隐式布局，打开方的 panfrost_resource_from_handle 按同一模板重算。screen 只用来
 * 取 arch（调用点在共享分流之后，是 panfrost 屏）。返回 false 时 *out_* 不写；
 * 单 mip 时 row_pitch_align 为 0 也返回 false。规则详见定义处。 */
bool
panfrost_wddm_shared_linear_layout(struct pipe_screen *pscreen,
                                   enum pipe_format format, unsigned width,
                                   unsigned height, unsigned last_level,
                                   unsigned array_size,
                                   uint32_t row_pitch_align,
                                   uint32_t *out_row_stride0,
                                   uint64_t *out_size);

/* ======================================================================== */
/* 上下文（pan_context.c）                                                   */
/* ======================================================================== */

/* 该 pipe 上下文提交所用的 D3D 运行时上下文 HANDLE（前端 d3d10umd
 * 填 DXGIDDICB_PRESENT.hContext 等用，呈现包因此排在此前已提交的渲染之后）。
 * 没有就返回 NULL：非 CSF 架构、组未建 / 已丢失（group_handle 0）、dev 不是
 * 回调传输建的。 */
void *panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx);

/* 该 pipe 上下文最近一次复位状态的来源（英文短串，例如 "read-back-refused"、
 * "kernel-device-removed"），前端在 get_device_reset_status 回非零之后调，用来
 * 写清设备移除的真实来源。*last_submit_failure 写最近一次提交失败的原因（没有
 * 时为 NULL）。非 CSF 架构或从没置过复位状态时返回 NULL。 */
const char *
panfrost_wddm_context_reset_source(struct pipe_context *pctx,
                                   const char **last_submit_failure);

/* 把 D3D11.1 的 ForcedSampleCount 写进光栅 CSO（struct panfrost_rasterizer_head）。
 * 前端（Rasterizer.cpp）建完 CSO 后对每个变体调一次，之后绑定该状态时
 * panfrost_bind_rasterizer_state 取值，绘制时进批次。只收功能规范 3.5.6.1 节的
 * 合法值 0、1、4、8、16，其余值（含 2）按 0 写并写一行原因；前端在建状态时已拒绝
 * 这些值。 */
void panfrost_rasterizer_set_force_samples(struct pipe_context *pctx,
                                           struct panfrost_rasterizer *rast,
                                           unsigned force_samples);

/* D11-OPT-TGVA：平铺资源的一次块级页表更新。前端（Tiled.cpp）把每个块的
 * 地址段换算好，这里按 128 项分块、排在渲染上下文之后执行。
 *
 * `va` 是绝对 GPU 地址，`size` 是段长（4 KiB 对齐），`alloc_size` 为 0 表示与
 * `size` 相同、否则是重复映射的分配范围；`alloc_offset` 是分配内偏移。
 * `mapped` 为假时映到本上下文的 64 KiB 占位分配。
 *
 * `no_overwrite` 对应 D3D 的 NO_OVERWRITE：为真时不先提交待执行批次。
 * 返回 0 时 `*out_done` 是已经处理到的栅栏点，下一批的信号值从它加一。 */
struct panfrost_tile_va_op {
   uint64_t va;
   uint64_t size;
   uint64_t alloc_size;
   uint64_t alloc_offset;
   uint32_t mapped;
};

int panfrost_wddm_tile_update_va(struct pipe_context *pctx,
                                 struct pipe_resource *tiled_res,
                                 struct pipe_resource *pool_res,
                                 const struct panfrost_tile_va_op *ops,
                                 uint32_t op_count, bool no_overwrite,
                                 uint64_t *out_done);

/* 销毁平铺资源前的空闲等待：提交待执行批次，等本上下文栅栏、VM 时间线与
 * 分页队列都到点。之后调用方才可以放掉预留段。 */
int panfrost_wddm_tile_wait_idle(struct pipe_context *pctx);

/* 平铺资源身份分配的预留段长（panfrost 布局字节数向上取整到 64 KiB）。预留
 * 长度只由 panfrost_resource_create_gpu_va 定，前端建立占位覆盖与核对布局都取
 * 这个值。 */
uint64_t panfrost_wddm_tile_reservation_size(struct pipe_resource *tiled_res);

/* ======================================================================== */
/* 着色器（pan_shader.c、pan_disk_cache.c、pan_gs.c）                        */
/* ======================================================================== */

/* 前端（Shader.cpp）建顶点、几何或域着色器的 CSO 用的私有入口：寄存器另写份的
 * 掩码（register_mirrors，位 r 表示把寄存器 r 的系统值分量另写到
 * VARYING_SLOT_VAR0 + r）在预编之前记上，预编的变体（顶点着色器与几何着色器的
 * rast 程序）按它取另写份的去留，与绘制时的键相同（pan_shader.c）。其余阶段返回
 * NULL 并写原因；几何着色器模拟关着时几何着色器返回 NULL。已经建好的 CSO 补记
 * 用 pan_context.h 的 panfrost_shader_set_register_mirrors。 */
void *panfrost_create_shader_state_mirrored(struct pipe_context *pctx,
                                            mesa_shader_stage stage,
                                            const struct pipe_shader_state *cso,
                                            uint32_t register_mirrors);

/* 运行时着色器缓存（WDDM 2.2）的钩子，前端（ShaderCache.cpp）按设备登记：get
 * 按键取回一份序列化的编译结果，put 存一份；context 原样回传。钩子与纯逻辑见
 * pan_shader_cache.h，取回登记值用 pan_context.h 的
 * panfrost_screen_get_shader_cache_hooks。 */
void panfrost_screen_set_shader_cache_hooks(
   struct pipe_screen *pscreen, void *context,
   bool (*get)(void *context, const uint8_t *key, size_t key_len, void **data,
               size_t *size),
   bool (*put)(void *context, const uint8_t *key, size_t key_len,
               const void *data, size_t size));

/* 11.x 的 RasterizedStream：记在流输出来源的 CSO 上（几何着色器的 CSO，或只做
 * 流输出时顶点着色器的 CSO）。gallium 的 pipe_shader_state 没有这个字段，前端
 * （Shader.cpp 的 CreateGeometryShaderWithStreamOutput11_1）建完状态后调它补记。
 * 缺省 0 = 流 0（D3D10 的唯一写法），10.x 路径不用调。取值的用法见定义处
 * （pan_gs.c）。 */
void
panfrost_gs_set_rasterized_stream(struct panfrost_uncompiled_shader *gs_state,
                                  unsigned stream);

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM_FRONTEND_H */
