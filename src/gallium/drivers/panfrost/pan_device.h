/*
 * Copyright 2018-2019 Alyssa Rosenzweig
 * Copyright 2018-2019 Collabora, Ltd.
 * Copyright © 2015 Intel Corporation
 * All Rights Reserved.
 * SPDX-License-Identifier: MIT
 */

#ifndef PAN_DEVICE_H
#define PAN_DEVICE_H

#include <xf86drm.h>
#include "renderonly/renderonly.h"
#include "util/bitset.h"
#include "util/list.h"
#include "util/simple_mtx.h"
#include "util/sparse_array.h"
#include "util/timespec.h"
#include "util/u_dynarray.h"
#ifdef _WIN32
#include "util/u_idalloc.h"
#endif

#include "panfrost/compiler/pan_compiler.h"
#include "pan_batch_timing.h"
#include "pan_blend_cso.h"
#include "pan_bo_sync.h"
#include "pan_fb_preload.h"
#include "pan_pool.h"
#include "pan_props.h"
#include "pan_util.h"
#include "pan_timebase.h"

#include "kmod/pan_kmod.h"

#include <genxml/gen_macros.h>

#if defined(__cplusplus)
extern "C" {
#endif

/* Always reserve the lower 32MB */
#define PAN_VA_USER_START 0x2000000ull

/* Max address space size allowed */
#define PAN_VA_USER_END (1ull << 48ull)

/* Driver limits */
#define PAN_MAX_CONST_BUFFERS 16

/* TODO: Mali hardware can texture up to 64k textures, but the
 * Gallium interface limits us to 32k at the moment
 * Also dEQP-GLES31.functional.fbo.no_attachments.maximums.all crashes with
 * 32k textures.
 */
#define PAN_MAX_MIP_LEVELS 15

/* How many power-of-two levels in the BO cache do we want? 2^12
 * minimum chosen as it is the page size that all allocations are
 * rounded to */

#define MIN_BO_CACHE_BUCKET (12) /* 2^12 = 4KB */
#define MAX_BO_CACHE_BUCKET (22) /* 2^22 = 4MB */

/* Fencepost problem, hence the off-by-one */
#define NR_BO_CACHE_BUCKETS (MAX_BO_CACHE_BUCKET - MIN_BO_CACHE_BUCKET + 1)

struct panfrost_precomp_cache;

struct panfrost_device {
   /* For ralloc */
   void *memctx;

   /* Kmod objects. */
   struct {
      /* The pan_kmod_dev object backing this device. */
      struct pan_kmod_dev *dev;

      /* VM attached to this device. */
      struct pan_kmod_vm *vm;
   } kmod;

   /* For pandecode */
   struct pandecode_context *decode_ctx;

   /* Properties of the GPU in use */
   unsigned arch;

   /* Number of shader cores */
   unsigned core_count;

   /* Range of core IDs, equal to the maximum core ID + 1. Satisfies
    * core_id_range >= core_count.
    */
   unsigned core_id_range;

   /* Maximum tilebuffer size in bytes for optimal performance. */
   unsigned optimal_tib_size;
   unsigned optimal_z_tib_size;

   unsigned thread_tls_alloc;
   struct pan_tiler_features tiler_features;
   const struct pan_model *model;
   bool has_afbc;
   bool has_afrc;
   bool relaxed_afbc_yuv_imports;

   /* Table of formats, indexed by a PIPE format */
   const struct pan_format *formats;
   const struct pan_blendable_format *blendable_formats;

   /* Bitmask of supported compressed texture formats */
   uint32_t compressed_formats;

   /* debug flags, see pan_util.h how to interpret */
   unsigned debug;

   /* The GPU fault injection rate. If zero, no faults are injected. */
   unsigned fault_injection_rate;

   struct renderonly *ro;

   simple_mtx_t bo_map_lock;
   struct util_sparse_array bo_map;
#ifdef _WIN32
   /* batch->bos 是按 BO 句柄下标的稠密数组（pan_job.c）。WDDM 分配句柄约为
    * 0x40000000，按句柄下标时每个批次约占 1 GiB，每次提交耗时数秒。因此 Windows
    * 上改按每个 BO 的紧凑槽号下标（panfrost_bo::slot）；bo_slot_map 由槽号映射到 BO。
    */
   struct util_idalloc_mt bo_slots;
   struct util_sparse_array bo_slot_map;

   /* 只有 GPU 地址的资源（平铺资源）的 GPU 访问记录，与 BO 的访问记录同一种记法
    * （pan_bo_sync.h，每个提交上下文一项）。这类资源与它们映射到的平铺池分配不在
    * 批次的 BO 表里，无从判断哪个批次用过它们，于是有这类资源活着时，每个上下文
    * 的每次成功提交都按写记进这一份（pan_csf_wddm.c 的 csf_attach_sync_points 调
    * panfrost_device_note_gpu_va_access）。panfrost_wddm_tile_wait_idle 按它逐个
    * 上下文等。gpu_va_sync_lock 与 BO 的 sync_lock 同级，是最内层的锁。 */
   simple_mtx_t gpu_va_sync_lock;
   struct pan_bo_sync gpu_va_sync;
   /* 活着的只有 GPU 地址的 BO 数（原子；panfrost_bo_create_gpu_va 加、
    * panfrost_bo_free 减）。为 0 时提交不记进 gpu_va_sync。 */
   uint32_t gpu_va_live;
#endif

   struct {
      simple_mtx_t lock;

      /* List containing all cached BOs sorted in LRU (Least
       * Recently Used) order. This allows us to quickly evict BOs
       * that are more than 1 second old.
       */
      struct list_head lru;

      /* The BO cache is a set of buckets with power-of-two sizes
       * ranging from 2^12 (4096, the page size) to
       * 2^(12 + MAX_BO_CACHE_BUCKETS).
       * Each bucket is a linked list of free panfrost_bo objects. */

      struct list_head buckets[NR_BO_CACHE_BUCKETS];
   } bo_cache;

   struct pan_fb_preload_cache fb_preload_cache;
   struct pan_blend_shader_cache blend_shaders;

   /* Tiler heap shared across all tiler jobs, allocated against the
    * device since there's only a single tiler. Since this is invisible to
    * the CPU, it's okay for multiple contexts to reference it
    * simultaneously; by keeping on the device struct, we eliminate a
    * costly per-context allocation. */

   struct panfrost_bo *tiler_heap;

   /* The tiler heap is shared by all contexts, and is written by tiler
    * jobs and read by fragment job. We need to ensure that a
    * vertex/tiler job chain from one context is not inserted between
    * the vertex/tiler and fragment job of another context, otherwise
    * we end up with tiler heap corruption.
    */
   simple_mtx_t submit_lock;

   /* Sample positions are preloaded into a write-once constant buffer,
    * such that they can be referenced fore free later. Needed
    * unconditionally on Bifrost, and useful for sharing with Midgard */

   struct panfrost_bo *sample_positions;

   struct panfrost_precomp_cache *precomp_cache;

   /* 批次切换的分类计时（pan_batch_timing.h）。开关关闭时只有一次布尔判断，
    * 不读时钟。前端在两次绑定之间的工作与着色器 CSO 建立记在这里，建批时
    * 转入批次；正在建批时 in_batch 为真，缓冲对象的计时也记在这里。 */
   struct pan_batch_timing timing;
};

static inline int
panfrost_device_fd(const struct panfrost_device *dev)
{
   return dev->kmod.dev->fd;
}

static inline uint32_t
panfrost_device_gpu_id(const struct panfrost_device *dev)
{
   return dev->kmod.dev->props.gpu_id;
}

static inline uint32_t
panfrost_device_gpu_prod_id(const struct panfrost_device *dev)
{
   return dev->kmod.dev->props.gpu_id >> 16;
}

static inline uint32_t
panfrost_device_gpu_rev(const struct panfrost_device *dev)
{
   return dev->kmod.dev->props.gpu_id & BITFIELD_MASK(16);
}

static inline int
panfrost_device_kmod_version_major(const struct panfrost_device *dev)
{
   return dev->kmod.dev->driver.version.major;
}

static inline int
panfrost_device_kmod_version_minor(const struct panfrost_device *dev)
{
   return dev->kmod.dev->driver.version.minor;
}

#ifdef _WIN32
/* Windows 没有 DRM fd，kmod dev 由调用方建好后传入（pan_wddm_kmod_dev_create*）。
 * 所有权一经传入即转给本函数：成功后归 screen，失败时已在本函数内毁掉。调用方不得再碰它。
 */
int panfrost_open_device(void *memctx, struct pan_kmod_dev *kmod_dev,
                         struct panfrost_device *dev);
#else
int panfrost_open_device(void *memctx, int fd, struct panfrost_device *dev);
#endif

void panfrost_close_device(struct panfrost_device *dev);

bool panfrost_supports_compressed_format(struct panfrost_device *dev,
                                         unsigned texfeat_bit);

static inline struct panfrost_bo *
pan_lookup_bo(struct panfrost_device *dev, uint32_t gem_handle)
{
   return (struct panfrost_bo *)util_sparse_array_get(&dev->bo_map, gem_handle);
}
#ifdef _WIN32
/* BO behind a batch->bos index (see bo_slots) */
static inline struct panfrost_bo *
pan_lookup_bo_by_slot(struct panfrost_device *dev, uint32_t slot)
{
   return *(struct panfrost_bo **)util_sparse_array_get(&dev->bo_slot_map,
                                                        slot);
}
#endif

static inline bool
pan_is_bifrost(const struct panfrost_device *dev)
{
   return dev->arch >= 6 && dev->arch <= 7;
}

/* 换算本体在纯逻辑头 pan_timebase.h（pan_timebase_test 逐值核对）：GPU_TIMESTAMP
 * 计数 → 纳秒，先除后乘不溢出，频率为 0 时返回 0。 */
static inline uint64_t
pan_gpu_time_to_ns(struct panfrost_device *dev, uint64_t gpu_time)
{
   return pan_timebase_to_ns(dev->kmod.dev->props.timestamp_frequency, gpu_time);
}

static inline uint32_t
pan_get_max_texel_buffer_elements(unsigned arch)
{
   if (arch >= 11)
      /* TODO 1<<27 can be made larger for v11+ with a refactor of the buffer
       * path away from using image logic. */
      return 1 << 27;
   else if (arch >= 6)
      return 1 << 27;
   else
      return 65536;
}

#if defined(__cplusplus)
} // extern "C"
#endif

#endif
