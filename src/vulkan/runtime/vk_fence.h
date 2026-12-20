/*
 * Copyright © 2021 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */
#ifndef VK_FENCE_H
#define VK_FENCE_H

#include "vk_object.h"
#include "vk_sync.h"

#ifdef __cplusplus
extern "C" {
#endif

struct vk_sync;

struct vk_fence {
   struct vk_object_base base;

   /* Temporary fence state.
    *
    * A fence *may* have temporary state.  That state is added to the fence by
    * an import operation and is reset back to NULL when the fence is reset.
    * A fence with temporary state cannot be signaled because the fence must
    * already be signaled before the temporary state can be exported from the
    * fence in the other process and imported here.
    */
   struct vk_sync *temporary;

   /** Permanent fence state.
    *
    * Every fence has some form of permanent state.
    *
    * This field must be last
    */
   alignas(8) struct vk_sync permanent;
};

VK_DEFINE_NONDISP_HANDLE_CASTS(vk_fence, base, VkFence,
                               VK_OBJECT_TYPE_FENCE);

VkResult vk_fence_create(struct vk_device *device,
                         const VkFenceCreateInfo *pCreateInfo,
                         const VkAllocationCallbacks *pAllocator,
                         struct vk_fence **fence_out);

void vk_fence_destroy(struct vk_device *device,
                      struct vk_fence *fence,
                      const VkAllocationCallbacks *pAllocator);

void vk_fence_reset_temporary(struct vk_device *device,
                              struct vk_fence *fence);

static inline struct vk_sync *
vk_fence_get_active_sync(struct vk_fence *fence)
{
   return fence->temporary ? fence->temporary : &fence->permanent;
}

#ifdef _WIN32
/* Win32 句柄的栅栏类型判定（纯函数）：GetPhysicalDeviceExternalFenceProperties
 * 与两个 Win32 入口、以及主机单测都用这一份。
 *
 * 句柄类型由类型的两个 Win32 回调算出：import_win32_handle / export_win32_handle
 * 非空即支持 OPAQUE_WIN32。KMT 句柄（OPAQUE_WIN32_KMT）要的是不持引用的全局
 * 句柄，本驱动的同步对象给不出，恒为 0。
 *
 * 栅栏要的类型特征是 BINARY | CPU_WAIT | CPU_RESET：二值信号量额外要求
 * GPU_WAIT（vk_semaphore.c 的 get_semaphore_sync_type），驱动的栅栏类型不声明
 * 它，因此信号量选不到栅栏类型。 */
static inline VkExternalFenceHandleTypeFlags
vk_win32_fence_import_types(const struct vk_sync_type *type)
{
   return type->import_win32_handle ?
          VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT : 0;
}

static inline VkExternalFenceHandleTypeFlags
vk_win32_fence_export_types(const struct vk_sync_type *type)
{
   return type->export_win32_handle ?
          VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT : 0;
}

static inline VkExternalFenceHandleTypeFlags
vk_win32_fence_handle_types(const struct vk_sync_type *type)
{
   return vk_win32_fence_export_types(type) &
          vk_win32_fence_import_types(type);
}

static inline bool
vk_win32_fence_type_matches(const struct vk_sync_type *type,
                            VkExternalFenceHandleTypeFlags handle_types)
{
   static const enum vk_sync_features req_features =
      VK_SYNC_FEATURE_BINARY |
      VK_SYNC_FEATURE_CPU_WAIT |
      VK_SYNC_FEATURE_CPU_RESET;

   if (req_features & ~type->features)
      return false;

   return !(handle_types & ~vk_win32_fence_handle_types(type));
}

/* 按 supported_sync_types 的次序选第一个能用的类型；NULL = 没有。
 *
 * 不带导出信息的栅栏（handle_types 为 0）也选第一个满足特征的类型。规范允许
 * 把 Win32 句柄永久导入任何栅栏（VkImportFenceWin32HandleInfoKHR 的有效用法
 * 不要求栅栏带导出信息建），运行时的永久导入又只能在建时选定的类型上做，
 * 因此驱动要把能导入 Win32 句柄的栅栏类型排在其它栅栏类型之前（dozen 的
 * 同步类型表同一做法）。 */
static inline const struct vk_sync_type *
vk_win32_fence_select_type(const struct vk_sync_type *const *types,
                           VkExternalFenceHandleTypeFlags handle_types)
{
   for (const struct vk_sync_type *const *t = types; *t; t++) {
      if (vk_win32_fence_type_matches(*t, handle_types))
         return *t;
   }

   return NULL;
}

/* vkImportFenceWin32HandleKHR 的判定（纯函数）。type 是要接收载荷的类型：
 * 永久导入时是栅栏建时选定的类型，暂时导入时是按句柄类型选出的类型（选不到
 * 时为 NULL）。可以导入时返回 NULL，否则返回英文的拒绝原因（写进日志）。
 * 句柄与名字的互斥由类型的 import_win32_handle 回调判定。 */
static inline const char *
vk_win32_fence_import_reject_reason(const struct vk_sync_type *type,
                                    VkExternalFenceHandleTypeFlagBits handle_type)
{
   if (handle_type == VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT)
      return "OPAQUE_WIN32_KMT is not supported (the driver's sync objects "
             "have no global share handle)";
   if (handle_type != VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT)
      return "handleType is not a Win32 fence handle type";
   if (type == NULL)
      return "no fence sync type can import OPAQUE_WIN32";
   if (!(vk_win32_fence_handle_types(type) & handle_type))
      return "the fence sync type has no Win32 import";
   return NULL;
}

/* vkGetFenceWin32HandleKHR 的判定（纯函数）。sync 是栅栏当前的载荷（有暂时
 * 载荷时是暂时载荷）。可以导出时返回 NULL，否则返回英文的拒绝原因。
 * 载荷没有 VK_SYNC_IS_SHAREABLE，说明它建时没带 OPAQUE_WIN32 导出信息、也不是
 * 导入来的（VUID-VkFenceGetWin32HandleInfoKHR-handleType-01448）；这时运行时的
 * vk_sync_export_win32_handle 会断言，因此在入口先拒绝。 */
static inline const char *
vk_win32_fence_export_reject_reason(const struct vk_sync *sync,
                                    VkExternalFenceHandleTypeFlagBits handle_type)
{
   if (handle_type != VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT)
      return "handleType is not OPAQUE_WIN32";
   if (!(vk_win32_fence_export_types(sync->type) & handle_type))
      return "the payload's sync type has no Win32 export";
   if (!(sync->flags & VK_SYNC_IS_SHAREABLE))
      return "the payload was created without OPAQUE_WIN32 in "
             "VkExportFenceCreateInfo::handleTypes and was not imported";
   return NULL;
}
#endif /* _WIN32 */

#ifdef __cplusplus
}
#endif

#endif /* VK_FENCE_H */
