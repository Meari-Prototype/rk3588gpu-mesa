/*
 * © Copyright 2019 Alyssa Rosenzweig
 * © Copyright 2019 Collabora, Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef __PAN_BO_H__
#define __PAN_BO_H__

#include <errno.h>
#include <string.h>
#include <time.h>
#include "util/list.h"
#include "util/simple_mtx.h"

#include "pan_bo_sync.h"
#include "pan_pool.h"

#include "kmod/pan_kmod.h"

/* Flags for allocated memory */

/* This memory region is executable */
#define PAN_BO_EXECUTE (1 << 0)

/* This memory region should be lazily allocated and grow-on-page-fault. Must
 * be used in conjunction with INVISIBLE */
#define PAN_BO_GROWABLE (1 << 1)

/* This memory region should not be mapped to the CPU */
#define PAN_BO_INVISIBLE (1 << 2)

/* This region may not be used immediately and will not mmap on allocate
 * (semantically distinct from INVISIBLE, which cannot never be mmaped) */
#define PAN_BO_DELAY_MMAP (1 << 3)

/* BO is shared across processes (imported or exported) and therefore cannot be
 * cached locally */
#define PAN_BO_SHARED (1 << 4)

/* BO might be exported at some point. PAN_BO_SHAREABLE does not imply
 * PAN_BO_SHARED if the BO has not been exported yet */
#define PAN_BO_SHAREABLE (1 << 5)

/* BO 只有 GPU 地址：平铺资源的身份分配，建立时把一段地址向 VidMm 预留，
 * 分配本身不建 CPU 映射。这种 BO 不进缓存、不让出、不建 CPU 映射（kmod 见
 * pan_wddm_kmod_bo_alloc_gpu_va）。它不进批次的 BO 表，没有访问记录可等：GPU
 * 空闲的等待由前端在销毁资源之前完成（panfrost_wddm_tile_wait_idle）。 */
#define PAN_BO_GPU_VA_ONLY (1 << 6)

/* 有上限的复用：这类 BO 每批取一块、提交之后还给缓存，新建与销毁的代价高
 * （WDDM 上每 2 MiB 一条页表更新的分页包）。缓存里同标志、大小合适而仍被 GPU
 * 使用的块达到上限时，申请方等其中最早放入的一块空闲再复用，不再新建（见下文
 * "有上限的复用"）。标志参与缓存的标志比较，这类块只与同类互相复用。目前只有
 * Windows 上每批的大线程栈块带它（pan_job.c 的 panfrost_batch_get_scratchpad）。 */
#define PAN_BO_BOUNDED_REUSE (1 << 7)

/* PAN_BO_BOUNDED_REUSE 要独占一位：缓存取块时按标志的整值比较，放入时按
 * PAN_BO_SHARED 等标志决定进不进缓存。它与别的标志共用一位时，带那个标志的普通 BO
 * 也按有上限的复用取，大线程栈块也带上那个标志的含义（例如与 PAN_BO_SHARED 共用时
 * 不进缓存，每批新建）。 */
static_assert((PAN_BO_BOUNDED_REUSE & (PAN_BO_BOUNDED_REUSE - 1)) == 0 &&
                 (PAN_BO_BOUNDED_REUSE &
                  (PAN_BO_EXECUTE | PAN_BO_GROWABLE | PAN_BO_INVISIBLE |
                   PAN_BO_DELAY_MMAP | PAN_BO_SHARED | PAN_BO_SHAREABLE |
                   PAN_BO_GPU_VA_ONLY)) == 0,
              "PAN_BO_BOUNDED_REUSE must be a bit of its own");

/* GPU access flags */

/* BO is either shared (can be accessed by more than one GPU batch) or private
 * (reserved by a specific GPU job). */
#define PAN_BO_ACCESS_PRIVATE (0 << 0)
#define PAN_BO_ACCESS_SHARED  (1 << 0)

/* BO is being read/written by the GPU */
#define PAN_BO_ACCESS_READ  (1 << 1)
#define PAN_BO_ACCESS_WRITE (1 << 2)
#define PAN_BO_ACCESS_RW    (PAN_BO_ACCESS_READ | PAN_BO_ACCESS_WRITE)

/* BO is accessed by the vertex/tiler job. */
#define PAN_BO_ACCESS_VERTEX_TILER (1 << 3)

/* BO is accessed by the fragment job. */
#define PAN_BO_ACCESS_FRAGMENT (1 << 4)

typedef uint8_t pan_bo_access;

struct panfrost_device;

struct panfrost_bo {
   /* Must be first for casting */
   struct list_head bucket_link;

   /* Used to link the BO to the BO cache LRU list. */
   struct list_head lru_link;

   /* Store the time this BO was use last, so the BO cache logic can evict
    * stale BOs.
    */
   time_t last_used;

   /* Atomic reference count */
   int32_t refcnt;

   /* Kernel representation of a buffer object. */
   struct pan_kmod_bo *kmod_bo;

   struct panfrost_device *dev;

   /* Mapping for the entire object (all levels) */
   struct pan_ptr ptr;

   uint32_t flags;

   /* Combination of PAN_BO_ACCESS_{READ,WRITE} flags encoding pending
    * GPU accesses to this BO. Useful to avoid calling the WAIT_BO ioctl
    * when the BO is idle.
    */
   uint32_t gpu_access;

