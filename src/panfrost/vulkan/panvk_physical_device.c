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

#include <errno.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <sys/sysinfo.h>
#else
/* 取模块标识失败时写一行 GetLastError 的取值。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "util/disk_cache.h"
#include "util/log.h"
#include "util/os_misc.h"
#include "util/u_atomic.h"
#include "util/u_call_once.h"
#include "git_sha1.h"

#include "vk_acceleration_structure.h"
#include "vk_android.h"
#include "vk_device.h"
#include "vk_drm_syncobj.h"
#include "vk_format.h"
#include "vk_log.h"
#include "vk_util.h"

#include "panvk_device.h"
#include "panvk_device_init.h"
#include "panvk_memory_type_rules.h"
#include "panvk_entrypoints.h"
#include "panvk_ext_mem_win32.h"
#include "panvk_image.h"
#include "panvk_instance.h"
#include "panvk_cache_uuid.h"
#include "panvk_cmat_switch.h"
#include "panvk_nir_lower_gs.h"
#include "panvk_physical_device.h"
#include "panvk_rt_tuning.h"
#include "panvk_shader_compile_env.h"
#include "panvk_wsi.h"

#include "pan_afbc.h"
#include "pan_props.h"

#ifdef PAN_WDDM
#include "csf/panvk_frag_diag.h" /* frag_sync_log 日志里的偏移 */
#include "lib/kmod/pan_wddm_kmod.h"
#include "util/stack_array.h"
#endif

#include "genxml/gen_macros.h"

#if defined(_WIN32) && defined(ENABLE_SHADER_CACHE)
/* 取不到模块标识的原因行只写第一次，之后只递增计数：同一进程里枚举与 D3D12 内部
 * 实例可能建多个物理设备，同一原因重复写满日志没有用处。 */
static unsigned identifier_failure_count;
#endif

#define PER_ARCH_FUNCS(_ver)                                                   \
   void panvk_v##_ver##_get_physical_device_extensions(                        \
      const struct panvk_physical_device *device,                              \
      struct vk_device_extension_table *ext);                                  \
                                                                               \
   void panvk_v##_ver##_get_physical_device_features(                          \
      const struct panvk_instance *instance,                                   \
      const struct panvk_physical_device *device,                              \
      struct vk_features *features);                                           \
                                                                               \
   void panvk_v##_ver##_get_physical_device_properties(                        \
      const struct panvk_instance *instance,                                   \
      const struct panvk_physical_device *device,                              \
      struct vk_properties *properties);                                       \
                                                                               \
   VkShaderStageFlags panvk_v##_ver##_subgroup_supported_stages(void);         \
                                                                               \
   VkResult panvk_v##_ver##_create_device(                                     \
      struct panvk_physical_device *physical_device,                           \
      const VkDeviceCreateInfo *pCreateInfo,                                   \
      const VkAllocationCallbacks *pAllocator, VkDevice *pDevice);             \
                                                                               \
   void panvk_v##_ver##_destroy_device(                                        \
      struct panvk_device *device, const VkAllocationCallbacks *pAllocator)

PER_ARCH_FUNCS(6);
PER_ARCH_FUNCS(7);
PER_ARCH_FUNCS(10);
PER_ARCH_FUNCS(12);
PER_ARCH_FUNCS(13);

static VkResult
create_kmod_dev(struct panvk_physical_device *device,
                const struct panvk_instance *instance, drmDevicePtr drm_device)
{
#ifdef PAN_WDDM
   /* rk3588gpu-win：WDDM 下不走 drmOpen/W1——适配器
    * 由枚举钩子（panvk_instance.c，QAI UMDRIVERPRIVATE 'QKGR' 识别）认出后把
    * LUID 存进 device->wddm_adapter_luid，这里直接 OpenAdapterFromLuid +
    * CreateDevice + Escape 0xC00×4 填 props。失败 =
    * INCOMPATIBLE_DRIVER，runtime 会跳过该适配器（连同机其它 ICD 不受影响，
    * 与下面 Linux 分支第 4 节的理由相同）。 */
   uint32_t flags = 0;

   /* 调用方已经建好 kmod 设备并把指针放在 device->kmod.dev 时直接采用：D3D12 前端
    * 经运行时回调建的那一个设备就是这个物理设备要用的（同一个适配器、同一套运行时
    * 上下文）。按 LUID 另开会在同一适配器上多出第二个内核设备与第二套上下文，运行时
    * 侧的驻留与分页队列也就分成两份。采用之后所有权转给本物理设备，由
    * destroy_kmod_dev 销毁。 */
   if (device->kmod.dev != NULL) {
      /* 记号给逻辑设备看：见到它就沿用同一个内核设备（panvk_vX_device.c 的
       * create_device），拆逻辑设备时不销毁这个设备。标记只在这里置；所有权
       * 转给本物理设备，由 destroy_kmod_dev 销毁。 */
      device->kmod.preset = true;
      mesa_logi("using the caller-supplied WDDM kmod device (adapter %016" PRIx64
                ")",
                pan_wddm_kmod_dev_get_luid64(device->kmod.dev));
      return VK_SUCCESS;
   }

   if (PANVK_DEBUG(NO_USER_MMAP_SYNC))
      flags |= PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL;

   /* 实例的 kmod 分配器在主机分配失败时把 errno 置成 -ENOMEM，panvk_errorf
    * 据此把结果换成 VK_ERROR_OUT_OF_HOST_MEMORY。调用前清零，避免别处留下的
    * 值被当成这一次的失败原因。 */
   errno = 0;
   device->kmod.dev = pan_wddm_kmod_dev_create(device->wddm_adapter_luid, flags,
                                               &instance->kmod.allocator);
   if (!device->kmod.dev) {
      /* 先取结果再写日志：结果取自 errno，写日志的 C 运行库函数可能改它。
       * 主机内存不足时枚举整次失败并返回给应用；其余原因是这个适配器用不了，
       * 枚举跳过它。 */
      VkResult result =
         panvk_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,
                      "cannot create WDDM kmod device for adapter %016" PRIx64,
                      device->wddm_adapter_luid);

      mesa_loge("cannot create WDDM kmod device for adapter %016" PRIx64
                ": %s (VkResult %d)",
                device->wddm_adapter_luid,
                result == VK_ERROR_OUT_OF_HOST_MEMORY ? "host allocation failed"
                                                      : "adapter not usable",
                (int)result);
      return result;
   }

   return VK_SUCCESS;
#else
   const char *path = drm_device->nodes[DRM_NODE_RENDER];
   drmVersionPtr version;
   int fd;

   fd = open(path, O_RDWR | O_CLOEXEC);
   if (fd < 0) {
      return panvk_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,
                          "failed to open device %s", path);
   }

   version = drmGetVersion(fd);
   if (!version) {
      close(fd);
      return panvk_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,
                          "failed to query kernel driver version for device %s",
                          path);
   }

   if (strcmp(version->name, "panfrost") && strcmp(version->name, "panthor")) {
      drmFreeVersion(version);
      close(fd);
      return VK_ERROR_INCOMPATIBLE_DRIVER;
   }

   drmFreeVersion(version);

   if (PANVK_DEBUG(STARTUP))
      mesa_logi("Found compatible device '%s'.", path);

   uint32_t flags = PAN_KMOD_DEV_FLAG_OWNS_FD;

   if (PANVK_DEBUG(NO_USER_MMAP_SYNC))
      flags |= PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL;

   device->kmod.dev = pan_kmod_dev_create(fd, flags, &instance->kmod.allocator);

   if (!device->kmod.dev) {
      close(fd);
      return panvk_errorf(instance, VK_ERROR_OUT_OF_HOST_MEMORY,
                          "cannot create device");
   }

   return VK_SUCCESS;
#endif
}

/* WDDM 下 pan_kmod_dev 不持有 fd（base.fd 恒 -1，hAdapter/hDevice
 * 由 wddm 后端的 dev_destroy 拆），不需要旧 W1 路径的关 fd 步骤 */
static void
destroy_kmod_dev(struct panvk_physical_device *device)
{
   pan_kmod_dev_destroy(device->kmod.dev);
}

static VkResult
get_drm_device_ids(struct panvk_physical_device *device,
                   const struct panvk_instance *instance,
                   drmDevicePtr drm_device)
{
#ifdef PAN_WDDM
   /* 设备接口路径不能 stat，也没有 DRM 设备号（VK_EXT_physical_device_drm 在 Windows 下不暴露） */
   device->drm.render_rdev = 0;
   device->drm.primary_rdev = 0;
   return VK_SUCCESS;
#endif
   struct stat st;

   if (stat(drm_device->nodes[DRM_NODE_RENDER], &st)) {
      return vk_errorf(instance, VK_ERROR_INITIALIZATION_FAILED,
                       "failed to query render node stat");
   }

   device->drm.render_rdev = st.st_rdev;

   if (drm_device->available_nodes & (1 << DRM_NODE_PRIMARY)) {
      if (stat(drm_device->nodes[DRM_NODE_PRIMARY], &st)) {
         return vk_errorf(instance, VK_ERROR_INITIALIZATION_FAILED,
                          "failed to query primary node stat");
      }

      device->drm.primary_rdev = st.st_rdev;
   }

   return VK_SUCCESS;
}

/* 光线追踪的四个调优旋钮。首次调用时读一遍环境变量、
 * 写一行日志（非法取值在行尾依次接上原文与改用的值），之后进程内复用。解析是
 * panvk_rt_tuning.h 的纯函数，单个旋钮的核对在单测 panvk_rt_tuning_test 里。
 * 后三项改变编出的着色器，经 panvk_shader_get_compile_env 进编译环境。 */
static struct panvk_rt_tuning rt_tuning;

static void
panvk_rt_tuning_init(void)
{
   const struct panvk_rt_tuning_env env = {
      .build = os_get_option("RK_VK_RT_BUILD"),
      .stack = os_get_option("RK_VK_RT_STACK"),
      .swizzle = os_get_option("RK_VK_RT_SWIZZLE"),
      .box16 = os_get_option("RK_VK_RT_BOX16"),
   };
   char note[PANVK_RT_TUNING_NOTE_SIZE];
   char line[768];
   char pipeline[8], ray_query[8];
   int len;

   panvk_rt_tuning_parse(&env, &rt_tuning, note, sizeof(note));

   len = snprintf(
      line, sizeof(line),
      "ray tracing tuning build=%s,%s stack=%s,%s swizzle=%u box16=%u",
      panvk_rt_build_type_name(rt_tuning.build_tl),
      panvk_rt_build_type_name(rt_tuning.build_bl),
      panvk_rt_tuning_stack_pipeline_text(pipeline, rt_tuning.stack_pipeline),
      panvk_rt_tuning_stack_ray_query_text(ray_query,
                                           rt_tuning.stack_ray_query),
      (unsigned)rt_tuning.swizzle, (unsigned)rt_tuning.box16);

   if (note[0] != '\0' && len > 0 && (size_t)len < sizeof(line))
      snprintf(line + len, sizeof(line) - (size_t)len, "%s", note);

   mesa_logi("panvk: %s", line);
}

const struct panvk_rt_tuning *
panvk_rt_tuning_get(void)
{
   static util_once_flag once = UTIL_ONCE_FLAG_INIT;

   util_call_once(&once, panvk_rt_tuning_init);
   return &rt_tuning;
}

/*
 * 着色器缓存的两级 UUID（pipelineCacheUUID 与 shaderBinaryUUID）：driver_build_sha、
 * GPU 型号、编译环境里由物理设备与进程决定的各项与模块标识。
 */
