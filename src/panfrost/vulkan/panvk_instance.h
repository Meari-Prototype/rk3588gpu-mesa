/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_INSTANCE_H
#define PANVK_INSTANCE_H

#include <stdint.h>

#include "vk_instance.h"
#include "util/xmlconfig.h"

#include "lib/kmod/pan_kmod.h"

#define PANVK_DEBUG(category) (unlikely(panvk_debug & PANVK_DEBUG_##category))

enum panvk_debug_flags {
   PANVK_DEBUG_STARTUP = 1 << 0,
   PANVK_DEBUG_NIR = 1 << 1,
   PANVK_DEBUG_TRACE = 1 << 2,
   PANVK_DEBUG_SYNC = 1 << 3,
   PANVK_DEBUG_NO_AFBC = 1 << 4,
   PANVK_DEBUG_LINEAR = 1 << 5,
   PANVK_DEBUG_DUMP = 1 << 6,
   /* 诊断开关：图形绘制的 DCD 不允许前向像素剔除（Forward Pixel Kill，较晚绘制的不透明
    * 片元通过早深度测试后，丢掉同一像素上排队未着色的较早片元）。剔除与否取决于
    * 片元在流水线里的时序，用于在开发板上判断读回结果随运行变化是否与它有关
    * （csf/panvk_vX_cmd_draw.c 的 DCD 标志字）。只影响性能，不改正确的绘制结果。 */
   PANVK_DEBUG_NO_FPK = 1 << 7,
   PANVK_DEBUG_CS = 1 << 8,
   PANVK_DEBUG_COPY_GFX = 1 << 9,
   PANVK_DEBUG_FORCE_SIMULTANEOUS = 1 << 10,
   PANVK_DEBUG_IMPLICIT_OTHERS_INV = 1 << 11,
   PANVK_DEBUG_FORCE_BLACKHOLE = 1 << 12,
   PANVK_DEBUG_WSI_AFBC = 1 << 13,
   PANVK_DEBUG_NO_WB_MMAP = 1 << 14,
   PANVK_DEBUG_NO_USER_MMAP_SYNC = 1 << 15,
   PANVK_DEBUG_COHERENT_BEFORE_CACHED = 1 << 16,
   /* 线框与点填充的选路诊断：绘制绑上多边形模式几何着色器时，每台设备每种状态
    * 组合写一行（csf/panvk_vX_cmd_gs.c 的 polygon_mode_route_diag）。 */
   PANVK_DEBUG_POLYGON_MODE = 1 << 17,
   /* 线框与点填充的位置记录：多边形模式几何着色器的光栅化段把交给硬件的位置
    * 另写一份到记录缓冲，命令缓冲重置或销毁时连同顶点着色器的输出与索引缓冲
    * 一起写进日志（csf/panvk_vX_cmd_gs.c 的 cmd_polygon_mode_trace_flush）。
    * 打开后编出的是带记录写的着色器变体；缺省的变体不变。 */
   PANVK_DEBUG_POLYGON_MODE_POSITIONS = 1 << 18,
   /* 线框与点填充的绘制转储：光栅化段那次 RUN_IDVS 发出之后，命令流把 IDVS 的
    * 寄存器与 tiler 描述符存进命令缓冲内存，命令缓冲重置或销毁时按字段解码写进
    * 日志（csf/panvk_vX_polygon_mode_draw.c）。着色器不变。 */
   PANVK_DEBUG_POLYGON_MODE_DRAW = 1 << 19,
   /* 线框的对照变体：光栅化段那次绘制只保留实例 0 的最后一个输入图元，其余图元
    * 的索引写成重启值（panvk_polygon_mode_gs.h 的"对照变体"）。 */
   PANVK_DEBUG_POLYGON_MODE_KEEP_LAST = 1 << 20,
   /* 线框的对照变体：在 polygon_mode_keep_last 之上，最后一个图元的索引值加 8、
    * 顶点偏移写 -8，光栅化段算出的位置不变，硬件读到的索引值变了。 */
   PANVK_DEBUG_POLYGON_MODE_SHIFT_LAST = 1 << 21,
   /* 线框的对照做法：多边形模式几何着色器按线段列表 v0 v1、v1 v2、v2 v0 输出，
    * 不按缺省的线带 v0 v1 v2 v0 加图元重启（panvk_polygon_mode_gs.h 的
    * panvk_polygon_mode_gs_output_prim）。用于在开发板上对照两种做法。 */
   PANVK_DEBUG_POLYGON_MODE_LINE_LIST = 1 << 22,
   /* 线框的对照变体：实例 0 中只保留环境变量 PANVK_POLYGON_MODE_KEEP 列出的
    * 输入图元（例如 "0,3"），其余图元的索引写成重启值。 */
   PANVK_DEBUG_POLYGON_MODE_KEEP = 1 << 23,
   /* 线框的对照变体：实例 0 的最后一个输入图元的索引移到索引缓冲最前，其余图元
    * 按原次序排在其后。 */
   PANVK_DEBUG_POLYGON_MODE_LAST_FIRST = 1 << 24,
   /* 线框的对照变体：线模式的绘制不剔除，并按 polygon_mode_last_first 的次序
    * 改写索引：原本被剔除的图元画在最后一个图元之后，使这次绘制的包围范围变大。 */
   PANVK_DEBUG_POLYGON_MODE_FAR_EDGE = 1 << 25,
   /* 线框的诊断：光栅化段那次绘制完成之后，命令流把硬件的位置 FIFO（tiler 描述符
    * 的几何缓冲）整块拷进命令缓冲内存，命令缓冲重置或销毁时按顶点查找并写进日志
    * （panvk_polygon_mode_gs.h 的"读回位置 FIFO"）。 */
   PANVK_DEBUG_POLYGON_MODE_READBACK = 1 << 26,
   /* 线框的对照变体：实例 0 的全部索引槽按环境变量 PANVK_POLYGON_MODE_INDICES
    * 给出的值改写，个数不足的槽写重启值（panvk_polygon_mode_gs.h 的"对照变体"）。 */
   PANVK_DEBUG_POLYGON_MODE_INDICES = 1 << 27,
   /* 线框的候选修法：线模式的光栅化段按图元拆成多次 RUN_IDVS，每次画一个图元的
    * 索引槽（panvk_polygon_mode_gs.h 的 panvk_polygon_mode_split_count）。 */
   PANVK_DEBUG_POLYGON_MODE_SPLIT = 1 << 28,
   /* 线框的候选修法：线模式的绘制在 DCD 的第 0 个标志字设 Primitive Barrier
    * （panvk_polygon_mode_hw_primitive_barrier）。 */
   PANVK_DEBUG_POLYGON_MODE_BARRIER = 1 << 29,
   /* 线框的退回开关：线模式的绘制把位置 FIFO 格式写回 Basic（缺省写 Extended，
    * panvk_polygon_mode_extended_fifo）。 */
   PANVK_DEBUG_POLYGON_MODE_FIFO_BASIC = 1 << 30,
};