   /* Driver-provided human-readable description of the BO for debugging.
    * Consists of a BO name and optional additional information, like
    * pixel format or buffer modifiers.
    */
   const char *label;
#ifdef _WIN32
   /* batch->bos 与 dev->bo_slot_map 的下标（pan_device.h 的 bo_slots） */
   uint32_t slot;
   /* GPU 访问记录：每个提交上下文一项（pan_bo_sync.h）。sync_lock 只保护 sync，
    * 是最内层的锁：持锁时只读栅栏的当前值、增减持有者的引用计数（减到 0 的
    * 放在锁外做），不等待、不取别的锁。BO 在缓存里时记录照样保留，取出与淘汰
    * 按它判空闲。 */
   simple_mtx_t sync_lock;
   struct pan_bo_sync sync;
#endif
};

static inline size_t
panfrost_bo_size(struct panfrost_bo *bo)
{
   return bo->kmod_bo->size;
}

static inline size_t
panfrost_bo_handle(struct panfrost_bo *bo)
{
   return bo->kmod_bo->handle;
}

struct panfrost_bo *panfrost_bo_from_kmod_bo(struct panfrost_device *dev,
                                             struct pan_kmod_bo *kmod_bo);

/* 导入的、CPU 映射不了的分配（导入模板带 PIPE_RESOURCE_FLAG_UNMAPPABLE）。
 * 这种 BO 不建 CPU 映射，资源的映射与拷贝经 GPU 与暂存资源。 */
static inline bool
pan_bo_is_unmappable_import(const struct panfrost_bo *bo)
{
   const uint32_t mask = PAN_KMOD_BO_FLAG_IMPORTED | PAN_KMOD_BO_FLAG_NO_MMAP;

   return bo && bo->kmod_bo && (bo->kmod_bo->flags & mask) == mask;
}

/* 缓存里的 BO 与 kmod 的"可驱逐"钩子的约定。
 *
 * - 放入（panfrost_bo_cache_put）：先清这一层的 CPU 指针 `ptr.cpu`，再调
 *   pan_kmod_bo_make_evictable。WDDM 后端在那里让出闲置的大 BO（阈值见
 *   rk3588gpu-win/docs/d3d-umd/resources/offer-reclaim/README.md），让出前后 kmod 的那层
 *   CPU 映射一律失效，所以 ptr.cpu 不能留。
 * - 取出（panfrost_bo_cache_fetch）：调 pan_kmod_bo_make_unevictable 收回。
 *   返回 false 时这块 BO 直接释放；返回 true 时内容可能是 VidMm 丢弃过的，一律当
 *   新分配的 BO 用——缓存从不保证 BO 的内容。
 */

/* BO 缓存的取出与过期淘汰判定。
 *
 * 这些判定抽成纯函数，pan_bo.c 的遍历与单测（pan_bo_cache_test.c）调用同一份，
 * 避免驱动与测试各写一套规则。
 *
 * "GPU 是否已用完"由 panfrost_bo_wait(entry, 0, true) 回答：Windows 上逐项读 BO
 * 访问记录里各上下文提交栅栏的 CPU 可读值（pan_bo_sync.h），任一项没到点就是忙；
 * 超时 0 只读值，不进内核，可以在 bo_cache.lock 内调。取出判定只在 idle 为真时才
 * 允许把 BO 交出去；要阻塞等的那一块先摘出缓存、放锁之后再等
 * （panfrost_bo_cache_after_wait）。
 */

/* 放入判定：一块 BO 的引用归零之后进不进缓存。
 *
 * WDDM 后端把进缓存的 BO 让出给 VidMm，取出时收回。VidMm 丢弃过内容的块，收回
 * 之后由 VidMm 在分页队列上重新提交后备页并重新驻留；这一步没有调用方可以接
 * 返回值，失败时系统把设备置成错误态，设备上的全部上下文作废。新建的分配则
 * 每一步（建分配、映射、驻留）都有返回码，失败只是这一次分配失败。重新驻留的
 * 量随块的大小增长，因此超过上限的块不进缓存，引用归零时直接销毁，下一次申请
 * 走新建。开发板实测：同一进程里新建的两块 1073741824 字节的图像 BO 读写正常；
 * 它们进缓存、被让出、被丢弃、再收回复用之后，第一次提交就使设备进入错误态。
 *
 * 上限的缺省值取 GPU 内核驱动报告的光圈段提交额度 256 MiB：单块超过它的 BO
 * 让出后一定排在 VidMm 丢弃的前列，留在缓存里也换不回复用。
 * 环境变量 PAN_BO_CACHE_MAX_BYTES 改上限，0 = 不设上限。只在 Windows 上生效。 */
#define PANFROST_BO_CACHE_MAX_BYTES_ENV     "PAN_BO_CACHE_MAX_BYTES"
#define PANFROST_BO_CACHE_MAX_BYTES_DEFAULT (256ull * 1024ull * 1024ull)

enum panfrost_bo_cache_put_action {
   /* 进缓存（WDDM 后端按让出阈值决定让不让出） */
   PANFROST_BO_CACHE_PUT_CACHE = 0,
   /* 超过上限：不进缓存，直接销毁 */
   PANFROST_BO_CACHE_PUT_FREE_LARGE,
};

