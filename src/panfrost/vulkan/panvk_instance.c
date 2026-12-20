/*
 * Copyright © 2021 Collabora Ltd.
 *
 * Derived from tu_device.c which is:
 * Copyright © 2016 Red Hat.
 * Copyright © 2016 Bas Nieuwenhuizen
 * Copyright © 2015 Intel Corporation
 *
 * SPDX-License-Identifier: MIT
 */

#include "util/build_id.h"
#include "util/driconf.h"
#include "util/mesa-sha1.h"
#include "util/os_misc.h"
#include "util/u_atomic.h"
#include "util/u_call_once.h"

#include "vk_alloc.h"
#include "vk_log.h"

#include "panvk_cache_uuid.h"
#include "panvk_device_init.h"
#include "panvk_entrypoints.h"
#include "panvk_instance.h"
#include "panvk_macros.h"
#include "panvk_physical_device.h"
#ifdef _WIN32
#include "panvk_win32_crash_diag.h"
#endif

#ifdef PAN_WDDM
#include "lib/kmod/pan_wddm_kmod.h"
#include "panvk_trace_policy.h"
#include "util/u_rk_user_dir.h"
#include <stdio.h>
#include <stdlib.h>
#ifndef _WIN32
#include <unistd.h>
#endif
/* rk3588gpu-win：每个事件写一行到标准错误，Windows 来宾另写
 * <系统临时目录>\RK3588\vkshim-trace.log（目录不在时跳过）。缺省不写：只有环境
 * 变量 RKVKTRACE 非空且不是 "0" 时才写（取值判定是 panvk_trace_policy.h 的
 * 纯函数，单测 tests/panvk_trace_switch_test.c）。开关在每次调用时读一次，
 * 取值不变。Windows 档本 TU 不引 windows.h（约定见 panvk_wddm_sync_glue.c），
 * 只声明 GetCurrentProcessId。 */
#ifdef _WIN32
__declspec(dllimport) unsigned long __stdcall GetCurrentProcessId(void);
#endif
static bool
panvk_trace_on(void)
{
   static int cached = -1;

   if (cached < 0) {
      const char *v = getenv("RKVKTRACE");
      cached = panvk_trace_switch_on(v);
   }
   return cached != 0;
}

static void
panvk_trace(const char *msg)
{
   char line[256];
#ifdef _WIN32
   unsigned long pid = GetCurrentProcessId();
   char path[512];
   FILE *f;

   if (!panvk_trace_on())
      return;

   snprintf(line, sizeof line, "RKVKTRACE pid=%lu %s\n", pid, msg);

   if (rk_user_log_path(path, sizeof path, "vkshim-trace.log")) {
      f = fopen(path, "a");
      if (f != NULL) {
         fputs(line, f);
         fclose(f);
      }
   }
#else
   if (!panvk_trace_on())
      return;
   snprintf(line, sizeof line, "RKVKTRACE pid=%ld %s\n", (long)getpid(), msg);
#endif
   fputs(line, stderr);
   fflush(stderr);
}
#endif

#ifdef HAVE_VALGRIND
#include <memcheck.h>
#include <valgrind.h>
#define VG(x) x
#else
#define VG(x)
#endif

