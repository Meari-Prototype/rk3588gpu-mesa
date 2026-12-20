/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_PHYSICAL_DEVICE_H
#define PANVK_PHYSICAL_DEVICE_H

#include <stdint.h>
#include <sys/types.h>

#include "panvk_instance.h"
#include "panvk_macros.h"
#include "panvk_memory_type_rules.h"
#include "panvk_video.h"

#include "vk_physical_device.h"
#include "vk_sync.h"
#include "vk_sync_timeline.h"
#include "vk_util.h"
#include "wsi_common.h"

#include "lib/kmod/pan_kmod.h"

struct pan_model;
struct pan_blendable_format;
struct pan_format;
struct panvk_instance;

/* 族表能放下的族数，即种类的个数：GPU、视频解码、视频编码、BIND。
 * panvk_queue_family_table_build 里有一条 STATIC_ASSERT 钉住它放得下全部种类。 */
#define PANVK_QUEUE_FAMILY_KIND_MAX 4

/* 一张族表：报出的族数与族号 → 种类（，按"报不报"算一次，见
 * panvk_queue_family_table_build）。种类取 enum panvk_queue_family：本头在
 * panvk_device.h 之前，取不到那个枚举，按一字节存编号，读取一律经
 * panvk_queue_family_kind。kinds[count] 之后填 PANVK_QUEUE_FAMILY_COUNT。 */
struct panvk_queue_family_table {
   uint32_t count;
   uint8_t kinds[PANVK_QUEUE_FAMILY_KIND_MAX];
};

struct panvk_physical_device {
   struct vk_physical_device vk;

   struct {
      struct pan_kmod_dev *dev;

      /* 调用方（D3D12 前端）预先建好并交进来的设备，见 create_kmod_dev 的采用
       * 分支。逻辑设备见到这一记号就沿用同一个内核设备，不按 LUID 另开；它归
       * 本物理设备，由 destroy_kmod_dev 销毁一次。枚举钩子建出来的物理设备由
       * vk_zalloc 清零，这里恒为 false（Vulkan 程序那一档）。 */
      bool preset;
   } kmod;

   const struct pan_model *model;

   /* Vulkan 视频事实：初始化时读一次，此后只读不改（panvk_video_facts_read）。
    * 不是 KMT 传输（D3D12 的内部设备）时是"没有视频"（节点序 0、开关缺失、
    * e08_ok 假）。 */
   struct panvk_video_facts video;

   union {
      struct {
         struct {
            uint32_t chunk_size;
            uint32_t initial_chunks;
            uint32_t max_chunks;
         } tiler;
      } csf;
   };

   struct {
      dev_t primary_rdev;
      dev_t render_rdev;
   } drm;

   /* rk3588gpu-win：WDDM 适配器 LUID（打包 u64，低 32 位 = LUID.LowPart，内存序
    * == LUID 的 8 字节原样）。枚举钩子（panvk_instance.c，QAI 'QKGR' 识别）存入、
    * create_kmod_dev 消费；deviceLUID经 pan_wddm_kmod_dev_get_luid64
    * 再取一遍，这里存是为了让 panvk 侧不碰 wddm 后端的 Windows 类型 */
   uint64_t wddm_adapter_luid;

   struct {
      const struct pan_blendable_format *blendable;
      const struct pan_format *all;
   } formats;

   char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
   uint8_t cache_uuid[VK_UUID_SIZE];

   /* 置真时不建盘上缓存，pipelineCacheUUID 与 shaderBinaryUUID 照算。D3D12 的内部
    * 物理设备在 panvk_physical_device_init 之前置真（D3D12 的着色器缓存走运行时的
    * 回调）；Vulkan 驱动与枚举钩子建出来的物理设备由 vk_zalloc 清零，仍然打开。 */
   bool skip_disk_cache;

   struct {
      VkMemoryHeap heaps[1];
      uint32_t heap_count;