static inline enum panfrost_bo_cache_put_action
panfrost_bo_cache_put_action(uint64_t size, uint64_t max_bytes)
{
   if (max_bytes != 0 && size > max_bytes)
      return PANFROST_BO_CACHE_PUT_FREE_LARGE;

   return PANFROST_BO_CACHE_PUT_CACHE;
}

/* 解析上限的环境变量取值。没设或空串用缺省值；首字符不是数字、带尾巴或溢出
 * 也用缺省值，并把 *bad 置真，由调用方写一次原因。十进制，或 0x 开头的十六
 * 进制；前导 0 按十进制读。 */
static inline uint64_t
panfrost_bo_cache_parse_max_bytes(const char *env, bool *bad)
{
   uint64_t value = 0;
   unsigned base = 10;
   const char *p = env;

   *bad = false;
   if (env == NULL || env[0] == '\0')
      return PANFROST_BO_CACHE_MAX_BYTES_DEFAULT;

   if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
      base = 16;
      p += 2;
   }

   if (*p == '\0') {
      *bad = true;
      return PANFROST_BO_CACHE_MAX_BYTES_DEFAULT;
   }

   for (; *p != '\0'; p++) {
      unsigned digit;

      if (*p >= '0' && *p <= '9')
         digit = (unsigned)(*p - '0');
      else if (base == 16 && *p >= 'a' && *p <= 'f')
         digit = (unsigned)(*p - 'a') + 10;
      else if (base == 16 && *p >= 'A' && *p <= 'F')
         digit = (unsigned)(*p - 'A') + 10;
      else {
         *bad = true;
         return PANFROST_BO_CACHE_MAX_BYTES_DEFAULT;
      }

      if (value > (UINT64_MAX - digit) / base) {
         *bad = true;
         return PANFROST_BO_CACHE_MAX_BYTES_DEFAULT;
      }
      value = value * base + digit;
   }

   return value;
}

/* 桶里一个条目的判定结果 */
enum panfrost_bo_cache_entry_action {
   /* 尺寸够、标志相同、GPU 已用完，可以取 */
   PANFROST_BO_CACHE_ENTRY_TAKE = 0,
   /* 尺寸不够，看下一个 */
   PANFROST_BO_CACHE_ENTRY_SKIP_SIZE,
   /* 尺寸够但标志不符，看下一个 */
   PANFROST_BO_CACHE_ENTRY_SKIP_FLAGS,
   /* 尺寸与标志都合适，但 GPU 还在用 */
   PANFROST_BO_CACHE_ENTRY_BUSY,
};

static inline enum panfrost_bo_cache_entry_action
panfrost_bo_cache_entry_action(size_t entry_size, uint32_t entry_flags,
                               size_t want_size, uint32_t want_flags, bool idle)
{
   if (entry_size < want_size)
      return PANFROST_BO_CACHE_ENTRY_SKIP_SIZE;

   if (entry_flags != want_flags)
      return PANFROST_BO_CACHE_ENTRY_SKIP_FLAGS;

   if (!idle)
      return PANFROST_BO_CACHE_ENTRY_BUSY;

   return PANFROST_BO_CACHE_ENTRY_TAKE;
}

/* 扫一个桶时累计的条数，交给下面的纯函数判"为什么没取中" */
struct panfrost_bo_cache_scan {
   unsigned entries;     /* 桶里的条目数 */
   unsigned busy;        /* 大小、标志都合适但 GPU 还在用 */
   unsigned wrong_flags; /* 够大但标志不符 */
   unsigned too_small;   /* 不够大 */
};

enum panfrost_bo_cache_miss_reason {
   PANFROST_BO_CACHE_MISS_NONE = 0,
   /* 桶里一个条目都没有 */
   PANFROST_BO_CACHE_MISS_BUCKET_EMPTY,
   /* 有大小、标志合适的块，但 GPU 还在用 */
   PANFROST_BO_CACHE_MISS_BUSY,
   /* 有够大的块，但标志不符 */
   PANFROST_BO_CACHE_MISS_FLAGS,
   /* 有块但都不够大 */
   PANFROST_BO_CACHE_MISS_OTHER,
};

static inline enum panfrost_bo_cache_miss_reason
panfrost_bo_cache_miss_from_scan(const struct panfrost_bo_cache_scan *scan)
{
   if (scan->entries == 0)
      return PANFROST_BO_CACHE_MISS_BUCKET_EMPTY;

   if (scan->busy)
      return PANFROST_BO_CACHE_MISS_BUSY;

   if (scan->wrong_flags)
      return PANFROST_BO_CACHE_MISS_FLAGS;

   return PANFROST_BO_CACHE_MISS_OTHER;
}

/* 只有"大小、标志都合适但忙"这一种未中值得等；桶里没有或不合适当场新建 */
static inline bool
panfrost_bo_cache_miss_can_wait(enum panfrost_bo_cache_miss_reason reason)
{
   return reason == PANFROST_BO_CACHE_MISS_BUSY;
}

/* 有界阻塞等待的缺省上限与覆盖开关（毫秒）。0 = 不等。只在 Windows 上读：
 * Linux 后端没有"分配几乎不失败"的问题，取不中直接新建。 */
