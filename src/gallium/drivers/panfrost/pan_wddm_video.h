/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * rk3588gpu-win：d3d10umd 视频提交前段要用的三个 panfrost 私有取数入口，以及视频
 * 处理器绘制前后的 pipe 状态保存与还原两项。
 * 前端只有 pipe_screen / pipe_context / pipe_resource，而 kmod 设备、3D 上下文在
 * kmod 层的组句柄、VM 栅栏、资源落在分配里的位置、blitter 保存的状态都在 panfrost
 * 内部，所以开这几个口让前端把提交、同步与绘制需要的值取到手，本头不接提交本身
 * （提交与映射、等待与信号都经 kmod 传输表与
 * pan_wddm_fence_*。
 *
 * 与 pan_wddm_sync.h（上下文同步口）同一分层：本头只用标准类型与前向声明的不透明
 * 结构，前端可直接经 extern "C" 声明引用；纯 panfrost 私有，不引 DDI。取不到值时的
 * 返回口径与 panfrost_wddm_context_sync / panfrost_wddm_context_runtime_hcontext 一致：
 *   · 指针型（kmod 设备）：拿不到返回 NULL（非 CSF 架构、kmod 未建）；
 *   · int 型：0 = 成功、出参已填；-ENOSYS = 没有这条路（非 CSF、组未建 / 已丢失）；
 *     -EINVAL = 参数指向的对象不成立（如别名没有后备 BO、平铺资源没有分配）。
 * 失败时所有出参一律清零。
 *
 * 前端经 /alternatename 弱链接这些入口（写法照 FE/SharedSync.cpp 的
 * d3d10umd_no_wddm_context_sync 段）：纯软件构建里 panfrost 没编入，落到前端里的空
 * 实现返回 NULL / -ENOSYS；软件屏本就不建 VideoDevice、走不到这里。
 */
// 文档：VID-D11V-SUB

#ifndef PAN_WDDM_VIDEO_H
#define PAN_WDDM_VIDEO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pipe_screen;
struct pipe_context;
struct pipe_resource;
struct pan_kmod_dev;   /* pan_kmod.h 的定义不需要，只当不透明句柄传（fence.h 同款约定） */
struct pan_wddm_fence; /* 上下文内的 VM monitored fence 快照（pan_wddm_fence.h） */

/* 1) 由屏取 kmod 设备。前端拿它作 kmod 视频入口（建上下文、映射、提交、栅栏）的第一
 *    参；本头只交出指针，不建任何上下文。非 CSF 架构或 kmod 设备未建时返回 NULL。 */
struct pan_kmod_dev *
panfrost_wddm_video_kmod_dev(struct pipe_screen *screen);

/* 2) 由平面别名 pipe_resource 取落在这块 KMT 分配里的三项：
 *      out_alloc_handle  分配的 KMT 句柄（供 32 位映射 / MakeResident 指这块分配）；
 *      out_alloc_size    整块分配的字节数（供核映射范围不越分配）；
 *      out_plane_offset  本平面在分配内的起始偏移（写表地址 = 32 位基址 + 此偏移）。
 *    成功返回 0；别名没有后备 BO（缓冲外的 gpu_va_only、或未建成）返回 -EINVAL。
 *    偏移取显式层距导入记进布局的 slices[0].offset_B（= 导入侧给的 winsys_handle.offset）。 */
int
panfrost_wddm_video_resource_alloc(struct pipe_resource *pres,
                                   uint32_t *out_alloc_handle,
                                   uint64_t *out_alloc_size,
                                   uint64_t *out_plane_offset);

/* 2b) 一块光栅表面在分配里的位置。视频处理硬件（RGA3）只读写线性排布，本结构
 *     把 panfrost 的布局换成它要的几项读数：
 *       alloc_handle   分配的 KMT 句柄（32 位映射用）；
 *       alloc_size     整块分配的字节数；
 *       offset         第 0 层第 0 级在这一块分配里的偏移；
 *       layer_stride   层距（单层时为 0）；
 *       row_stride     一行的字节数；
 *       linear         布局是线性（其余三项在不是线性时不可用）；
 *       converted      这一次调用把它转成了线性（分配换过，句柄要重新取）。
 *     不是线性的资源：make_linear 为真且 panfrost 控制着布局（modifier_constant
 *     为假）时先转成线性再取；否则返回 -EINVAL，linear 保持 0。没有后备 BO（平铺
 *     身份分配、未建成）同样返回 -EINVAL，linear 保持它的取值。 */
struct panfrost_wddm_raster
{
   uint32_t alloc_handle;
   uint64_t alloc_size;
   uint64_t offset;
   uint64_t layer_stride;
   uint32_t row_stride;
   bool     linear;
   bool     converted;
};

int
panfrost_wddm_video_resource_raster(struct pipe_context *pctx,
                                    struct pipe_resource *pres,
                                    bool make_linear,
                                    struct panfrost_wddm_raster *out);

/* 2c) 视频处理硬件写过这一级之后置有效位、清校验和有效位（与 GPU 侧的块拷贝
 *     同一写法）：3D 一侧此后不会把这一级当成没有内容而跳过清除，校验和也
 *     不再当作可用。 */
void
panfrost_wddm_video_resource_written(struct pipe_resource *pres, unsigned level);

/* 3) 取本 pipe 上下文的 3D 上下文在 kmod 层的组句柄与其 VM 栅栏：
 *      out_group_handle  3D 组句柄（kmod 层 32 位 id；视频→3D 方向的等待排在它上面）；
 *      out_vm_fence      指向本上下文内活跃的 VM 栅栏（3D→视频方向的 GPU 等取它的
 *                        handle / cpu_va / gpu_va；不拷贝，用完即弃，上下文重建后作废）。
 *    成功返回 0；非 CSF 架构、组未建 / 已丢失（group_handle 0）返回 -ENOSYS。
 *    CSF 架构上另把进程 VM 尚未完成的分页点交给 kmod 视频层
 *    （pan_wddm_kmod_video_note_paging），此后本设备的视频提交在视频上下文上先等它：
 *    建 BO 时的驻留可能还排在分页队列里，只有 panfrost 设备知道 VM。前端每一帧提交
 *    之前都调本函数，所以放在这里；组未建时同样交。 */
int
panfrost_wddm_video_context_sync(struct pipe_context *pctx,
                                 uint32_t *out_group_handle,
                                 struct pan_wddm_fence **out_vm_fence);

/* 4) 视频处理与 10 位转换绘制前后的 pipe 状态保存与还原。
 *    前端的绘制在设备自己的 pipe 上下文上进行，会改帧缓冲、视口、裁剪框、混合、
 *    深度模板、片元着色器、采样器状态与视图、顶点状态、光栅化器与片元常量缓冲。
 *    保存把它们记进上下文里只给这两项用的一份快照（ctx->video_saver，与 u_blitter
 *    清除、blit 用的 ctx->blitter 分开），并把渲染条件关掉（这些绘制必须无条件
 *    执行）；还原按保存的值逐项写回，另有裁剪框、渲染条件与"保存时没有顶点缓冲"
 *    三项在还原段单独处理（见 .c 的注释）。保存位取"纹理 | 帧缓冲 | 片元状态 |
 *    片元常量"。两项之间可以调用清除与 blit。
 *    返回 0 成功；-ENOSYS 表示没有这条路径（非 CSF、还没保存过），-ENOMEM 表示
 *    快照无法创建，调用方此时不绘制。 */
int
panfrost_wddm_video_state_save(struct pipe_context *pctx);

int
panfrost_wddm_video_state_restore(struct pipe_context *pctx);

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM_VIDEO_H */
