/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include "genxml/decode.h"

#include "vulkan/util/vk_util.h"

#include "panvk_android.h"
#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_memory_type_rules.h"
#include "panvk_entrypoints.h"
#include "panvk_ext_mem_win32.h"

#include "pan_props.h"

#include "util/log.h"

#include "vk_debug_utils.h"
#include "vk_log.h"

#ifdef _WIN32
/* rk3588gpu-win：按 NT 句柄、全局共享句柄或名字打开共享资源（kmod 的三种来源
 * 入口与表面描述）；导出侧另要图像的实际布局与其用共享布局函数算出的布局比较
 * （panvk_image.h 的 panvk_image_shared_layout_diff） */
#include "kmod/pan_wddm_xport.h"

/* 视频单元用的 32 位地址：映射由视频一侧按需建，解映射在这里（释放 BO 之前） */
#include "panvk_video.h"
#include "panvk_image.h"
#include "panvk_physical_device.h"

/* 导出的行距取两个前端与 PanVK 共用的唯一行距函数 */
#include "lib/pan_wddm_shared_layout.h"
#endif

/* 拒绝时的原因行按原因计数，第 1 次、第 10 次与 100 的倍数次各写一行并带次数，
 * 其余只计数（panvk_ext_mem_win32_log_due；串行上板时一轮日志要看得出是哪个原因、
 * 多不多）。程序输出的字符串用英文，注释用中文。来源判定、绑定核对与判定入口的
 * 拒绝按状态各自计数，导入参数的拒绝共用一个计数 */
static uint32_t panvk_ext_mem_win32_import_info_count;
static uint32_t panvk_ext_mem_win32_status_counts[PANVK_EXT_MEM_WIN32_STATUS_COUNT];

/* 第 1 次、第 10 次与 100 的倍数次才写这一行 */
static bool
panvk_ext_mem_win32_log_due(uint32_t n)
{
   return n == 1 || n == 10 || (n % 100) == 0;
}

/* 来源判定的拒绝行：写对象（句柄类型、句柄值或名字）与第一处不合格的字段。
 * 出错的是描述块时，字段名与原因短语来自 pan_wddm_shared_desc_check；出错的是
 * 头部、格式或句柄类型时来自 panvk_ext_mem_win32_classify */
void
panvk_ext_mem_win32_log_source(const char *object, uint32_t handle_type,
                               uint64_t handle, const uint16_t *name,
                               const struct panvk_ext_mem_win32_classified *c)
{
   /* 按原因（状态）各自计数：来源判定与绑定核对的原因很多，共用一个计数时
    * 前一个原因会占掉后一个原因的第一行 */
   const uint32_t idx = (uint32_t)c->status < PANVK_EXT_MEM_WIN32_STATUS_COUNT
                           ? (uint32_t)c->status
                           : 0;
   const uint32_t n = ++panvk_ext_mem_win32_status_counts[idx];

   if (!panvk_ext_mem_win32_log_due(n))
      return;

   if (name != NULL) {
      mesa_loge("panvk: %s rejected: handleType 0x%x (%s), name \"%ls\", "
                "field %s is 0x%" PRIx64 " (%s), reason: %s "
                "(this reason %u times)",
                object, handle_type,
                panvk_ext_mem_win32_handle_type_name(handle_type),
                (const wchar_t *)name,
                c->field != NULL ? c->field : "-", c->value,
                c->reason != NULL ? c->reason : "-",
                panvk_ext_mem_win32_status_name(c->status), (unsigned)n);
      return;
   }

   mesa_loge("panvk: %s rejected: handleType 0x%x (%s), handle 0x%" PRIx64
             ", field %s is 0x%" PRIx64 " (%s), reason: %s "
             "(this reason %u times)",
             object, handle_type,
             panvk_ext_mem_win32_handle_type_name(handle_type), handle,
             c->field != NULL ? c->field : "-", c->value,
             c->reason != NULL ? c->reason : "-",
             panvk_ext_mem_win32_status_name(c->status), (unsigned)n);
}

/* 导入参数的拒绝行：句柄与名字各自有没有给出，写字段名不写裸数 */
void
panvk_ext_mem_win32_log_import_info(const char *object, uint32_t handle_type,
                                    bool has_handle, bool has_name,
                                    enum panvk_ext_mem_win32_status status)
{
   const uint32_t n = ++panvk_ext_mem_win32_import_info_count;

   if (!panvk_ext_mem_win32_log_due(n))
      return;

   mesa_loge("panvk: %s rejected: handleType 0x%x (%s), field handle %s, "
             "field name %s, reason: %s (this reason %u times)",
             object, handle_type,
             panvk_ext_mem_win32_handle_type_name(handle_type),
             has_handle ? "is given" : "is NULL",
             has_name ? "is given" : "is NULL",
             panvk_ext_mem_win32_status_name(status), (unsigned)n);
}

#ifdef _WIN32
/* 导出侧的原因行：对象、导出类型、分配大小、专用图像的格式与修饰符、第一处不合格
 * 的字段与原值。outcome 写结果："rejected"（分配失败）或 "written as a heap
 * only"（专用图像 D3D 表达不了，描述块退回堆加覆盖缓冲，分配仍然成功）。按原因
 * （状态）各自计数，第 1 次、第 10 次与 100 的倍数次各写一行
 * （panvk_ext_mem_win32_log_due），其余只计数。描述块过不了核对时字段、原值与
 * 原因短语来自 pan_wddm_shared_desc_check */
static uint32_t
   panvk_ext_mem_win32_export_counts[PANVK_EXT_MEM_WIN32_STATUS_COUNT];

static void
panvk_ext_mem_win32_log_export(const char *object, const char *outcome,
                               uint32_t handle_types, uint64_t size,
                               uint32_t vk_format, uint64_t modifier,
                               enum panvk_ext_mem_win32_status status,
                               const char *field, uint64_t value,
                               const char *reason)
{
   const uint32_t idx = (uint32_t)status < PANVK_EXT_MEM_WIN32_STATUS_COUNT
                           ? (uint32_t)status
                           : 0;
   const uint32_t n = ++panvk_ext_mem_win32_export_counts[idx];

   if (!panvk_ext_mem_win32_log_due(n))
      return;

   mesa_loge("panvk: %s %s: export handleTypes 0x%x, %" PRIu64
             " bytes, VkFormat %u, modifier 0x%016" PRIx64 ", field %s is "
             "0x%" PRIx64 " (%s), reason: %s (this reason %u times)",
             object, outcome, handle_types, size, vk_format, modifier,
             field != NULL ? field : "-", value,
             reason != NULL ? reason : "-",
             panvk_ext_mem_win32_status_name(status), (unsigned)n);
}
#endif

/* 大小不够单独一行：只写"装不下"看不出差多少。开发板那次差 2560 字节，就是
 * 请求字节数与按页取整的差，有了这两个数一眼能分清 */
static uint32_t panvk_ext_mem_win32_size_count;
void
panvk_ext_mem_win32_log_size_handle(const char *object, uint32_t handle_type,
                                    uint64_t wanted,
                                    const struct panvk_ext_mem_win32_import_desc *desc)
{
   const uint32_t n = ++panvk_ext_mem_win32_size_count;
   if (!panvk_ext_mem_win32_log_due(n))
      return;

   mesa_loge("panvk: %s rejected: handleType 0x%x (%s), %" PRIu64
             " bytes wanted, the shared allocation is %ux%u pitch %u "
             "DXGI_FORMAT %u with %" PRIu64 " bytes requested (%" PRIu64
             " in 4 KiB pages), reason: %s (this reason %u times)",
             object, handle_type,
             panvk_ext_mem_win32_handle_type_name(handle_type), wanted,
             desc->width, desc->height, desc->pitch, desc->dxgi_format,
             desc->size, panvk_ext_mem_win32_shared_capacity(desc->size),
             panvk_ext_mem_win32_status_name(PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL),
             (unsigned)n);
}