#define PANFROST_BO_CACHE_WAIT_MS_ENV    "PAN_BO_CACHE_WAIT_MS"
#define PANFROST_BO_CACHE_WAIT_MS_DEFAULT 50

/* 非负十进制整数开关的解析，def 是缺省值。没设、空串用缺省值；首字符不是数字、
 * 带尾巴或溢出也用缺省值，并把 *bad 置真（由调用方写一次原因）。再大也不让
 * 毫秒到纳秒的换算溢出（钳到 INT64_MAX / 1000000）。 */
static inline int64_t
panfrost_bo_cache_parse_count(const char *env, int64_t def, bool *bad)
{
   unsigned long long value;
   char *end = NULL;

   *bad = false;
   if (env == NULL || env[0] == '\0')
      return def;

   if (env[0] < '0' || env[0] > '9') {
      *bad = true;
      return def;
   }

   errno = 0;
   value = strtoull(env, &end, 10);
   if (end == env || *end != '\0' || errno == ERANGE) {
      *bad = true;
      return def;
   }

   if (value > (unsigned long long)(INT64_MAX / 1000000ll))
      value = (unsigned long long)(INT64_MAX / 1000000ll);

   return (int64_t)value;
}

/* PAN_BO_CACHE_WAIT_MS 的解析，返回毫秒。 */
static inline int64_t
panfrost_bo_cache_parse_wait_ms(const char *env, bool *bad)
{
   return panfrost_bo_cache_parse_count(
      env, (int64_t)PANFROST_BO_CACHE_WAIT_MS_DEFAULT, bad);
}

/* 候选块的完成点是否已经提交给内核：point 是这块 BO 访问记录里最大的读写点，
 * submitted_max 是该时间线上已排进内核信号包的最大点。点大于它时，这个点的
 * 信号包还没交给内核，在下次提交刷新之前栅栏永远读不到它——等了也白等，
 * 不如直接新建（上游在"取不中就新建"上同样不等）。点 0 = 没有可等的工作。 */
static inline bool
panfrost_bo_cache_point_submitted(uint64_t point, uint64_t submitted_max)
{
   return point <= submitted_max;
}

/* 有上限的复用（带 PAN_BO_BOUNDED_REUSE 的 BO，只在 Windows 上生效）。
 *
 * 每批取一块、提交之后放回缓存的大块，在提交积压时都处于"GPU 还在用"：每个在途
 * 的批各占一块，块数随积压增长。开发板实测（投屏，每块 79691776 字节的线程栈块）：
 * 提交排队约 5 s，约一半的取块等满 PAN_BO_CACHE_WAIT_MS 后新建，20 s 内新建 27 块，
 * 缓存里积到 28 块约 2.1 GB；每块的建立与销毁各约 40 个分页包，分页包又招来抢占。
 * 上游在同一处遇忙就新建，Linux 上新建一块只是一次 ioctl，没有这个代价。
 *
 * 规则：非阻塞那一趟取不中、原因是忙时，数缓存里同标志、大小合适而仍忙的块
 * （这类块提交之后就回缓存，在途的块都在缓存里）。
 *   - 少于上限：照普通块处理，等 PAN_BO_CACHE_WAIT_MS，等不到新建；
 *   - 达到上限：等其中最早放入的一块空闲，最多 PAN_BO_CACHE_BOUNDED_WAIT_MS；
 *     等到就复用。申请方（提交线程）在这段时间里阻塞，在途的批因此不超过上限；
 *   - 达到上限而没等到（超时、设备丢失、候选块的完成点没提交给内核或等待被关掉）：
 *     新建一块，块数超过上限，写一行原因并计数。申请不因上限而失败。
 * 上限按块数计，总量是上限乘块的大小（79691776 字节的块、缺省上限时 304 MiB）。
 * 同一设备的两个线程同时判定为"少于上限"时会各建一块，块数可以多出一块。
 *
 * 上限的缺省值 4 没有规范出处，是可调参数。来由：开发板实测抢占时硬件队列里同一
 * 进程有 2 个提交，再加正在建的一批与一块余量；投屏一帧约 4 批。0 = 不设上限。
 * 等待的缺省值 2000 ms 取系统判定 GPU 超时的缺省时间 TdrDelay（2 秒）
 * [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/tdr-registry-keys.md]：
 * 已提交的一批执行超过这个时间系统即按超时复位，再等没有意义。它同样是可调参数：
 * 排在别的进程的提交之后的时间不计入 TdrDelay，正常的块可能等得更久。0 = 不等。 */
#define PANFROST_BO_CACHE_BOUNDED_MAX_ENV         "PAN_BO_CACHE_BOUNDED_MAX"
#define PANFROST_BO_CACHE_BOUNDED_MAX_DEFAULT     4
#define PANFROST_BO_CACHE_BOUNDED_WAIT_MS_ENV     "PAN_BO_CACHE_BOUNDED_WAIT_MS"
#define PANFROST_BO_CACHE_BOUNDED_WAIT_MS_DEFAULT 2000

/* 是否达到上限。busy_blocks 是缓存里同标志、大小合适而仍忙的块数
 *（panfrost_bo_cache_fetch_core 的 scan.busy）。 */
static inline bool
panfrost_bo_cache_bounded_at_limit(uint32_t flags, unsigned busy_blocks,
                                   uint64_t max_blocks)
{
   return (flags & PAN_BO_BOUNDED_REUSE) && max_blocks != 0 &&
          busy_blocks >= max_blocks;
}

