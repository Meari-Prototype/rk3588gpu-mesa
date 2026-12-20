/*
 * Copyright © 2023 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

/*
 * This file exposes some core KMD functionalities in a driver-agnostic way.
 * The drivers are still assumed to be regular DRM drivers, such that some
 * operations can be handled generically.
 *
 * Any operation that's too specific to be abstracted can either have a backend
 * specific helper exposed through pan_kmod_<backend>.h, or no helper at all
 * (in the latter case, users are expected to call the ioctl directly).
 *
 * If some operations are not natively supported by a KMD, the kmod backend
 * should fail or emulate the functionality (if deemed necessary).
 */

#pragma once

/* Linux 来宾档的构建只在命令行加 -DPAN_WDDM；Windows 档由本头在 _WIN32 下
 * 定义 PAN_WDDM。共用文件里的条件都用 PAN_WDDM，所以要先包含它。Windows 档
 * 只借它定义宏，不产生任何类型声明。 */
#include "pan_wddm_abi.h"

#include "pan_kmod_alloc_failure.h"

#include <fcntl.h>
#include <unistd.h>

/* Linux 来宾档没有 libdrm（构建把 dep_libdrm 落到 null_dep），系统里也不装
 * xf86drm.h。Windows 档继续用 winshim 的替身，DRM 后端档用系统的 libdrm；来宾档
 * 用 mesa 的无 libdrm 替身（util/libdrm.h，定义 drmVersion、drmDevicePtr 与
 * drmGetDevices2 等的内联桩）。PanVK 的物理设备接口带 drmDevicePtr，那个类型也
 * 由这个替身给出。 */
#if !defined(PAN_WDDM) || defined(_WIN32)
#include <xf86drm.h>
#else
#include "util/libdrm.h"
#endif

#include "drm-uapi/drm.h"

#include "util/cache_ops.h"
#include "util/log.h"
#include "util/macros.h"
#include "util/os_file.h"
#include "util/os_mman.h"
#include "util/ralloc.h"
#include "util/simple_mtx.h"
#include "util/sparse_array.h"
#include "util/u_atomic.h"
#include "util/u_dynarray.h"
#include "util/perf/cpu_trace.h"

#include "kmod/panthor_kmod.h"

