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
#ifndef VK_SEMAPHORE_H
#define VK_SEMAPHORE_H

#include "vk_object.h"
#include "vk_sync.h"

#ifdef __cplusplus
extern "C" {
#endif

struct vk_sync;

struct vk_semaphore {
   struct vk_object_base base;

   /** VkSemaphoreTypeCreateInfo::semaphoreType */
   VkSemaphoreType type;

   /* Temporary semaphore state.
    *
    * A semaphore *may* have temporary state.  That state is added to the
    * semaphore by an import operation and is reset back to NULL when the
    * semaphore is reset.  A semaphore with temporary state cannot be signaled
    * because the semaphore must already be signaled before the temporary
    * state can be exported from the semaphore in the other process and
    * imported here.
    */
   struct vk_sync *temporary;

   /** Permanent semaphore state.
    *
    * Every semaphore has some form of permanent state.
    *
    * This field must be last
    */
   alignas(8) struct vk_sync permanent;
};

VK_DEFINE_NONDISP_HANDLE_CASTS(vk_semaphore, base, VkSemaphore,
                               VK_OBJECT_TYPE_SEMAPHORE);

void vk_semaphore_reset_temporary(struct vk_device *device,
                                  struct vk_semaphore *semaphore);

static inline struct vk_sync *
vk_semaphore_get_active_sync(struct vk_semaphore *semaphore)
{
   return semaphore->temporary ? semaphore->temporary : &semaphore->permanent;
}

#ifdef _WIN32
/* 信号量的 Win32 句柄类型判定（纯函数）：vk_semaphore.c 的句柄类型函数、两个
 * Win32 入口与主机单测都用这一份。
 *
 * 类型带 import_win32_handle / export_win32_handle 回调即支持 OPAQUE_WIN32；
 * 带 TIMELINE 特征的另支持 D3D12_FENCE（D3D12 栅栏就是时间线）。KMT 句柄不支持：
 * 驱动的同步对象没有全局共享句柄。 */
static inline VkExternalSemaphoreHandleTypeFlags
vk_win32_semaphore_import_types(const struct vk_sync_type *type)
{
   if (type->import_win32_handle == NULL)
      return 0;
   return VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT |
          ((type->features & VK_SYNC_FEATURE_TIMELINE) ?
           VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT : 0);
}

static inline VkExternalSemaphoreHandleTypeFlags
vk_win32_semaphore_export_types(const struct vk_sync_type *type)
{
   if (type->export_win32_handle == NULL)
      return 0;
   return VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT |
          ((type->features & VK_SYNC_FEATURE_TIMELINE) ?
           VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT : 0);
}

/* vkImportSemaphoreWin32HandleKHR 的判定（纯函数）。type 是要接收载荷的类型：
 * 永久导入时是信号量建时选定的类型，暂时导入时是按句柄类型选出的类型（选不到
 * 时为 NULL）。可以导入时返回 NULL，否则返回英文的拒绝原因（写进日志）。
 *
 * 二值信号量的类型（二值包装）没有 Win32 回调，查询侧对它报 0，导入一律拒绝；
 * 暂时导入进时间线信号量是使用错误（VUID-VkImportSemaphoreWin32HandleInfoKHR-flags-03322），
 * 这一条由入口按原样以 VK_ERROR_UNKNOWN 拒绝，不在这里判。 */
static inline const char *
vk_win32_semaphore_import_reject_reason(const struct vk_sync_type *type,
                                        VkExternalSemaphoreHandleTypeFlagBits handle_type)
{
   if (handle_type == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT)
      return "OPAQUE_WIN32_KMT is not supported (the driver's sync objects "
             "have no global share handle)";
   if (handle_type != VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT &&
       handle_type != VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT)
      return "handleType is not a Win32 semaphore handle type";
   if (type == NULL)
      return "no semaphore sync type of this semaphore type can import "
             "the handle type";
   if (!(vk_win32_semaphore_import_types(type) &
         vk_win32_semaphore_export_types(type) & handle_type))
      return "the semaphore sync type cannot import this handle type (binary "
             "semaphores have no Win32 handle; D3D12_FENCE needs a timeline)";
   return NULL;
}

/* vkGetSemaphoreWin32HandleKHR 的判定（纯函数）。sync 是信号量当前的载荷。
 * 载荷没有 VK_SYNC_IS_SHAREABLE，说明它建时没带导出信息、也不是导入来的
 * （VUID-VkSemaphoreGetWin32HandleInfoKHR-handleType-01126）；这时运行时的
 * vk_sync_export_win32_handle 会断言，因此在入口先拒绝。 */
static inline const char *
vk_win32_semaphore_export_reject_reason(const struct vk_sync *sync,
                                        VkExternalSemaphoreHandleTypeFlagBits handle_type)
{
   if (handle_type != VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT &&
       handle_type != VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT)
      return "handleType is not OPAQUE_WIN32 or D3D12_FENCE";
   if (!(vk_win32_semaphore_export_types(sync->type) & handle_type))
      return "the payload's sync type cannot export this handle type";
   if (!(sync->flags & VK_SYNC_IS_SHAREABLE))
      return "the payload was created without this handle type in "
             "VkExportSemaphoreCreateInfo::handleTypes and was not imported";
   return NULL;
}
#endif /* _WIN32 */

#ifdef __cplusplus
}
#endif

#endif /* VK_SEMAPHORE_H */