/* 非阻塞那一趟取不中、原因是忙之后怎么做 */
enum panfrost_bo_cache_busy_action {
   /* 这一种等待被关掉（上限为 0 ms）：不等，新建 */
   PANFROST_BO_CACHE_BUSY_NEW_NO_WAIT = 0,
   /* 候选块的完成点没提交给内核：等不到，不等，新建 */
   PANFROST_BO_CACHE_BUSY_NEW_UNSUBMITTED,
   /* 在锁外等候选块，最多 timeout_ns；没等到新建 */
   PANFROST_BO_CACHE_BUSY_WAIT,
};

struct panfrost_bo_cache_busy_plan {
   enum panfrost_bo_cache_busy_action action;
   /* 带 PAN_BO_BOUNDED_REUSE 的块达到了上限。此时不是 WAIT、或 WAIT 没等到，
    * 新建的那一块就超过上限 */
   bool at_limit;
   /* WAIT 的等待上限 */
   int64_t timeout_ns;
};

/* 判定次序：先按是否达到上限选等待上限（达到取 bounded_wait_ns，否则取
 * wait_ns），上限为 0 即不等；再看候选块的完成点是否已提交
 *（panfrost_bo_cache_point_submitted），没提交不等；其余等待。读不到候选块时
 * point 与 submitted_max 都传 0，按已提交处理。 */
static inline struct panfrost_bo_cache_busy_plan
panfrost_bo_cache_plan_busy(uint32_t flags, unsigned busy_blocks,
                            uint64_t max_blocks, int64_t wait_ns,
                            int64_t bounded_wait_ns, uint64_t point,
                            uint64_t submitted_max)
{
   struct panfrost_bo_cache_busy_plan plan;

   plan.at_limit =
      panfrost_bo_cache_bounded_at_limit(flags, busy_blocks, max_blocks);
   plan.timeout_ns = plan.at_limit ? bounded_wait_ns : wait_ns;

   if (plan.timeout_ns <= 0)
      plan.action = PANFROST_BO_CACHE_BUSY_NEW_NO_WAIT;
   else if (!panfrost_bo_cache_point_submitted(point, submitted_max))
      plan.action = PANFROST_BO_CACHE_BUSY_NEW_UNSUBMITTED;
   else
      plan.action = PANFROST_BO_CACHE_BUSY_WAIT;

   return plan;
}

/* 过期淘汰的秒数：最近 2 秒用过的不淘汰。上游用 <= 2 而不是 <= 1，是因为只
 * 比较整秒，1～2 秒之间用过的块可能被留下；这里保持同一口径。 */
#define PANFROST_BO_CACHE_STALE_AGE_SECS 2

static inline bool
panfrost_bo_cache_is_stale(int64_t now_sec, int64_t last_used_sec)
{
   return now_sec - last_used_sec > PANFROST_BO_CACHE_STALE_AGE_SECS;
}

enum panfrost_bo_cache_evict_action {
   /* 还年轻，LRU 后面的更年轻，直接停 */
   PANFROST_BO_CACHE_KEEP_RECENT = 0,
   /* 已过期但 GPU 还在用，留着 */
   PANFROST_BO_CACHE_KEEP_BUSY,
   /* 已过期且空闲，可以释放 */
   PANFROST_BO_CACHE_FREE,
};

static inline enum panfrost_bo_cache_evict_action
panfrost_bo_cache_evict_action(int64_t now_sec, int64_t last_used_sec,
                               bool idle)
{
   if (!panfrost_bo_cache_is_stale(now_sec, last_used_sec))
      return PANFROST_BO_CACHE_KEEP_RECENT;

   if (!idle)
      return PANFROST_BO_CACHE_KEEP_BUSY;

   return PANFROST_BO_CACHE_FREE;
}

/* 全部淘汰：设备销毁时 GPU 已经不在，忙的也能放；分配失败这条路径上 GPU 还在
 * 用，只能放空闲的。 */
static inline bool
panfrost_bo_cache_all_evict_can_free(bool idle, bool device_teardown)
{
   return device_teardown || idle;
}

/* 缓存取出时摘出来、在锁外等过的那一块怎么处理。idle = 等到了；reclaimed =
 * WDDM 后端收回让出过的分配成功（pan_kmod_bo_make_unevictable 返回 true）。 */
enum panfrost_bo_cache_wait_outcome {
   /* 等到了、收回了：交给调用方 */
   PANFROST_BO_CACHE_WAIT_TAKE = 0,
   /* 没等到（超时或设备丢失）：放回缓存，调用方新建 */
   PANFROST_BO_CACHE_WAIT_RETURN,
   /* 等到了但收回失败：这块不能再用，释放 */
   PANFROST_BO_CACHE_WAIT_FREE,
};

static inline enum panfrost_bo_cache_wait_outcome
panfrost_bo_cache_after_wait(bool idle, bool reclaimed)
{
   if (!idle)
      return PANFROST_BO_CACHE_WAIT_RETURN;

   return reclaimed ? PANFROST_BO_CACHE_WAIT_TAKE : PANFROST_BO_CACHE_WAIT_FREE;
}