static const struct debug_control panvk_debug_options[] = {
   {"startup", PANVK_DEBUG_STARTUP},
   {"nir", PANVK_DEBUG_NIR},
   {"trace", PANVK_DEBUG_TRACE},
   {"sync", PANVK_DEBUG_SYNC},
   {"noafbc", PANVK_DEBUG_NO_AFBC},
   {"linear", PANVK_DEBUG_LINEAR},
   {"dump", PANVK_DEBUG_DUMP},
   {"nofpk", PANVK_DEBUG_NO_FPK},
   {"cs", PANVK_DEBUG_CS},
   {"copy_gfx", PANVK_DEBUG_COPY_GFX},
   {"force_simultaneous", PANVK_DEBUG_FORCE_SIMULTANEOUS},
   {"implicit_others_inv", PANVK_DEBUG_IMPLICIT_OTHERS_INV},
   {"force_blackhole", PANVK_DEBUG_FORCE_BLACKHOLE},
   {"wsi_afbc", PANVK_DEBUG_WSI_AFBC},
   {"no_wb_mmap", PANVK_DEBUG_NO_WB_MMAP},
   {"no_user_mmap_sync", PANVK_DEBUG_NO_USER_MMAP_SYNC},
   {"coherent_before_cached", PANVK_DEBUG_COHERENT_BEFORE_CACHED},
   {"cached_before_coherent", PANVK_DEBUG_CACHED_BEFORE_COHERENT},
   {"polygon_mode", PANVK_DEBUG_POLYGON_MODE},
   {"polygon_mode_positions", PANVK_DEBUG_POLYGON_MODE_POSITIONS},
   {"polygon_mode_draw", PANVK_DEBUG_POLYGON_MODE_DRAW},
   {"polygon_mode_keep_last", PANVK_DEBUG_POLYGON_MODE_KEEP_LAST},
   {"polygon_mode_shift_last", PANVK_DEBUG_POLYGON_MODE_SHIFT_LAST},
   {"polygon_mode_line_list", PANVK_DEBUG_POLYGON_MODE_LINE_LIST},
   {"polygon_mode_keep", PANVK_DEBUG_POLYGON_MODE_KEEP},
   {"polygon_mode_last_first", PANVK_DEBUG_POLYGON_MODE_LAST_FIRST},
   {"polygon_mode_far_edge", PANVK_DEBUG_POLYGON_MODE_FAR_EDGE},
   {"polygon_mode_readback", PANVK_DEBUG_POLYGON_MODE_READBACK},
   {"polygon_mode_indices", PANVK_DEBUG_POLYGON_MODE_INDICES},
   {"polygon_mode_split", PANVK_DEBUG_POLYGON_MODE_SPLIT},
   {"polygon_mode_barrier", PANVK_DEBUG_POLYGON_MODE_BARRIER},
   {"polygon_mode_fifo_basic", PANVK_DEBUG_POLYGON_MODE_FIFO_BASIC},
   {"tiler_oom_diag", PANVK_DEBUG_TILER_OOM_DIAG},
   {NULL, 0},
};

uint64_t panvk_debug;

static void
panvk_debug_init_once(void)
{
   panvk_debug =
      parse_debug_string(os_get_option("PANVK_DEBUG"), panvk_debug_options);
}