#if defined(__cplusplus)
extern "C" {
#endif

struct pan_kmod_dev;

/* GPU VM creation flags. */
enum pan_kmod_vm_flags {
   /* Set if you want the VM to automatically assign virtual addresses when
    * pan_kmod_vm_map(). If this flag is set, all pan_kmod_vm_map() calls
    * must have va=PAN_KMOD_VM_MAP_AUTO_VA.
    */
   PAN_KMOD_VM_FLAG_AUTO_VA = BITFIELD_BIT(0),

   /* Let the backend know whether it should track the VM activity or not.
    * Needed if PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT is used.
    */
   PAN_KMOD_VM_FLAG_TRACK_ACTIVITY = BITFIELD_BIT(1),
};

#define PAN_PGSIZE_4K (uint64_t)0x1000
#define PAN_PGSIZE_2M (uint64_t)0x200000

/* Object representing a GPU VM. */
struct pan_kmod_vm {
   /* Page sizes supported by this VM. */
   uint64_t pgsize_bitmap;

   /* Combination of pan_kmod_vm_flags flags. */
   uint32_t flags;

   /* The VM handle returned by the KMD. If the KMD supports only one VM per
    * context, this should be zero.
    */
   uint32_t handle;

   /* Device this VM was created from. */
   struct pan_kmod_dev *dev;
};

/* Buffer object flags. */
enum pan_kmod_bo_flags {
   /* Allow GPU execution on this buffer. */
   PAN_KMOD_BO_FLAG_EXECUTABLE = BITFIELD_BIT(0),

   /* Allocate memory when a GPU fault occurs instead of allocating
    * up-front.
    */
   PAN_KMOD_BO_FLAG_ALLOC_ON_FAULT = BITFIELD_BIT(1),

   /* If set, the buffer object will never be CPU-mapped in userspace. */
   PAN_KMOD_BO_FLAG_NO_MMAP = BITFIELD_BIT(2),

   /* Set when the buffer object has been exported. Users don't directly
    * control this flag, it's set when pan_kmod_bo_export() is called.
    */
   PAN_KMOD_BO_FLAG_EXPORTED = BITFIELD_BIT(3),

   /* Set when the buffer object has been impported. Users don't directly
    * control this flag, it's set when pan_kmod_bo_import() is called.
    */
   PAN_KMOD_BO_FLAG_IMPORTED = BITFIELD_BIT(4),

   /* If set, the buffer in mapped GPU-uncached when pan_kmod_vm_map()
    * is called.
    */
   PAN_KMOD_BO_FLAG_GPU_UNCACHED = BITFIELD_BIT(5),

   /* CPU map the buffer object in userspace by forcing the "Write-Back
    * Cacheable" cacheability attribute. The mapping otherwise uses the
    * "Non-Cacheable" attribute if the ACE-Lite coherency protocol isn't
    * supported by the GPU.
    */
   PAN_KMOD_BO_FLAG_WB_MMAP = BITFIELD_BIT(6),

   /* Set by default when the device is IO coherent. We might want to
    * make it optional at some point and pass a NON_COHERENT flag to
    * the KMD to force non-coherent mappings on IO coherent setup.
    */
   PAN_KMOD_BO_FLAG_IO_COHERENT = BITFIELD_BIT(7),

   /* 只有 GPU 地址的分配：建立时向 VidMm 预留一段 GPU 地址，分配本身不建
    * CPU 映射。平铺资源的身份分配用它，段随 BO 释放而整段放掉；BO 不走
    * 缓存、不让出，见 pan_wddm_kmod_bo_alloc_gpu_va。 */
   PAN_KMOD_BO_FLAG_GPU_VA_ONLY = BITFIELD_BIT(8),

   /* 这块分配按内核段规则只能放在扫描段（可显示与不可 CPU 访问两位都带，或
    * 带主表面位）。只由 WDDM 分配句柄导入（pan_kmod_bo_import_wddm）的调用方
    * 按分配的私有数据判定后置位；借来的 BO 进驻留管理时按它取固定宽限期，
    * 与 NO_MMAP 分开。（只在 WDDM 后端使用，DRM 后端忽略。） */
   PAN_KMOD_BO_FLAG_SCANOUT_ONLY = BITFIELD_BIT(9),

   /* 这块分配的驻留归 D3D12 运行时管：运行时在建立与打开时驻留它，应用经运行时
    * MakeResident / Evict 驻留与逐出。VidMm 对同一设备上的同一分配只有一个
    * 驻留计数，kmod 再取一份引用会使应用的逐出失效，所以带这一位的 BO 第一次
    * GPU 映射时不驻留，也不进 kmod 的共享分配驻留管理。只由 WDDM 分配句柄导入
    * （pan_kmod_bo_import_wddm）的调用方给出：D3D12 前端对带运行时堆句柄的堆、
    * 打开的堆与着色器可见描述符堆的内嵌堆置位。（只在 WDDM 后端使用，DRM
    * 后端忽略。） */
   PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY = BITFIELD_BIT(10),
   /* rk3588gpu-win：CPU 可缓存且与 GPU 一致的映射。只在 WDDM 后端、且内核驱动
    * 报出 RKGPU_CAP_BO_WB_MMAP 时出现在 supported_bo_flags 里：带这一位的 BO
    * 在内核里按 DXGK_ALLOCATIONINFO.FlagsWddm2.Cached 建分配，CPU 映射是可缓存
    * 内存，缓存一致性由 VidMm 负责（WDK 的 Cached 一节：非一致段上的缓存分配由
    * 视频内存管理器在适当的时候清处理器缓存）。用户态同时带上 WB_MMAP，映射边界
    * 的缓存维护照旧。DRM 后端不置。 */
   PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT = BITFIELD_BIT(11),
};

/* Allowed group priority flags. */
enum pan_kmod_group_allow_priority_flags {
   /* Allow low priority group. */
   PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW = BITFIELD_BIT(0),

   /* Allow medium priority group. */
   PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM = BITFIELD_BIT(1),

   /* Allow high priority group. */
   PAN_KMOD_GROUP_ALLOW_PRIORITY_HIGH = BITFIELD_BIT(2),

   /* Allow realtime priority group. */
   PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME = BITFIELD_BIT(3),
};

/* Buffer object. */
struct pan_kmod_bo {
   /* Atomic reference count. The only reason we need to refcnt BOs at this
    * level is because of how DRM prime import works: the import logic
    * returns the handle of an existing object if the object was previously
    * imported or was created by the driver.
    * In order to prevent call GEM_CLOSE on an object that's still supposed
    * to be active, we need count the number of users left.
    */
   int32_t refcnt;

   /* Size of the buffer object. */
   uint64_t size;

   /* Handle attached to the buffer object. */
   uint32_t handle;

   /* Combination of pan_kmod_bo_flags flags. */
   uint32_t flags;

   /* True if some deferred syncs targetting this BO are pending. */
   bool has_pending_deferred_syncs;

   /* If non-NULL, the buffer object can only by mapped on this VM. Typical
    * the case for all internal/non-shareable buffers. The backend can
    * optimize things based on this information. Calling pan_kmod_bo_export()
    * on such buffer objects is forbidden.
    */
   struct pan_kmod_vm *exclusive_vm;

   /* The device this buffer object was created from. */
   struct pan_kmod_dev *dev;

   /* User private data. Use pan_kmod_bo_{set,get}_user_priv() to access it. */
   void *user_priv;
};

/* List of GPU properties needed by the UMD. */
struct pan_kmod_dev_props {
   /* GPU ID. */
   uint32_t gpu_id;

   /* GPU variant. */
   uint32_t gpu_variant;

   /* Bitmask encoding the number of shader cores exposed by the GPU. */
   uint64_t shader_present;

   /* Tiler features bits. */
   uint32_t tiler_features;

   /* Memory related feature bits. */
   uint32_t mem_features;

   /* MMU feature bits. */
   uint32_t mmu_features;
#define MMU_FEATURES_VA_BITS(mmu_features) (mmu_features & 0xff)

   /* Texture feature bits. */
   uint32_t texture_features[4];

   /* Maximum number of threads per core. */
   uint32_t max_threads_per_core;

   /* Maximum number of compute tasks per core. */
   uint8_t max_tasks_per_core;

   /* Maximum number of threads per workgroup. */
   uint32_t max_threads_per_wg;

   /* Number of registers per core. Can be used to determine the maximum
    * number of threads that can be allocated for a specific shader based on
    * the number of registers assigned to this shader.
    */
   uint32_t num_registers_per_core;

   /* Maximum number of thread-local storage instance per core.
    * If the GPU doesn't have a THREAD_TLS_ALLOC register or the register
    * value is zero, the backend should assign the value of max_threads_per_core
    * here.
    */
   uint32_t max_tls_instance_per_core;

   /* AFBC feature bits. */
   uint32_t afbc_features;

   /* Support cycle count and timestamp propagation as job requirement */
   bool gpu_can_query_timestamp;

   /* Cycle counter and timestamp device coherent propogation is enabled */
   bool timestamp_device_coherent;

   /* GPU Timestamp frequency */
   uint64_t timestamp_frequency;

   /* A mask of flags containing the allowed group priorities. */
   enum pan_kmod_group_allow_priority_flags allowed_group_priorities_mask;

   /* Mask of BO flags supported by the KMD. */
   uint32_t supported_bo_flags;

   /* GPU is IO coherent, meaning BOs can be created with WB_MMAP without
    * requiring explicit CPU cache maintenance.
    */
   bool is_io_coherent;
};

/* Memory allocator for kmod internal allocations. */
struct pan_kmod_allocator {
   /* Allocate and set to zero. */
   void *(*zalloc)(const struct pan_kmod_allocator *allocator, size_t size,
                   bool transient);

   /* Free. */
   void (*free)(const struct pan_kmod_allocator *allocator, void *data);

   /* Private data allocator data. Can be NULL if unused. */
   void *priv;
};

/* Synchronization type. */
enum pan_kmod_sync_type {
   PAN_KMOD_SYNC_TYPE_WAIT = 0,
   PAN_KMOD_SYNC_TYPE_SIGNAL,
};

/* Synchronization operation. */
struct pan_kmod_sync_op {
   /* Type of operation. */
   enum pan_kmod_sync_type type;

   /* Syncobj handle. */
   uint32_t handle;

   /* Syncobj point. Zero for binary syncobjs. */
   uint64_t point;
};

/* Special value passed to pan_kmod_vm_map() to signify the VM it should
 * automatically allocate a VA. Only valid if the VM was created with
 * PAN_KMOD_VM_FLAG_AUTO_VA.
 */
#define PAN_KMOD_VM_MAP_AUTO_VA ~0ull

/* Special value return when the vm_map() operation failed. */
#define PAN_KMOD_VM_MAP_FAILED ~0ull

/* VM operations can be executed in different modes. */
enum pan_kmod_vm_op_mode {
   /* The map/unmap operation is executed immediately, which might cause
    * GPU faults if the GPU was still accessing buffers when we unmap or
    * remap.
    */
   PAN_KMOD_VM_OP_MODE_IMMEDIATE,

   /* The map/unmap operation is executed asynchronously, and the user
    * provides explicit wait/signal sync operations.
    */
   PAN_KMOD_VM_OP_MODE_ASYNC,

   /* The map/unmap operation is executed when the next GPU/VM idle-point
    * is reached. This guarantees fault-free unmap/remap operations when the
    * kmod user doesn't want to deal with synchronizations explicitly.
    */
   PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT,
};

/* VM operation type. */
enum pan_kmod_vm_op_type {
   /* Map a buffer object. */
   PAN_KMOD_VM_OP_TYPE_MAP,

   /* Unmap a VA range. */
   PAN_KMOD_VM_OP_TYPE_UNMAP,

   /* Do nothing. Used as a way to execute sync operations on a VM queue,
    * without touching the VM.
    */
   PAN_KMOD_VM_OP_TYPE_SYNC_ONLY,
};

/* VM operation data. */
struct pan_kmod_vm_op {
   /* The type of operation being requested. */
   enum pan_kmod_vm_op_type type;

   /* VA range. */
   struct {
      /* Start of the VA range.
       * Must be PAN_KMOD_VM_MAP_AUTO_VA if PAN_KMOD_VM_FLAG_AUTO_VA was set
       * at VM creation time. In that case, the allocated VA is returned
       * in this field.
       */
      uint64_t start;

      /* Size of the VA range */
      uint64_t size;
   } va;

   union {
      /* Arguments specific to map operations. */
      struct {
         /* Buffer object to map. */
         struct pan_kmod_bo *bo;

         /* Offset in the buffer object. */
         /* 用 64 位无符号数而不是 off_t：Windows 的 off_t 是 32 位 long，
          * 2 GiB 及以上的偏移会变成负数。 */
         uint64_t bo_offset;
      } map;
   };

   /* Synchronization operations attached to the VM operation. */
   struct {
      /* Number of synchronization operations. Must be zero if mode is
       * PAN_KMOD_VM_OP_MODE_IMMEDIATE or PAN_KMOD_VM_OP_MODE_WAIT_IDLE.
       */
      uint32_t count;

      /* Array of synchronization operation descriptors. NULL if count is zero. */
      const struct pan_kmod_sync_op *array;
   } syncs;
};

/* VM state. */
enum pan_kmod_vm_state {
   PAN_KMOD_VM_USABLE,
   PAN_KMOD_VM_FAULTY,
};

/* Device flags. */
enum pan_kmod_dev_flags {
   /* Set when the fd passed to pan_kmod_create() is expected to be
    * owned by the device, iff the device creation succeeded.
    */
   PAN_KMOD_DEV_FLAG_OWNS_FD = (1 << 0),

   /* Force BO syncs through the kernel. */
   PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL = (1 << 1),
};

/* Encode a virtual address range. */
struct pan_kmod_va_range {
   /* Start of the VA range. */
   uint64_t start;

   /* Size of the VA range. */
   uint64_t size;
};

/* 同一批页表更新的一个操作。地址与长度都按字节，除 hAllocation 外都由调用方
 * 逐字段给出；入口核 4 KiB 对齐、范围与重复块。字段含义照 WDK 的
 * D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION。 */
enum pan_kmod_va_update_type {
   PAN_KMOD_VA_UPDATE_MAP = 0,
   PAN_KMOD_VA_UPDATE_UNMAP = 1,
   PAN_KMOD_VA_UPDATE_COPY = 2,
   PAN_KMOD_VA_UPDATE_MAP_PROTECT = 3,
};

struct pan_kmod_va_update_op {
   enum pan_kmod_va_update_type type;

   /* 目的地址与长度（COPY 也用它作为目的地址）。 */
   struct {
      uint64_t start;
      uint64_t size;
   } va;

   /* 三部分分开存放。MAP_PROTECT 同时要分配的字段与保护位，不能用联合体，
    * 否则保护位会覆盖分配句柄。 */
   struct {
      /* MAP / MAP_PROTECT：映射到哪块分配。alloc_size 对应
       * AllocationSizeInBytes：0 表示与 va.size 相同；小于 va.size 时同一个
       * 分配范围重复映射，va.size 必须是它的整数倍。 */
      struct {
         struct pan_kmod_bo *bo;
         uint64_t offset;
         uint64_t alloc_size;
      } map;

      /* MAP_PROTECT / UNMAP 的保护位（D3DDIGPUVIRTUALADDRESS_PROTECTION_TYPE
       * 四个位）MAP 固定读写。 */
      struct {
         uint32_t write : 1;
         uint32_t execute : 1;
         uint32_t zero : 1;
         uint32_t no_access : 1;
         uint64_t driver_protection;
      } protect;

      /* COPY 的源地址；源地址必须落在 copy_source 段里。 */
      struct {
         uint64_t source;
      } copy;
   };
};

/* 一次页表更新调用。目的地址都必须落在 segment 里：同一次调用的目的地址
 * 属于同一段预留（页表更新回调的约束）。COPY 的源地址落在 copy_source
 * 里；没有 COPY 时它可全 0。
 *
 * fence_handle 是渲染上下文的监视栅栏，fence_value 是该上下文已经信号到或将要
 * 信号到的值 N：页表更新每 128 项一块，第 k 块（从 0）以 N+k 为 FenceValue，
 * 系统在 GPU 上等栅栏到达 N+k 才执行它，完成后分页上下文把栅栏信号到 N+k+1。
 * 全部完成后栅栏到达 N+块数，入口经 *out_done_fence 交回这个完成点。
 *
 * 入口在 CPU 上等不等，由下面两项决定（两项都为假时是缺省模式）
 * - 缺省：块与块之间 CPU 等前一块完成，返回前 CPU 等到完成点。没有更新入口或
 *   更新回错时，先 CPU 等到最后完成的点，再退回立即映射。
 * - no_cpu_wait：只排队、不在 CPU 上等。Flags.DoNotWait 仍为 0，系统仍然在
 *   GPU 上等 FenceValue，次序由系统保证；入口不等任何完成点，返回的完成点仍是
 *   N+块数。调用方负责让此后进入这个渲染上下文的工作排在完成点之后（在同一个
 *   上下文上发一次 GPU 等待，等这块栅栏到达完成点）。退回立即映射要先等 GPU，
 *   这一模式下没有更新入口或更新回错时直接失败并写原因，不退回。
 * - do_not_wait：对应 D3DDDICB_UPDATEGPUVIRTUALADDRESS.Flags.DoNotWait = 1，系统
 *   在执行之前不等同步对象，页表更新不再排在 FenceValue 之后；入口也不在 CPU 上
 *   等。不退回立即映射，原因同上。
 * 两项都为真时入口拒绝并写原因。
 * 后两种模式下，没有更新入口或第 k+1 块回错而返回 -1 时，前 k 块已交给系统，
 * 分页上下文会把栅栏信号到 N+k。返回 -1 时 *out_done_fence 仍是已排出部分的
 * 完成点 N+k（一块都没排出时等于 N），调用方要以它为此后的同步点，否则此后的
 * 信号值会与已排出的块重复或倒序。参数检查拒绝的 -1 不写 *out_done_fence。
 * fence_cpu_va 是栅栏值的 CPU 只读映射，可为 NULL（NULL 时等待一律进内核）。 */
struct pan_kmod_va_update {
   const struct pan_kmod_va_update_op *ops;
   uint32_t op_count;

   /* 目的地址所属的预留段。 */
   struct pan_kmod_va_range segment;

   /* COPY 源地址所属的预留段。 */
   struct pan_kmod_va_range copy_source;

   /* 渲染上下文句柄（回调传输是组 id，KMT 传输是 D3DKMT 上下文句柄）。 */
   uint64_t hcontext;

   uint32_t fence_handle;
   uint64_t fence_value;
   const volatile uint64_t *fence_cpu_va;
   bool no_cpu_wait;
   bool do_not_wait;
};

/* KMD backend vtable.
 *
 * All methods described there are mandatory, unless explicitly flagged as
 * optional.
 */
struct pan_kmod_ops {
   /* Create a pan_kmod_dev object.
    * Return NULL if the creation fails for any reason.
    */
   struct pan_kmod_dev *(*dev_create)(
      int fd, uint32_t flags, const drmVersionPtr version,
      const struct pan_kmod_allocator *allocator);

   /* Destroy a pan_kmod_dev object. */
   void (*dev_destroy)(struct pan_kmod_dev *dev);

   /* Query the maxium user VA range.
    * Users are free to use a subset of this range if they need less VA space.
    * This method is optional, when not specified, kmod assumes the whole VA
    * space (extracted from MMU_FEATURES.VA_BITS) is usable.
    */
   struct pan_kmod_va_range (*dev_query_user_va_range)(
      const struct pan_kmod_dev *dev);

   /* Allocate a buffer object.
    * Return NULL if the creation fails for any reason.
    *
    * 失败时把原因写进 *why。why 不为 NULL，进来时已清零（原因是 UNKNOWN）
    * 成功时不写。
    */
   struct pan_kmod_bo *(*bo_alloc)(struct pan_kmod_dev *dev,
                                   struct pan_kmod_vm *exclusive_vm,
                                   uint64_t size, uint32_t flags,
                                   struct pan_kmod_alloc_failure *why);

   /* Free buffer object. */
   void (*bo_free)(struct pan_kmod_bo *bo);

   /* Import a buffer object.
    * Return NULL if the import fails for any reason.
    */
   struct pan_kmod_bo *(*bo_import)(struct pan_kmod_dev *dev, uint32_t handle,
                                    uint64_t size, uint32_t flags);

   /* Post export operations.
    * Return 0 on success, -1 otherwise.
    * This method is optional.
    */
   int (*bo_export)(struct pan_kmod_bo *bo, int dmabuf_fd);

   /* Get the file offset to use to mmap() a buffer object. */
   off_t (*bo_get_mmap_offset)(struct pan_kmod_bo *bo);

   /* Flush the pending BO map syncs. */
   int (*flush_bo_map_syncs)(struct pan_kmod_dev *dev);

   /* Wait for a buffer object to be ready for read or read/write accesses. */
   bool (*bo_wait)(struct pan_kmod_bo *bo, int64_t timeout_ns,
                   bool for_read_only_access);

   /* Make a buffer object evictable. This method is optional. */
   void (*bo_make_evictable)(struct pan_kmod_bo *bo);

   /* Make the buffer object unevictable. This method is optional. */
   bool (*bo_make_unevictable)(struct pan_kmod_bo *bo);

   /* Create a VM object. */
   struct pan_kmod_vm *(*vm_create)(struct pan_kmod_dev *dev, uint32_t flags,
                                    uint64_t va_start, uint64_t va_range);

   /* Destroy a VM object. */
   void (*vm_destroy)(struct pan_kmod_vm *vm);

   /* Execute VM operations.
    * Return 0 if the submission suceeds, -1 otherwise.
    * For PAN_KMOD_VM_OP_MODE_IMMEDIATE submissions, the return value also
    * reflects the successfulness of the VM operation, for other modes,
    * if any of the VM operation fails, the VM might be flagged as unusable
    * and users should create a new VM to recover.
    */
   int (*vm_bind)(struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode,
                  struct pan_kmod_vm_op *ops, uint32_t op_count);

   /* 执行一批页表更新（可选）。WDDM 后端接 pfnUpdateGpuVirtualAddressCb / KMT
    * D3DKMTUpdateGpuVirtualAddress；别的后端没有这个入口。返回 0 时
    * *out_done_fence 是处理到的栅栏点，下一批从它加一开始；失败返回 -1，
    * no_cpu_wait 与 do_not_wait 模式下部分块已排出时 *out_done_fence 的含义
    * 见 struct pan_kmod_va_update。 */
   int (*vm_update_va)(struct pan_kmod_vm *vm,
                       const struct pan_kmod_va_update *update,
                       uint64_t *out_done_fence);

   /* Query the VM state.
    * This method is optional. When missing the VM is assumed to always be
    * usable.
    */
   enum pan_kmod_vm_state (*vm_query_state)(struct pan_kmod_vm *vm);

   /* Query the current GPU timestamp */
   uint64_t (*query_timestamp)(const struct pan_kmod_dev *dev);

   /* Label the BO */
   void (*bo_set_label)(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo, const char *label);

   /* rk3588gpu-win：BO 的 CPU 映射入口（可选，缺省 NULL 走 bo_get_mmap_offset +
    * os_mmap 老路）。WDDM 后端用 Lock2/Unlock2 实现（25 -30：W1 的 os_mmap
    * 走 W1 内核通道，WDDM 开发板打不开），仅支持整 BO 映射（PanVK 的全部用法）。
    * 失败返回 MAP_FAILED。 */
   void *(*bo_mmap)(struct pan_kmod_bo *bo, off_t bo_offset, size_t size,
                    int prot, int flags, void *host_addr);

   /* 查询内核设备是否已被移除（整卡复位、停掉设备之后，这个设备上的内核调用
    * 全部失败且不会恢复）。可选：没有这个入口的后端按"未移除"处理。实现可以
    * 进一次内核询问，调用方只在某次内核调用失败之后调用它，不放在常走的路径上。
    * 一旦返回真，此后恒为真。 */
   bool (*dev_query_removed)(struct pan_kmod_dev *dev);

   /* rk3588gpu-win：为同一个 VM 按需再预留一个 4 GiB 的独立数据窗（可选）。
    * 只在后端支持同一进程共享 4 GiB 窗口表（[4 GiB, 512 GiB)）时实现：WDDM
    * 从共用池里选一个空闲的 4 GiB 对齐整窗向 VidMm 预留，记在 VM 自己持有的
    * 窗口数组里（VM 销毁时归还，不占着表项不放），写回 [*out_start,
    * *out_start + *out_size)。首窗（VM 建时的显式 VA 堆）保持不动。退路区间
    * （[1 GiB, 4 GiB) 单窗）、没有预留入口、或非 WDDM 后端返回
    * PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED；窗口表满返回
    * PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED；其它失败返回 PAN_KMOD_VM_ADD_WINDOW_FAILED。
    * 失败不改变已有首窗与已持有的数据窗。 */
   int (*vm_add_va_window)(struct pan_kmod_vm *vm, uint64_t *out_start,
                           uint64_t *out_size);

   /* rk3588gpu-win：本设备当前是否具备按需增配 4 GiB 数据窗的能力（可选；没有
    * 这个入口的后端按 false）。用于 physical device 上报 memoryHeaps 容量时
    * 判断能否把额外数据窗算进单设备最大可达 VA：没有预留入口（运行时回调
    * 缺失）、退回 [1 GiB, 4 GiB) 单窗、或非 WDDM 时返回 false，heap 按单首窗
    * 容量裁剪。窗口池被同进程别处占满属运行时动态状态，不由此判断。 */
   bool (*dev_can_add_va_windows)(struct pan_kmod_dev *dev);
};

/* pan_kmod_vm_add_va_window() 的失败码（成功回 0） */
#define PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED (-1)
#define PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED   (-2)
#define PAN_KMOD_VM_ADD_WINDOW_FAILED      (-3)

/* KMD information. */
struct pan_kmod_driver {
   /* KMD version. */
   struct {
      uint32_t major;
      uint32_t minor;
   } version;
};

static inline bool
pan_kmod_driver_version_at_least(const struct pan_kmod_driver *driver,
                                 uint32_t major, uint32_t minor)
{
   if (driver->version.major < major)
      return false;

   if (driver->version.major > major)
      return true;

   return driver->version.minor >= minor;
}

enum pan_kmod_bo_sync_type {
   PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH,
   PAN_KMOD_BO_SYNC_CPU_CACHE_FLUSH_AND_INVALIDATE,
};

/* Used to queue BO sync operations. */
struct pan_kmod_deferred_bo_sync {
   struct pan_kmod_bo *bo;
   uint64_t start;
   uint64_t size;
   enum pan_kmod_bo_sync_type type;
   /* rk3588gpu-win：这一段在 CPU 映射的起点，即 bo_offset 对齐到缓存粒度之后的
    * 那一字节的地址。用户态自己维护的后端（有 util 缓存操作）不用它；WDDM 后端把
    * 排队的操作交给内核时按它取地址（Escape 0xE12，见 pan_wddm_kmod.c 的
    * wddm_flush_bo_map_syncs），Windows 上用户态一条缓存指令都不执行。BO 解除映射
    * 之前先把这个队列交空，所以出队时这个地址仍有效。 */
   void *cpu_ptr;
};

/* Device object. */
struct pan_kmod_dev {
   /* FD attached to the device. */
   int fd;

   /* Device flags. */
   uint32_t flags;

   /* KMD backing this device. */
   struct pan_kmod_driver driver;

   /* KMD-agnostic device properties. */
   struct pan_kmod_dev_props props;

   /* kmod backend ops assigned at device creation. */
   const struct pan_kmod_ops *ops;

   /* DRM prime import returns the handle of a pre-existing GEM if we are
    * importing an object that was created by us or previously imported.
    * We need to make sure we return the same pan_kmod_bo in that case,
    * otherwise freeing one pan_kmod_bo will make all other BOs sharing
    * the same handle invalid.
    */
   struct {
      struct util_sparse_array array;
      simple_mtx_t lock;
   } handle_to_bo;

   /* Pending BO syncs. */
   struct {
      bool user_cache_ops_pending;
      struct util_dynarray array;
      simple_mtx_t lock;
   } pending_bo_syncs;

   /* Allocator attached to the device. */
   const struct pan_kmod_allocator *allocator;

   /* User private data. Use pan_kmod_dev_{set,get}_user_priv() to access it. */
   void *user_priv;
};

#define pan_kmod_ioctl(fd, op, arg)                                          \
   ({                                                                        \
      MESA_TRACE_SCOPE("pan_kmod_ioctl op=" #op);                            \
      drmIoctl(fd, op, arg);                                                 \
   })

struct pan_kmod_dev *
pan_kmod_dev_create(int fd, uint32_t flags,
                    const struct pan_kmod_allocator *allocator);

void pan_kmod_dev_destroy(struct pan_kmod_dev *dev);

static inline struct pan_kmod_va_range
pan_kmod_dev_query_user_va_range(const struct pan_kmod_dev *dev)
{
   if (dev->ops->dev_query_user_va_range)
      return dev->ops->dev_query_user_va_range(dev);

   return (struct pan_kmod_va_range){
      .start = 0,
      .size = 1ull << MMU_FEATURES_VA_BITS(dev->props.mmu_features),
   };
}

static inline void
pan_kmod_dev_set_user_priv(struct pan_kmod_dev *dev, void *data)
{
   dev->user_priv = data;
}

static inline void *
pan_kmod_dev_get_user_priv(struct pan_kmod_dev *dev)
{
   return dev->user_priv;
}

struct pan_kmod_bo *pan_kmod_bo_alloc(struct pan_kmod_dev *dev,
                                      struct pan_kmod_vm *exclusive_vm,
                                      uint64_t size, uint32_t flags);

/* 同 pan_kmod_bo_alloc()，另把失败的原因交给调用方。返回 NULL 时 *why 是原因
 * （后端没有填写时是 PAN_KMOD_ALLOC_FAIL_UNKNOWN）成功时 *why 全 0。why 可以是
 * NULL。需要按原因选错误码或写日志的调用方用这个入口。 */
struct pan_kmod_bo *pan_kmod_bo_alloc_why(struct pan_kmod_dev *dev,
                                          struct pan_kmod_vm *exclusive_vm,
                                          uint64_t size, uint32_t flags,
                                          struct pan_kmod_alloc_failure *why);

static inline struct pan_kmod_bo *
pan_kmod_bo_get(struct pan_kmod_bo *bo)
{
   if (!bo)
      return NULL;

   ASSERTED int32_t refcnt = p_atomic_inc_return(&bo->refcnt);

   /* If refcnt was zero before our increment, we're in trouble. */
   assert(refcnt > 1);

   return bo;
}

void pan_kmod_bo_put(struct pan_kmod_bo *bo);

static inline void *
pan_kmod_bo_cmdxchg_user_priv(struct pan_kmod_bo *bo, void *old_data,
                              void *new_data)
{
   return (void *)p_atomic_cmpxchg((uintptr_t *)&bo->user_priv,
                                   (uintptr_t)old_data, (uintptr_t)new_data);
}

static inline void
pan_kmod_bo_set_user_priv(struct pan_kmod_bo *bo, void *data)
{
   bo->user_priv = data;
}

static inline void *
pan_kmod_bo_get_user_priv(const struct pan_kmod_bo *bo)
{
   return bo->user_priv;
}

struct pan_kmod_bo *pan_kmod_bo_import(struct pan_kmod_dev *dev, int fd,
                                       uint32_t flags);

#ifdef PAN_WDDM
/* rk3588gpu-win：WDDM 分配句柄导入（实现在 pan_kmod.c 的 PAN_WDDM 分支；上方
 * DRM 版的 PAN_WDDM 变体——句柄是 D3DKMT 分配句柄不是 dmabuf fd，多带 size 与
 * 归属）。按句柄去重：同一 h_allocation 重复导入回同一个 pan_kmod_bo 并加引用
 * （dev->handle_to_bo + 锁，同 DRM 分支； 定 3 禁按 hAllocation 开稠密
 * 数组），重复导入以首次的归属为准。放引用一律 pan_kmod_bo_put；最后一次放
 * 触发 bo_free、按归属销毁（owned=true 自有 = 创建方 → Deallocate2 按
 * h_rt_resource；false 借来 = 打开方 → 只 Unlock2，不销毁分配、不显式 Free
 * GPU VA）。h_allocation == 0 或 size == 0 → NULL 且不留表项。
 * 调用方须保证最后一次 pan_kmod_bo_put 落在运行时句柄仍有效时（自有：
 * hRTResource 未被运行时回收；借来：打开侧分配句柄未被运行时关），即
 * pfnDestroyResource 返回前（验收方案 4）。
 * 调用方是 gallium panfrost_bo_import（PAN_WDDM 分支）PanVK 的
 * pan_kmod_bo_import 调用点不受影响（PAN_WDDM 下仍早退回 NULL）。
 * flags 恒加 PAN_KMOD_BO_FLAG_IMPORTED；打开方能从分配私有数据判定"只能放在
 * 扫描段"时再加 PAN_KMOD_BO_FLAG_SCANOUT_ONLY（驻留管理按它取固定宽限期，
 * 自有导入改为借来时读同一个标志）分配的驻留归 D3D12 运行时管时再加
 * PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY（第一次映射不驻留）。 */
struct pan_kmod_bo *pan_kmod_bo_import_wddm(struct pan_kmod_dev *dev,
                                            uint32_t h_allocation, uint64_t size,
                                            bool owned, void *h_rt_resource,
                                            uint32_t flags);

/* 按共享句柄打开之后的导入：同 pan_kmod_bo_import_wddm 的借来档（flags 0），
 * 另外在同一段 handle_to_bo.lock 内决定这次是否新建 BO。新建时 *created 为真，
 * BO 改成打开档并记下这次打开的资源、键控互斥与同步对象三个句柄（最后一次放时
 * 关掉它们）同一分配本进程已经导入过时 *created 为假，回已有的 BO 并加引用，
 * 这次打开的三个句柄归调用方关。用途：两个线程同时打开同一共享资源时，不能在
 * 锁外按引用数猜哪一方是新建的（两方都可能读到 2，都把自己的打开关掉）。
 * 失败回 NULL，*created 为假，不留表项。 */
struct pan_kmod_bo *pan_kmod_bo_import_wddm_opened(struct pan_kmod_dev *dev,
                                                   uint32_t h_allocation,
                                                   uint64_t size,
                                                   uint32_t h_resource,
                                                   uint32_t h_keyed_mutex,
                                                   uint32_t h_sync_object,
                                                   bool *created);

/* 放弃一次自有导入对分配的归属，交还调用方。用途：pan_kmod_bo_import_wddm 以
 * owned=true 导入成功、下一步失败（例如 GPU VA 映射失败）时，调用方要整体按失败
 * 处理并自己收回这块分配（前端显式 Deallocate）不放弃的话，接着那次
 * pan_kmod_bo_put 会按 h_rt_resource 再销毁一次，同一分配销毁两次。
 * 只在调用方持有唯一引用、且这块 BO 是自有导入时改为借来（之后最后一次放只
 * Unlock2），回 true；还有别的引用（同一句柄的重复导入命中，分配仍在别处使用）
 * 或不是自有导入时不改，回 false，调用方仍然 put。判断在 handle_to_bo.lock 下做，
 * 与导入命中时加引用互斥。 */
bool pan_kmod_bo_disown_wddm(struct pan_kmod_bo *bo);
#endif

static inline int
pan_kmod_bo_export(struct pan_kmod_bo *bo)
{
#ifdef PAN_WDDM
   /* rk3588gpu-win：Windows 没有 PRIME / dmabuf fd，不引用 drmPrimeHandleToFD
    * （gallium 经 pan_bo.c 可达，链接期无定义）回 -1，口径同下面 drm 失败。
    * PanVK 唯一调用点（panvk_device_memory.c）已在 PAN_WDDM 下先 return。 */
   mesa_loge("pan_kmod_bo_export: no PRIME fd export on Windows");
   return -1;
#else
   int fd;

   if (drmPrimeHandleToFD(bo->dev->fd, bo->handle, DRM_CLOEXEC | DRM_RDWR,
                          &fd)) {
      mesa_loge("drmPrimeHandleToFD() failed (err=%d)", errno);
      return -1;
   }

   if (bo->dev->ops->bo_export && bo->dev->ops->bo_export(bo, fd)) {
      close(fd);
      return -1;
   }

   bo->flags |= PAN_KMOD_BO_FLAG_EXPORTED;
   return fd;
#endif
}

static inline bool
pan_kmod_bo_wait(struct pan_kmod_bo *bo, int64_t timeout_ns,
                 bool for_read_only_access)
{
   return bo->dev->ops->bo_wait(bo, timeout_ns, for_read_only_access);
}

static inline void
pan_kmod_bo_make_evictable(struct pan_kmod_bo *bo)
{
   if (bo->dev->ops->bo_make_evictable)
      bo->dev->ops->bo_make_evictable(bo);
}

static inline bool
pan_kmod_bo_make_unevictable(struct pan_kmod_bo *bo)
{
   if (bo->dev->ops->bo_make_unevictable)
      return bo->dev->ops->bo_make_unevictable(bo);

   return true;
}

static inline void *
pan_kmod_bo_mmap(struct pan_kmod_bo *bo, off_t bo_offset, size_t size, int prot,
                 int flags, void *host_addr)
{
   /* Don't bother trying an mmap() if it's not allowed. */
   if (bo->flags & PAN_KMOD_BO_FLAG_NO_MMAP)
      return MAP_FAILED;

   if ((uint64_t)bo_offset + (uint64_t)size > bo->size)
      return MAP_FAILED;

   /* rk3588gpu-win：后端私有映射入口（WDDM = Lock2/Unlock2），优先于
    * mmap-offset 老路；其它后端没挂，走原路径 */
   if (bo->dev->ops->bo_mmap)
      return bo->dev->ops->bo_mmap(bo, bo_offset, size, prot, flags, host_addr);

#ifdef PAN_WDDM
   /* rk3588gpu-win：mmap-offset 老路（os_mmap）在 Windows 无实现（W1 退役，
    *   #8）。Windows 唯一后端 WDDM 挂 bo_mmap op（Lock2），上面已
    * return；走到这里 = 后端没挂 bo_mmap，按映射失败上报。 */
   return MAP_FAILED;
#else
   off_t mmap_offset = bo->dev->ops->bo_get_mmap_offset(bo);
   if (mmap_offset < 0)
      return MAP_FAILED;

   host_addr = os_mmap(host_addr, size, prot, flags, bo->dev->fd,
                       mmap_offset + bo_offset);
   if (host_addr == MAP_FAILED)
      mesa_loge("mmap(..., size=%zu, prot=%d, flags=0x%x) failed: %s",
                size, prot, flags, strerror(errno));

   return host_addr;
#endif
}

/* rk3588gpu-win：pan_kmod_bo_mmap 的配对拆除。后端挂了 bo_mmap op（WDDM =
 * Lock2 整 BO 缓存映射）时映射随 bo_free 的 Unlock2 回收，这里
 * no-op 返回 0；其它后端走 os_munmap 老路。
 * 返回 0 = 成功，与 os_munmap 同口径（调用点的 ASSERTED ret/assert 照旧）。 */
static inline int
pan_kmod_bo_munmap(struct pan_kmod_bo *bo, void *addr, size_t size)
{
   if (bo->dev->ops->bo_mmap)
      return 0;

#ifdef PAN_WDDM
   /* rk3588gpu-win：os_munmap 老路在 Windows 无实现（同 pan_kmod_bo_mmap）
    * WDDM 后端不会走到，走到 = 后端没挂 bo_mmap，按失败上报。 */
   return -1;
#else
   return os_munmap(addr, size);
#endif
}

static inline bool
pan_kmod_can_sync_bo_map_from_userland(struct pan_kmod_dev *dev)
{
   return util_has_cache_ops() &&
          !(dev->flags & PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL);
}

void pan_kmod_queue_bo_map_sync(struct pan_kmod_bo *bo, uint64_t bo_offset,
                                void *cpu_ptr, uint64_t range,
                                enum pan_kmod_bo_sync_type type);

void pan_kmod_flush_bo_map_syncs(struct pan_kmod_dev *dev);

static inline void
pan_kmod_set_bo_label(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo, const char *label)
{
   if (dev->ops->bo_set_label)
      dev->ops->bo_set_label(dev, bo, label);
}

static inline uint64_t
pan_kmod_bo_size(struct pan_kmod_bo *bo)
{
   return bo->size;
}

static inline uint32_t
pan_kmod_bo_handle(struct pan_kmod_bo *bo)
{
   return bo->handle;
}

static inline struct pan_kmod_vm *
pan_kmod_vm_create(struct pan_kmod_dev *dev, uint32_t flags, uint64_t va_start,
                   uint64_t va_range)
{
   return dev->ops->vm_create(dev, flags, va_start, va_range);
}

static inline void
pan_kmod_vm_destroy(struct pan_kmod_vm *vm)
{
   vm->dev->ops->vm_destroy(vm);
}

static inline int
pan_kmod_vm_bind(struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode,
                 struct pan_kmod_vm_op *ops, uint32_t op_count)
{
   return vm->dev->ops->vm_bind(vm, mode, ops, op_count);
}

/* 本设备当前是否具备按需增配 4 GiB 数据窗的能力（见
 * pan_kmod_ops.dev_can_add_va_windows）。没有该入口的后端回 false。 */
static inline bool
pan_kmod_dev_can_add_va_windows(struct pan_kmod_dev *dev)
{
   if (!dev || !dev->ops->dev_can_add_va_windows)
      return false;

   return dev->ops->dev_can_add_va_windows(dev);
}

/* 为同一个 VM 按需再预留一个 4 GiB 数据窗（见 pan_kmod_ops.vm_add_va_window）。
 * 成功回 0，失败回 PAN_KMOD_VM_ADD_WINDOW_*（非 WDDM 后端没有这个入口，回
 * UNSUPPORTED）。 */
static inline int
pan_kmod_vm_add_va_window(struct pan_kmod_vm *vm, uint64_t *out_start,
                          uint64_t *out_size)
{
   if (!vm || !vm->dev->ops->vm_add_va_window)
      return PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED;

   return vm->dev->ops->vm_add_va_window(vm, out_start, out_size);
}

/* 页表更新：后端没有实现时回 -1（调用方按不可用处理）。 */
static inline int
pan_kmod_vm_update_va(struct pan_kmod_vm *vm,
                      const struct pan_kmod_va_update *update,
                      uint64_t *out_done_fence)
{
   if (!vm || !vm->dev->ops->vm_update_va)
      return -1;

   return vm->dev->ops->vm_update_va(vm, update, out_done_fence);
}

static inline enum pan_kmod_vm_state
pan_kmod_vm_query_state(struct pan_kmod_vm *vm)
{
   if (vm->dev->ops->vm_query_state)
      return vm->dev->ops->vm_query_state(vm);

   return PAN_KMOD_VM_USABLE;
}

static inline uint32_t
pan_kmod_vm_handle(struct pan_kmod_vm *vm)
{
   return vm->handle;
}

static inline uint64_t
pan_kmod_query_timestamp(const struct pan_kmod_dev *dev)
{
   return dev->ops->query_timestamp(dev);
}

/* 一次内核调用（建 BO、映射、CPU 映射等）失败之后，上层用它分辨"设备已移除"
 * 与其它失败：前者要按设备丢失上报，后者按原错误上报。
 *
 * 没有 dev_query_removed 的后端返回假。Linux 的 panfrost 与 panthor 后端属于
 * 这一类：DRM 设备没有"已移除"这个不可恢复的状态可查，GPU 复位后的失效由
 * 组状态与 VM 状态（pan_kmod_vm_query_state）报告。 */
static inline bool
pan_kmod_dev_query_removed(struct pan_kmod_dev *dev)
{
   if (dev && dev->ops->dev_query_removed)
      return dev->ops->dev_query_removed(dev);

   return false;
}

#if defined(__cplusplus)
} // extern "C"
#endif