/* 缓存取出的循环（pan_bo.c 的 panfrost_bo_cache_fetch 调它，主机单测
 * pan_bo_cache_test.c 用假后端驱动同一份）。锁、判忙、收回与释放经回调传入：
 *   - lock、unlock：取、放 bo_cache.lock；
 *   - wait：panfrost_bo_wait(bo, timeout_ns, true)，timeout_ns 为 0 时只读栅栏值；
 *   - reclaim：pan_kmod_bo_make_unevictable，返回 false = 收回失败；
 *   - free：panfrost_bo_free，在锁内（扫桶时）或锁外（等过之后）调。
 * 锁内只做判定与摘出：判忙用超时 0。timeout_ns 不为 0 时，第一块"大小、标志都合适
 * 但忙"的从桶与 LRU 摘下、放锁、在锁外等：等待期间别的线程仍然放入与取出。等到
 * 且收回了就交出；等到但收回失败就释放；没等到放回桶头与 LRU 头（last_used 不变，
 * 过期淘汰仍然先看到它）。
 *
 * 普通块扫到第一块合适但忙的就停（上游的做法：最早放入的忙，后面的多半也忙）。
 * 带 PAN_BO_BOUNDED_REUSE 的请求扫完整个桶：scan.busy 是合适而忙的块的总数，
 * 调用方拿它与上限比较；忙块后面有空闲块时取那一块；要等时等的仍是第一块
 *（最早放入的）忙块。 */
struct panfrost_bo_cache_fetch_ops {
   void (*lock)(void *cb);
   void (*unlock)(void *cb);
   bool (*wait)(void *cb, struct panfrost_bo *bo, int64_t timeout_ns);
   bool (*reclaim)(void *cb, struct panfrost_bo *bo);
   void (*free)(void *cb, struct panfrost_bo *bo);
};

struct panfrost_bo_cache_fetch_result {
   /* 交出的块；NULL = 没取中 */
   struct panfrost_bo *bo;
   /* 扫桶的计数，没取中时交给 panfrost_bo_cache_miss_from_scan */
   struct panfrost_bo_cache_scan scan;
   /* 锁外等过、等到并交出 */
   bool wait_hit;
   /* 锁外等过、没等到（超时或设备丢失），块已放回 */
   bool waited_and_failed;
};

static inline void
panfrost_bo_cache_fetch_core(struct list_head *bucket, struct list_head *lru,
                             size_t size, uint32_t flags, int64_t timeout_ns,
                             const struct panfrost_bo_cache_fetch_ops *ops,
                             void *cb,
                             struct panfrost_bo_cache_fetch_result *out)
{
   struct panfrost_bo *busy_entry = NULL;
   struct panfrost_bo *first_busy = NULL;
   const bool wait = timeout_ns != 0;
   const bool bounded = (flags & PAN_BO_BOUNDED_REUSE) != 0;

   memset(out, 0, sizeof(*out));

   ops->lock(cb);
   list_for_each_entry_safe(struct panfrost_bo, entry, bucket, bucket_link) {
      enum panfrost_bo_cache_entry_action action =
         panfrost_bo_cache_entry_action(panfrost_bo_size(entry), entry->flags,
                                        size, flags, true);

      out->scan.entries++;

      if (action == PANFROST_BO_CACHE_ENTRY_SKIP_SIZE) {
         out->scan.too_small++;
         continue;
      }

      if (action == PANFROST_BO_CACHE_ENTRY_SKIP_FLAGS) {
         out->scan.wrong_flags++;
         continue;
      }

      if (!ops->wait(cb, entry, 0)) {
         out->scan.busy++;
         if (bounded) {
            if (!first_busy)
               first_busy = entry;
            continue;
         }
         if (wait) {
            list_del(&entry->bucket_link);
            list_del(&entry->lru_link);
            busy_entry = entry;
         }
         break;
      }

      list_del(&entry->bucket_link);
      list_del(&entry->lru_link);

      /* 收回失败（含分配的内容可能与换入竞争）：这块不能再用，释放，看下一块。
       * 收回成功时内容可能被 VidMm 丢弃过：缓存取出的 BO 本来就不带内容。 */
      if (!ops->reclaim(cb, entry)) {
         ops->free(cb, entry);
         continue;
      }

      out->bo = entry;
      break;
   }
   if (bounded && wait && !out->bo && first_busy) {
      list_del(&first_busy->bucket_link);
      list_del(&first_busy->lru_link);
      busy_entry = first_busy;
   }
   ops->unlock(cb);

   if (!busy_entry)
      return;

   const bool idle = ops->wait(cb, busy_entry, timeout_ns);
   const bool reclaimed = idle && ops->reclaim(cb, busy_entry);

   switch (panfrost_bo_cache_after_wait(idle, reclaimed)) {
   case PANFROST_BO_CACHE_WAIT_TAKE:
      out->bo = busy_entry;
      out->wait_hit = true;
      break;
   case PANFROST_BO_CACHE_WAIT_FREE:
      /* 等到了但不能再用：不算"等超时"，按其它原因的未中 */
      ops->free(cb, busy_entry);
      out->scan.busy = 0;
      break;
   case PANFROST_BO_CACHE_WAIT_RETURN:
      ops->lock(cb);
      list_add(&busy_entry->bucket_link, bucket);
      list_add(&busy_entry->lru_link, lru);
      ops->unlock(cb);
      out->waited_and_failed = true;
      break;
   }
}