void
panvk_ext_mem_win32_log_size(const char *object, uint64_t wanted,
                             const struct panvk_ext_mem_win32_import_desc *desc)
{
   panvk_ext_mem_win32_log_size_handle(object, PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT,
                                       wanted, desc);
}

static void
panvk_memory_emit_report(struct panvk_device *device,
                         const struct panvk_device_memory *mem,
                         const VkMemoryAllocateInfo *alloc_info,
                         VkResult result)
{
   if (likely(!device->vk.memory_reports))
      return;

   if (result != VK_SUCCESS) {
      vk_emit_device_memory_report(
         &device->vk, VK_DEVICE_MEMORY_REPORT_EVENT_TYPE_ALLOCATION_FAILED_EXT,
         /* mem_obj_id */ 0, alloc_info->allocationSize,
         VK_OBJECT_TYPE_DEVICE_MEMORY,
         /* obj_handle */ 0, alloc_info->memoryTypeIndex);
      return;
   }

   VkDeviceMemoryReportEventTypeEXT type;
   if (alloc_info) {
      type = mem->vk.import_handle_type
                ? VK_DEVICE_MEMORY_REPORT_EVENT_TYPE_IMPORT_EXT
                : VK_DEVICE_MEMORY_REPORT_EVENT_TYPE_ALLOCATE_EXT;
   } else {
      type = mem->vk.import_handle_type
                ? VK_DEVICE_MEMORY_REPORT_EVENT_TYPE_UNIMPORT_EXT
                : VK_DEVICE_MEMORY_REPORT_EVENT_TYPE_FREE_EXT;
   }

   vk_emit_device_memory_report(&device->vk, type, mem->bo->handle,
                                mem->bo->size, VK_OBJECT_TYPE_DEVICE_MEMORY,
                                (uintptr_t)(mem), mem->vk.memory_type_index);
}