/* 诊断开关：增量渲染的记录。tiler OOM 异常处理程序把每一次处理看到的各平铺器
 * 描述符的状态写进片元子队列的诊断缓冲，拆队列时写进日志
 * （csf/panvk_tiler_oom_diag.h）。只在建设备之前读一次：处理程序在建设备时生成。
 * 枚举常量放不下第 31 位以上的值，这一位用宏定义。 */
#define PANVK_DEBUG_TILER_OOM_DIAG (1ull << 32)

/* 内存类型表的次序反向开关：缺省是写合并（HOST_VISIBLE | HOST_COHERENT）在下标小
 * 的位置、非一致的 HOST_CACHED 排在它之后（见 panvk_memory_type_rules.h 的头注释）；
 * 这个开关把两种换回去（上游次序）。COHERENT_BEFORE_CACHED（第 16 位）保留为强制
 * 缺省次序的开关，与这个同时打开时仍按缺省次序。枚举常量放不下第 31 位，用宏。 */
#define PANVK_DEBUG_CACHED_BEFORE_COHERENT (1ull << 31)

extern uint64_t panvk_debug;

/* rk3588gpu-win：Windows 走 win32 WSI（软件呈现，、7.8 节第 8 条） */
#if defined(VK_USE_PLATFORM_WAYLAND_KHR) || \
    defined(VK_USE_PLATFORM_WIN32_KHR) || \
    defined(VK_USE_PLATFORM_XCB_KHR) || \
    defined(VK_USE_PLATFORM_XLIB_KHR) || \
    defined(VK_USE_PLATFORM_DISPLAY_KHR)
#define PANVK_USE_WSI_PLATFORM
#endif

struct panvk_instance {
   struct vk_instance vk;

   uint32_t api_version;

   struct driOptionCache dri_options;
   struct driOptionCache available_dri_options;

   uint8_t driver_build_sha[SHA1_DIGEST_LENGTH];
   uint32_t force_vk_vendor;

   bool enable_vertex_pipeline_stores_atomics;
   bool force_enable_shader_atomics;

   struct {
      struct pan_kmod_allocator allocator;
   } kmod;
};

VK_DEFINE_HANDLE_CASTS(panvk_instance, vk.base, VkInstance,
                       VK_OBJECT_TYPE_INSTANCE)

static inline struct panvk_instance *
to_panvk_instance(struct vk_instance *instance)
{
   return container_of(instance, struct panvk_instance, vk);
}

#endif