/* 引用归零的 BO 怎么收尾。缓存不收的 BO 直接释放；超过缓存上限的大块不进缓存，
 * 先等 GPU 用完再释放。等待在 bo_map_lock 之外做：大块不共享（共享的 BO 缓存
 * 也不收），没有别的导入能在等待期间按句柄找回它。 */
enum panfrost_bo_release_action {
   PANFROST_BO_RELEASE_CACHED = 0,
   PANFROST_BO_RELEASE_FREE,
   PANFROST_BO_RELEASE_WAIT_THEN_FREE,
};

/* 等 GPU 用完这块 BO。wait_readers 为假时只等写它的提交（CPU 要读），为真时也等
 * 读它的提交（CPU 要写、释放或复用）。timeout_ns：0 = 只查一次，INT64_MAX = 不限。
 * 返回 true = 空闲；false = 超时、设备丢失或某个上下文的栅栏饱和。
 * Windows 上按访问记录逐个上下文等（pan_bo_sync.h），只取这块 BO 的 sync_lock。
 * 超时 0 只读栅栏值，可以在任何锁内调；阻塞等待不在 bo_map_lock 与 bo_cache.lock
 * 内调。 */
bool panfrost_bo_wait(struct panfrost_bo *bo, int64_t timeout_ns,
                      bool wait_readers);
void panfrost_bo_reference(struct panfrost_bo *bo);
void panfrost_bo_unreference(struct panfrost_bo *bo);
struct panfrost_bo *panfrost_bo_create(struct panfrost_device *dev, size_t size,
                                       uint32_t flags, const char *label);

#ifdef _WIN32
struct panfrost_fence_holder;
struct util_dynarray;

/* 提交成功之后记一次访问：holder 的上下文在 point 完成的这一批读（write 为假）或
 * 写了这块 BO。记录持 holder 的一个引用。记录已满时先在 CPU 上等任一项完成，
 * 不丢记录；设备丢失时等不到，这一次不记并写一行原因。 */
void panfrost_bo_note_access(struct panfrost_bo *bo,
                             struct panfrost_fence_holder *holder,
                             uint64_t point, bool write);

struct pan_map_wait_note;

/* 映射报忙与读回等待的诊断（pan_resource_map_fail.h）：读这块 BO 的访问记录，把
 * 没到点的项数与第一项（是不是 self 的上下文、等的点、栅栏当前读数）写进 n 的
 * pending、first_self、point、current，其余字段不动。wait_readers 同
 * panfrost_bo_wait。只读栅栏值，不等；取这块 BO 的 sync_lock（最内层的锁），不在
 * 已持这把锁时调。 */
void panfrost_bo_sync_pending_note(struct panfrost_bo *bo,
                                   const struct panfrost_fence_holder *self,
                                   bool wait_readers,
                                   struct pan_map_wait_note *n);

/* 提交之前收集 GPU 一侧要等的点：把这块 BO 上别的上下文尚未到点的读写点并进
 * items（元素是 struct pan_bo_sync_wait_item，同一上下文只留一项、取最大点）。
 * self 是提交方的栅栏持有者，write 表示提交方写这块 BO。新加的项持持有者的一个
 * 引用，用完由 panfrost_bo_wait_set_release 放。返回 false = 内存不足，集合
 * 不完整，调用方不能提交。 */
bool panfrost_bo_collect_gpu_waits(struct panfrost_bo *bo,
                                   struct panfrost_fence_holder *self,
                                   bool write, struct util_dynarray *items);

/* 放掉等待集合里各项持有者的引用并清空集合 */
void panfrost_bo_wait_set_release(struct util_dynarray *items);

/* 只有 GPU 地址的资源的访问记录（panfrost_device 的 gpu_va_sync）。
 * note：提交成功之后调；有这类资源活着时按写记 holder 在 point 完成的这一批。
 * wait：CPU 一侧逐个上下文等记录里的各项，返回 false = 设备丢失或某一项的栅栏
 * 饱和。fini：设备销毁时放掉记录持有的引用。 */
void panfrost_device_note_gpu_va_access(struct panfrost_device *dev,
                                        struct panfrost_fence_holder *holder,
                                        uint64_t point);
bool panfrost_device_wait_gpu_va_idle(struct panfrost_device *dev);
void panfrost_device_gpu_va_sync_fini(struct panfrost_device *dev);
#endif

#ifdef _WIN32
/* 只有 GPU 地址的 BO（平铺资源的身份分配）。size 向上取整到 64 KiB，先在
 * VidMm 里预留一段、再建一块不建 CPU 映射的分配；*out_va 是预留段的起点。
 * 这块 BO 不进缓存、不让出、不能 CPU 映射；GPU 空闲的等待由前端在销毁资源之前
 * 完成。失败返回 NULL，*out_va 为 0（原因由 kmod 那一行写）。 */
struct panfrost_bo *panfrost_bo_create_gpu_va(struct panfrost_device *dev,
                                              size_t size, uint32_t flags,
                                              const char *label,
                                              uint64_t *out_va);
#endif