static void
init_shader_caches(struct panvk_physical_device *device,
                   const struct panvk_instance *instance)
{
   struct mesa_sha1 sha_ctx;
   _mesa_sha1_init(&sha_ctx);

   _mesa_sha1_update(&sha_ctx, instance->driver_build_sha,
                     sizeof(instance->driver_build_sha));

   _mesa_sha1_update(&sha_ctx, &device->kmod.dev->props.gpu_id,
                     sizeof(device->kmod.dev->props.gpu_id));

   /* 编译环境里由物理设备与进程决定的各项（最大核号、两个调试开关、
    * 子组阶段位与三个光线追踪调优字节）也进这两个 UUID，见
    * panvk_shader_compile_env.h 的分工说明。这时属性表还没有填，阶段位取属性表
    * 所用的同一个函数。 */
   VkShaderStageFlags subgroup_stages = 0;
   panvk_arch_dispatch_ret(pan_arch(device->kmod.dev->props.gpu_id),
                           subgroup_supported_stages, subgroup_stages);
   const struct panvk_rt_tuning *tuning = panvk_rt_tuning_get();
   panvk_shader_compile_env_uuid_hash(
      &sha_ctx, device->kmod.dev->props.shader_present,
      panvk_gs_xfb_trace_enabled(), PANVK_DEBUG(POLYGON_MODE_POSITIONS),
      subgroup_stages, tuning->stack_pipeline, tuning->stack_ray_query,
      panvk_rt_tuning_swizzle_box16_byte(tuning));

#ifdef _WIN32
   /* Windows 的 PE 文件没有 ELF build-id：pipelineCacheUUID 与 shaderBinaryUUID
    * 计入 init_shader_caches 所在模块文件的最后写入时间，换驱动包后应用保存的
    * 管线缓存与着色器二进制一律失效。driverUUID 的来源 driver_build_sha 不变。
    * 取不到模块标识时 UUID 按现有算法算、磁盘缓存不打开。 */
   struct mesa_sha1 identifier_ctx;
   uint8_t identifier[SHA1_DIGEST_LENGTH];
   bool have_identifier;
#ifdef ENABLE_SHADER_CACHE
   unsigned long win_error = 0;
#endif

   _mesa_sha1_init(&identifier_ctx);
   have_identifier = disk_cache_get_function_identifier(init_shader_caches,
                                                        &identifier_ctx);
   if (have_identifier) {
      _mesa_sha1_final(&identifier_ctx, identifier);
      panvk_cache_uuid_hash_module(&sha_ctx, identifier);
   }
#ifdef ENABLE_SHADER_CACHE
   else {
      win_error = GetLastError();
   }
#endif
#endif

   unsigned char sha[SHA1_DIGEST_LENGTH];
   _mesa_sha1_final(&sha_ctx, sha);

   STATIC_ASSERT(VK_UUID_SIZE <= SHA1_DIGEST_LENGTH);
   memcpy(device->cache_uuid, sha, VK_UUID_SIZE);

#ifdef ENABLE_SHADER_CACHE
#ifdef _WIN32
   if (!have_identifier) {
      if (identifier_failure_count++ == 0) {
         mesa_logw("panvk: disk cache not opened for physical device %p: the last "
                   "write time of the module that contains init_shader_caches is "
                   "unavailable (GetLastError = %lu); shaders on this device are "
                   "not cached",
                   (void *)device, win_error);
      }
      device->skip_disk_cache = true;
   }
#endif

   if (device->skip_disk_cache)
      return;

   char renderer[17];
   ASSERTED int len = snprintf(renderer, sizeof(renderer), "panvk_0x%08x",
                               device->kmod.dev->props.gpu_id);
   assert(len == sizeof(renderer) - 1);

   char timestamp[SHA1_DIGEST_STRING_LENGTH];
#ifdef _WIN32
   /* 驱动标识串计入模块标识：换驱动包后旧条目一律不命中。 */
   panvk_disk_cache_driver_key(instance->driver_build_sha, identifier, timestamp);
#else
   _mesa_sha1_format(timestamp, instance->driver_build_sha);
#endif

   const uint64_t driver_flags = 0;
   device->vk.disk_cache = disk_cache_create(renderer, timestamp, driver_flags);
#endif
}

static void
free_disk_cache(struct panvk_physical_device *device)
{
#ifdef ENABLE_SHADER_CACHE
   if (device->vk.disk_cache) {
      disk_cache_destroy(device->vk.disk_cache);
      device->vk.disk_cache = NULL;
   }
#else
   assert(device->vk.disk_cache == NULL);
#endif
}

static VkResult
get_core_mask(struct panvk_physical_device *device,
              const struct panvk_instance *instance, const char *option_name,
              uint64_t *mask)
{
   uint64_t present = device->kmod.dev->props.shader_present;
   *mask = driQueryOptionu64(&instance->dri_options, option_name) & present;

   if (!*mask)
      return panvk_errorf(instance, VK_ERROR_INITIALIZATION_FAILED,
                          "None of the cores specified in %s are present. "
                          "Available shader cores are 0x%" PRIx64 ".\n",
                          option_name, present);

   return VK_SUCCESS;
}

static VkResult
get_core_masks(struct panvk_physical_device *device,
               const struct panvk_instance *instance)
{
   VkResult result;

   result = get_core_mask(device, instance, "pan_compute_core_mask",
                          &device->compute_core_mask);
   if (result != VK_SUCCESS)
      return result;
   result = get_core_mask(device, instance, "pan_fragment_core_mask",
                          &device->fragment_core_mask);

   return result;
}

static uint64_t
get_system_heap_size()
{
#ifdef _WIN32
   /* 没有 sysinfo()，用 mesa 自带的跨平台实现（GlobalMemoryStatusEx） */
   uint64_t total_ram = 0;
   os_get_total_physical_memory(&total_ram);
#else
   struct sysinfo info;
   sysinfo(&info);

   uint64_t total_ram = (uint64_t)info.totalram * info.mem_unit;
#endif

   /* We don't want to burn too much ram with the GPU.  If the user has 4GiB
    * or less, we use at most half.  If they have more than 4GiB, we use 3/4.
    */
   uint64_t available_ram;
   if (total_ram <= 4ull * 1024 * 1024 * 1024)
      available_ram = total_ram / 2;
   else
      available_ram = total_ram * 3 / 4;

   return available_ram;
}

static VkResult
get_device_heaps(struct panvk_physical_device *device,
                 const struct panvk_instance *instance)
{
   const struct pan_kmod_dev_props *props = &device->kmod.dev->props;
   struct panvk_memory_type_table table;

   uint64_t heap_size = get_system_heap_size();

#ifdef PAN_WDDM
   /* rk3588gpu-win：报出的显存堆大小不能超过单设备实际最大可达的 GPU VA 容量。
    * 先向 kmod 问设备是否具备按需增配 4 GiB 数据窗的能力
    * （pan_kmod_dev_can_add_va_windows）：有预留入口且能扩窗时上限 = 同窗内部堆
    * 首窗可用部分 + 数据堆最多 PANVK_AS_DATA_WINDOW_MAX 个 4 GiB 数据窗
    * （panvk_va_heap_cap）；没有预留入口/运行时回调缺失时只能按单首窗实际容量
    * （4064 MiB）裁剪；退路 [1 GiB, 4 GiB) 单窗模式按 query_user_va_range 报的
    * 3 GiB 裁剪。共享 64 窗池被同进程别处占满属运行时动态状态，无法在这里
    * 预知：运行时扩窗失败由 panvk_as_alloc_data 一次性日志说明回退与容量虚高。 */
   {
      const struct pan_kmod_va_range va =
         pan_kmod_dev_query_user_va_range(device->kmod.dev);
      const bool can_grow =
         pan_kmod_dev_can_add_va_windows(device->kmod.dev);
      const uint64_t cap =
         panvk_va_heap_cap(va.size, PANVK_AS_DATA_WINDOW_MAX, can_grow);

      if (heap_size > cap) {
         mesa_logi("panvk: physical device: memoryHeaps[0].size capped from "
                   "0x%" PRIx64 " to 0x%" PRIx64 " bytes (single-window VA "
                   "capacity, can_add_va_windows=%d, user VA range [0x%" PRIx64
                   ", +0x%" PRIx64 "))",
                   heap_size, cap, (int)can_grow, va.start, va.size);
         heap_size = cap;
      }
   }
#endif

   device->memory.heap_count = 1;
   device->memory.heaps[0] = (VkMemoryHeap) {
      .size = heap_size,
      .flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT,
   };

   /* 类型表由 panvk_memory_type_rules.h 的纯函数按设备属性填出（单测传同一组
    * 属性核对逐项取值与次序）。带 HOST_CACHED 的类型只在 kmod 报得出时才加：
    * WB_MMAP 是"CPU 映射可缓存"，WB_MMAP_COHERENT 是"以及一致性由内核负责"
    * （WDDM 的 Cached，见 pan_wddm_kmod.h）。NO_WB_MMAP 调试开关把两种可缓存的
    * 类型一起去掉，与改动前一致。
    *
    * 次序缺省是"写合并（HOST_COHERENT）在前、非一致的 HOST_CACHED 在后"（上游
    * 次序反过来）：本平台带 HOST_CACHED 的类型要靠用户态自己维护缓存，而按属性位
    * 择一的调用（selectBestMemoryType）取到的是前面那一种，让"不需要维护"的那一种
    * 排在前面（理由与 CTS m_encodeBuffer 的 186 条见 panvk_memory_type_rules.h 的
    * 头注释）。COHERENT_BEFORE_CACHED 调试开关保留（强制同一缺省），
    * CACHED_BEFORE_COHERENT 把它反过来。 */
   panvk_memory_type_table_fill(
      &table, props->is_io_coherent,
      (props->supported_bo_flags & PAN_KMOD_BO_FLAG_WB_MMAP) != 0,
      (props->supported_bo_flags & PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT) != 0,
      !PANVK_DEBUG(NO_WB_MMAP),
      PANVK_DEBUG(COHERENT_BEFORE_CACHED) ||
         !PANVK_DEBUG(CACHED_BEFORE_COHERENT));
   assert(table.count <= ARRAY_SIZE(device->memory.types));

   device->memory.type_count = table.count;
   for (uint32_t i = 0; i < table.count; i++)
      device->memory.types[i] = table.types[i];

   return VK_SUCCESS;
}

static VkResult
get_device_sync_types(struct panvk_physical_device *device,
                      const struct panvk_instance *instance)
{
#ifdef PAN_WDDM
   /* rk3588gpu-win：WDDM 后端没有 fd（base.fd 恒 -1）——同步类型 =
    * vk_wddm_sync 时间线 + vk_sync_binary 二值包装（类型对按值存放在 glue，
    * 注册 &wddm.base / &binary.sync）。
    * 0 特征占位分支已删除（vkCreateDevice 在 vk_sync_type_validate 处
    * 失败的过渡态结束）。glue 的销毁在 panvk_physical_device_finish 与本文件
    * init 的失败路径。 */
   if (device->kmod.dev->fd < 0) {
      const struct vk_sync_type *wddm_types[3];

      device->wddm_sync_glue = panvk_wddm_sync_glue_create(wddm_types);
      if (!device->wddm_sync_glue)
         return panvk_errorf(instance, VK_ERROR_OUT_OF_HOST_MEMORY,
                             "failed to allocate the WDDM sync types");

      STATIC_ASSERT(ARRAY_SIZE(device->sync_types) == 4);
      device->sync_types[0] = wddm_types[0];
      device->sync_types[1] = wddm_types[1];
      /* 次序由 glue 定（见 panvk_wddm_sync_glue_create）：Windows 档是时间线、
       * 栅栏类型、二值包装；非 Windows 档第三项是 NULL */
      device->sync_types[2] = wddm_types[2];
      device->sync_types[3] = NULL;
      return VK_SUCCESS;
   }
#endif

#ifndef PAN_WDDM
   /* drm syncobj 段（vk_drm_syncobj_get_type 在 vk_drm_syncobj.c，
    * 两档都不编，dep_libdrm 落 null_dep）。上面 PAN_WDDM 分支已按 fd < 0
    * 早退，本段在 Windows 与 Linux 来宾档都不可达；段内原 W1 时代的 import/export
    * 钩子摘除块一并删除（它是 #ifdef _WIN32，包进本段后成死代码）。 */
   const unsigned arch = pan_arch(device->kmod.dev->props.gpu_id);
   uint32_t sync_type_count = 0;

   device->drm_syncobj_type = vk_drm_syncobj_get_type(device->kmod.dev->fd);
   if (!device->drm_syncobj_type.features) {
      return vk_errorf(instance, VK_ERROR_INITIALIZATION_FAILED,
                       "failed to query syncobj features");
   }

   device->sync_types[sync_type_count++] = &device->drm_syncobj_type;

   if (arch >= 10) {
      assert(device->drm_syncobj_type.features & VK_SYNC_FEATURE_TIMELINE);
   } else {
      /* We don't support timelines in the uAPI yet and we don't want it getting
       * suddenly turned on by vk_drm_syncobj_get_type() without us adding panvk
       * code for it first.
       */
      device->drm_syncobj_type.features &= ~VK_SYNC_FEATURE_TIMELINE;

      device->sync_timeline_type =
         vk_sync_timeline_get_type(&device->drm_syncobj_type);
      device->sync_types[sync_type_count++] = &device->sync_timeline_type.sync;
   }

   assert(sync_type_count < ARRAY_SIZE(device->sync_types));
   device->sync_types[sync_type_count] = NULL;
#endif /* !PAN_WDDM */

   return VK_SUCCESS;
}

float
panvk_get_gpu_system_timestamp_period(const struct panvk_physical_device *device)
{
   if (!device->kmod.dev->props.gpu_can_query_timestamp ||
       !device->kmod.dev->props.timestamp_frequency)
      return 0;

   const float ns_per_s = 1000000000.0;
   return ns_per_s / (float)device->kmod.dev->props.timestamp_frequency;
}

void
panvk_physical_device_finish(struct panvk_physical_device *device)
{
   panvk_wsi_finish(device);

#ifdef _WIN32
   panvk_video_facts_fini(&device->video);
#endif

   free_disk_cache(device);

#ifdef PAN_WDDM
   /* rk3588gpu-win：vk_wddm_sync 类型对（get_device_sync_types 里分配） */
   panvk_wddm_sync_glue_destroy(device->wddm_sync_glue);
#endif

   destroy_kmod_dev(device);

   vk_physical_device_finish(&device->vk);
}