static void
panvk_debug_init(void)
{
   static once_flag once = ONCE_FLAG_INIT;
   call_once(&once, panvk_debug_init_once);

   /* log per VkInstance creation */
   if (PANVK_DEBUG(STARTUP)) {
      char debug_string[256];
      dump_debug_control_string(debug_string, sizeof(debug_string),
                                panvk_debug_options, panvk_debug);
      mesa_logi("panvk_debug: %s", debug_string);
   }
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_EnumerateInstanceVersion(uint32_t *pApiVersion)
{
   uint32_t version_override = vk_get_version_override();
   *pApiVersion = version_override ? version_override :
      VK_MAKE_API_VERSION(0, 1, 4, VK_HEADER_VERSION);

   return VK_SUCCESS;
}

static const struct vk_instance_extension_table panvk_instance_extensions = {
   .KHR_device_group_creation = true,
   .KHR_external_memory_capabilities = true,
   .KHR_external_semaphore_capabilities = true,
   .KHR_external_fence_capabilities = true,
   .KHR_get_physical_device_properties2 = true,
#ifdef PANVK_USE_WSI_PLATFORM
   .KHR_get_surface_capabilities2 = true,
   .KHR_surface = true,
   .KHR_surface_maintenance1 = true,
   .EXT_surface_maintenance1 = true,
   .EXT_swapchain_colorspace = true,
#endif
#ifdef VK_USE_PLATFORM_DISPLAY_KHR
   .KHR_display = true,
   .EXT_direct_mode_display = true,
   .EXT_display_surface_counter = true,
#endif
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
   .KHR_wayland_surface = true,
#endif
#ifdef VK_USE_PLATFORM_XCB_KHR
   .KHR_xcb_surface = true,
#endif
#ifdef VK_USE_PLATFORM_XLIB_KHR
   .KHR_xlib_surface = true,
#endif
#ifdef VK_USE_PLATFORM_XLIB_XRANDR_EXT
   .EXT_acquire_xlib_display = true,
#endif
#ifdef VK_USE_PLATFORM_WIN32_KHR
   .KHR_win32_surface = true,
#endif
   .EXT_debug_report = true,
   .EXT_debug_utils = true,
#ifndef VK_USE_PLATFORM_WIN32_KHR
   .EXT_headless_surface = true,
#endif
};

#ifndef PAN_WDDM
static VkResult
panvk_physical_device_try_create(struct vk_instance *vk_instance,
                                 struct _drmDevice *drm_device,
                                 struct vk_physical_device **out)
{
   struct panvk_instance *instance =
      container_of(vk_instance, struct panvk_instance, vk);

   if (!(drm_device->available_nodes & (1 << DRM_NODE_RENDER)) ||
       drm_device->bustype != DRM_BUS_PLATFORM)
      return VK_ERROR_INCOMPATIBLE_DRIVER;

   struct panvk_physical_device *device =
      vk_zalloc(&instance->vk.alloc, sizeof(*device), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!device)
      return panvk_error(instance, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result = panvk_physical_device_init(device, instance, drm_device);
   if (result != VK_SUCCESS) {
      vk_free(&instance->vk.alloc, device);
      return result;
   }

   *out = &device->vk;
   return VK_SUCCESS;
}
#else
/* rk3588gpu-win：WDDM 开发板的 drmOpen 打不开，
 * 不走 runtime 的 try_create_for_drm，
 * 照 dzn 的做法挂 physical_devices.enumerate（dzn_device.c:1743/1801）：
 * D3DKMTEnumAdapters3（IncludeComputeOnly | IncludeDisplayOnly，开发板 MCDM 不在
 * EnumAdapters2 缺省枚举里）→ QAI UMDRIVERPRIVATE 应答头 'QKGR' 识别
 * （kmtsmoke k:610-683 同款）→ 是我们的才 panvk_physical_device_init。D3DKMT
 * 细节全在 pan_wddm_kmod.c（pan_wddm_kmod_enumerate_adapters）。 */
struct panvk_win_enum_ctx {
   struct panvk_instance *instance;
   struct vk_instance *vk;
   unsigned count;
   bool oom;
};

static void
panvk_destroy_physical_device(struct vk_physical_device *device);

/* 枚举因主机内存不足而停止的次数。原因只在第一次写全，之后只计数：应用的分配
 * 回调逐次失败时每一次枚举都会走到这里。 */
static uint32_t panvk_enum_oom_count;

static void
panvk_enum_report_oom(uint64_t luid, const char *step)
{
   const uint32_t n = p_atomic_inc_return(&panvk_enum_oom_count);

   if (n == 1)
      mesa_loge("panvk: physical device enumeration stopped at adapter %016"
                PRIx64 ": host allocation failed in %s (the instance "
                "VkAllocationCallbacks returned NULL); "
                "vkEnumeratePhysicalDevices returns "
                "VK_ERROR_OUT_OF_HOST_MEMORY; later occurrences of this reason "
                "are only counted",
                luid, step);
   else if (n % 64 == 0)
      mesa_loge("panvk: physical device enumeration stopped by a host "
                "allocation failure %u times", n);
}

static int
panvk_wddm_adapter_cb(uint64_t luid, void *priv)
{
   struct panvk_win_enum_ctx *ctx = priv;

   struct panvk_physical_device *device =
      vk_zalloc(&ctx->vk->alloc, sizeof(*device), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!device) {
      panvk_enum_report_oom(luid, "the panvk_physical_device allocation");
      ctx->oom = true;
      return -1;
   }

   device->wddm_adapter_luid = luid;

   VkResult result = panvk_physical_device_init(device, ctx->instance, NULL);

   switch (panvk_enum_adapter_action(result)) {
   case PANVK_ENUM_ADAPTER_ADD:
      list_addtail(&device->vk.link, &ctx->vk->physical_devices.list);
      ctx->count++;
      return 0;

   case PANVK_ENUM_ADAPTER_ABORT_OOM:
      /* 主机内存不足不是"适配器不合适"：停止枚举并把错误传回应用 */
      vk_free(&ctx->vk->alloc, device);
      panvk_enum_report_oom(luid, "panvk_physical_device_init");
      ctx->oom = true;
      return -1;

   case PANVK_ENUM_ADAPTER_SKIP:
      break;
   }

   /* 这个适配器不合适（KMD 没起 / 不是本驱动），继续枚举 */
   vk_free(&ctx->vk->alloc, device);
   return 0;
}

static VkResult
panvk_enumerate_physical_devices_win(struct vk_instance *vk_instance)
{
   struct panvk_instance *instance =
      container_of(vk_instance, struct panvk_instance, vk);
   struct panvk_win_enum_ctx ctx = {
      .instance = instance,
      .vk = vk_instance,
   };
   char trace[96];
   VkResult result = VK_SUCCESS;
   int ret;

   panvk_trace("physical-devices-in");
   ret = pan_wddm_kmod_enumerate_adapters(panvk_wddm_adapter_cb, &ctx);
   if (ctx.oom)
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
   else if (ret != 0)
      result = VK_ERROR_INITIALIZATION_FAILED;

   /* 枚举失败时运行时不把这次枚举记为完成，下一次 vkEnumeratePhysicalDevices
    * 会重新进来。失败之前已经挂进链表的物理设备在这里销毁，否则重新枚举会把
    * 同一个适配器再挂一次。 */
   if (result != VK_SUCCESS) {
      list_for_each_entry_safe(struct vk_physical_device, pdevice,
                               &vk_instance->physical_devices.list, link) {
         list_del(&pdevice->link);
         panvk_destroy_physical_device(pdevice);
      }
      ctx.count = 0;
   }

   /* 验收判据：PC 上枚举不到本驱动适配器是正常态，给一行 stderr 提示
    * （mesa log 缺省 INFO 级，直接进 stderr） */
   if (result == VK_SUCCESS && !ctx.count)
      mesa_logi("no RK3588 WDDM adapter");

   snprintf(trace, sizeof trace, "physical-devices-out result=%d devices=%u",
            (int)result, ctx.count);
   panvk_trace(trace);

   /* vk_instance.h：没有兼容设备时必须回 VK_SUCCESS（loader 会枚举所有 ICD，
    * 任一失败就把整次枚举判失败） */
   return result;
}
#endif

static void
panvk_destroy_physical_device(struct vk_physical_device *device)
{
   panvk_physical_device_finish((struct panvk_physical_device *)device);
   vk_free(&device->instance->alloc, device);
}

static void *
panvk_kmod_zalloc(const struct pan_kmod_allocator *allocator, size_t size,
                  bool transient)
{
   const VkAllocationCallbacks *vkalloc = allocator->priv;

   void *obj = vk_zalloc(vkalloc, size, 8,
                         transient ? VK_SYSTEM_ALLOCATION_SCOPE_COMMAND
                                   : VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);

   /* We force errno to -ENOMEM on host allocation failures so we can properly
    * report it back as VK_ERROR_OUT_OF_HOST_MEMORY. */
   if (!obj)
      errno = -ENOMEM;

   return obj;
}

static void
panvk_kmod_free(const struct pan_kmod_allocator *allocator, void *data)
{
   const VkAllocationCallbacks *vkalloc = allocator->priv;

   return vk_free(vkalloc, data);
}

static const driOptionDescription panvk_dri_options[] = {
   DRI_CONF_SECTION_PERFORMANCE
      DRI_CONF_ADAPTIVE_SYNC(true)
      DRI_CONF_VK_X11_OVERRIDE_MIN_IMAGE_COUNT(0)
      DRI_CONF_VK_X11_STRICT_IMAGE_COUNT(false)
      DRI_CONF_VK_X11_ENSURE_MIN_IMAGE_COUNT(false)
      DRI_CONF_VK_XWAYLAND_WAIT_READY(false)
   DRI_CONF_SECTION_END

   DRI_CONF_SECTION_DEBUG
      DRI_CONF_FORCE_VK_VENDOR()
      DRI_CONF_VK_WSI_FORCE_SWAPCHAIN_TO_CURRENT_EXTENT(false)
      DRI_CONF_VK_X11_IGNORE_SUBOPTIMAL(false)
   DRI_CONF_SECTION_END

   DRI_CONF_SECTION_MISCELLANEOUS
      DRI_CONF_PAN_COMPUTE_CORE_MASK(~0ull)
      DRI_CONF_PAN_FRAGMENT_CORE_MASK(~0ull)
      DRI_CONF_PAN_ENABLE_VERTEX_PIPELINE_STORES_ATOMICS(false)
      DRI_CONF_PAN_FORCE_ENABLE_SHADER_ATOMICS(false)
   DRI_CONF_SECTION_END
};

static void
panvk_init_dri_options(struct panvk_instance *instance)
{
   driParseOptionInfo(&instance->available_dri_options, panvk_dri_options, ARRAY_SIZE(panvk_dri_options));
   driParseConfigFiles(&instance->dri_options, &instance->available_dri_options, 0, "panvk", NULL, NULL,
                       instance->vk.app_info.app_name, instance->vk.app_info.app_version,
                       instance->vk.app_info.engine_name, instance->vk.app_info.engine_version);

   instance->force_vk_vendor =
      driQueryOptioni(&instance->dri_options, "force_vk_vendor");

   instance->enable_vertex_pipeline_stores_atomics = driQueryOptionb(
      &instance->dri_options, "pan_enable_vertex_pipeline_stores_atomics");
   instance->force_enable_shader_atomics = driQueryOptionb(
      &instance->dri_options, "pan_force_enable_shader_atomics");
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateInstance(const VkInstanceCreateInfo *pCreateInfo,
                     const VkAllocationCallbacks *pAllocator,
                     VkInstance *pInstance)
{
   struct panvk_instance *instance;
   VkResult result;
#ifdef _WIN32
   char trace[128];
#endif

   assert(pCreateInfo->sType == VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);

   panvk_debug_init();

#ifdef _WIN32
   /* RK_VK_CRASH_DIAG=1 时登记崩溃诊断，进程内只登记一次 */
   (void)panvk_win32_crash_diag_init();
#endif

#ifdef _WIN32
   snprintf(trace, sizeof trace,
            "create-instance-in api=0x%08x extensions=%u layers=%u",
            (unsigned)(pCreateInfo->pApplicationInfo != NULL
                          ? pCreateInfo->pApplicationInfo->apiVersion : 0u),
            (unsigned)pCreateInfo->enabledExtensionCount,
            (unsigned)pCreateInfo->enabledLayerCount);
   panvk_trace(trace);
#endif

#ifndef _WIN32
   const struct build_id_note *note =
      build_id_find_nhdr_for_addr(panvk_CreateInstance);
   if (!note) {
      return panvk_errorf(NULL, VK_ERROR_INITIALIZATION_FAILED,
                          "Failed to find build-id");
   }

   unsigned build_id_len = build_id_length(note);
   if (build_id_len < BUILD_ID_EXPECTED_HASH_LENGTH) {
      return panvk_errorf(NULL, VK_ERROR_INITIALIZATION_FAILED,
                          "build-id too short.  It needs to be a SHA");
   }
#endif

   pAllocator = pAllocator ?: vk_default_allocator();
   instance = vk_zalloc(pAllocator, sizeof(*instance), 8,
                        VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!instance) {
#ifdef _WIN32
      /* 用常量写结果码，避免手抄成别的 VkResult 值 */
      snprintf(trace, sizeof trace, "create-instance-out result=%d",
               (int)VK_ERROR_OUT_OF_HOST_MEMORY);
      panvk_trace(trace);
#endif
      return panvk_error(NULL, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   struct vk_instance_dispatch_table dispatch_table;

   vk_instance_dispatch_table_from_entrypoints(
      &dispatch_table, &panvk_instance_entrypoints, true);
   vk_instance_dispatch_table_from_entrypoints(
      &dispatch_table, &wsi_instance_entrypoints, false);
   result = vk_instance_init(&instance->vk, &panvk_instance_extensions,
                             &dispatch_table, pCreateInfo, pAllocator);
   if (result != VK_SUCCESS) {
      vk_free(pAllocator, instance);
#ifdef _WIN32
      snprintf(trace, sizeof trace, "create-instance-out result=%d", (int)result);
      panvk_trace(trace);
#endif
      return panvk_error(NULL, result);
   }

   panvk_init_dri_options(instance);

   instance->kmod.allocator = (struct pan_kmod_allocator){
      .zalloc = panvk_kmod_zalloc,
      .free = panvk_kmod_free,
      .priv = &instance->vk.alloc,
   };

#ifdef PAN_WDDM
   instance->vk.physical_devices.enumerate = panvk_enumerate_physical_devices_win;
#else
   instance->vk.physical_devices.try_create_for_drm =
      panvk_physical_device_try_create;
#endif
   instance->vk.physical_devices.destroy = panvk_destroy_physical_device;

   if (PANVK_DEBUG(STARTUP))
      mesa_logi("Created an instance");

   VG(VALGRIND_CREATE_MEMPOOL(instance, 0, false));

   STATIC_ASSERT(sizeof(instance->driver_build_sha) == SHA1_DIGEST_LENGTH);

   /* driver_build_sha 由种子与五个架构的序列化布局快照派生，派生方法与维护要求
    * 见 panvk_cache_uuid.h。rk3588gpu-win：Windows 的 PE 文件没有 ELF build-id，种子用
    * PANVK_WIN_BUILD_ID_SEED（mesa 版本号与格式版本号），不含编译时刻与源码提交
    * 号，同一版本增量构建后 UUID 不变。 */
   const struct panvk_shader_layout_snapshot *const shader_layouts[] = {
#ifndef PAN_V10_ONLY
      panvk_v6_shader_layout_snapshot(),
      panvk_v7_shader_layout_snapshot(),
#endif
      panvk_v10_shader_layout_snapshot(),
#ifndef PAN_V10_ONLY
      panvk_v12_shader_layout_snapshot(),
      panvk_v13_shader_layout_snapshot(),
#endif
   };
#ifdef _WIN32
   panvk_driver_build_sha(PANVK_WIN_BUILD_ID_SEED,
                          sizeof(PANVK_WIN_BUILD_ID_SEED), shader_layouts,
                          ARRAY_SIZE(shader_layouts),
                          instance->driver_build_sha);
#else
   unsigned char build_id_sha[SHA1_DIGEST_LENGTH];

   copy_build_id_to_sha1(build_id_sha, note);
   panvk_driver_build_sha(build_id_sha, sizeof(build_id_sha), shader_layouts,
                          ARRAY_SIZE(shader_layouts),
                          instance->driver_build_sha);
#endif

   *pInstance = panvk_instance_to_handle(instance);

#ifdef _WIN32
   panvk_trace("create-instance-out result=0");
#endif

   return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL
panvk_DestroyInstance(VkInstance _instance,
                      const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(panvk_instance, instance, _instance);

   if (!instance)
      return;

   driDestroyOptionCache(&instance->dri_options);
   driDestroyOptionInfo(&instance->available_dri_options);

   vk_instance_finish(&instance->vk);
   vk_free(&instance->vk.alloc, instance);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_EnumerateInstanceLayerProperties(uint32_t *pPropertyCount,
                                       VkLayerProperties *pProperties)
{
   *pPropertyCount = 0;
   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_EnumerateInstanceExtensionProperties(const char *pLayerName,
                                           uint32_t *pPropertyCount,
                                           VkExtensionProperties *pProperties)
{
   if (pLayerName)
      return panvk_error(NULL, VK_ERROR_LAYER_NOT_PRESENT);

   return vk_enumerate_instance_extension_properties(
      &panvk_instance_extensions, pPropertyCount, pProperties);
}

PFN_vkVoidFunction
panvk_GetInstanceProcAddr(VkInstance _instance, const char *pName)
{
   VK_FROM_HANDLE(panvk_instance, instance, _instance);
   return vk_instance_get_proc_addr(&instance->vk, &panvk_instance_entrypoints,
                                    pName);
}

/* The loader wants us to expose a second GetInstanceProcAddr function
 * to work around certain LD_PRELOAD issues seen in apps.
 */
PUBLIC
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance instance, const char *pName)
{
   return panvk_GetInstanceProcAddr(instance, pName);
}