int panfrost_bo_mmap(struct panfrost_bo *bo);
struct panfrost_bo *panfrost_bo_import(struct panfrost_device *dev, int fd);
#ifdef _WIN32
/* WDDM 分配句柄导入（走 pan_kmod_bo_import_wddm，带 size 与归属）。其余语义同
 * panfrost_bo_import：bo_map_lock 内做 gallium 层去重（pan_lookup_bo 按句柄）、
 * 命中时放掉多拿的 kmod 引用；未命中时分配紧凑槽号、vm_bind(AUTO_VA)、置
 * PAN_BO_SHARED。no_mmap 为真表示这块分配 CPU 映射不了（导入模板带
 * PIPE_RESOURCE_FLAG_UNMAPPABLE）：kmod BO 置 PAN_KMOD_BO_FLAG_NO_MMAP，
 * panfrost_bo_mmap 拒绝映射，资源的映射经暂存资源。这是分配本身的属性，按句柄
 * 去重命中既有 BO 时同样置上。scanout_only 为真表示这块分配只能放在扫描段
 * （打开方按分配的私有数据判定）：kmod BO 置 PAN_KMOD_BO_FLAG_SCANOUT_ONLY，
 * 驻留管理按它取固定 1 s 宽限期；拿不到这一信息的调用方传假。 */
struct panfrost_bo *panfrost_bo_import_wddm(struct panfrost_device *dev,
                                            uint32_t h_allocation,
                                            uint64_t size, bool owned,
                                            void *h_rt_resource, bool no_mmap,
                                            bool scanout_only);

/* 按 NT 句柄导入共享分配（走 pan_wddm_kmod_bo_import_shared 的 VK 导入档）。
 * 回来的 BO 不拥有底层分配：最后一次放只关本进程这次打开的句柄，D3D 或 Vulkan
 * 一侧的分配归建侧。out 回填资源级私有数据的核对结果：head_valid 说明分配带不带
 * 有效的 RKG_SURF_PRIV（D3D11 建的共享纹理带，GL 互操作导出的没有），surf 在没有
 * 描述时只有 size 有效。其余语义同 panfrost_bo_import_wddm（按句柄去重、AUTO_VA
 * 映射、PAN_BO_SHARED、no_mmap）。 */
struct pan_wddm_shared_import;
struct panfrost_bo *
panfrost_bo_import_shared_nt(struct panfrost_device *dev, void *nt_handle,
                             struct pan_wddm_shared_import *out, bool no_mmap);
#endif
int panfrost_bo_export(struct panfrost_bo *bo);
void panfrost_bo_cache_evict_all(struct panfrost_device *dev);

/* BO 缓存的计数与日志。
 *
 * 计数只在 pan_bo.c 与 pan_bo_wddm.c 里累加。累计计数行在每新建 1000 块 BO（最多前 10 行）与
 * 设备销毁时各写一行，行内括号注明来源；与上一行完全相同的不再写。进程退出与
 * 本库卸载时不写（卸载回调里取 CRT 流锁不安全，见 pan_bo.c 文件开头）。逐次日志
 * 只写前 PANFROST_BO_CACHE_LOG_FIRST 条，所以缺省日志不会被缓存往返产生的重复行占满。
 *
 * panfrost_bo_cache_note_batch_submit 由 pan_job.c 的 panfrost_batch_submit 在
 * 真正提交命令流之前调一次，只计数，不改提交逻辑。
 *
 * panfrost_bo_stats_note 给驱动别处只写第一次原因的事件计数：调用方在返回 1 时
 * 写原因行，之后的次数并进累计计数行（每种事件一项，名字见 pan_bo.c 的
 * panfrost_bo_cache_log_stats）。
 */
enum panfrost_bo_stat_event {
   /* 平铺资源的设备级访问记录已满，先等一项完成（pan_bo_wddm.c） */
   PANFROST_BO_STAT_GPU_VA_SYNC_FULL,
   /* 平铺资源的设备级访问记录等不到空位而没记下（pan_bo_wddm.c） */
   PANFROST_BO_STAT_GPU_VA_SYNC_DROPPED,
   /* panfrost_wddm_tile_wait_idle 逐个上下文等失败（pan_context.c） */
   PANFROST_BO_STAT_TILE_IDLE_WAIT_FAILED,
   /* 推送常量的四种原因（pan_cmdstream.c 的 panfrost_push_const_source）：缓冲
    * 没有 CPU 映射、映射失败、读本批要写的缓冲、等 GPU 写失败 */
   PANFROST_BO_STAT_PUSH_CONST_UNMAPPED,
   PANFROST_BO_STAT_PUSH_CONST_MAP_FAILED,
   PANFROST_BO_STAT_PUSH_CONST_SAME_BATCH,
   PANFROST_BO_STAT_PUSH_CONST_WAIT_FAILED,
   PANFROST_BO_STAT_EVENT_COUNT,
};

void panfrost_bo_cache_note_batch_submit(void);
void panfrost_bo_cache_log_stats(const char *reason);
/* 记一次事件，返回这是第几次（从 1 起） */
uint64_t panfrost_bo_stats_note(enum panfrost_bo_stat_event event);

const char *panfrost_bo_replace_label(struct panfrost_bo *bo, const char *label,
                                      bool set_kernel_label);
static inline const char *
panfrost_bo_set_label(struct panfrost_bo *bo, const char *label)
{
   return panfrost_bo_replace_label(bo, label, true);
}

#endif /* __PAN_BO_H__ */