VkResult
panvk_physical_device_init(struct panvk_physical_device *device,
                           struct panvk_instance *instance,
                           drmDevicePtr drm_device)
{
   VkResult result;

   result = create_kmod_dev(device, instance, drm_device);
   if (result != VK_SUCCESS)
      return result;

#ifdef _WIN32
   /* Vulkan 视频事实：设备一建好就读一次（节点映射、四个开关、0xE08、
    * RK_VK_VIDEO）。之后的能力与扩展判定只读它，不再问内核。 */
   panvk_video_facts_read(device->kmod.dev, &device->video);
#endif

   device->model = pan_get_model(device->kmod.dev->props.gpu_id,
                                 device->kmod.dev->props.gpu_variant);

   unsigned arch = pan_arch(device->kmod.dev->props.gpu_id);

   if (!device->model) {
      result = panvk_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,
                            "Unknown gpu_id (%#x) or variant (%#x)",
                            device->kmod.dev->props.gpu_id,
                            device->kmod.dev->props.gpu_variant);
      goto fail;
   }

   switch (arch) {
   case 6:
   case 7:
      if (!os_get_option("PAN_I_WANT_A_BROKEN_VULKAN_DRIVER")) {
         result = panvk_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,
                               "WARNING: panvk is not well-tested on v%d, "
                               "pass PAN_I_WANT_A_BROKEN_VULKAN_DRIVER=1 "
                               "if you know what you're doing.", arch);
         goto fail;
      }
      break;

   case 10:
   case 12:
   case 13:
      break;

   default:
      result = panvk_errorf(instance, VK_ERROR_INCOMPATIBLE_DRIVER,
                            "%s not supported", device->model->name);
      goto fail;
   }

   result = get_drm_device_ids(device, instance, drm_device);
   if (result != VK_SUCCESS)
      goto fail;

   device->formats.all = pan_format_table(arch);
   device->formats.blendable = pan_blendable_format_table(arch);

   unsigned core_id_range;
   unsigned core_count =
      pan_query_core_count(&device->kmod.dev->props, &core_id_range);

   memset(device->name, 0, sizeof(device->name));
   sprintf(device->name, "%s MC%u", device->model->name, core_count);

   result = get_core_masks(device, instance);
   if (result != VK_SUCCESS)
      goto fail;

   result = get_device_heaps(device, instance);
   if (result != VK_SUCCESS)
      goto fail;

   result = get_device_sync_types(device, instance);
   if (result != VK_SUCCESS)
      goto fail;

   if (arch >= 10) {
      /* 取值与依据见 panvk_device_init.h */
      device->csf.tiler.chunk_size = PANVK_CSF_TILER_CHUNK_SIZE;
      device->csf.tiler.initial_chunks = PANVK_CSF_TILER_INITIAL_CHUNKS;
#ifdef PAN_WDDM
      /* 上板实验 heap_chunks3、heap_chunks4、heap_chunks5、heap_chunks8（kmod 的
       * PAN_WDDM_COHERENCY_DIAG，见 pan_wddm_kmod.h）：初始块数改为 3、4、5 或 8。
       * 开关关时取上面的缺省值 */
      const unsigned diag_chunks = pan_wddm_coherency_diag_heap_chunks(
         pan_wddm_kmod_coherency_diag(device->kmod.dev));
      if (diag_chunks != 0) {
         device->csf.tiler.initial_chunks = diag_chunks;
         mesa_logi("panvk: coherency diag heap_chunks%u: tiler heap starts with "
                   "%u chunks instead of %u",
                   diag_chunks, diag_chunks,
                   (unsigned)PANVK_CSF_TILER_INITIAL_CHUNKS);
      }
      if (pan_wddm_kmod_coherency_diag(device->kmod.dev) &
          PAN_WDDM_COHERENCY_DIAG_TILING_WAIT_ALL)
         mesa_logi("panvk: coherency diag tiling_wait_all: no effect, the end "
                   "of tiling already waits for all iteration scoreboard "
                   "slots");
      /* 片元一侧的判别实验定了修法之后，这个名字只写日志：它要等的东西（结束片元
       * 作业、释放描述符环与遮挡查询这几处延迟操作等全部迭代槽）已经是缺省做法。
       * 名字与解析保留，旧驱动包的日志仍能归因到同一项。 */
      if (pan_wddm_kmod_coherency_diag(device->kmod.dev) &
          PAN_WDDM_COHERENCY_DIAG_FRAG_END_WAIT_ALL)
         mesa_logi("panvk: coherency diag frag_end_wait_all: no effect, the "
                   "deferred operations that end the fragment job already wait "
                   "for all iteration scoreboard slots");
      if (pan_wddm_kmod_coherency_diag(device->kmod.dev) &
          PAN_WDDM_COHERENCY_DIAG_FRAG_SYNC_LOG)
         mesa_logi("panvk: coherency diag frag_sync_log: the fragment stream "
                   "records the tiling wait point, the vertex/tiler sequence "
                   "number read after the wait and the pass counts in the "
                   "line after the queue sync objects (syncobjs +0x%x)",
                   (unsigned)PANVK_FRAG_DIAG_OFFSET);
      if (pan_wddm_kmod_coherency_diag(device->kmod.dev) &
          PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP)
         mesa_logi("panvk: coherency diag frag_plist_snap: after the tiling "
                   "wait the fragment stream copies the tiler context (%u "
                   "bytes) and the first %u bytes of its bin pointer table "
                   "into a ring of %u slots after the queue sync objects "
                   "(header syncobjs +0x%x, slots from +0x%x, 0x%x bytes "
                   "each, magic 0x%08x)",
                   (unsigned)PANVK_FRAG_PLIST_SNAP_CTX_BYTES,
                   (unsigned)PANVK_FRAG_PLIST_SNAP_TABLE_BYTES,
                   (unsigned)PANVK_FRAG_PLIST_SNAP_SLOTS,
                   (unsigned)PANVK_FRAG_PLIST_SNAP_OFFSET,
                   (unsigned)PANVK_FRAG_PLIST_SNAP_SLOT0,
                   (unsigned)sizeof(struct panvk_frag_plist_snap_slot),
                   (unsigned)PANVK_FRAG_PLIST_SNAP_MAGIC);
      if (pan_wddm_kmod_coherency_diag(device->kmod.dev) &
          PAN_WDDM_COHERENCY_DIAG_FRAG_START_DELAY) {
         if (pan_wddm_kmod_coherency_diag(device->kmod.dev) &
             PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP)
            mesa_logw("panvk: coherency diag frag_start_delay is ignored: "
                      "frag_plist_snap is also set and uses the same memory");
         else
            mesa_logi("panvk: coherency diag frag_start_delay: after the "
                      "tiling wait the fragment stream does %u rounds of the "
                      "snapshot's loads and stores inside the queue sync "
                      "object allocation (header syncobjs +0x%x, magic "
                      "0x%08x), without reading the tiler context or the "
                      "bin pointer table",
                      (unsigned)PANVK_FRAG_START_DELAY_ROUNDS,
                      (unsigned)PANVK_FRAG_PLIST_SNAP_OFFSET,
                      (unsigned)PANVK_FRAG_START_DELAY_MAGIC);
      }
      if (pan_wddm_kmod_coherency_diag(device->kmod.dev) &
          PAN_WDDM_COHERENCY_DIAG_VT_SYNC_SYSTEM)
         mesa_logi("panvk: coherency diag vt_sync_system: the vertex/tiler "
                   "stream signals the fragment stream after the tiling with "
                   "a system scope sync add (the default is the CSG scope)");
#endif
      device->csf.tiler.max_chunks = PANVK_CSF_TILER_MAX_CHUNKS;
#ifdef PAN_WDDM
      /* 一次性探针 heap_max<N>（ISS-VK-CMD-GFX-T560；kmod 的 PAN_WDDM_COHERENCY_DIAG，
       * 见 pan_wddm_kmod.h）：块上限改为 N。环境变量没设时不读、不写，与没有这一项
       * 时相同；内核不另截块上限，上限 127 不超出它的内核对象预留区 */
      {
         const char *diag_env = os_get_option(PAN_WDDM_COHERENCY_DIAG_ENV);

         if (diag_env != NULL) {
            bool diag_bad = false;
            const unsigned diag_max =
               pan_wddm_coherency_diag_heap_max(diag_env, &diag_bad);

            if (diag_bad)
               mesa_logw("panvk: coherency diag: %s=\"%s\" has a heap_max "
                         "name outside heap_max%u..heap_max%u or without a "
                         "number; it is ignored",
                         PAN_WDDM_COHERENCY_DIAG_ENV, diag_env,
                         (unsigned)PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_MIN,
                         (unsigned)PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_MAX);
            if (diag_max != 0) {
               device->csf.tiler.max_chunks = diag_max;
               mesa_logi("panvk: coherency diag heap_max%u: tiler heap max "
                         "chunks %u instead of %u",
                         diag_max, diag_max,
                         (unsigned)PANVK_CSF_TILER_MAX_CHUNKS);
            }
         }
      }
#endif
   }

   if (arch != 10)
      vk_warn_non_conformant_implementation("panvk");

   struct vk_device_extension_table supported_extensions;
   panvk_arch_dispatch(arch, get_physical_device_extensions, device,
                       &supported_extensions);

   struct vk_features supported_features;
   panvk_arch_dispatch(arch, get_physical_device_features, instance,
                       device, &supported_features);

   struct vk_physical_device_dispatch_table dispatch_table;
   vk_physical_device_dispatch_table_from_entrypoints(
      &dispatch_table, &panvk_physical_device_entrypoints, true);
   vk_physical_device_dispatch_table_from_entrypoints(
      &dispatch_table, &wsi_physical_device_entrypoints, false);

   result =
      vk_physical_device_init(&device->vk, &instance->vk, &supported_extensions,
                              &supported_features, NULL, &dispatch_table);

   if (result != VK_SUCCESS)
      goto fail;

   /* 队列族表（设计判断第 1 条）：按"报不报"算一次，此后只读。视频事实在函数开头
    * 读过，支持的稀疏绑定已由 vk_physical_device_init 存进 vk.supported_features，
    * 这时的输入不再变化。编码族随编码的报告门槛（就绪位两位、开关、VEPU580 节点与
    * 0xE08）；就绪位全 0 时表里只有 GPU 一族，与起点相同。 */
   {
      uint32_t video_codecs = 0;
      uint32_t video_enc_codecs = 0;

#ifdef _WIN32
      video_codecs = panvk_video_reported_codecs(&device->video,
                                                 PANVK_VIDEO_CODECS_READY);
      video_enc_codecs = panvk_video_enc_reported_codecs(
         &device->video, PANVK_VIDEO_CODECS_ENC_READY);
#endif

      panvk_queue_family_table_build(
         &device->queue_families,
         device->vk.supported_features.sparseBinding, video_codecs,
         video_enc_codecs != 0);
   }

   /* initialize disk cache after vk_physical_device_init */
   init_shader_caches(device, instance);

   /* pipeline binary props rely on disk cache init state */
   panvk_arch_dispatch(arch, get_physical_device_properties, instance, device,
                       &device->vk.properties);

#ifdef PAN_WDDM
   /* rk3588gpu-win：loader v7 枚举物理设备要 deviceLUID。
    * AdapterLUID = 打开适配器用的 LUID，8 字节内存序原样拷进 deviceLUID（dzn
    * dzn_device.c:1076 同款拷法），deviceNodeMask 单节点恒 1。放在 per-arch
    * properties 之后：那是整块重置 *properties 的。 */
   {
      uint64_t luid = pan_wddm_kmod_dev_get_luid64(device->kmod.dev);

      if (luid) {
         STATIC_ASSERT(VK_LUID_SIZE == sizeof(luid));
         memcpy(device->vk.properties.deviceLUID, &luid, VK_LUID_SIZE);
         device->vk.properties.deviceNodeMask = 1;
         device->vk.properties.deviceLUIDValid = true;
      }
   }
#endif

   device->vk.supported_sync_types = device->sync_types;

   result = panvk_wsi_init(device);
   if (result != VK_SUCCESS)
      goto fail;

   return VK_SUCCESS;

fail:
   free_disk_cache(device);

#ifdef _WIN32
   panvk_video_facts_fini(&device->video);
#endif

#ifdef PAN_WDDM
   /* rk3588gpu-win：get_device_sync_types 之后失败（wsi_init 等）不泄漏；
    * 物理设备由 vk_zalloc 建（panvk_instance.c），没走到时是 NULL */
   panvk_wddm_sync_glue_destroy(device->wddm_sync_glue);
#endif

   if (device->vk.instance)
      vk_physical_device_finish(&device->vk);

   destroy_kmod_dev(device);

   return result;
}

uint32_t
panvk_queue_family_table_build(struct panvk_queue_family_table *table,
                               bool sparse_binding, uint32_t video_codecs,
                               bool video_encode_ready)
{
   /* 报出的次序（设计判断第 1 条）：族号按这个次序给报出的种类依次编号。视频编码
    * 族在解码族之后、BIND 之前，所以解码不报、编码报时编码族占族 1，没有空洞。 */
   static const enum panvk_queue_family order[] = {
      PANVK_QUEUE_FAMILY_GPU,
      PANVK_QUEUE_FAMILY_VIDEO_DECODE,
      PANVK_QUEUE_FAMILY_VIDEO_ENCODE,
      PANVK_QUEUE_FAMILY_BIND,
   };

   /* 族表的格子放得下全部种类（种类数加一即为 COUNT）。 */
   STATIC_ASSERT(PANVK_QUEUE_FAMILY_COUNT <= PANVK_QUEUE_FAMILY_KIND_MAX);

   table->count = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(order); i++) {
      const enum panvk_queue_family kind = order[i];
      const bool reported =
         kind == PANVK_QUEUE_FAMILY_VIDEO_ENCODE
            ? video_encode_ready
            : panvk_queue_family_reported(kind, sparse_binding, video_codecs);

      if (reported)
         table->kinds[table->count++] = (uint8_t)kind;
   }

   for (unsigned i = table->count; i < PANVK_QUEUE_FAMILY_KIND_MAX; i++)
      table->kinds[i] = (uint8_t)PANVK_QUEUE_FAMILY_COUNT;

   return table->count;
}