      VkMemoryType types[PANVK_MEMORY_TYPE_MAX];
      uint32_t type_count;
   } memory;

   struct vk_sync_type drm_syncobj_type;
   struct vk_sync_timeline_type sync_timeline_type;
   const struct vk_sync_type *sync_types[4];

   /* 队列族表：panvk_physical_device_init 里按视频事实与支持
    * 的特性算一次，此后只读。属性的报出与设备内的族号换算都读它，离线假设备不运行
    * init，count 为 0。 */
   struct panvk_queue_family_table queue_families;

#ifdef PAN_WDDM
   /* rk3588gpu-win：vk_wddm_sync 类型对的存放处（约定：按值持有
    * struct vk_wddm_sync_type、注册 &held.base；二值 = vk_sync_binary 包装，
    * dzn dzn_private.h:1274 同构）。不透明指针——本头不引入 windows.h
    * （vk_wddm_sync.h 会带进 d3dkmthk.h），分配/填充/销毁全在
    * panvk_wddm_sync_glue.c（唯一包含 vk_wddm_sync.h 的 panvk 共享 TU） */
   struct panvk_wddm_sync_glue *wddm_sync_glue;
#endif

   struct wsi_device wsi_device;

   uint64_t compute_core_mask;
   uint64_t fragment_core_mask;
};

VK_DEFINE_HANDLE_CASTS(panvk_physical_device, vk.base, VkPhysicalDevice,
                       VK_OBJECT_TYPE_PHYSICAL_DEVICE)

static inline struct panvk_physical_device *
to_panvk_physical_device(struct vk_physical_device *phys_dev)
{
   return container_of(phys_dev, struct panvk_physical_device, vk);
}

float panvk_get_gpu_system_timestamp_period(
   const struct panvk_physical_device *device);

VkResult panvk_physical_device_init(struct panvk_physical_device *device,
                                    struct panvk_instance *instance,
                                    drmDevicePtr drm_device);

void panvk_physical_device_finish(struct panvk_physical_device *device);

#ifdef PAN_WDDM
/* rk3588gpu-win：分配并填充 vk_wddm_sync 类型对（时间线 + 二值包装）。
 * 成功 → out_types = { &glue->wddm.base, &glue->binary.sync, &glue->fence.base }
 * （第三项只在 Windows 档存在，其余档为 NULL）、返回 glue；
 * 失败（OOM）→ NULL。get_hdevice 回调在 glue.c 内：
 * to_panvk_device(vk_device)->kmod.dev → pan_wddm_kmod_dev_get_hdevice。 */
struct panvk_wddm_sync_glue *
panvk_wddm_sync_glue_create(const struct vk_sync_type *out_types[3]);

void
panvk_wddm_sync_glue_destroy(struct panvk_wddm_sync_glue *glue);
#endif

VkSampleCountFlags panvk_get_sample_counts(unsigned arch,
                                           unsigned max_tib_size,
                                           unsigned max_cbuf_atts,
                                           unsigned format_size);

VkSampleCountFlags panvk_image_format_sample_counts(
   const struct panvk_physical_device *physical_device, VkFormat format);

#ifdef PAN_ARCH
void panvk_per_arch(get_physical_device_extensions)(
   const struct panvk_physical_device *device,
   struct vk_device_extension_table *ext);

void panvk_per_arch(get_physical_device_features)(
   const struct panvk_instance *instance,
   const struct panvk_physical_device *device, struct vk_features *features);

void panvk_per_arch(get_physical_device_properties)(
   const struct panvk_instance *instance,
   const struct panvk_physical_device *device,
   struct vk_properties *properties);

/* 物理设备报告的 subgroupSupportedStages，由架构与环境变量 RK_VK_GS、RK_VK_MESH
 * 决定，进程内不变。 */
VkShaderStageFlags panvk_per_arch(subgroup_supported_stages)(void);
#endif

#endif
