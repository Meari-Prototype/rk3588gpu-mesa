/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：GL-ZINK-EXP

#ifndef ZINK_EXPORT_WIN32_H
#define ZINK_EXPORT_WIN32_H

/*
 * zink 在 Windows 上导出 GL 对象时的判定。纯函数，zink_resource.c 的导出入口
 * （resource_get_handle 的 Windows 一支）调用。
 *
 * 本头只依赖标准头与 winsys_handle.h，不包含 Vulkan 与 zink 的类型：调用方把
 * 资源的相关状态抄进 struct zink_w32x_res，判定因此能在主机单测里逐值核对，
 * 不必建 Vulkan 设备。日志由调用方写，本头不写。
 *
 * 判定次序（前一条拒绝时不再看后面）：
 *   1. 句柄类型不是 WINSYS_HANDLE_TYPE_WIN32_HANDLE：拒绝。导出只交 NT 句柄，
 *      OpenCL 的 GL 共享接口（mesa_glinterop.h）只收这一种。
 *   2. 窗口系统图像：拒绝。它的内存归窗口系统所有，不能换后备对象。
 *   3. 导入来的对象：拒绝。换后备对象会断开与导入内存的联系；Vulkan 驱动也
 *      不把导入的内存再导出。
 *   4. 用户内存：拒绝。内存归调用方所有，不能换后备对象，也不能导出。
 *   5. 稀疏资源：拒绝。没有一整块可以导出的内存。
 *   6. 图像有多个平面或是辅助平面：拒绝。导出接口只交一个平面的布局。
 *   7. 图像多重采样（nr_samples 大于 1；0 与 1 都是单采样）：拒绝。Vulkan 的
 *      线性图像只能单采样，导出要求线性布局。
 *   8. 已可导出，且是缓冲或线性图像：直接导出。
 *   9. 已可导出但图像不是线性：拒绝。这种图像取不到行距，导入方推不出布局。
 *  10. 其余：先换成可导出的线性后备对象，再导出。
 * 缓冲没有平面与采样数，第 6、7 两条只看图像。换后备对象前后的同步见
 * zink_w32x_rebind_sync。
 */

#include <stdbool.h>
#include <stdint.h>

#include "frontend/winsys_handle.h"

/* 取值与 drm_fourcc.h 的 DRM_FORMAT_MOD_LINEAR、DRM_FORMAT_MOD_INVALID 相同，由
 * zink_export_win32_test.c 对 drm_fourcc.h 做编译期核对。
 * zink_resource.c 在 Windows 上把这两个名字都定义成 0，不能用。 */
#define ZINK_W32X_MOD_LINEAR UINT64_C(0)
#define ZINK_W32X_MOD_INVALID UINT64_C(0x00ffffffffffffff)

enum zink_w32x_action {
   /* 资源已可导出，直接取句柄。 */
   ZINK_W32X_EXPORT,
   /* 先换成可导出的线性后备对象，再取句柄。 */
   ZINK_W32X_MAKE_EXPORTABLE,
   /* 不导出，原因见 enum zink_w32x_reason。 */
   ZINK_W32X_REJECT,
};

/* 拒绝的原因。NO_LINEAR_BACKING 及其后各项不由 zink_w32x_decide 给出，由导出
 * 入口在判定之后的步骤失败时使用，与前面各项共用名字表与计数。 */
enum zink_w32x_reason {
   ZINK_W32X_REASON_NONE,
   ZINK_W32X_REASON_HANDLE_TYPE,
   ZINK_W32X_REASON_DISPLAY_TARGET,
   ZINK_W32X_REASON_IMPORTED,
   ZINK_W32X_REASON_USER_MEMORY,
   ZINK_W32X_REASON_SPARSE,
   ZINK_W32X_REASON_MULTI_PLANE,
   ZINK_W32X_REASON_MULTISAMPLE,
   ZINK_W32X_REASON_OPTIMAL_EXPORTABLE,
   ZINK_W32X_REASON_NO_LINEAR_BACKING,
   ZINK_W32X_REASON_BAD_STRIDE,
   ZINK_W32X_REASON_GET_HANDLE_FAILED,
   ZINK_W32X_REASON_DUPLICATE_FAILED,
   ZINK_W32X_REASON_COUNT,
};

/* 判定用到的资源状态，由调用方从资源与后备对象抄出。 */
struct zink_w32x_res {
   /* resource_get_handle 收到的 winsys_handle::type。 */
   unsigned handle_type;
   bool is_buffer;
   /* pipe_resource::nr_samples；0 与 1 都是单采样。只对图像有意义。 */
   unsigned nr_samples;
   /* 格式的平面数（util_format_get_num_planes）。只对图像有意义。 */
   unsigned num_planes;
   /* 后备对象是多平面图像的辅助平面。只对图像有意义。 */
   bool is_aux;
   /* 窗口系统图像（后备对象带显示目标）。 */
   bool display_target;
   /* 建时带 winsys_handle（内存对象导入与 resource_from_handle）。 */
   bool imported;
   /* 建自 resource_from_user_memory。 */
   bool user_mem;
   /* PIPE_RESOURCE_FLAG_SPARSE。 */
   bool sparse;
   /* 后备对象的内存建时带导出类型。 */
   bool exportable;
   /* 图像按 VK_IMAGE_TILING_LINEAR 建；缓冲填真。 */
   bool linear;
};