enum panvk_queue_family
panvk_queue_family_kind(const struct panvk_physical_device *pdev, uint32_t index)
{
   if (pdev->queue_families.count != 0) {
      if (index < pdev->queue_families.count)
         return (enum panvk_queue_family)pdev->queue_families.kinds[index];
   } else if (index < PANVK_QUEUE_FAMILY_COUNT) {
      /* 没跑 panvk_physical_device_init 的物理设备（主机单测用的离线假设备）没有
       * 族表：族号就是种类编号，与改动前相同，命令池这一类单测照旧按它给族号。
       * 生产侧的物理设备都经 panvk_physical_device_init 建出族表，GPU 那一族恒报、
       * 建出的族数至少是 1，因此生产设备走不到这一支。 */
      return (enum panvk_queue_family)index;
   }

   /* 应用给的族号超出报出的族数：同一原因只在第一次写全文，此后只计数。 */
   static uint32_t out_of_range;

   if (p_atomic_inc_return(&out_of_range) == 1) {
      mesa_logw("panvk: queue family index out of range (object=physical device "
                "0x%p, field=queueFamilyIndex, value=%u, reported=%u, "
                "result=kind %u); later indexes out of range are counted",
                (void *)pdev, index, pdev->queue_families.count,
                (unsigned)PANVK_QUEUE_FAMILY_COUNT);
   }

   return PANVK_QUEUE_FAMILY_COUNT;
}