static void *
panvk_memory_mmap(struct panvk_device_memory *mem)
{
   if (!mem->addr.host) {
      void *addr = pan_kmod_bo_mmap(mem->bo, 0, pan_kmod_bo_size(mem->bo),
                                    PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
      if (addr == MAP_FAILED)
         return NULL;

      mem->addr.host = addr;
   }

   return mem->addr.host;
}

static void
panvk_memory_munmap(struct panvk_device_memory *mem)
{
   if (mem->addr.host) {
      ASSERTED int ret =
         pan_kmod_bo_munmap(mem->bo, (void *)mem->addr.host,
                            pan_kmod_bo_size(mem->bo));

      assert(!ret);
      mem->addr.host = NULL;
   }
}

#ifdef _WIN32
/* 判定入口给出 EXPORT_RESOURCE 之后算导出分配的图像布局。格式经 image->vk.format
 * 取对应的 pipe 格式，再按族表取带类型的 DXGI 行（SRGB 图像按 SRGB 的 DXGI 格式
 * 写，TYPELESS 母格式不用于导出）。行距、层距与总长取 panvk_image_shared_layout_facts
 * （行距是唯一的 pan_wddm_shared_wsi_row_pitch，与 D3D12 建共享资源同一个函数；三个
 * 打开方按同一组事实核描述块）。形状、格式与修饰符由判定入口判过，这里不再判；
 * 算不出行距时把 plan 改成只写堆并写原因，返回假 */
static bool
panvk_memory_export_layout(const struct panvk_image *image,
                           struct panvk_ext_mem_win32_export_layout *out,
                           struct panvk_ext_mem_win32_plan *plan,
                           uint32_t *out_dropped)
{
   const enum pipe_format pfmt = vk_format_to_pipe_format(image->vk.format);
   const struct panvk_ext_mem_win32_fmt_row *row =
      panvk_ext_mem_win32_fmt_row_from_pipe(pfmt);

   *out = (struct panvk_ext_mem_win32_export_layout){ 0 };
   *out_dropped = 0;

   /* 行距、层距与总长取图像布局的六项事实（与打开方核对描述块同一个口径） */
   struct pan_wddm_shared_layout_facts facts;
   const bool have_facts = panvk_image_shared_layout_facts(image, &facts);
   const uint64_t row_pitch = have_facts ? facts.row_pitch : 0;

   /* 表内修饰符的行距不会是 0；为 0 时共用函数已写原因行，退回只写堆，不写
    * 一个打不开的资源描述 */
   if (row == NULL || row_pitch == 0) {
      plan->kind = PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY;
      plan->status = PANVK_EXT_MEM_WIN32_EXPORT_MODIFIER_UNSUPPORTED;
      plan->field = "row_pitch";
      plan->value = row_pitch;
      plan->reason = "cannot be computed by the shared WSI row pitch function";
      return false;
   }

   out->width = image->vk.extent.width;
   out->height = image->vk.extent.height;
   out->mip_levels = image->vk.mip_levels;
   out->array_size = image->vk.array_layers;
   out->sample_count = (uint32_t)image->vk.samples;
   out->dxgi_format = row->dxgi_format;
   out->modifier = image->vk.drm_format_mod;
   out->row_pitch = row_pitch;
   out->image_size = facts.image_size;
   out->slice_pitch = facts.slice_pitch;
   /* 打开方按这组资源标志给它的资源选用途（D3D12 的图像用途、D3D11 的
    * BindFlags）。取应用给的用途，不取 panvk_image_init 为元操作补过位的
    * vk.usage，再去掉这个 DXGI 格式做不到的用途（理由见
    * panvk_ext_mem_win32_export_resource_flags），去掉的位由调用方写原因 */
   out->resource_flags = panvk_ext_mem_win32_export_resource_flags(
      (uint32_t)(image->app_usage | image->app_stencil_usage), row->dxgi_format,
      out_dropped);
   /* 布局与两个前端共用的布局函数逐项相同时置 CROSS_API（D3D 用户态驱动只按这
    * 一位读描述块打开图像）；共用函数不认这一组属性时同样不置。显式行距只在
    * 建图时给了时才交（与 D3D12 前端同一约定）：PanVK 自建的图像是隐式布局，
    * 按显式行距比时单级图像的总长不按 4 KiB 取整，大小不是 4 KiB 倍数的图像会
    * 误判为不同。打开方按描述里的行距显式重算，只核总长不超过描述记的值 */
   out->cross_api =
      panvk_image_shared_layout_diff(image, image->explicit_row_pitch) == NULL;

   return true;
}

/* 导出建分配的资源级私有数据。专用于图像时先交判定入口（与查询、建图同一个
 * 函数）：EXPORT_RESOURCE 时写资源与布局字段，D3D 表达不了的（判定入口给出
 * EXPORT_HEAP_ONLY、算不出行距、按资源打包的描述块过不了核对）退回"堆加覆盖
 * 缓冲"，与非专用导出同一组字段，写一行原因、分配仍然成功：查询对不透明句柄
 * 报了可导出，按同一组参数的专用导出不能失败。只有只写堆的描述块也打不出来
 * （allocationSize 为 0）时回假，*why 是拒绝原因。*out_alloc_size 是建共享
 * 分配要用的字节数 */
static bool
panvk_memory_export_priv(const VkMemoryAllocateInfo *alloc_info,
                         uint32_t handle_type, bool cpu_visible, void *priv,
                         size_t priv_size,
                         struct panvk_ext_mem_win32_plan *why,
                         uint32_t *out_vk_format, uint64_t *out_modifier,
                         uint64_t *out_alloc_size)
{
   const VkMemoryDedicatedAllocateInfo *dedicated =
      vk_find_struct_const(alloc_info->pNext, MEMORY_DEDICATED_ALLOCATE_INFO);
   struct panvk_ext_mem_win32_export_layout layout;
   struct panvk_ext_mem_win32_export_info info = {
      .cpu_visible = cpu_visible,
      .size = alloc_info->allocationSize,
   };
   struct panvk_ext_mem_win32_plan plan = {
      .kind = PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY,
      .status = PANVK_EXT_MEM_WIN32_OK,
   };
   uint32_t dropped = 0;

   *out_vk_format = 0;
   *out_modifier = 0;

   if (dedicated != NULL && dedicated->image != VK_NULL_HANDLE) {
      VK_FROM_HANDLE(panvk_image, image, dedicated->image);
      struct panvk_ext_mem_win32_facts facts;

      /* 原因行里的格式与修饰符是图像的实际值 */
      *out_vk_format = image->vk.format;
      *out_modifier = image->vk.drm_format_mod;

      panvk_image_ext_mem_win32_facts(image, true, &facts);
      if (panvk_ext_mem_win32_plan(handle_type, &facts, &plan) ==
             PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE &&
          panvk_memory_export_layout(image, &layout, &plan, &dropped))
         info.image = &layout;
   }

   /* 资源标志去掉了格式做不到的用途：资源照写，写一行原因（同一原因只写第一
    * 次）。字段的原值是去掉的位 */
   if (info.image != NULL && dropped != 0)
      panvk_ext_mem_win32_log_export(
         "vkAllocateMemory export", "written without some resource flags",
         handle_type, alloc_info->allocationSize, *out_vk_format,
         *out_modifier, PANVK_EXT_MEM_WIN32_EXPORT_USAGE_DROPPED,
         "resource_flags", dropped,
         "are not supported by the DXGI format (RENDER_TARGET 0x1, "
         "UNORDERED_ACCESS 0x80)");

   struct panvk_ext_mem_win32_plan packed = { 0 };

   if (!panvk_ext_mem_win32_pack_export_checked(&info, priv, priv_size,
                                                &packed)) {
      *why = packed;
      return false;
   }

   /* 共享分配按描述块记下的堆大小建：只写堆时已按 64 KiB 取整（见
    * panvk_ext_mem_win32_export_alloc_size），带图像资源时等于 allocationSize */
   *out_alloc_size = panvk_ext_mem_win32_export_heap_byte_size(priv);

   /* 退回只写堆时写一行原因：判定入口或行距给出的原因优先，其次是资源描述块
    * 核对给出的原因 */
   *why = plan.status != PANVK_EXT_MEM_WIN32_OK ? plan : packed;
   return true;
}

static_assert(PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_VISIBLE ==
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT &&
                 PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_COHERENT ==
                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT &&
                 PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_CACHED ==
                    VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
              "memory property constants differ from the SDK");

/* 导入分配的主机访问事实：打开结果里的分配级私有数据 Flags、导入 BO 的标志、
 * 本设备是否 IO 一致与来源判定从描述块记下的堆 CPU 页属性。type_flags 写出本设备
 * 每个内存类型的 propertyFlags，返回类型个数 */
static uint32_t
panvk_memory_import_host(const struct panvk_physical_device *phys_dev,
                         const struct pan_wddm_shared_import *import,
                         const struct pan_kmod_bo *bo,
                         const struct panvk_ext_mem_win32_import_desc *desc,
                         struct panvk_ext_mem_win32_import_host *out,
                         uint32_t type_flags[VK_MAX_MEMORY_TYPES])
{
   const uint32_t count = phys_dev->memory.type_count;

   *out = (struct panvk_ext_mem_win32_import_host){
      .alloc_priv_flags = panvk_ext_mem_win32_alloc_priv_flags(
         import->alloc_priv, import->alloc_priv_size),
      .heap_cpu_not_available = desc->heap_cpu_not_available,
      .bo_no_mmap = (bo->flags & PAN_KMOD_BO_FLAG_NO_MMAP) != 0,
      .bo_wb_mmap = (bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP) != 0,
      .bo_io_coherent = (bo->flags & PAN_KMOD_BO_FLAG_IO_COHERENT) != 0,
      .dev_io_coherent = phys_dev->kmod.dev->props.is_io_coherent,
      .bo_flags = bo->flags,
   };

   for (uint32_t i = 0; i < count; i++)
      type_flags[i] = phys_dev->memory.types[i].propertyFlags;

   return count;
}
#endif /* _WIN32 */

VKAPI_ATTR VkResult VKAPI_CALL
panvk_AllocateMemory(VkDevice _device,
                     const VkMemoryAllocateInfo *pAllocateInfo,
                     const VkAllocationCallbacks *pAllocator,
                     VkDeviceMemory *pMem)
{
   if (panvk_android_is_ahb_memory(pAllocateInfo)) {
      return panvk_android_allocate_ahb_memory(_device, pAllocateInfo,
                                               pAllocator, pMem);
   }

   VK_FROM_HANDLE(panvk_device, device, _device);
   struct panvk_physical_device *physical_device =
      to_panvk_physical_device(device->vk.physical);
   struct panvk_device_memory *mem;
#ifdef _WIN32
   uint32_t win32_export_type = 0;
#endif
   bool can_be_exported = false;
   VkResult result;

   assert(pAllocateInfo->sType == VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);

   const VkMemoryType *type =
      &physical_device->memory.types[pAllocateInfo->memoryTypeIndex];

   const VkExportMemoryAllocateInfo *export_info =
      vk_find_struct_const(pAllocateInfo->pNext, EXPORT_MEMORY_ALLOCATE_INFO);

   if (export_info && export_info->handleTypes) {
#ifdef _WIN32
      /* VK_KHR_external_memory_win32 的导出：只收恰好一位 OPAQUE_WIN32 或
       * OPAQUE_WIN32_KMT。两位同时给、fd 类型、D3D 的句柄、0 与表外位都写原因
       * 拒绝（Windows 上没有 fd 导出，见 panvk_GetMemoryFdKHR） */
      enum panvk_ext_mem_win32_status export_status =
         panvk_ext_mem_win32_check_export(export_info->handleTypes,
                                          &win32_export_type);

      if (export_status != PANVK_EXT_MEM_WIN32_OK) {
         panvk_ext_mem_win32_log_export(
            "vkAllocateMemory export", "rejected", export_info->handleTypes,
            pAllocateInfo->allocationSize, 0, 0, export_status, "handleTypes",
            export_info->handleTypes,
            "is neither OPAQUE_WIN32 nor OPAQUE_WIN32_KMT alone");
         return panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
      }
#else
      if (export_info->handleTypes &
          ~(VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT |
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT))
         return panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);

      can_be_exported = true;
#endif
   }

   mem = vk_device_memory_create(&device->vk, pAllocateInfo, pAllocator,
                                 sizeof(*mem));
   if (mem == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   const VkImportMemoryFdInfoKHR *fd_info =
      vk_find_struct_const(pAllocateInfo->pNext, IMPORT_MEMORY_FD_INFO_KHR);

   if (fd_info && !fd_info->handleType)
      fd_info = NULL;

#ifdef _WIN32
   /* rk3588gpu-win：VK_KHR_external_memory_win32 的导入。
    * handleType 为 0 等同没有这个结构（Vulkan 规定）。 */
   const VkImportMemoryWin32HandleInfoKHR *win32_info =
      vk_find_struct_const(pAllocateInfo->pNext,
                           IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR);

   if (win32_info && !win32_info->handleType)
      win32_info = NULL;
#else
   const void *win32_info = NULL;
#endif

   if (fd_info) {
#ifdef _WIN32
      /* rk3588gpu-win：Windows 第一版没有 fd 导入（不暴露 *_fd / dma_buf 扩展，），防御性拒绝 */
      result = panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
      goto err_destroy_mem;
#endif
      assert(
         fd_info->handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT ||
         fd_info->handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);

      mem->bo = pan_kmod_bo_import(device->kmod.dev, fd_info->fd, 0);
      if (!mem->bo) {
         result = panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
         goto err_destroy_mem;
      }
   } else if (win32_info) {
#ifdef _WIN32
      /* 句柄类型决定打开的来源：两种 KMT 类型收的是全局共享句柄（值按 32 位
       * 用），其余四种是 NT 句柄；名字只对 NT 句柄有效（memory.adoc 的
       * VkImportMemoryWin32HandleInfoKHR 使用规则） */
      bool by_name = false;
      enum panvk_ext_mem_win32_status ext_status =
         panvk_ext_mem_win32_check_import_info(
            win32_info->handleType, win32_info->handle != NULL,
            win32_info->name != NULL, &by_name);

      if (ext_status != PANVK_EXT_MEM_WIN32_OK) {
         panvk_ext_mem_win32_log_import_info(
            "vkAllocateMemory import", win32_info->handleType,
            win32_info->handle != NULL, win32_info->name != NULL, ext_status);
         result = panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
         goto err_destroy_mem;
      }

      struct pan_wddm_shared_src src = { 0 };

      if (by_name) {
         src.type = PAN_WDDM_SHARED_SRC_NAME;
         src.name = (const uint16_t *)win32_info->name;
      } else if (panvk_ext_mem_win32_handle_type_is_kmt(win32_info->handleType)) {
         src.type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE;
         src.global_handle = (uint32_t)(uintptr_t)win32_info->handle;
      } else {
         src.type = PAN_WDDM_SHARED_SRC_NT_HANDLE;
         src.nt_handle = win32_info->handle;
      }

      struct pan_wddm_shared_import import;

      /* expected_size 传 0：以私有数据里的分配大小为准，应用给的 allocationSize
       * 只用来核对是否装得下。VK 导入档：有合格描述块时头部字段一个都不核、
       * 布局交给下面的来源判定（kmod 不判句柄类型，也不包含 Vulkan 头） */
      mem->bo = pan_wddm_kmod_bo_import_shared(
         device->kmod.dev, &src, 0, WDDM_SHARED_PRIV_VK_IMPORT, &import);
      if (!mem->bo) {
         /* kmod 侧已写出句柄、调用与返回码 */
         result = panvk_kmod_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
         goto err_destroy_mem;
      }

      /* 头部有效时按 RKG_SURF_PRIV 的实际值记 mip 级数、层数与采样数：kmod 的
       * VK 导入档对没有描述块的有效头部放行多级 mip 与多层（只核单采样与
       * 线性），开发板上 D3D11 建过 7 级 mip 的共享纹理。头部无效时三项由
       * panvk_ext_mem_win32_head_counts 按 1 作为最后的处理，这种输入在分类里会被拒绝、
       * 原因行由分类写出。头部全 56 字节的内容由 kmod 核过（魔数、版本、宽高、
       * 行距 64 字节对齐、单采样、线性） */
      uint32_t head_mip_levels, head_array_size, head_sample_count;

      panvk_ext_mem_win32_head_counts(import.res_priv, import.res_priv_size,
                                      import.head_valid, &head_mip_levels,
                                      &head_array_size, &head_sample_count);

      const struct panvk_ext_mem_win32_head head = {
         .valid = import.head_valid,
         .width = import.surf.width,
         .height = import.surf.height,
         .pitch = import.surf.pitch,
         .dxgi_format = import.surf.format,
         .mip_levels = head_mip_levels,
         .array_size = head_array_size,
         .sample_count = head_sample_count,
         .modifier = import.surf.modifier,
         .size = import.surf.size,
      };

      /* 拒绝行写这次打开用的对象：句柄值，或按名字打开时的名字原文 */
      const uint64_t log_handle =
         src.type == PAN_WDDM_SHARED_SRC_NAME
            ? 0
            : src.type == PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE
                 ? src.global_handle
                 : (uint64_t)(uintptr_t)src.nt_handle;
      const uint16_t *log_name =
         src.type == PAN_WDDM_SHARED_SRC_NAME ? src.name : NULL;

      struct panvk_ext_mem_win32_classified classified;

      ext_status = panvk_ext_mem_win32_classify(
         win32_info->handleType, &head, import.res_priv, import.res_priv_size,
         &classified);
      if (ext_status != PANVK_EXT_MEM_WIN32_OK) {
         panvk_ext_mem_win32_log_source("vkAllocateMemory import",
                                        win32_info->handleType, log_handle,
                                        log_name, &classified);
         result = panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
         goto err_put_bo;
      }

      /* 内存类型：要在 vkGetMemoryWin32HandlePropertiesKHR 报的 memoryTypeBits
       * 里（同一个判定），CPU 不可见的分配不能按 HOST_VISIBLE 的类型导入
       * （VUID-VkMemoryAllocateInfo-memoryTypeIndex-00645 要求类型在其中） */
      struct panvk_ext_mem_win32_import_host import_host;
      uint32_t type_flags[VK_MAX_MEMORY_TYPES];
      const uint32_t type_count = panvk_memory_import_host(
         physical_device, &import, mem->bo, &classified.desc, &import_host,
         type_flags);
      struct panvk_ext_mem_win32_classified type_why;

      if (panvk_ext_mem_win32_check_import_type(
             type_flags, type_count, pAllocateInfo->memoryTypeIndex,
             &import_host, &type_why) != PANVK_EXT_MEM_WIN32_OK) {
         panvk_ext_mem_win32_log_source("vkAllocateMemory import",
                                        win32_info->handleType, log_handle,
                                        log_name, &type_why);
         result = panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
         goto err_put_bo;
      }

      /* 大小：D3D11 的两种纹理句柄与 D3D12_RESOURCE 不看 allocationSize，内存
       * 对象的大小取共享分配按页取整后的大小（规范要求向系统查询）；其余三种
       * 照旧核 allocationSize 放得进共享分配。被拒时走 err_put_bo：这时还没从
       * VA 堆取地址、也没映射，只放 BO；最后一次放关掉这次打开的资源句柄与
       * 这次打开另外拿到的键控互斥、同步对象句柄，不销毁 D3D 侧的分配，也不关
       * 应用给的句柄 */
      uint64_t import_size = 0;

      if (panvk_ext_mem_win32_import_size(win32_info->handleType,
                                          pAllocateInfo->allocationSize,
                                          classified.desc.size,
                                          &import_size) !=
          PANVK_EXT_MEM_WIN32_OK) {
         panvk_ext_mem_win32_log_size_handle("vkAllocateMemory import",
                                             win32_info->handleType,
                                             pAllocateInfo->allocationSize,
                                             &classified.desc);
         result = panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
         goto err_put_bo;
      }
      mem->vk.size = import_size;

      panvk_ext_mem_win32_import_set_classified(&mem->win32_import, &classified,
                                                import.h_keyed_mutex,
                                                import.h_sync_object);
#else
      /* 非 Windows 平台没有 VK_KHR_external_memory_win32，防御性拒绝 */
      result = panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
      goto err_destroy_mem;
#endif
   } else {
      /* 只有纯非一致的可缓存类型（表里的类型 2）才带 WB_MMAP，由应用依法做
       * 缓存维护；含 HOST_COHERENT 的类型（类型 1 与非 IO 一致平台上的类型 3）
       * 一律不带 WB_MMAP / WB_MMAP_COHERENT，走物理写合并映射，满足
       * HOST_COHERENT 契约。导出缓冲不缓存。见 panvk_memory_type_rules.h。 */
      uint32_t bo_flags = panvk_memory_type_bo_flags(
         type->propertyFlags, can_be_exported, PAN_KMOD_BO_FLAG_WB_MMAP);

      bo_flags = panvk_device_adjust_bo_flags(device, bo_flags);

#ifdef _WIN32
      if (win32_export_type != 0) {
         /* 建一块可共享的分配：资源级私有数据写头部与描述块，NT 导出建时另置
          * NtSecuritySharing，KMT 导出取出内核回的全局共享句柄。地址、映射与
          * 驻留与普通分配相同（下面的公共段）。
          *
          * 分配级私有数据、BO 标志与大小由 kmod 与普通建法走同一段，逐字节
          * 相同；共享归属的 BO 最后一次放时按资源销毁。 */
         uint8_t res_priv[PAN_WDDM_SHARED_PRIV_BYTES];
         struct panvk_ext_mem_win32_plan export_why;
         uint32_t export_vk_format;
         uint64_t export_modifier;
         uint64_t export_size = 0;
         uint32_t global_share = 0;

         if (!panvk_memory_export_priv(
                pAllocateInfo, win32_export_type,
                (type->propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0,
                res_priv, sizeof(res_priv), &export_why, &export_vk_format,
                &export_modifier, &export_size)) {
            panvk_ext_mem_win32_log_export(
               "vkAllocateMemory export", "rejected", win32_export_type,
               pAllocateInfo->allocationSize, export_vk_format, export_modifier,
               export_why.status, export_why.field, export_why.value,
               export_why.reason);
            result = panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
            goto err_destroy_mem;
         }

         /* 专用图像 D3D 表达不了：描述块已退回堆加覆盖缓冲，写一行原因 */
         if (export_why.status != PANVK_EXT_MEM_WIN32_OK)
            panvk_ext_mem_win32_log_export(
               "vkAllocateMemory export", "written as a heap only",
               win32_export_type, pAllocateInfo->allocationSize,
               export_vk_format, export_modifier, export_why.status,
               export_why.field, export_why.value, export_why.reason);

         mem->bo = pan_wddm_kmod_bo_alloc_shared(
            device->kmod.dev, export_size, bo_flags,
            win32_export_type == PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT, res_priv,
            (uint32_t)sizeof(res_priv), &global_share);
         if (!mem->bo) {
            result = panvk_kmod_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
            goto err_destroy_mem;
         }

         mem->w32_export.handle_type = win32_export_type;
         mem->w32_export.global_share = global_share;

         /* VkExportMemoryWin32HandleInfoKHR 挂在 VkMemoryAllocateInfo 上（规范
          * 的 VkMemoryGetWin32HandleInfoKHR 不收 pNext），其中的安全属性与名字
          * 只保证到这次 vkAllocateMemory 结束，而且带名字的对象要在分配后就能
          * 被别的进程按名字打开。因此带这个结构时当场共享成 NT 句柄并留存，
          * 与栅栏、信号量的导出参数同一做法（vk_wddm_sync 的
          * set_win32_export_params）。不带时由第一次 vkGetMemoryWin32HandleKHR
          * 按缺省参数（匿名、缺省安全、GENERIC_ALL）共享 */
         const VkExportMemoryWin32HandleInfoKHR *win32_export =
            vk_find_struct_const(pAllocateInfo->pNext,
                                 EXPORT_MEMORY_WIN32_HANDLE_INFO_KHR);

         if (win32_export != NULL &&
             win32_export_type == PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT) {
            void *nt_handle = NULL;

            if (pan_wddm_kmod_bo_share_nt(
                   device->kmod.dev, mem->bo, win32_export->pAttributes,
                   (const uint16_t *)win32_export->name, win32_export->dwAccess,
                   &nt_handle) != 0) {
               /* kmod 已写出分配句柄、共享方式、名字、会话号与返回码 */
               result = panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
               goto err_put_bo;
            }
            mem->w32_export.nt_handle = nt_handle;
            mem->w32_export.nt_inherit =
               win32_export->pAttributes != NULL &&
               win32_export->pAttributes->bInheritHandle;
         }
      } else
#endif
      {
         mem->bo = panvk_kmod_bo_alloc(device,
                                       can_be_exported ? NULL : device->kmod.vm,
                                       pAllocateInfo->allocationSize, bo_flags,
                                       "vkAllocateMemory", &result);
         if (!mem->bo) {
            result = panvk_kmod_error(device, result);
            goto err_destroy_mem;
         }
      }
   }

   /* Always GPU-map at creation time. */
   struct pan_kmod_vm_op op = {
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va = {
         .start = PAN_KMOD_VM_MAP_AUTO_VA,
         .size = pan_kmod_bo_size(mem->bo),
      },
      .map = {
         .bo = mem->bo,
         .bo_offset = 0,
      },
   };

   if (!(device->kmod.vm->flags & PAN_KMOD_VM_FLAG_AUTO_VA)) {
      uint64_t va_align =
         pan_choose_gpu_va_alignment(device->kmod.vm, op.va.size);

      /* rk3588gpu-win：应用内存走独立数据堆（as.data_heap，与 D3D12 的应用堆
       * 共用），按需申请 4 GiB 数据窗；退路单窗或扩窗失败时回退 as.heap。内部
       * 同窗对象不经过这里，首窗的 4 GiB 同窗约束保持不变 */
      op.va.start = panvk_as_alloc_data(device, op.va.size, va_align, NULL);
      if (!op.va.start) {
         panvk_report_alloc_failure(device, PANVK_ALLOC_FAIL_VA_HEAP,
                                    "vkAllocateMemory", op.va.size, va_align,
                                    0);
         result = panvk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
         goto err_put_bo;
      }
   }

   int ret =
      pan_kmod_vm_bind(device->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);
   if (ret) {
      panvk_report_alloc_failure(device, PANVK_ALLOC_FAIL_VM_BIND,
                                 "vkAllocateMemory", op.va.size, 0, ret);
      result = panvk_kmod_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      goto err_return_va;
   }

   mem->addr.dev = op.va.start;

   if (fd_info) {
      /* From the Vulkan spec:
       *
       *    "Importing memory from a file descriptor transfers ownership of
       *    the file descriptor from the application to the Vulkan
       *    implementation. The application must not perform any operations on
       *    the file descriptor after a successful import."
       *
       * If the import fails, we leave the file descriptor open.
       */
      close(fd_info->fd);
   }

   if (device->debug.decode_ctx) {
      if (PANVK_DEBUG(DUMP) || PANVK_DEBUG(TRACE)) {
         void *cpu = pan_kmod_bo_mmap(mem->bo, 0, pan_kmod_bo_size(mem->bo),
                                      PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
         if (cpu != MAP_FAILED)
            mem->debug.host_mapping = cpu;
         else
            vk_logw(VK_LOG_OBJS(_device),
                    "failed to map VkMemory for dump or trace.\n");
      }

      pandecode_inject_mmap(device->debug.decode_ctx, mem->addr.dev,
                            mem->debug.host_mapping, pan_kmod_bo_size(mem->bo),
                            NULL);
   }

   panvk_memory_emit_report(device, mem, pAllocateInfo, VK_SUCCESS);

   /* 键控互斥的持有状态随内存对象走。VK_KHR_win32_keyed_mutex 的一次取得可以
    * 到后续提交才释放，因此这里只初始化；失败路径不走到这里。
    * initialized 标出锁已显式初始化：镜像（panvk_d3d12_memory.c）不经本函数建
    * 的内存对象没有初始化锁，vkFreeMemory 与状态读写都要跳过它们 */
   simple_mtx_init(&mem->keyed_mutex.lock, mtx_plain);
   mem->keyed_mutex.initialized = true;
   mem->keyed_mutex.held = false;
   mem->keyed_mutex.fence = 0;

   *pMem = panvk_device_memory_to_handle(mem);

   return VK_SUCCESS;

err_return_va:
   if (!(device->kmod.vm->flags & PAN_KMOD_VM_FLAG_AUTO_VA)) {
      panvk_as_free(device, op.va.start, op.va.size);
   }

err_put_bo:
#ifdef _WIN32
   /* 建时已共享出的 NT 句柄（带 VkExportMemoryWin32HandleInfoKHR 的导出）
    * 随这次失败一起关掉 */
   if (mem->w32_export.nt_handle != NULL) {
      CloseHandle((HANDLE)mem->w32_export.nt_handle);
      mem->w32_export.nt_handle = NULL;
   }
#endif
   pan_kmod_bo_put(mem->bo);

err_destroy_mem:
   vk_device_memory_destroy(&device->vk, pAllocator, &mem->vk);
   panvk_memory_emit_report(device, /* mem */ NULL, pAllocateInfo, result);

   return result;
}

VKAPI_ATTR void VKAPI_CALL
panvk_FreeMemory(VkDevice _device, VkDeviceMemory _mem,
                 const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_device_memory, mem, _mem);

   if (mem == NULL)
      return;

   if (device->debug.decode_ctx) {
      pandecode_inject_free(device->debug.decode_ctx, mem->addr.dev,
                            pan_kmod_bo_size(mem->bo));

      if (mem->debug.host_mapping)
         pan_kmod_bo_munmap(mem->bo, mem->debug.host_mapping,
                            pan_kmod_bo_size(mem->bo));
   }

   panvk_memory_munmap(mem);

#ifdef _WIN32
   /* 视频单元只认 4 GiB 以下的地址，这段映射是分配的一块独立地址：在释放 BO 之前
    * 解掉（次序固定在这里，不放到下面）。视频单元已不再访问它的前提由 Vulkan 保证
    * ——应用不得释放仍被提交使用的内存；设备已丢失时仍然解映射，"有等不到的在途
    * 作业"由 kmod 自己判定并保留地址。没映射过的内存不调内核。 */
   panvk_video_memory_unmap32(device, mem);
#endif

   struct pan_kmod_vm_op op = {
      .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
      .va = {
         .start = mem->addr.dev,
         .size = pan_kmod_bo_size(mem->bo),
      },
   };

   ASSERTED int ret =
      pan_kmod_vm_bind(device->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);
   assert(!ret);

   if (!(device->kmod.vm->flags & PAN_KMOD_VM_FLAG_AUTO_VA)) {
      panvk_as_free(device, op.va.start, op.va.size);
   }

   panvk_memory_emit_report(device, mem, /* alloc_info */ NULL, VK_SUCCESS);

   /* 键控互斥仍持有：键控互斥的句柄随导入的 BO 最后一次放时关闭，这里不代放；
    * 系统会不会因此放弃这把互斥没有查到依据，只写一行警告。系统打开的分配与
    * 应用给的句柄都不动。
    * 只对经过 vkAllocateMemory 的对象做：镜像（panvk_d3d12_memory.c）建的
    * 内存对象没有初始化过这把锁 */
   if (mem->keyed_mutex.initialized) {
      simple_mtx_lock(&mem->keyed_mutex.lock);
      if (mem->keyed_mutex.held)
         mesa_loge("panvk: VK_KHR_win32_keyed_mutex: memory 0x%" PRIx64
                   " is still held at vkFreeMemory (fence=%" PRIu64 "); the "
                   "keyed mutex handle is closed with the imported BO",
                   (uint64_t)(uintptr_t)mem, mem->keyed_mutex.fence);
      simple_mtx_unlock(&mem->keyed_mutex.lock);
      simple_mtx_destroy(&mem->keyed_mutex.lock);
      mem->keyed_mutex.initialized = false;
   }

#ifdef _WIN32
   /* 导出建的分配在本进程留存一份 NT 句柄（D3DKMTShareObjects 得到的那一份），
    * 这里关掉；应用拿到的是副本，自己关。KMT 的全局共享句柄不需要关，它随分配
    * 一起由内核回收。导入的分配不留存句柄（键控互斥与同步对象归 BO） */
   if (mem->w32_export.nt_handle != NULL) {
      CloseHandle((HANDLE)mem->w32_export.nt_handle);
      mem->w32_export.nt_handle = NULL;
   }
#endif

   /* 导入的分配是借来的：最后一次放 BO 只关这次打开得到的资源句柄，连同这次
    * 打开另外拿到的键控互斥与同步对象句柄；D3D 侧的分配与应用给的句柄都不动 */
   pan_kmod_bo_put(mem->bo);
   simple_mtx_destroy(&mem->video.lock);
   vk_device_memory_destroy(&device->vk, pAllocator, &mem->vk);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_MapMemory2KHR(VkDevice _device, const VkMemoryMapInfoKHR *pMemoryMapInfo,
                    void **ppData)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_device_memory, mem, pMemoryMapInfo->memory);

   if (mem == NULL) {
      *ppData = NULL;
      return VK_SUCCESS;
   }

   const VkDeviceSize offset = pMemoryMapInfo->offset;
   const VkDeviceSize size = vk_device_memory_range(
      &mem->vk, pMemoryMapInfo->offset, pMemoryMapInfo->size);

   /* From the Vulkan spec version 1.0.32 docs for MapMemory:
    *
    *  * If size is not equal to VK_WHOLE_SIZE, size must be greater than 0
    *    assert(size != 0);
    *  * If size is not equal to VK_WHOLE_SIZE, size must be less than or
    *    equal to the size of the memory minus offset
    */
   assert(size > 0);
   assert(offset + size <= mem->bo->size);

   if (size != (size_t)size) {
      return panvk_errorf(device, VK_ERROR_MEMORY_MAP_FAILED,
                          "requested size 0x%" PRIx64
                          " does not fit in %u bits",
                          size, (unsigned)(sizeof(size_t) * 8));
   }

   /* From the Vulkan 1.2.194 spec:
    *
    *    "memory must not be currently host mapped"
    */
   if (mem->addr.host)
      return panvk_errorf(device, VK_ERROR_MEMORY_MAP_FAILED,
                          "Memory object already mapped.");

   void *addr = panvk_memory_mmap(mem);
   if (!addr)
      return panvk_kmod_errorf(device, VK_ERROR_MEMORY_MAP_FAILED,
                               "Memory object couldn't be mapped.");

   *ppData = addr + offset;
   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_UnmapMemory2KHR(VkDevice _device,
                      const VkMemoryUnmapInfoKHR *pMemoryUnmapInfo)
{
   VK_FROM_HANDLE(panvk_device_memory, mem, pMemoryUnmapInfo->memory);

   panvk_memory_munmap(mem);

   return VK_SUCCESS;
}

static VkResult
sync_memory_ranges(struct panvk_device *device, uint32_t memoryRangeCount,
                   const VkMappedMemoryRange *pMemoryRanges,
                   enum pan_kmod_bo_sync_type type)
{
   for (uint32_t i = 0; i < memoryRangeCount; i++) {
      const VkMappedMemoryRange *r = &pMemoryRanges[i];
      if (r->size == 0)
         continue;

      VK_FROM_HANDLE(panvk_device_memory, memory, r->memory);

      pan_kmod_queue_bo_map_sync(
         memory->bo, r->offset, (char *)memory->addr.host + r->offset,
         vk_device_memory_range(&memory->vk, r->offset, r->size), type);
   }

   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_FlushMappedMemoryRanges(VkDevice _device, uint32_t memoryRangeCount,
                              const VkMappedMemoryRange *pMemoryRanges)
{
   VK_FROM_HANDLE(panvk_device, device, _device);

   return sync_memory_ranges(device, memoryRangeCount, pMemoryRanges,
                             PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_InvalidateMappedMemoryRanges(VkDevice _device, uint32_t memoryRangeCount,
                                   const VkMappedMemoryRange *pMemoryRanges)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VkResult result =
      sync_memory_ranges(device, memoryRangeCount, pMemoryRanges,
                         PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH_AND_INVALIDATE);

   if (result == VK_SUCCESS)
      pan_kmod_flush_bo_map_syncs(device->kmod.dev);

   return result;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetMemoryFdKHR(VkDevice _device, const VkMemoryGetFdInfoKHR *pGetFdInfo,
                     int *pFd)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_device_memory, memory, pGetFdInfo->memory);

   assert(pGetFdInfo->sType == VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR);

   /* At the moment, we support only the below handle types. */
   assert(
      pGetFdInfo->handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT ||
      pGetFdInfo->handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);

#ifdef _WIN32
   /* rk3588gpu-win：Windows 第一版没有 fd 导出 */
   return panvk_error(device, VK_ERROR_FEATURE_NOT_PRESENT);
#endif
   int prime_fd = pan_kmod_bo_export(memory->bo);
   if (prime_fd < 0)
      return panvk_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);

   *pFd = prime_fd;
   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetMemoryFdPropertiesKHR(VkDevice _device,
                               VkExternalMemoryHandleTypeFlagBits handleType,
                               int fd,
                               VkMemoryFdPropertiesKHR *pMemoryFdProperties)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->vk.physical);

   assert(handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);

#ifdef _WIN32
   /* rk3588gpu-win：同上，没有 dma-buf */
   return VK_ERROR_INVALID_EXTERNAL_HANDLE;
#endif
   struct pan_kmod_bo *bo = pan_kmod_bo_import(device->kmod.dev, fd, 0);
   if (!bo)
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;

   pMemoryFdProperties->memoryTypeBits = 0;

   /* Keep things simple by only allowing host-visible if the BO doesn't require
    * kernel-side synchronization going through the dma-buf exporter, which is
    * reflected through the PAN_KMOD_BO_FLAG_FORCE_FULL_KERNEL_SYNC flag.
    */
   const bool can_do_host_visible = !(bo->flags & PAN_KMOD_BO_FLAG_NO_MMAP);
   const bool can_do_host_coherent = !(bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP) ||
                                     (bo->flags & PAN_KMOD_BO_FLAG_IO_COHERENT);
   const bool can_do_host_cached = (bo->flags & PAN_KMOD_BO_FLAG_WB_MMAP);

   pMemoryFdProperties->memoryTypeBits = 0;
   for (uint32_t i = 0; i < phys_dev->memory.type_count; i++) {
      if (!can_do_host_visible && (phys_dev->memory.types[i].propertyFlags &
                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
         continue;
      if (!can_do_host_coherent && (phys_dev->memory.types[i].propertyFlags &
                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
         continue;
      if (!can_do_host_cached && (phys_dev->memory.types[i].propertyFlags &
                                  VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
         continue;

      pMemoryFdProperties->memoryTypeBits |= BITFIELD_BIT(i);
   }

   pan_kmod_bo_put(bo);
   return VK_SUCCESS;
}

#ifdef _WIN32
/* rk3588gpu-win：VK_KHR_external_memory_win32 的 vkGetMemoryWin32HandleKHR。
 *
 * 建时按 VkExportMemoryAllocateInfo 选了恰好一种句柄（OPAQUE_WIN32 或
 * OPAQUE_WIN32_KMT），这里只交这一种；别的类型写原因返回
 * VK_ERROR_INVALID_EXTERNAL_HANDLE。
 *
 * NT：用 D3DKMTShareObjects 把这块分配共享成一个 NT 句柄，留在内存对象上，交给
 * 应用的是 DuplicateHandle 出的副本（应用自己关；本进程留存的那一份在
 * vkFreeMemory 时关；副本按建时的 bInheritHandle 决定能否被子进程继承）。建时 VkMemoryAllocateInfo 带了
 * VkExportMemoryWin32HandleInfoKHR 的，vkAllocateMemory 已按其中的名字、安全属性
 * 与访问位共享好（dwAccess 为 0 时由 kmod 取 GENERIC_ALL）；没带的，第一次调用
 * 时按缺省参数共享。
 *
 * KMT：交回建分配时内核给的全局共享句柄，每次相同，不需要关。
 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetMemoryWin32HandleKHR(
   VkDevice _device, const VkMemoryGetWin32HandleInfoKHR *pGetWin32HandleInfo,
   HANDLE *pHandle)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   VK_FROM_HANDLE(panvk_device_memory, mem, pGetWin32HandleInfo->memory);

   const uint32_t handle_type = pGetWin32HandleInfo->handleType;

   if (handle_type != mem->w32_export.handle_type) {
      panvk_ext_mem_win32_log_export(
         "vkGetMemoryWin32HandleKHR", "rejected", handle_type,
         pan_kmod_bo_size(mem->bo), 0, 0,
         PANVK_EXT_MEM_WIN32_EXPORT_TYPE_UNSUPPORTED, "handleType", handle_type,
         "is not the handle type this memory was allocated for");
      return panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
   }

   if (handle_type == PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT) {
      if (mem->w32_export.global_share == 0) {
         panvk_ext_mem_win32_log_export(
            "vkGetMemoryWin32HandleKHR", "rejected", handle_type,
            pan_kmod_bo_size(mem->bo), 0, 0,
            PANVK_EXT_MEM_WIN32_EXPORT_HANDLE_FAILED, "hGlobalShare", 0,
            "is 0, the allocation has no global share handle");
         return panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
      }

      *pHandle = (HANDLE)(uintptr_t)mem->w32_export.global_share;
      return VK_SUCCESS;
   }

   /* NT：建时带 VkExportMemoryWin32HandleInfoKHR 的，留存的那一份已在
    * vkAllocateMemory 里做好；不带的在第一次取时按缺省参数（匿名、缺省安全、
    * GENERIC_ALL）做。之后每次只复制 */
   if (mem->w32_export.nt_handle == NULL) {
      void *nt_handle = NULL;

      if (pan_wddm_kmod_bo_share_nt(device->kmod.dev, mem->bo, NULL, NULL, 0,
                                    &nt_handle) != 0) {
         /* kmod 已写出分配句柄、共享方式、名字与返回码 */
         return panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
      }

      mem->w32_export.nt_handle = nt_handle;
      mem->w32_export.nt_inherit = false;
   }

   /* 副本的继承位按建时 pAttributes->bInheritHandle 置：规范规定没给
    * VkExportMemoryWin32HandleInfoKHR 或 pAttributes 为空时子进程不继承句柄
    * [参考: ext-src/vulkan-docs/chapters/memory.adoc:2445-2451] */
   if (!DuplicateHandle(GetCurrentProcess(), (HANDLE)mem->w32_export.nt_handle,
                        GetCurrentProcess(), pHandle, 0,
                        mem->w32_export.nt_inherit ? TRUE : FALSE,
                        DUPLICATE_SAME_ACCESS)) {
      panvk_ext_mem_win32_log_export(
         "vkGetMemoryWin32HandleKHR", "rejected", handle_type,
         pan_kmod_bo_size(mem->bo), 0, 0,
         PANVK_EXT_MEM_WIN32_EXPORT_HANDLE_FAILED, "DuplicateHandle",
         (uint64_t)GetLastError(),
         "failed on the handle kept by the memory object");
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   return VK_SUCCESS;
}

/* rk3588gpu-win：VK_KHR_external_memory_win32 的 vkGetMemoryWin32HandlePropertiesKHR。
 *
 * 句柄类型按规范的 VUID-vkGetMemoryWin32HandlePropertiesKHR-handleType-00666 收
 * 四种有类型的句柄（D3D11 的两种、D3D12 的两种）；不透明句柄按使用错误拒绝，
 * 0、多位与表外类型也拒绝。句柄按句柄类型解释：两种 KMT 类型收的是全局共享
 * 句柄，其余是 NT 句柄；这个入口没有名字。
 *
 * 先真正打开一次共享资源、核对两级私有数据与来源（与 vkAllocateMemory 同一个
 * 打开入口与同一个来源判定），据此报能绑的内存类型，然后放掉这次打开（同一
 * 分配已导入过时，kmod 复用已有 BO、这次只是引用计数加减）。
 *
 * 拒绝时按 Vulkan 规定回 VK_ERROR_INVALID_EXTERNAL_HANDLE，并写一行原因。
 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetMemoryWin32HandlePropertiesKHR(
   VkDevice _device, VkExternalMemoryHandleTypeFlagBits handleType, HANDLE handle,
   VkMemoryWin32HandlePropertiesKHR *pMemoryWin32HandleProperties)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(device->vk.physical);
   enum panvk_ext_mem_win32_status ext_status =
      panvk_ext_mem_win32_check_handle_props(handleType);

   if (ext_status != PANVK_EXT_MEM_WIN32_OK || !handle) {
      panvk_ext_mem_win32_log_import_info(
         "vkGetMemoryWin32HandlePropertiesKHR", handleType, handle != NULL,
         false,
         ext_status == PANVK_EXT_MEM_WIN32_OK
            ? PANVK_EXT_MEM_WIN32_IMPORT_NO_HANDLE_OR_NAME
            : ext_status);
      return panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
   }

   struct pan_wddm_shared_src src = { 0 };

   if (panvk_ext_mem_win32_handle_type_is_kmt(handleType)) {
      src.type = PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE;
      src.global_handle = (uint32_t)(uintptr_t)handle;
   } else {
      src.type = PAN_WDDM_SHARED_SRC_NT_HANDLE;
      src.nt_handle = handle;
   }

   struct pan_wddm_shared_import import;
   struct pan_kmod_bo *bo = pan_wddm_kmod_bo_import_shared(
      device->kmod.dev, &src, 0, WDDM_SHARED_PRIV_VK_IMPORT, &import);

   if (!bo) {
      /* kmod 侧已写出句柄、调用与返回码 */
      return panvk_kmod_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
   }

   uint32_t head_mip_levels, head_array_size, head_sample_count;

   panvk_ext_mem_win32_head_counts(import.res_priv, import.res_priv_size,
                                   import.head_valid, &head_mip_levels,
                                   &head_array_size, &head_sample_count);

   const struct panvk_ext_mem_win32_head head = {
      .valid = import.head_valid,
      .width = import.surf.width,
      .height = import.surf.height,
      .pitch = import.surf.pitch,
      .dxgi_format = import.surf.format,
      .mip_levels = head_mip_levels,
      .array_size = head_array_size,
      .sample_count = head_sample_count,
      .modifier = import.surf.modifier,
      .size = import.surf.size,
   };
   struct panvk_ext_mem_win32_classified classified;

   ext_status = panvk_ext_mem_win32_classify(handleType, &head, import.res_priv,
                                             import.res_priv_size, &classified);
   if (ext_status != PANVK_EXT_MEM_WIN32_OK) {
      panvk_ext_mem_win32_log_source("vkGetMemoryWin32HandlePropertiesKHR",
                                     handleType, (uint64_t)(uintptr_t)handle,
                                     NULL, &classified);
      pan_kmod_bo_put(bo);
      return panvk_error(device, VK_ERROR_INVALID_EXTERNAL_HANDLE);
   }

   /* 能绑的内存类型按分配的 CPU 可见性与 BO 标志剔除（与 vkAllocateMemory 导入
    * 时核 memoryTypeIndex 同一个判定）：D3D12 默认堆、CPU 不可见的 D3D11 纹理
    * 不报 HOST_VISIBLE 的类型 */
   struct panvk_ext_mem_win32_import_host import_host;
   uint32_t type_flags[VK_MAX_MEMORY_TYPES];
   const uint32_t type_count = panvk_memory_import_host(
      phys_dev, &import, bo, &classified.desc, &import_host, type_flags);

   pMemoryWin32HandleProperties->memoryTypeBits =
      panvk_ext_mem_win32_import_type_bits(type_flags, type_count, &import_host);

   pan_kmod_bo_put(bo);
   return VK_SUCCESS;
}
#endif /* _WIN32 */

VKAPI_ATTR void VKAPI_CALL
panvk_GetDeviceMemoryCommitment(VkDevice device, VkDeviceMemory memory,
                                VkDeviceSize *pCommittedMemoryInBytes)
{
   *pCommittedMemoryInBytes = 0;
}

VKAPI_ATTR uint64_t VKAPI_CALL
panvk_GetDeviceMemoryOpaqueCaptureAddress(
   VkDevice _device, const VkDeviceMemoryOpaqueCaptureAddressInfo *pInfo)
{
   VK_FROM_HANDLE(panvk_device_memory, memory, pInfo->memory);

   return memory->addr.dev;
}