/* 按头部注释的次序判定。只读入参、不分配；why 为空指针时不写原因，非空时
 * 导出（EXPORT 与 MAKE_EXPORTABLE）写 ZINK_W32X_REASON_NONE。 */
static inline enum zink_w32x_action
zink_w32x_decide(const struct zink_w32x_res *r, enum zink_w32x_reason *why)
{
   enum zink_w32x_reason reason = ZINK_W32X_REASON_NONE;
   enum zink_w32x_action action = ZINK_W32X_REJECT;

   if (r->handle_type != WINSYS_HANDLE_TYPE_WIN32_HANDLE)
      reason = ZINK_W32X_REASON_HANDLE_TYPE;
   else if (r->display_target)
      reason = ZINK_W32X_REASON_DISPLAY_TARGET;
   else if (r->imported)
      reason = ZINK_W32X_REASON_IMPORTED;
   else if (r->user_mem)
      reason = ZINK_W32X_REASON_USER_MEMORY;
   else if (r->sparse)
      reason = ZINK_W32X_REASON_SPARSE;
   else if (!r->is_buffer && (r->num_planes > 1 || r->is_aux))
      reason = ZINK_W32X_REASON_MULTI_PLANE;
   else if (!r->is_buffer && r->nr_samples > 1)
      reason = ZINK_W32X_REASON_MULTISAMPLE;
   else if (r->exportable && (r->is_buffer || r->linear))
      action = ZINK_W32X_EXPORT;
   else if (r->exportable)
      reason = ZINK_W32X_REASON_OPTIMAL_EXPORTABLE;
   else
      action = ZINK_W32X_MAKE_EXPORTABLE;

   if (why)
      *why = reason;
   return action;
}

/* 换后备对象（ZINK_W32X_MAKE_EXPORTABLE）时要做的同步，按位组合。
 *
 * 导出的 NT 句柄由另一个设备导入（rusticl 用 panfrost 打开同一块内存）。Windows
 * 上没有 dma-buf 那样的隐式同步：导入方在取得时只等调用方上下文的 GLsync，看不
 * 到复制上下文的批次。旧对象的内容（例如还挂着、没进批次的清除）在复制上下文里
 * 复制进新对象，复制没做完就交出句柄，导入方读到的是新对象的初值。
 *   FLUSH_CALLER  先 flush 调用方上下文：挂起的清除与未提交的命令进批次，在队列上
 *                 排在复制之前。没有调用方上下文时不做。
 *   WAIT_COPY     复制上下文提交之后等它做完，再交出句柄。复制批次的时间线信号覆盖
 *                 同一队列上提交更早的批次，等到它也就等到了上一步 flush 的命令。
 * 直接导出与拒绝不换后备对象，两步都不做。 */
#define ZINK_W32X_SYNC_FLUSH_CALLER (1u << 0)
#define ZINK_W32X_SYNC_WAIT_COPY (1u << 1)

static inline unsigned
zink_w32x_rebind_sync(enum zink_w32x_action action, bool has_caller)
{
   if (action != ZINK_W32X_MAKE_EXPORTABLE)
      return 0;
   return (has_caller ? ZINK_W32X_SYNC_FLUSH_CALLER : 0) | ZINK_W32X_SYNC_WAIT_COPY;
}

/* 原因的英文小写名，用于日志。越界的值返回 "unknown"。 */
static inline const char *
zink_w32x_reason_name(enum zink_w32x_reason reason)
{
   static const char *const names[ZINK_W32X_REASON_COUNT] = {
      [ZINK_W32X_REASON_NONE] = "none",
      [ZINK_W32X_REASON_HANDLE_TYPE] = "handle_type",
      [ZINK_W32X_REASON_DISPLAY_TARGET] = "display_target",
      [ZINK_W32X_REASON_IMPORTED] = "imported",
      [ZINK_W32X_REASON_USER_MEMORY] = "user_memory",
      [ZINK_W32X_REASON_SPARSE] = "sparse",
      [ZINK_W32X_REASON_MULTI_PLANE] = "multi_plane",
      [ZINK_W32X_REASON_MULTISAMPLE] = "multisample",
      [ZINK_W32X_REASON_OPTIMAL_EXPORTABLE] = "optimal_exportable",
      [ZINK_W32X_REASON_NO_LINEAR_BACKING] = "no_linear_backing",
      [ZINK_W32X_REASON_BAD_STRIDE] = "bad_stride",
      [ZINK_W32X_REASON_GET_HANDLE_FAILED] = "get_handle_failed",
      [ZINK_W32X_REASON_DUPLICATE_FAILED] = "duplicate_failed",
   };

   if ((unsigned)reason >= ZINK_W32X_REASON_COUNT || !names[reason])
      return "unknown";
   return names[reason];
}

/* 核对报出的行距：不为 0，且不小于一行像素的字节数（宽 × 每块字节）。宽或
 * 每块字节为 0 时说明资源描述有误，返回假。乘法在 64 位里做，不会溢出。 */
static inline bool
zink_w32x_stride_ok(uint32_t width, uint32_t block_bytes, uint64_t stride)
{
   if (width == 0 || block_bytes == 0)
      return false;
   return stride != 0 && stride >= (uint64_t)width * block_bytes;
}

#endif /* ZINK_EXPORT_WIN32_H */