static void
panvk_fill_global_priority(const struct panvk_physical_device *physical_device,
                           enum panvk_queue_family kind,
                           VkQueueFamilyGlobalPriorityPropertiesKHR *prio)
{
   const unsigned arch = pan_arch(physical_device->kmod.dev->props.gpu_id);
   uint32_t prio_idx = 0;

   switch (kind) {
   case PANVK_QUEUE_FAMILY_GPU: {
      enum pan_kmod_group_allow_priority_flags prio_mask =
         physical_device->kmod.dev->props.allowed_group_priorities_mask;

      /* Non-medium priority context is not hooked-up in the JM backend, even
       * though the panfrost kmod advertize it. Manually filter non-medium
       * priority for now.
       */
      if (arch < 10)
         prio_mask &= PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;

      if (prio_mask & PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW)
         prio->priorities[prio_idx++] = VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
      if (prio_mask & PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM)
         prio->priorities[prio_idx++] = VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR;
      if (prio_mask & PAN_KMOD_GROUP_ALLOW_PRIORITY_HIGH)
         prio->priorities[prio_idx++] = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR;
      if (prio_mask & PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME)
         prio->priorities[prio_idx++] = VK_QUEUE_GLOBAL_PRIORITY_REALTIME_KHR;
      break;
   }

   case PANVK_QUEUE_FAMILY_BIND:
      prio->priorities[prio_idx++] = VK_QUEUE_GLOBAL_PRIORITY_MEDIUM;
      break;

   /* 视频解码队列只报 MEDIUM：影子上下文不经应用的全局优先级，作业在内部的
    * 一条队列上串行执行。 */
   case PANVK_QUEUE_FAMILY_VIDEO_DECODE:
      prio->priorities[prio_idx++] = VK_QUEUE_GLOBAL_PRIORITY_MEDIUM;
      break;

   /* 视频编码队列与解码同一条口径：编码作业也在内部的一条队列上串行执行。 */
   case PANVK_QUEUE_FAMILY_VIDEO_ENCODE:
      prio->priorities[prio_idx++] = VK_QUEUE_GLOBAL_PRIORITY_MEDIUM;
      break;

   default:
      UNREACHABLE("Unknown queue family kind");
   }

   prio->priorityCount = prio_idx;
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetPhysicalDeviceQueueFamilyProperties2(
   VkPhysicalDevice physicalDevice, uint32_t *pQueueFamilyPropertyCount,
   VkQueueFamilyProperties2 *pQueueFamilyProperties)
{
   VK_FROM_HANDLE(panvk_physical_device, physical_device, physicalDevice);
   VK_OUTARRAY_MAKE_TYPED(VkQueueFamilyProperties2, out, pQueueFamilyProperties,
                          pQueueFamilyPropertyCount);
   unsigned arch = pan_arch(physical_device->kmod.dev->props.gpu_id);

   /* 视频解码族：已报出的格式不为 0 时才报（就绪位全 0 或 RK_VK_VIDEO=0 时与
    * 没有视频代码的设备相同）。编解码操作位按已报出的格式取。编码族随编码的格式
    * 门槛（就绪位两位、开关、VEPU580 节点与 0xE08），两位都不置时不报（设计判断
    * 第 12 条）。 */
   uint32_t video_codecs = 0;
   uint32_t video_enc_codecs = 0;
   VkVideoCodecOperationFlagsKHR video_ops = 0;
   VkVideoCodecOperationFlagsKHR video_enc_ops = 0;
#ifdef _WIN32
   video_codecs = panvk_video_reported_codecs(&physical_device->video,
                                             PANVK_VIDEO_CODECS_READY);
   video_ops = panvk_video_codec_operations(video_codecs);
   video_enc_codecs = panvk_video_enc_reported_codecs(
      &physical_device->video, PANVK_VIDEO_CODECS_ENC_READY);
   video_enc_ops = panvk_video_codec_operations(video_enc_codecs);
#endif

   /* 族表：跑过 panvk_physical_device_init 的设备读它算好的那一张；离线假设备不跑
    * init，表为空，按同一函数现算（结果与 init 时算出的相同）。 */
   struct panvk_queue_family_table local;
   const struct panvk_queue_family_table *fams =
      &physical_device->queue_families;

   if (fams->count == 0) {
      panvk_queue_family_table_build(
         &local, physical_device->vk.supported_features.sparseBinding,
         video_codecs, video_enc_codecs != 0);
      fams = &local;
   }

   /* 属性按种类给出，再按族表逐个族号报出：族号与种类不再相等，取属性先取种类。 */
   const VkQueueFamilyProperties qfamily_props[PANVK_QUEUE_FAMILY_COUNT] = {
      [PANVK_QUEUE_FAMILY_GPU] = {
         .queueFlags =
            VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT,
         /* poly heap 是设备级资源，清零和分配只等待本队列；只报一条队列，
            避免两条队列并发覆盖同一块 heap。 */
         .queueCount = 1,
         .timestampValidBits =
            arch >= 10 &&
                  physical_device->kmod.dev->props.gpu_can_query_timestamp
               ? 64
               : 0,
         .minImageTransferGranularity = {1, 1, 1},
      },
      [PANVK_QUEUE_FAMILY_BIND] = {
         .queueFlags = VK_QUEUE_SPARSE_BINDING_BIT,
         .queueCount = 1,
      },
      /* 视频解码队列一条，不带 TRANSFER：码流由内部 GPU 队列拷进公共层的作业槽，
       * 应用不在这一条队列上拷贝图像。时间戳与查询结果状态都不经它。 */
      [PANVK_QUEUE_FAMILY_VIDEO_DECODE] = {
         .queueFlags = VK_QUEUE_VIDEO_DECODE_BIT_KHR,
         .queueCount = 1,
         .timestampValidBits = 0,
         .minImageTransferGranularity = {1, 1, 1},
      },
      /* 视频编码队列一条，同解码不带 TRANSFER：码流由内部 GPU 队列从公共层的作业
       * 槽拷出。编码就绪位有置位时报出编码族，都为 0 时不报；两种格式各自报不报
       * 再按能力门槛判。 */
      [PANVK_QUEUE_FAMILY_VIDEO_ENCODE] = {
         .queueFlags = VK_QUEUE_VIDEO_ENCODE_BIT_KHR,
         .queueCount = 1,
         .timestampValidBits = 0,
         .minImageTransferGranularity = {1, 1, 1},
      },
   };

   for (uint32_t family = 0; family < fams->count; family++) {
      const enum panvk_queue_family kind =
         (enum panvk_queue_family)fams->kinds[family];

      vk_outarray_append_typed(VkQueueFamilyProperties2, &out, p) {
         p->queueFamilyProperties = qfamily_props[kind];

         VkQueueFamilyGlobalPriorityPropertiesKHR *prio =
            vk_find_struct(p->pNext, QUEUE_FAMILY_GLOBAL_PRIORITY_PROPERTIES_KHR);
         if (prio)
            panvk_fill_global_priority(physical_device, kind, prio);

         VkQueueFamilyVideoPropertiesKHR *video =
            vk_find_struct(p->pNext, QUEUE_FAMILY_VIDEO_PROPERTIES_KHR);
         if (video) {
            /* 编解码操作位按族的种类给：解码族回已报出的解码操作，编码族回已报出的
             * 编码操作，其余族没有视频操作。 */
            video->videoCodecOperations =
               kind == PANVK_QUEUE_FAMILY_VIDEO_DECODE
                  ? video_ops
                  : (kind == PANVK_QUEUE_FAMILY_VIDEO_ENCODE ? video_enc_ops : 0);
         }

         VkQueueFamilyQueryResultStatusPropertiesKHR *query_status =
            vk_find_struct(p->pNext,
                           QUEUE_FAMILY_QUERY_RESULT_STATUS_PROPERTIES_KHR);
         if (query_status)
            query_status->queryResultStatusSupport =
               kind == PANVK_QUEUE_FAMILY_VIDEO_DECODE ||
                     kind == PANVK_QUEUE_FAMILY_VIDEO_ENCODE
                  ? VK_TRUE
                  : VK_FALSE;
      }
   }
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceCooperativeMatrixPropertiesKHR(
   VkPhysicalDevice physicalDevice, uint32_t *pPropertyCount,
   VkCooperativeMatrixPropertiesKHR *pProperties)
{
   VK_FROM_HANDLE(panvk_physical_device, physical_device, physicalDevice);
   VK_OUTARRAY_MAKE_TYPED(VkCooperativeMatrixPropertiesKHR, out, pProperties,
                          pPropertyCount);
   unsigned arch = pan_arch(physical_device->kmod.dev->props.gpu_id);
   const char *env = os_get_option("RK_VK_CMAT");

   /* v10 起才可能报，v10 缺省不报（只有 RK_VK_CMAT=1 才报）：v10 没有 MMUL，
    * 乘加由子组洗牌加标量乘加模拟，比 ncnn 与 llama.cpp 自己的内核慢一个量级，
    * 报出会把它们换到更慢的路上；v11 及以后有 MMUL，缺省报出。判定见
    * panvk_cmat_enabled_for_arch（panvk_cmat_switch.h）。开关关着时交回 0 组，
    * 扩展与特性也不报。 */
   if (!panvk_cmat_enabled_for_arch(arch, env))
      return VK_SUCCESS;

   /* 六组属性照上游 PanVK：f32 的 4×4×4 与 16×16×16，f16 到 f32 的 4×8×8 与
    * 16×32×32，s8 到 s32 与 u8 到 u32 的 4×16×16。范围都是子组
    * （VK_SCOPE_SUBGROUP_KHR），饱和累加都为假。 */
   vk_outarray_append_typed(VkCooperativeMatrixPropertiesKHR, &out, p) {
      *p = (VkCooperativeMatrixPropertiesKHR){
         .sType = VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR,
         .MSize = 4,
         .NSize = 4,
         .KSize = 4,
         .AType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .BType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .CType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .ResultType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .saturatingAccumulation = false,
         .scope = VK_SCOPE_SUBGROUP_KHR,
      };
   }

   vk_outarray_append_typed(VkCooperativeMatrixPropertiesKHR, &out, p) {
      *p = (VkCooperativeMatrixPropertiesKHR){
         .sType = VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR,
         .MSize = 16,
         .NSize = 16,
         .KSize = 16,
         .AType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .BType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .CType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .ResultType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .saturatingAccumulation = false,
         .scope = VK_SCOPE_SUBGROUP_KHR,
      };
   }

   vk_outarray_append_typed(VkCooperativeMatrixPropertiesKHR, &out, p) {
      *p = (VkCooperativeMatrixPropertiesKHR){
         .sType = VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR,
         .MSize = 4,
         .NSize = 8,
         .KSize = 8,
         .AType = VK_COMPONENT_TYPE_FLOAT16_KHR,
         .BType = VK_COMPONENT_TYPE_FLOAT16_KHR,
         .CType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .ResultType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .saturatingAccumulation = false,
         .scope = VK_SCOPE_SUBGROUP_KHR,
      };
   }

   vk_outarray_append_typed(VkCooperativeMatrixPropertiesKHR, &out, p) {
      *p = (VkCooperativeMatrixPropertiesKHR){
         .sType = VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR,
         .MSize = 16,
         .NSize = 32,
         .KSize = 32,
         .AType = VK_COMPONENT_TYPE_FLOAT16_KHR,
         .BType = VK_COMPONENT_TYPE_FLOAT16_KHR,
         .CType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .ResultType = VK_COMPONENT_TYPE_FLOAT32_KHR,
         .saturatingAccumulation = false,
         .scope = VK_SCOPE_SUBGROUP_KHR,
      };
   }

   vk_outarray_append_typed(VkCooperativeMatrixPropertiesKHR, &out, p) {
      *p = (VkCooperativeMatrixPropertiesKHR){
         .sType = VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR,
         .MSize = 4,
         .NSize = 16,
         .KSize = 16,
         .AType = VK_COMPONENT_TYPE_SINT8_KHR,
         .BType = VK_COMPONENT_TYPE_SINT8_KHR,
         .CType = VK_COMPONENT_TYPE_SINT32_KHR,
         .ResultType = VK_COMPONENT_TYPE_SINT32_KHR,
         .saturatingAccumulation = false,
         .scope = VK_SCOPE_SUBGROUP_KHR,
      };
   }

   vk_outarray_append_typed(VkCooperativeMatrixPropertiesKHR, &out, p) {
      *p = (VkCooperativeMatrixPropertiesKHR){
         .sType = VK_STRUCTURE_TYPE_COOPERATIVE_MATRIX_PROPERTIES_KHR,
         .MSize = 4,
         .NSize = 16,
         .KSize = 16,
         .AType = VK_COMPONENT_TYPE_UINT8_KHR,
         .BType = VK_COMPONENT_TYPE_UINT8_KHR,
         .CType = VK_COMPONENT_TYPE_UINT32_KHR,
         .ResultType = VK_COMPONENT_TYPE_UINT32_KHR,
         .saturatingAccumulation = false,
         .scope = VK_SCOPE_SUBGROUP_KHR,
      };
   }

   return vk_outarray_status(&out);
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetPhysicalDeviceMemoryProperties2(
   VkPhysicalDevice physicalDevice,
   VkPhysicalDeviceMemoryProperties2 *pMemoryProperties)
{
   VK_FROM_HANDLE(panvk_physical_device, physical_device, physicalDevice);

   pMemoryProperties->memoryProperties.memoryHeapCount =
      physical_device->memory.heap_count;
   for (uint32_t i = 0; i < physical_device->memory.heap_count; i++) {
      pMemoryProperties->memoryProperties.memoryHeaps[i] =
          physical_device->memory.heaps[i];
   }

   pMemoryProperties->memoryProperties.memoryTypeCount =
      physical_device->memory.type_count;
   for (uint32_t i = 0; i < physical_device->memory.type_count; i++) {
      pMemoryProperties->memoryProperties.memoryTypes[i] =
          physical_device->memory.types[i];
   }
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_CreateDevice(VkPhysicalDevice physicalDevice,
                   const VkDeviceCreateInfo *pCreateInfo,
                   const VkAllocationCallbacks *pAllocator, VkDevice *pDevice)
{
   VK_FROM_HANDLE(panvk_physical_device, physical_device, physicalDevice);
   unsigned arch = pan_arch(physical_device->kmod.dev->props.gpu_id);
   VkResult result = VK_ERROR_INITIALIZATION_FAILED;

#ifdef _WIN32
   /* rk3588gpu-win：开发板返工（zink wgltri 在 wglCreateContext 里 abort）：
    * 启用 VK_KHR/EXT_calibrated_timestamps 时 vk_device_init 要在
    * CLOCK_MONOTONIC(_RAW) 里挑主机校准域（src/vulkan/runtime/vk_device.c:243），
    * _WIN32 下 vk_device_get_timestamp 对任何主机域都回 FEATURE_NOT_PRESENT
    * （:807 #ifndef _WIN32），calibrate_time_domain 留在 DEVICE → :259 assert。
    * runtime 不改：这两个扩展名不交给 vk_device_init，建成后再把
    * enabled_extensions 标志补回（vkGetDeviceProcAddr 按调用时的标志放行入口）；
    * 时间域与取时间戳由 panvk_wddm_sync_glue.c 的两个 Win32 入口接管
    * （DEVICE + QUERY_PERFORMANCE_COUNTER）。物理设备不支持时名字照传，
    * 让 vk_device_init 按原口径回 EXTENSION_NOT_PRESENT。 */
   const struct vk_device_extension_table *supported =
      &physical_device->vk.supported_extensions;
   bool enable_khr_cts = false, enable_ext_cts = false;
   uint32_t ext_count = 0;
   STACK_ARRAY(const char *, ext_names, pCreateInfo->enabledExtensionCount);
   if (!ext_names)
      return panvk_error(physical_device, VK_ERROR_OUT_OF_HOST_MEMORY);

   for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; i++) {
      const char *name = pCreateInfo->ppEnabledExtensionNames[i];

      if (supported->KHR_calibrated_timestamps &&
          !strcmp(name, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME))
         enable_khr_cts = true;
      else if (supported->EXT_calibrated_timestamps &&
               !strcmp(name, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME))
         enable_ext_cts = true;
      else
         ext_names[ext_count++] = name;
   }

   VkDeviceCreateInfo create_info = *pCreateInfo;
   create_info.enabledExtensionCount = ext_count;
   create_info.ppEnabledExtensionNames = ext_names;
   pCreateInfo = &create_info;
#endif

   panvk_arch_dispatch_ret(arch, create_device, result, physical_device,
                           pCreateInfo, pAllocator, pDevice);

#ifdef _WIN32
   STACK_ARRAY_FINISH(ext_names);

   if (result == VK_SUCCESS) {
      VK_FROM_HANDLE(panvk_device, device, *pDevice);

      device->vk.enabled_extensions.KHR_calibrated_timestamps = enable_khr_cts;
      device->vk.enabled_extensions.EXT_calibrated_timestamps = enable_ext_cts;
   }
#endif

   return result;
}

VKAPI_ATTR void VKAPI_CALL
panvk_DestroyDevice(VkDevice _device, const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   struct panvk_physical_device *physical_device =
      to_panvk_physical_device(device->vk.physical);
   unsigned arch = pan_arch(physical_device->kmod.dev->props.gpu_id);

   panvk_arch_dispatch(arch, destroy_device, device, pAllocator);
}

static bool
unsupported_yuv_format(enum pipe_format pfmt)
{
   switch (pfmt) {
   /* 3-plane YUV 444 and 16-bit 3-plane YUV are not supported natively by
    * the HW.
    */
   case PIPE_FORMAT_Y8_U8_V8_444_UNORM:
   case PIPE_FORMAT_Y16_U16_V16_420_UNORM:
   case PIPE_FORMAT_Y16_U16_V16_422_UNORM:
   case PIPE_FORMAT_Y16_U16_V16_444_UNORM:
      return true;
   default:
      return false;
   }
}

static bool
format_is_supported(struct panvk_physical_device *physical_device,
                    const struct pan_format fmt, enum pipe_format pfmt)
{
   if (pfmt == PIPE_FORMAT_NONE)
      return false;

   if (unsupported_yuv_format(pfmt))
      return false;

   /* If the format ID is zero, it's not supported. */
   if (!fmt.hw)
      return false;

   /* Compressed formats (ID < 32) are optional. We need to check against
    * the supported formats reported by the GPU. */
   if (util_format_is_compressed(pfmt)) {
      uint32_t supported_compr_fmts =
         pan_query_compressed_formats(&physical_device->kmod.dev->props);

      if (!(BITFIELD_BIT(fmt.texfeat_bit) & supported_compr_fmts))
         return false;
   }

   return true;
}

static VkFormatFeatureFlags2
get_image_plane_format_features(struct panvk_physical_device *physical_device,
                                VkFormat format)
{
   VkFormatFeatureFlags2 features = 0;
   enum pipe_format pfmt = vk_format_to_pipe_format(format);
   const struct pan_format fmt = physical_device->formats.all[pfmt];
   unsigned arch = pan_arch(physical_device->kmod.dev->props.gpu_id);

   if (!format_is_supported(physical_device, fmt, pfmt))
      return 0;

   if (fmt.bind & PAN_BIND_SAMPLER_VIEW) {
      features |= VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |
                  VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT |
                  VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;

      if (arch >= 10)
         features |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_MINMAX_BIT;

      /* Integer formats only support nearest filtering */
      if (!util_format_is_scaled(pfmt) && !util_format_is_pure_integer(pfmt))
         features |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

      features |= VK_FORMAT_FEATURE_2_BLIT_SRC_BIT;

      if (vk_format_has_depth(format))
         features |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT;
   }

   if (fmt.bind & PAN_BIND_RENDER_TARGET) {
      features |= VK_FORMAT_FEATURE_2_BLIT_DST_BIT;
      features |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;
      features |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT;
   }

   const bool is_r64 = util_format_is_int64(util_format_description(pfmt));

   if (fmt.bind & PAN_BIND_STORAGE_IMAGE) {
      features |= VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT;

      /* R64 没有原生格式，不支持无格式读写。 */
      if (!is_r64)
         features |= VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT |
                     VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;

      if (pfmt == PIPE_FORMAT_R32_UINT || pfmt == PIPE_FORMAT_R32_SINT ||
          is_r64)
         features |= VK_FORMAT_FEATURE_2_STORAGE_IMAGE_ATOMIC_BIT;
   }

   /* R64 没有采样位；给传输位以便应用经传输回读。 */
   if (is_r64 && (fmt.bind & PAN_BIND_STORAGE_IMAGE))
      features |= VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT |
                  VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT;

   if (fmt.bind & PAN_BIND_DEPTH_STENCIL)
      features |= VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT;

   if (features != 0)
      features |= VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT;

   return features;
}

static VkFormatFeatureFlags2
get_image_format_features(struct panvk_physical_device *physical_device,
                          VkFormat format)
{
   const struct vk_format_ycbcr_info *ycbcr_info =
         vk_format_get_ycbcr_info(format);

   if (ycbcr_info == NULL)
      return get_image_plane_format_features(physical_device, format);

   if (unsupported_yuv_format(vk_format_to_pipe_format(format)))
      return 0;

   /* For multi-plane, we get the feature flags of each plane separately,
    * then take their intersection as the overall format feature flags
    */
   VkFormatFeatureFlags2 features = ~0ull;
   bool cosited_chroma = false;
   for (uint8_t plane = 0; plane < ycbcr_info->n_planes; plane++) {
      const struct vk_format_ycbcr_plane *plane_info =
         &ycbcr_info->planes[plane];
      features &=
         get_image_plane_format_features(physical_device, plane_info->format);
      if (plane_info->denominator_scales[0] > 1 ||
          plane_info->denominator_scales[1] > 1)
         cosited_chroma = true;
   }
   if (features == 0)
      return 0;

   /* Uh... We really should be able to sample from YCbCr */
   assert(features & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT);
   assert(features & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT);

   /* Siting is handled in the YCbCr lowering pass. */
   features |= VK_FORMAT_FEATURE_2_MIDPOINT_CHROMA_SAMPLES_BIT;
   if (cosited_chroma)
      features |= VK_FORMAT_FEATURE_2_COSITED_CHROMA_SAMPLES_BIT;

   /* These aren't allowed for YCbCr formats */
   features &= ~(VK_FORMAT_FEATURE_2_BLIT_SRC_BIT |
                 VK_FORMAT_FEATURE_2_BLIT_DST_BIT |
                 VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT |
                 VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BLEND_BIT |
                 VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT |
                 VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT |
                 VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT);

   /* This is supported on all YCbCr formats */
   features |=
      VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_YCBCR_CONVERSION_LINEAR_FILTER_BIT;

   if (ycbcr_info->n_planes > 1) {
      /* SEPARATE_RECONSTRUCTION_FILTER_BIT 表示亮度与色度各用一套滤波器，对
       * 多平面格式有意义。 */
      features |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_YCBCR_CONVERSION_SEPARATE_RECONSTRUCTION_FILTER_BIT;

      /* DISJOINT_BIT 表示每个平面可以各自绑定一块内存。视频解码图像的两个平面
       * 必须排在同一分配里、按固定偏移，应用不能带 VK_IMAGE_CREATE_DISJOINT_BIT
       * 建这种图像，因此 10 位两平面视频格式不报这一位；其余多平面格式照旧。 */
      if (format != VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16)
         features |= VK_FORMAT_FEATURE_2_DISJOINT_BIT;
   }

   return features;
}

/* Note: update nir_shader_compiler_options.max_samples when changing this. */
VkSampleCountFlags
panvk_get_sample_counts(unsigned arch, unsigned max_tib_size,
                        unsigned max_cbuf_atts, unsigned format_size)
{
   VkSampleCountFlags sample_counts =
      VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;

   unsigned max_msaa =
      pan_get_max_msaa(arch, max_tib_size, max_cbuf_atts, format_size);

   assert(max_msaa >= 4);

   if (arch >= 12)
      sample_counts |= VK_SAMPLE_COUNT_2_BIT;

   if (max_msaa >= 8)
      sample_counts |= VK_SAMPLE_COUNT_8_BIT;

   if (max_msaa >= 16)
      sample_counts |= VK_SAMPLE_COUNT_16_BIT;

   return sample_counts;
}

/* 设备对一个非压缩格式报的采样数集合。查询图像格式属性与创建图像共用这一份：
 * 创建时按它把设备不报的采样数取到设备报的采样数（panvk_sample_count.h）。 */
VkSampleCountFlags
panvk_image_format_sample_counts(
   const struct panvk_physical_device *physical_device, VkFormat format)
{
   unsigned arch = pan_arch(physical_device->kmod.dev->props.gpu_id);
   unsigned max_tib_size = pan_query_tib_size(physical_device->model);
   unsigned max_cbuf_atts = pan_get_max_cbufs(arch, max_tib_size);

   assert(!vk_format_is_compressed(format));

   enum pipe_format pfmt = vk_format_to_pipe_format(format);
   unsigned format_size =
      pan_format_tib_size(pfmt, physical_device->formats.blendable[pfmt].internal);

   return panvk_get_sample_counts(arch, max_tib_size, max_cbuf_atts,
                                  format_size);
}

static VkFormatFeatureFlags2
get_buffer_format_features(struct panvk_physical_device *physical_device,
                           VkFormat format)
{
   VkFormatFeatureFlags2 features = 0;
   enum pipe_format pfmt = vk_format_to_pipe_format(format);
   const struct pan_format fmt = physical_device->formats.all[pfmt];

   if (format_is_supported(physical_device, fmt, pfmt)) {
      /* Reject sRGB formats (see
       * https://github.com/KhronosGroup/Vulkan-Docs/issues/2214).
       */
      if ((fmt.bind & PAN_BIND_VERTEX_BUFFER) && !util_format_is_srgb(pfmt))
         features |= VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT;

      if (fmt.bind & PAN_BIND_TEXEL_BUFFER)
         features |= VK_FORMAT_FEATURE_2_UNIFORM_TEXEL_BUFFER_BIT |
                     VK_FORMAT_FEATURE_2_STORAGE_TEXEL_BUFFER_BIT |
                     VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT |
                     VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT;

      if (pfmt == PIPE_FORMAT_R32_UINT || pfmt == PIPE_FORMAT_R32_SINT)
         features |= VK_FORMAT_FEATURE_2_STORAGE_TEXEL_BUFFER_ATOMIC_BIT;
   }

   /* 加速结构三角形顶点由公共 BVH 叶子构建（leaf.comp）与更新着色器（update.comp）
    * 共用的 load_vertices() 按字节地址读入，不依赖硬件缓冲格式表；物理设备报出
    * VK_KHR_acceleration_structure 时按公共运行时的同一张表报出这一位（参考
    * radv_formats.c 第 473 行）。 */
   if (physical_device->vk.supported_extensions.KHR_acceleration_structure &&
       vk_acceleration_struct_vtx_format_supported(format))
      features |=
         VK_FORMAT_FEATURE_2_ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR;

   return features;
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetPhysicalDeviceFormatProperties2(VkPhysicalDevice physicalDevice,
                                         VkFormat format,
                                         VkFormatProperties2 *pFormatProperties)
{
   VK_FROM_HANDLE(panvk_physical_device, physical_device, physicalDevice);
   const unsigned arch = pan_arch(physical_device->kmod.dev->props.gpu_id);

   VkFormatFeatureFlags2 tex =
      get_image_format_features(physical_device, format);
   VkFormatFeatureFlags2 buffer =
      get_buffer_format_features(physical_device, format);
   /* 视频图像格式查询报出的格式要在这里带上对应的视频特性位（判定与依据见
    * panvk_video_physical.c 的 panvk_video_format_features）。视频图像按线性与最优
    * 两种 tiling 都排同一份布局，两种 tiling 都报；DRM 修饰符一栏不带：显式修饰符
    * 建视频图像会被拒绝。视频代码只在 Windows 档编。 */
   VkFormatFeatureFlags2 video = 0;
#ifdef _WIN32
   video = panvk_video_format_features(
      &physical_device->video,
      PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODECS_ENC_READY, format);
#endif

   pFormatProperties->formatProperties = (VkFormatProperties){
      .linearTilingFeatures = tex | video,
      .optimalTilingFeatures = tex | video,
      .bufferFeatures = buffer,
   };

   VkFormatProperties3 *formatProperties3 =
      vk_find_struct(pFormatProperties->pNext, FORMAT_PROPERTIES_3);
   if (formatProperties3) {
      formatProperties3->linearTilingFeatures = tex | video;
      formatProperties3->optimalTilingFeatures = tex | video;
      formatProperties3->bufferFeatures = buffer;
   }

   VkDrmFormatModifierPropertiesListEXT *list = vk_find_struct(
      pFormatProperties->pNext, DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT);
   if (list) {
      VK_OUTARRAY_MAKE_TYPED(VkDrmFormatModifierPropertiesEXT, out,
                             list->pDrmFormatModifierProperties,
                             &list->drmFormatModifierCount);
      if (tex &&
          PANVK_DEBUG(WSI_AFBC))
      {
         PAN_SUPPORTED_MODIFIERS(supported);
         for (int mi = 0; mi < ARRAY_SIZE(supported); mi++) {
            /* 64 KiB 交错布局没有实现 WSI 与显式修饰符的导出，不对外报 */
            if (supported[mi] == DRM_FORMAT_MOD_ARM_INTERLEAVED_64K)
               continue;

            if (drm_is_afbc(supported[mi]) &&
                pan_afbc_supports_format(arch, vk_format_to_pipe_format(format)))
            {
               vk_outarray_append_typed(VkDrmFormatModifierPropertiesEXT, &out, mod_props)
               {
                  mod_props->drmFormatModifier = supported[mi];
                  mod_props->drmFormatModifierPlaneCount = 1;
                  mod_props->drmFormatModifierTilingFeatures =
                     (VkFormatFeatureFlags)tex;
               }
            }
         }
      }

      if (tex) {
         vk_outarray_append_typed(VkDrmFormatModifierPropertiesEXT, &out,
                                  mod_props)
         {
            mod_props->drmFormatModifier = DRM_FORMAT_MOD_LINEAR;
            mod_props->drmFormatModifierPlaneCount = 1;
            mod_props->drmFormatModifierTilingFeatures =
               (VkFormatFeatureFlags)tex;
         }
      }
   }

   VkSubpassResolvePerformanceQueryEXT *subpass_resolve_perf = vk_find_struct(
      pFormatProperties->pNext, SUBPASS_RESOLVE_PERFORMANCE_QUERY_EXT);
   if (subpass_resolve_perf) {
      /* We always resolve in a separate command instead of in HW atm. */
      subpass_resolve_perf->optimal = VK_FALSE;
   }
}

/* sparse_residency_layout_refusal 的结果：0 与 pan_interleaved_64k_refusal 的各值
 * 相同（0 为支持），另加一项别名到 YUV 平面。作日志计数的下标，同一原因只写第一次。 */
#define SPARSE_RESIDENCY_REFUSE_ALIAS_YUV PAN_INTERLEAVED_64K_REFUSE_COUNT
#define SPARSE_RESIDENCY_REFUSE_COUNT (PAN_INTERLEAVED_64K_REFUSE_COUNT + 1)

/* 稀疏驻留图像只用 64 KiB 交错布局（panvk_image_mod_rules.h）。格式查询按建图选
 * 修饰符的同一组条件判 64K 收不收，查询回答支持的组合建图一定选得出 64K：
 *   1. ALIAS_BIT 且格式能别名到 YUV 平面（vk_image_can_be_aliased_to_yuv_plane）：
 *      修饰符规则对这种图像拒绝 64K；
 *   2. pan lib 的 pan_interleaved_64k_check（64K 处理表项的 test_props 调同一个
 *      函数）：YUV、块字节数不是 1/2/4/8/16、多重采样、主机拷贝。用途带
 *      standard_sparse_mapping_granularity，与 panvk_image.c 的 get_iusage 对稀疏驻留
 *      图像置的相同；WSI 图像不是稀疏图像，wsi 取假；PanVK 不用 CRC，crc 取假。
 * samples 由调用方给：图像格式查询不带采样数，按单采样判；稀疏格式查询按它的
 * samples 判。块压缩格式带传输用途时建图补的 BLOCK_TEXEL_VIEW_COMPATIBLE 不限制
 * 64K：64K 的块宽高只按块字节数取，压缩格式与同字节数的 UINT 视图寻址相同。
 * 支持时回 0；不支持时回原因的编号，*out_reason 是原因（英文静态字符串）。 */
static unsigned
sparse_residency_layout_refusal(VkFormat format, VkImageCreateFlags flags,
                                VkImageUsageFlags all_usage,
                                VkSampleCountFlagBits samples,
                                const char **out_reason)
{
   const struct vk_image alias_probe = {
      .create_flags = flags,
      .format = format,
   };

   *out_reason = NULL;
   if (vk_image_can_be_aliased_to_yuv_plane(&alias_probe)) {
      *out_reason = "ALIAS with a format aliasable to a YUV plane does not "
                    "allow the 64 KiB interleaved layout";
      return SPARSE_RESIDENCY_REFUSE_ALIAS_YUV;
   }

   const struct pan_image_props iprops = {
      .format = vk_format_to_pipe_format(format),
      .nr_samples = samples,
   };
   const struct pan_image_usage iusage = {
      .standard_sparse_mapping_granularity = true,
      .host_copy = (all_usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT) != 0,
   };
   const enum pan_interleaved_64k_refusal r =
      pan_interleaved_64k_check(&iprops, &iusage);

   *out_reason = pan_interleaved_64k_refusal_reason(r);
   return r;
}

/* 稀疏驻留不报时写一行原因：对象是本次查询，字段是格式、标志、用途与采样数。 */
static void
sparse_residency_log_refusal(const char *query, VkFormat format,
                             VkImageCreateFlags flags,
                             VkImageUsageFlags all_usage,
                             VkSampleCountFlagBits samples, unsigned refusal,
                             const char *reason)
{
   static uint32_t refused[SPARSE_RESIDENCY_REFUSE_COUNT];

   if (refusal < SPARSE_RESIDENCY_REFUSE_COUNT &&
       p_atomic_inc_return(&refused[refusal]) == 1)
      mesa_logw("panvk: sparse residency not reported (object=%s "
                "format=%u flags=0x%x usage=0x%x samples=%u): %s",
                query, format, flags, all_usage, (unsigned)samples,
                reason ? reason : "unknown");
}

static VkResult
get_image_format_properties(struct panvk_physical_device *physical_device,
                            const VkPhysicalDeviceImageFormatInfo2 *info,
                            VkImageFormatProperties *pImageFormatProperties,
                            VkFormatFeatureFlags2 *p_feature_flags)
{
   VkFormatFeatureFlags2 format_feature_flags;
   VkExtent3D maxExtent;
   uint32_t maxMipLevels;
   uint32_t maxArraySize;
   VkSampleCountFlags sampleCounts = VK_SAMPLE_COUNT_1_BIT;
   enum pipe_format format = vk_format_to_pipe_format(info->format);

   const VkImageStencilUsageCreateInfo *stencil_usage_info =
      vk_find_struct_const(info->pNext, IMAGE_STENCIL_USAGE_CREATE_INFO);
   VkImageUsageFlags stencil_usage =
      stencil_usage_info ? stencil_usage_info->stencilUsage : info->usage;
   VkImageUsageFlags all_usage = info->usage | stencil_usage;
   const struct vk_format_ycbcr_info *ycbcr_info =
      vk_format_get_ycbcr_info(info->format);

   if (info->flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) {
      if (!physical_device->vk.supported_features.sparseBinding)
         goto unsupported;

      /*
       * Sparse only manipulates device mappings and we implement host copies on
       * host. Purely hypotetically, we could implement host copies for sparse
       * images in one of, but not limited to, the following ways:
       *
       *    * submitting a device copy and immediately waiting on it
       *
       *    * mirror sparse binds' modifications to device mappings on host
       *
       *    * share a single address space and thus mappings between host and device
       *
       * but realistically speaking, the set of people, apps and tests in the
       * CTS that expect a driver to implement host copies on sparse images is
       * exactly empty, so let's just not bother.
       */
      if (info->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT)
         goto unsupported;
   }

   if (info->flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT) {
      if (!((info->type == VK_IMAGE_TYPE_2D &&
             physical_device->vk.supported_features.sparseResidencyImage2D) ||
            (info->type == VK_IMAGE_TYPE_3D &&
             physical_device->vk.supported_features.sparseResidencyImage3D)))
         goto unsupported;

      /* Only single aspect (thus single plane) stuff is supported for now */
      if (util_bitcount(vk_format_aspects(info->format)) != 1)
         goto unsupported;

      if (info->tiling != VK_IMAGE_TILING_OPTIMAL)
         goto unsupported;

      /* 图像格式查询不带采样数：按单采样判，多重采样由稀疏格式查询判 */
      const char *sparse_layout_reason;
      const unsigned sparse_layout_refusal = sparse_residency_layout_refusal(
         info->format, info->flags, all_usage, VK_SAMPLE_COUNT_1_BIT,
         &sparse_layout_reason);
      if (sparse_layout_refusal != 0) {
         sparse_residency_log_refusal("image format query", info->format,
                                      info->flags, all_usage,
                                      VK_SAMPLE_COUNT_1_BIT,
                                      sparse_layout_refusal,
                                      sparse_layout_reason);
         goto unsupported;
      }

      struct panvk_sparse_block_desc sblock_desc = panvk_get_sparse_block_desc(info->type, info->format);
      if (!panvk_sparse_block_is_valid(sblock_desc))
         goto unsupported;

      VkImageUsageFlags allowed_usages =
         VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
         VK_IMAGE_USAGE_TRANSFER_DST_BIT |
         VK_IMAGE_USAGE_SAMPLED_BIT |
         VK_IMAGE_USAGE_STORAGE_BIT |
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
         VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
         VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
      if (all_usage & ~allowed_usages)
         goto unsupported;
   }

   switch (info->tiling) {
   case VK_IMAGE_TILING_LINEAR:
   case VK_IMAGE_TILING_OPTIMAL:
      break;
   case VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT: {
      const VkPhysicalDeviceImageDrmFormatModifierInfoEXT *mod_info =
         vk_find_struct_const(
            info->pNext, PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT);

      /* TODO: switch to using a more generic function for checking mod support here
       * when adding new modifiers, so that this case doesn't become too big. */
      const bool can_use_afbc = 
         PANVK_DEBUG(WSI_AFBC) &&
         panvk_image_can_use_afbc(physical_device, info->format, info->usage,
                                  info->type, info->tiling, 0);
      const bool supported = (drm_is_afbc(mod_info->drmFormatModifier) && can_use_afbc) ||
         mod_info->drmFormatModifier == DRM_FORMAT_MOD_LINEAR;
      if (!supported)
         goto unsupported;

      /* The only difference between optimal and linear is currently whether
       * depth/stencil attachments are allowed on depth/stencil formats.
       * There's no reason to allow importing depth/stencil textures, so just
       * disallow it and then this annoying edge case goes away.
       */
      if (util_format_is_depth_or_stencil(format))
         goto unsupported;
      break;
   }
   default:
      /* VK_KHR_maintenance5: Physical-device-level functions can now be called
       * with any value in the valid range for a type beyond the defined
       * enumerants [...] */
      goto unsupported;
   }

   /* For the purposes of these checks, we don't care about all the extra
    * YCbCr features and we just want the intersection of features available
    * to all planes of the given format.
    */
   if (ycbcr_info == NULL) {
      format_feature_flags =
         get_image_format_features(physical_device, info->format);
   } else {
      format_feature_flags = ~0u;
      assert(ycbcr_info->n_planes > 0);
      for (uint8_t plane = 0; plane < ycbcr_info->n_planes; plane++) {
         const VkFormat plane_format = ycbcr_info->planes[plane].format;
         format_feature_flags &=
            get_image_format_features(physical_device, plane_format);
      }
   }

   if (format_feature_flags == 0)
      goto unsupported;

   if (ycbcr_info && info->type != VK_IMAGE_TYPE_2D)
      goto unsupported;

   switch (info->type) {
   case VK_IMAGE_TYPE_1D:
      maxExtent.width = 1 << 16;
      maxExtent.height = 1;
      maxExtent.depth = 1;
      maxMipLevels = 17; /* log2(maxWidth) + 1 */
      maxArraySize = 1 << 16;
      break;
   case VK_IMAGE_TYPE_2D:
      maxExtent.width = 1 << 16;
      maxExtent.height = 1 << 16;
      maxExtent.depth = 1;
      maxMipLevels = 17; /* log2(maxWidth) + 1 */
      maxArraySize = 1 << 16;
      break;
   case VK_IMAGE_TYPE_3D:
      maxExtent.width = 1 << 16;
      maxExtent.height = 1 << 16;
      maxExtent.depth = 1 << 16;
      maxMipLevels = 17; /* log2(maxWidth) + 1 */
      maxArraySize = 1;
      break;
   default:
      /* VK_KHR_maintenance5: Physical-device-level functions can now be called
       * with any value in the valid range for a type beyond the defined
       * enumerants [...] */
      goto unsupported;
   }

   if (ycbcr_info)
      maxMipLevels = 1;

   /* 多重采样只报给能按这个采样数建出的图像。不含存储用途时按渲染目标与深度
    * 模板那一组报；含存储用途时，架构 10 及以上的存储描述符带采样数，格式能做
    * 存储图像才报同一组采样数。Bifrost 的存储图像仍按单采样处理（依据见特性表
    * shaderStorageImageMultisample 一处），不报。 */
   const bool multisampled_supported =
      !(all_usage & VK_IMAGE_USAGE_STORAGE_BIT) ||
      (pan_arch(physical_device->kmod.dev->props.gpu_id) >= 10 &&
       (format_feature_flags & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT));

   if (info->tiling == VK_IMAGE_TILING_OPTIMAL &&
       info->type == VK_IMAGE_TYPE_2D && ycbcr_info == NULL &&
       (format_feature_flags &
        (VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT |
         VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT)) &&
       !(info->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) &&
       multisampled_supported) {
      sampleCounts |=
         panvk_image_format_sample_counts(physical_device, info->format);
   }

   /* From the Vulkan 1.2.199 spec:
   *
   *    "VK_IMAGE_CREATE_EXTENDED_USAGE_BIT specifies that the image can be
   *    created with usage flags that are not supported for the format the
   *    image is created with but are supported for at least one format a
   *    VkImageView created from the image can have."
   *
   * If VK_IMAGE_CREATE_EXTENDED_USAGE_BIT is set, views can be created with
   * different usage than the image so we can't always filter on usage.
   * There is one exception to this below for storage.
   */
   if (!(info->flags & VK_IMAGE_CREATE_EXTENDED_USAGE_BIT)) {
      if (all_usage & VK_IMAGE_USAGE_SAMPLED_BIT) {
         if (!(format_feature_flags & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT)) {
            goto unsupported;
         }
      }

      if (all_usage & VK_IMAGE_USAGE_STORAGE_BIT) {
         if (!(format_feature_flags & VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT)) {
            goto unsupported;
         }
      }

      if (all_usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT ||
          ((all_usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) &&
           !vk_format_is_depth_or_stencil(info->format))) {
         if (!(format_feature_flags & VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT)) {
            goto unsupported;
         }
      }

      if ((all_usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) ||
          ((all_usage & VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT) &&
           vk_format_is_depth_or_stencil(info->format))) {
         if (!(format_feature_flags &
               VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT)) {
            goto unsupported;
         }
      }
   }

   *pImageFormatProperties = (VkImageFormatProperties){
      .maxExtent = maxExtent,
      .maxMipLevels = maxMipLevels,
      .maxArrayLayers = maxArraySize,
      .sampleCounts = sampleCounts,

      /* We need to limit images to 32-bit range, because the maximum
       * slice-stride is 32-bit wide, meaning that if we allocate an image
       * with the maximum width and height, we end up overflowing it.
       *
       * We get around this by simply limiting the maximum resource size.
       */
      .maxResourceSize = UINT32_MAX,
   };

   if (p_feature_flags)
      *p_feature_flags = format_feature_flags;

   return VK_SUCCESS;
unsupported:
   *pImageFormatProperties = (VkImageFormatProperties){
      .maxExtent = {0, 0, 0},
      .maxMipLevels = 0,
      .maxArrayLayers = 0,
      .sampleCounts = 0,
      .maxResourceSize = 0,
   };

   return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

/* 外部内存的两个查询按编译目标取句柄类型（panvk_ext_mem_win32.h 的
 * panvk_ext_mem_query_*）。条件与 panvk_vX_physical_device.c 的 PANVK_WIN32 相同 */
static bool
panvk_ext_mem_query_is_win32(void)
{
#ifdef _WIN32
   return true;
#else
   return false;
#endif
}

/* 查询侧的纯函数用自己的常量，取值与 SDK 的枚举绑在一起，不一致就编不过 */
static_assert(PANVK_EXT_MEM_OPAQUE_FD_BIT ==
                    VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT &&
                 PANVK_EXT_MEM_DMA_BUF_BIT ==
                    VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT &&
                 PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT ==
                    VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT &&
                 PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT ==
                    VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT &&
                 PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT ==
                    VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT,
              "external memory query constants differ from the SDK");

#ifdef _WIN32
/* 属性表里的六种句柄类型必须与 SDK 的枚举一致：查询侧报的类型与创建侧接受的
 * 类型是同一组常量，不一致就编不过。 */
static_assert(VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT ==
                    PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT &&
                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT ==
                    PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT &&
                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT ==
                    PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT &&
                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT ==
                    PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT &&
                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT ==
                    PANVK_EXT_MEM_WIN32_D3D12_HEAP_BIT &&
                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT ==
                    PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT,
              "query side and import side disagree on the handle types");
#endif

static VkResult
panvk_get_external_image_format_properties(
   const struct panvk_physical_device *physical_device,
   const VkPhysicalDeviceImageFormatInfo2 *pImageFormatInfo,
   VkExternalMemoryHandleTypeFlagBits handleType,
   VkImageFormatProperties *image_format_props,
   VkExternalMemoryProperties *external_properties)
{
   /* fd 句柄类型在 Windows 上为空：Windows 上没有 fd 导入与导出
    * （vkAllocateMemory 拒绝 VkImportMemoryFdInfoKHR，vkGetMemoryFdKHR 回
    * VK_ERROR_FEATURE_NOT_PRESENT），查询侧报了 fd 类型的话，应用按查询结果分配
    * 内存会失败 */
   const bool is_win32 = panvk_ext_mem_query_is_win32();
   const VkExternalMemoryHandleTypeFlags supported_handle_types =
      panvk_ext_mem_query_fd_handle_types(is_win32);

   /* Win32 的六种句柄交判定入口（panvk_ext_mem_win32.h 的
    * panvk_ext_mem_win32_query_image），与 vkCreateImage、vkAllocateMemory 的
    * 导出和绑定导入调同一个函数：不透明句柄与 D3D12 堆对任何图像都报支持（表达
    * 不了的专用导出退回只写堆），D3D 纹理句柄按 D3D 纹理的条件；采样数逐位交
    * 入口，D3D 纹理句柄只留单采样。表外的类型（fd、多位、0）落到下面的 fd 路径 */
   if (is_win32) {
      const VkPhysicalDeviceImageDrmFormatModifierInfoEXT *mod_info =
         vk_find_struct_const(pImageFormatInfo->pNext,
                              PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT);
      const struct panvk_ext_mem_win32_facts facts = {
         .kind = PANVK_EXT_MEM_WIN32_IMAGE,
         .image_type = pImageFormatInfo->type,
         .vk_format = pImageFormatInfo->format,
         .pipe_format = vk_format_to_pipe_format(pImageFormatInfo->format),
         .tiling = pImageFormatInfo->tiling,
         .usage = pImageFormatInfo->usage,
         .create_flags = pImageFormatInfo->flags,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .plane_count = vk_format_get_plane_count(pImageFormatInfo->format),
         .modifier_known = mod_info != NULL,
         .modifier = mod_info != NULL ? mod_info->drmFormatModifier : 0,
      };
      struct panvk_ext_mem_win32_plan plan;
      uint32_t sample_counts = 0;

      if (panvk_ext_mem_win32_query_image(handleType, &facts,
                                          image_format_props->sampleCounts,
                                          &sample_counts, &plan)) {
         image_format_props->sampleCounts = sample_counts;
         *external_properties = (VkExternalMemoryProperties){
            .externalMemoryFeatures = plan.props.features,
            .exportFromImportedHandleTypes = plan.props.export_from_imported,
            .compatibleHandleTypes = plan.props.compatible,
         };
         return VK_SUCCESS;
      }

      if (plan.status != PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED) {
         return panvk_errorf(
            physical_device, VK_ERROR_FORMAT_NOT_SUPPORTED,
            "VkExternalMemoryTypeFlagBits(%s) unsupported for VkFormat(%d) "
            "VkImageType(%d) VkImageTiling(%d) flags 0x%x: field %s is 0x%" PRIx64
            " (%s), reason: %s",
            panvk_ext_mem_win32_handle_type_name(handleType),
            pImageFormatInfo->format, pImageFormatInfo->type,
            pImageFormatInfo->tiling, pImageFormatInfo->flags,
            plan.field != NULL ? plan.field : "-", plan.value,
            plan.reason != NULL ? plan.reason : "-",
            panvk_ext_mem_win32_status_name(plan.status));
      }
   }

   if (!(handleType & supported_handle_types)) {
      return panvk_errorf(physical_device, VK_ERROR_FORMAT_NOT_SUPPORTED,
                          "VkExternalMemoryTypeFlagBits(0x%x) unsupported%s",
                          handleType,
                          is_win32 ? ": Windows has no fd handle types, and the "
                                     "Win32 handle types are answered one at a time"
                                   : "");
   }

   /* pan_image_layout_init requires 2D for explicit layout */
   if (pImageFormatInfo->type != VK_IMAGE_TYPE_2D) {
      return panvk_errorf(
         physical_device, VK_ERROR_FORMAT_NOT_SUPPORTED,
         "VkExternalMemoryTypeFlagBits(0x%x) unsupported for VkImageType(%d)",
         handleType, pImageFormatInfo->type);
   }

   /* There is no restriction on opaque fds.  But for dma-bufs, we want to
    * make sure vkGetImageSubresourceLayout can be used to query the image
    * layout of an exported dma-buf.  We also want to make sure
    * VkImageDrmFormatModifierExplicitCreateInfoEXT can be used to specify the
    * image layout of an imported dma-buf.  These add restrictions on the
    * image tilings.
    */
   VkExternalMemoryFeatureFlags features = 0;
   if (handleType == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT ||
       pImageFormatInfo->tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT) {
      features |= VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT |
                  VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
   } else if (pImageFormatInfo->tiling == VK_IMAGE_TILING_LINEAR) {
      features |= VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
   }

   if (!features) {
      return panvk_errorf(
         physical_device, VK_ERROR_FORMAT_NOT_SUPPORTED,
         "VkExternalMemoryTypeFlagBits(0x%x) unsupported for VkImageTiling(%d)",
         handleType, pImageFormatInfo->tiling);
   }

   *external_properties = (VkExternalMemoryProperties){
      .externalMemoryFeatures = features,
      .exportFromImportedHandleTypes = supported_handle_types,
      .compatibleHandleTypes = supported_handle_types,
   };

   return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceImageFormatProperties2(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceImageFormatInfo2 *base_info,
   VkImageFormatProperties2 *base_props)
{
   VK_FROM_HANDLE(panvk_physical_device, physical_device, physicalDevice);
   const VkImageStencilUsageCreateInfo *stencil_usage_info = NULL;
   const VkPhysicalDeviceExternalImageFormatInfo *external_info = NULL;
   const VkPhysicalDeviceImageViewImageFormatInfoEXT *image_view_info = NULL;
   VkExternalImageFormatProperties *external_props = NULL;
   VkFilterCubicImageViewImageFormatPropertiesEXT *cubic_props = NULL;
   VkFormatFeatureFlags2 format_feature_flags;
   VkHostImageCopyDevicePerformanceQuery *hic_props = NULL;
   VkSamplerYcbcrConversionImageFormatProperties *ycbcr_props = NULL;
   VkResult result;

   result = get_image_format_properties(physical_device, base_info,
                                        &base_props->imageFormatProperties,
                                        &format_feature_flags);
   if (result != VK_SUCCESS)
      return result;

#ifdef _WIN32
   /* 带视频用途的图像：usage 与 pNext 上的 VkVideoProfileListInfoKHR 在这一侧核
    * （判据、返回码与日志在 panvk_video_physical.c）。就绪位传解码与编码两组的并集：
    * 编码两位都不置时编码用途照旧按 IMAGE_USAGE_NOT_SUPPORTED 拒绝。不是视频用途时
    * 不动，查询的其余部分与改动前逐项相同。 */
   {
      const char *video_reason = "reported";

      result = panvk_video_check_image_format(
         physical_device,
         PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODECS_ENC_READY,
         base_info->usage, base_info->flags, base_info->pNext, &video_reason);
      if (result != VK_SUCCESS)
         goto fail;
   }
#endif

   /* Extract input structs */
   vk_foreach_struct_const(s, base_info->pNext) {
      switch (s->sType) {
      case VK_STRUCTURE_TYPE_IMAGE_STENCIL_USAGE_CREATE_INFO:
         stencil_usage_info = (const void*)s;
         break;
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO:
         external_info = (const void *)s;
         break;
      case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_VIEW_IMAGE_FORMAT_INFO_EXT:
         image_view_info = (const void *)s;
         break;
      default:
         break;
      }
   }

   /* Extract output structs */
   vk_foreach_struct(s, base_props->pNext) {
      switch (s->sType) {
      case VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES:
         external_props = (void *)s;
         break;
      case VK_STRUCTURE_TYPE_FILTER_CUBIC_IMAGE_VIEW_IMAGE_FORMAT_PROPERTIES_EXT:
         cubic_props = (void *)s;
         break;
      case VK_STRUCTURE_TYPE_HOST_IMAGE_COPY_DEVICE_PERFORMANCE_QUERY:
         hic_props = (void *)s;
         break;
      case VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_IMAGE_FORMAT_PROPERTIES:
         ycbcr_props = (void *)s;
         break;
      default:
         break;
      }
   }

   /* From the Vulkan 1.0.42 spec:
    *
    *    If handleType is 0, vkGetPhysicalDeviceImageFormatProperties2 will
    *    behave as if VkPhysicalDeviceExternalImageFormatInfo was not
    *    present and VkExternalImageFormatProperties will be ignored.
    */
   if (external_info && external_info->handleType != 0) {
      VkExternalImageFormatProperties fallback_external_props;

      if (!external_props) {
         memset(&fallback_external_props, 0, sizeof(fallback_external_props));
         external_props = &fallback_external_props;
      }

      if (external_info->handleType ==
          VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID) {
         result = vk_android_get_ahb_image_properties(physicalDevice, base_info,
                                                      base_props);
      } else {
         result = panvk_get_external_image_format_properties(
            physical_device, base_info, external_info->handleType,
            &base_props->imageFormatProperties,
            &external_props->externalMemoryProperties);
      }
      if (result != VK_SUCCESS)
         goto fail;

      /* fd、dma-buf 与 Android 硬件缓冲按显式布局导入（VkImageDrmFormatModifier
       * ExplicitCreateInfoEXT 只给一级一层），照上游只报一级、一层、单采样。
       * Win32 句柄不走显式布局：不透明句柄的导入方与导出方按同一组建图参数各自
       * 算出相同的布局，表达不了的导出退回只写堆；D3D 纹理句柄按导入描述用共用
       * 布局函数重算多级多层。级数、层数照基础查询报，采样数由
       * panvk_get_external_image_format_properties 交判定入口收（D3D 纹理句柄只留
       * 单采样）。在 Windows 上走到这里的只有六种 Win32 句柄（fd 类型上面已回
       * VK_ERROR_FORMAT_NOT_SUPPORTED） */
      if (external_info->handleType ==
             VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID ||
          !panvk_ext_mem_query_is_win32()) {
         /* pan_image_layout_init requirements for explicit layout */
         base_props->imageFormatProperties.maxMipLevels = 1;
         base_props->imageFormatProperties.maxArrayLayers = 1;
         base_props->imageFormatProperties.sampleCounts = 1;
      }
   }

   if (cubic_props) {
      /* note: blob only allows cubic filtering for 2D and 2D array views
       * its likely we can enable it for 1D and CUBE, needs testing however
       */
      if ((image_view_info->imageViewType == VK_IMAGE_VIEW_TYPE_2D ||
           image_view_info->imageViewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY) &&
          (format_feature_flags &
           VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_CUBIC_BIT_EXT)) {
         cubic_props->filterCubic = true;
         cubic_props->filterCubicMinmax = true;
      } else {
         cubic_props->filterCubic = false;
         cubic_props->filterCubicMinmax = false;
      }
   }

   if (hic_props) {
      VkImageUsageFlags stencil_usage = stencil_usage_info ?
         stencil_usage_info->stencilUsage : base_info->usage;

      /* We don't support AFBC for images used for host transfer. So, if an
       * image could have been tiled as AFBC if it weren't for host transfer,
       * report suboptimal access. */
      VkImageUsageFlags usage = base_info->usage | stencil_usage;
      usage &= ~VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
      bool can_use_afbc = panvk_image_can_use_afbc(
         physical_device, base_info->format, usage, base_info->type,
         base_info->tiling, base_info->flags);
      hic_props->optimalDeviceAccess = !can_use_afbc;
      hic_props->identicalMemoryLayout = !can_use_afbc;
   }

   const struct vk_format_ycbcr_info *ycbcr_info =
      vk_format_get_ycbcr_info(base_info->format);
   const unsigned plane_count =
      vk_format_get_plane_count(base_info->format);

   /* From the Vulkan 1.3.259 spec, VkImageCreateInfo:
    *
    *    VUID-VkImageCreateInfo-imageCreateFormatFeatures-02260
    *
    *    "If format is a multi-planar format, and if imageCreateFormatFeatures
    *    (as defined in Image Creation Limits) does not contain
    *    VK_FORMAT_FEATURE_2_DISJOINT_BIT, then flags must not contain
    *    VK_IMAGE_CREATE_DISJOINT_BIT"
    *
    * 多平面格式中只有 10 位两平面视频格式不报 DISJOINT（两个平面排在同一分配
    * 里），它下面单独判一次。其余多平面格式照旧报 DISJOINT。还有
    *
    *    VUID-VkImageCreateInfo-format-01577
    *
    *    "If format is not a multi-planar format, and flags does not include
    *    VK_IMAGE_CREATE_ALIAS_BIT, flags must not contain
    *    VK_IMAGE_CREATE_DISJOINT_BIT"
    */
   if (plane_count == 1 &&
       !(base_info->flags & VK_IMAGE_CREATE_ALIAS_BIT) &&
       (base_info->flags & VK_IMAGE_CREATE_DISJOINT_BIT))
      goto fail;

   if (plane_count > 1 &&
       (base_info->flags & VK_IMAGE_CREATE_DISJOINT_BIT) &&
       !(get_image_format_features(physical_device, base_info->format) &
         VK_FORMAT_FEATURE_2_DISJOINT_BIT)) {
      /* 查询路径可能被应用反复调用：同一原因只写第一次，之后只计数。对象是本次
       * 查询的格式，字段是格式特性里没有的 DISJOINT 位与 flags 里的那一位。 */
      static uint32_t log_count;

      if (p_atomic_inc_return(&log_count) == 1)
         mesa_logw("panvk: image format query rejected for VkFormat %u (0x%x): "
                   "the format reports no DISJOINT feature, but the flags "
                   "contain VK_IMAGE_CREATE_DISJOINT_BIT (0x%x); later queries "
                   "with this reason are counted",
                   (unsigned)base_info->format, (unsigned)base_info->format,
                   (unsigned)VK_IMAGE_CREATE_DISJOINT_BIT);

      result = VK_ERROR_FORMAT_NOT_SUPPORTED;
      goto fail;
   }

   if (ycbcr_info &&
       ((base_info->flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) ||
       (base_info->flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT)))
      goto fail;

   if ((base_info->flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT) &&
       (base_info->usage & VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT))
      goto fail;

   if (ycbcr_props)
      ycbcr_props->combinedImageSamplerDescriptorCount = 1;

   return VK_SUCCESS;

fail:
   if (result == VK_ERROR_FORMAT_NOT_SUPPORTED) {
      /* From the Vulkan 1.0.42 spec:
       *
       *    If the combination of parameters to
       *    vkGetPhysicalDeviceImageFormatProperties2 is not supported by
       *    the implementation for use in vkCreateImage, then all members of
       *    imageFormatProperties will be filled with zero.
       */
      base_props->imageFormatProperties = (VkImageFormatProperties){};
   }

   return result;
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetPhysicalDeviceSparseImageFormatProperties2(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceSparseImageFormatInfo2 *pFormatInfo,
   uint32_t *pPropertyCount, VkSparseImageFormatProperties2 *pProperties)
{
   VK_OUTARRAY_MAKE_TYPED(VkSparseImageFormatProperties2, out, pProperties, pPropertyCount);

   VkPhysicalDeviceImageFormatInfo2 img_info = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
      .format = pFormatInfo->format,
      .type = pFormatInfo->type,
      .tiling = pFormatInfo->tiling,
      .usage = pFormatInfo->usage,
      .flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
               VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT,
   };
   VkImageFormatProperties2 img_props = {};
   if (panvk_GetPhysicalDeviceImageFormatProperties2(physicalDevice, &img_info, &img_props) != VK_SUCCESS)
      return;

   if (!(img_props.imageFormatProperties.sampleCounts & pFormatInfo->samples))
      return;

   /*
    * We don't support multisampled sparse partially-resident images for now.
    * Weirdly enough, banning it the obvious way by making
    * get_image_format_properties report sampleCounts of 1 when flags includes
    * SPARSE_RESIDENCY causes "required sample counts not supported" CTS fails,
    * so we ban them here.
    *
    * 按建图的同一组条件判（64K 不收多重采样），不支持时写原因。
    */
   const char *sparse_layout_reason;
   const unsigned sparse_layout_refusal = sparse_residency_layout_refusal(
      pFormatInfo->format, img_info.flags, pFormatInfo->usage,
      pFormatInfo->samples, &sparse_layout_reason);
   if (sparse_layout_refusal != 0) {
      sparse_residency_log_refusal("sparse image format query",
                                   pFormatInfo->format, img_info.flags,
                                   pFormatInfo->usage, pFormatInfo->samples,
                                   sparse_layout_refusal, sparse_layout_reason);
      return;
   }

   vk_outarray_append_typed(VkSparseImageFormatProperties2, &out, prop) {
      prop->properties = panvk_get_sparse_image_fmt_props(pFormatInfo->type, pFormatInfo->format);
   }
}

VKAPI_ATTR void VKAPI_CALL
panvk_GetPhysicalDeviceExternalBufferProperties(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceExternalBufferInfo *pExternalBufferInfo,
   VkExternalBufferProperties *pExternalBufferProperties)
{
   if (pExternalBufferInfo->handleType ==
       VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID) {
      vk_android_get_ahb_buffer_properties(physicalDevice, pExternalBufferInfo,
                                           pExternalBufferProperties);
      return;
   }

   const bool is_win32 = panvk_ext_mem_query_is_win32();
   const struct panvk_ext_mem_win32_facts buffer_facts = {
      .kind = PANVK_EXT_MEM_WIN32_BUFFER,
   };
   struct panvk_ext_mem_win32_plan plan;

   /* Windows 上的六种 Win32 句柄交判定入口（与缓冲的导出、导入同一个函数）：
    * 不透明句柄按"堆加覆盖缓冲"导出，D3D11 的两种只用于图像、缓冲一侧三项按
    * 请求的类型回答（特性为 0），D3D12_RESOURCE 报 DEDICATED_ONLY，与
    * vkGetBufferMemoryRequirements2 的 requiresDedicatedAllocation 出自同一张
    * 属性表（panvk_ext_mem_win32_requires_dedicated）。句柄类型不在属性表里时
    * 落到下面的平台规则 */
   if (is_win32 && panvk_ext_mem_win32_check_import_handle_type(
                      pExternalBufferInfo->handleType) == PANVK_EXT_MEM_WIN32_OK) {
      panvk_ext_mem_win32_plan(pExternalBufferInfo->handleType, &buffer_facts,
                               &plan);
      pExternalBufferProperties->externalMemoryProperties =
         (VkExternalMemoryProperties){
            .externalMemoryFeatures = plan.props.features,
            .exportFromImportedHandleTypes = plan.props.export_from_imported,
            .compatibleHandleTypes = plan.props.compatible,
         };
      return;
   }

   /* 表外的类型（fd、多位、0）按平台规则回答：Windows 上 fd 类型为空，
    * compatibleHandleTypes 按 Vulkan 的规定至少含请求的类型
    * （panvk_ext_mem_win32.h 的 panvk_ext_mem_query_buffer） */
   const struct panvk_ext_mem_query_props props = panvk_ext_mem_query_buffer(
      pExternalBufferInfo->handleType, is_win32);

   pExternalBufferProperties->externalMemoryProperties =
      (VkExternalMemoryProperties){
         .externalMemoryFeatures = props.features,
         .exportFromImportedHandleTypes = props.export_from_imported,
         .compatibleHandleTypes = props.compatible,
      };
}
