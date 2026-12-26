/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 资源映射（panfrost_ptr_map）失败或拒绝时的原因行：原因的分类、"同一原因仅写
 * 第一次"的判定，以及原因行的格式。
 *
 * 当设备被移除（GPU 超时恢复、重启 GPU 设备）后，内核拒绝新建分配，也拒绝把分配
 * 映射到 CPU。当映射路径对这类失败断言时，宿主进程会退出；宿主进程可能是资源
 * 管理器这类外壳进程。因此，这类失败一律使映射返回 NULL，由前端按设备丢失上报
 * （d3d10umd 的 MapFailed 返回 D3DDDIERR_DEVICEREMOVED），进程继续运行。
 *
 * 当设备丢失后，应用通常还会连续映射很多次，每次都写一行会使日志被重复行占满。
 * 因此，每个原因仅在第一次写一行，之后仅计数。计数按进程共用，因为用户态驱动的
 * 日志按进程分文件。
 *
 * 本头仅依赖标准头与 util/u_atomic.h（仅含宏与内联函数），用于主机单测直接包含，
 * 输入开发板实测的取值，无需创建屏幕或访问 WDDM。
 */
// 文档：D3D-GAL-LOST

#ifndef PAN_RESOURCE_MAP_FAIL_H
#define PAN_RESOURCE_MAP_FAIL_H

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "util/u_atomic.h"

/* 原因行的缓冲大小，单位字节。各字段都取最长值时一行约 480 字节；单测按最长
 * 取值为每个原因生成一行，核对不被截断。 */
#define PAN_MAP_FAIL_LINE_MAX 640u

enum pan_map_fail_reason {
   /* transfer 结构本身无法分配（CPU 内存不足） */
   PAN_MAP_FAIL_TRANSFER_ALLOC = 0,
   /* AFBC 与 AFRC 布局无法直接映射，须先创建一份线性暂存资源，该资源的 BO 无法
    * 创建。设备被移除后，内核对新建分配返回 STATUS_DEVICE_REMOVED，属于这一类 */
   PAN_MAP_FAIL_STAGING_CREATE,
   /* 暂存资源的 BO 映射到 CPU 失败 */
   PAN_MAP_FAIL_STAGING_MMAP,
   /* 资源自身的 BO（或映射时换上的新 BO）映射到 CPU 失败 */
   PAN_MAP_FAIL_BO_MMAP,
   /* 16x16 交错分块布局须使用一块 CPU 中转缓冲，该缓冲无法分配 */
   PAN_MAP_FAIL_TILED_BUFFER,
   /* 拒绝：带最小值与最大值缓存的索引缓冲不接受直接、持久的写映射。应用经这种
    * 映射写入时驱动无法得知，缓存无法失效 */
   PAN_MAP_FAIL_INDEX_PERSISTENT_WRITE,
   /* 读回之前的等待失败或拒绝：上下文记过提交失败，或上下文栅栏没等到点。
    * 这种映射不交出，前端据此报错，不读未写入的缓冲 */
   PAN_MAP_FAIL_READBACK_WAIT,
   /* unmap 时把 16x16 交错布局的资源转为线性布局，线性布局比原 BO 大，新 BO
    * 无法创建。资源保留交错布局与原 BO，写入仍然按交错布局写回；这一行在 unmap
    * 时写，不是映射失败 */
   PAN_MAP_FAIL_LINEAR_CONVERT_BO,
   /* 拒绝：资源要经暂存资源映射，而这一格式与布局在资源与线性暂存资源之间既
    * 不能 blit（块压缩、不可渲染的格式），也不能按块拷贝（AFBC、AFRC，或块字节
    * 数不在支持范围内）。不建暂存资源 */
   PAN_MAP_FAIL_STAGING_COPY,
   /* 拒绝：本上下文排过 GPU 等待（fence_server_sync，OpenCL 信号量一侧），映射
    * 前在 CPU 上等它们，等待失败（设备丢失：栅栏读到 TDR 饱和值，或等待原语回
    * -ENODEV）。不交出映射：CPU 读写要等对方的写入，等不到时不读未写入、不先写 */
   PAN_MAP_FAIL_SERVER_WAIT,
   PAN_MAP_FAIL_REASON_COUNT,
};

/* 每个原因在原因行里的写法 */
struct pan_map_fail_reason_desc {
   /* 失败或拒绝的内容（英文，写进日志） */
   const char *what;
   /* 返回失败的调用；拒绝时为 NULL */
   const char *call;
   /* 失败的返回值是空指针（true）还是整数返回码（false） */
   bool ret_is_ptr;
   /* 失败来自内核调用：内核的 NTSTATUS 由 pan_wddm_kmod 在本行之前写出 */
   bool kernel;
   /* 这一行在 unmap 时写：映射已经交出，失败只让 unmap 改走后备做法，行尾不写
    * "map returns NULL" */
   bool at_unmap;
};

static inline const struct pan_map_fail_reason_desc *
pan_map_fail_reason_desc(enum pan_map_fail_reason reason)
{
   static const struct pan_map_fail_reason_desc descs[PAN_MAP_FAIL_REASON_COUNT] = {
      [PAN_MAP_FAIL_TRANSFER_ALLOC] = {
         "transfer object allocation", "rzalloc", true, false},
      [PAN_MAP_FAIL_STAGING_CREATE] = {
         "AFBC/AFRC staging resource creation", "resource_create", true, true},
      [PAN_MAP_FAIL_STAGING_MMAP] = {
         "AFBC/AFRC staging BO CPU mapping", "panfrost_bo_mmap", false, true},
      [PAN_MAP_FAIL_BO_MMAP] = {
         "resource BO CPU mapping", "panfrost_bo_mmap", false, true},
      [PAN_MAP_FAIL_TILED_BUFFER] = {
         "tiled-layout CPU staging buffer allocation", "ralloc_size", true, false},
      [PAN_MAP_FAIL_INDEX_PERSISTENT_WRITE] = {
         "direct persistent write map of an index buffer with a min/max cache",
         NULL, false, false},
      [PAN_MAP_FAIL_READBACK_WAIT] = {
         "map after a read-back wait that did not reach its point", NULL,
         false, false},
      [PAN_MAP_FAIL_LINEAR_CONVERT_BO] = {
         "linear-layout BO creation at unmap", "panfrost_bo_create", true, true,
         true},
      [PAN_MAP_FAIL_STAGING_COPY] = {
         "staged map of a format and layout that neither blit nor block copy "
         "can move to a linear staging resource",
         NULL, false, false},
      [PAN_MAP_FAIL_SERVER_WAIT] = {
         "map after a CPU wait for the context's queued semaphore points that "
         "did not reach them",
         "pan_wddm_fence_wait_from_cpu", false, false},
   };

   if ((unsigned)reason >= PAN_MAP_FAIL_REASON_COUNT)
      return NULL;
   return &descs[reason];
}

/* 记录一次失败或拒绝。返回 true 表示这是该原因在本进程中的第一次，调用方写原因
 * 行；之后仅计数。counts 每个原因一格，由调用方提供（静态数组，初值 0）。越界的
 * 原因不计数，返回 false。 */
static inline bool
pan_map_fail_note(uint32_t counts[PAN_MAP_FAIL_REASON_COUNT],
                  enum pan_map_fail_reason reason)
{
   if ((unsigned)reason >= PAN_MAP_FAIL_REASON_COUNT)
      return false;
   return p_atomic_inc_return(&counts[reason]) == 1;
}

/* 原因行的各字段。对象用资源指针、WDDM 分配句柄与 D3D 资源句柄三者标识。 */
struct pan_map_fail_info {
   enum pan_map_fail_reason reason;
   /* 被映射的资源 */
   const void *rsrc;
   /* 资源当前 BO 的 WDDM 分配句柄；没有 BO 时为 0 */
   uint32_t alloc;
   /* 资源的 D3D 句柄（分配的属主）；驱动内部资源与非 Windows 平台为 0 */
   uint64_t owner;
   /* 格式名（util_format_short_name） */
   const char *format;
   /* 资源的布局（DRM 格式修饰符） */
   uint64_t modifier;
   /* 映射的 mip 级与范围 */
   unsigned level;
   int x, y, z;
   int width, height, depth;
   /* 要分配或映射的字节数；无法计算时为 0 */
   uint64_t bytes;
   /* 整数返回码；ret_is_ptr 的原因不使用 */
   int ret;
   /* 写这一行时设备是否已被移除 */
   bool device_removed;
};

/* 把原因行写入 buf（不含换行），返回 snprintf 的返回值。缓冲不足时截断。 */
static inline int
pan_map_fail_format(char *buf, size_t size, const struct pan_map_fail_info *info)
{
   const struct pan_map_fail_reason_desc *desc =
      pan_map_fail_reason_desc(info->reason);
   /* 失败时写"哪个调用返回了什么"；拒绝不是调用失败，这一段为空 */
   char result[64] = "";

   if (!desc)
      return snprintf(buf, size, "panfrost: map failed, unknown reason %u",
                      (unsigned)info->reason);

   if (desc->call && desc->ret_is_ptr)
      snprintf(result, sizeof(result), " (%s returned NULL)", desc->call);
   else if (desc->call)
      snprintf(result, sizeof(result), " (%s returned %d)", desc->call,
               info->ret);

   return snprintf(
      buf, size,
      "panfrost: map %s: %s%s, rsc=%p alloc=0x%x owner=0x%" PRIx64
      " format=%s modifier=0x%" PRIx64 " level=%u box=%d,%d,%d %dx%dx%d"
      " bytes=%" PRIu64 " device_removed=%u; %s, later ones "
      "with this reason are only counted%s",
      desc->call ? "failed" : "refused", desc->what, result,
      info->rsrc, (unsigned)info->alloc, info->owner,
      info->format ? info->format : "?", info->modifier, info->level, info->x,
      info->y, info->z, info->width, info->height, info->depth, info->bytes,
      info->device_removed ? 1u : 0u,
      desc->at_unmap ? "the 16x16 interleaved layout is kept and written back"
                     : "map returns NULL",
      desc->kernel ? " (NTSTATUS on the preceding pan_wddm_kmod line)" : "");
}

/* ------------------------------------------------------------------------
 * 映射要等 GPU 时的诊断（D3D-PRES-CAPT 录屏）。
 *
 * 开发板上录屏的 capprobe 在 IMFSinkWriter::Finalize 里卡满 30 s，用户态驱动日志
 * 的末尾是一次 ResourceCopyRegion 之后连着三次 ResourceMap，前两次报"还在画"，
 * 第三次进去之后再没有任何入口。日志看不出第三次是 DONOTWAIT 还是阻塞的读回、
 * 等的是哪个上下文的哪个点、那个点交没交给 GPU、栅栏有没有在走。这里给出两种行
 * 的内容与判定：
 *   - 报忙说明：PIPE_MAP_DONTBLOCK 的映射返回 NULL 时由 panfrost_map_would_block
 *     记在上下文上，前端的"还在画"行与详细档的映射出口行带上它。写为什么忙（写它
 *     的批还在本上下文里没交出、当场交出 / 已交出的访问没到点 / ...）、访问记录里
 *     没到点的项数与第一项（本上下文还是别的上下文、等的点、当前读数、这个点在不在
 *     本上下文已交出的范围里）、本上下文已交出的最后一个点与栅栏读数、交出之后本
 *     上下文里还用着这块 BO 的未交出批数（例如视频格式资源的另一个平面别名），以及
 *     本上下文最近一次提交在 GPU 上排在它前面的等待（别的上下文的点数、分页点与
 *     分页栅栏读数）。
 *   - 读回等待的分段行：阻塞的读映射在 CPU 上等写它的提交，每段 2 s，第 1、2、4、
 *     8… 段等满写一行"还在等"（带同样几项与已等毫秒数），写过之后到点再写一行。
 *     段满本身不算失败，接着等；等待原语提前回来（设备丢失、等待出错）时按失败
 *     返回，与一次等到底的失败结果相同。
 * 纯函数，主机单测 pan_resource_map_fail_test.c 直接调用。
 * ------------------------------------------------------------------------ */

/* 栅栏饱和值（TDR），与 pan_bo_sync.h 的 PAN_BO_SYNC_TDR_VALUE 同值 */
#define PAN_MAP_WAIT_TDR_VALUE UINT64_MAX

/* 读回等待一段的长度（毫秒），与 pan_wddm_kmod_video_core 的 CPU 等栅栏同一口径 */
#define PAN_MAP_WAIT_SEGMENT_MS 2000u

/* 报忙说明一段文字与读回等待一行的缓冲大小（字节）；单测按各字段最长取值核对
 * 不被截断 */
#define PAN_MAP_WAIT_NOTE_MAX 448u
#define PAN_MAP_WAIT_LINE_MAX 800u

/* DONTBLOCK 的映射为什么返回 NULL */
enum pan_map_busy_why {
   /* 没有报忙（或还没有 DONTBLOCK 的映射） */
   PAN_MAP_BUSY_NONE = 0,
   /* 读映射：写它的批还在本上下文里没交出，当场交出（异步，不等） */
   PAN_MAP_BUSY_WRITER_FLUSHED,
   /* 写映射：读写它的批还在本上下文里没交出，当场交出（异步，不等） */
   PAN_MAP_BUSY_USERS_FLUSHED,
   /* 没有未交出的批，访问记录里已交出的访问还没到点 */
   PAN_MAP_BUSY_SUBMITTED,
   /* 只有 GPU 地址的资源：本上下文的提交栅栏还没到已交出的最后一个点 */
   PAN_MAP_BUSY_CTX_FENCE,
   /* 排进本上下文的服务器等待（fence_server_sync）还没到点 */
   PAN_MAP_BUSY_SERVER_WAIT,
   PAN_MAP_BUSY_WHY_COUNT,
};

static inline const char *
pan_map_busy_why_name(enum pan_map_busy_why why)
{
   static const char *const names[PAN_MAP_BUSY_WHY_COUNT] = {
      [PAN_MAP_BUSY_NONE] = "none",
      [PAN_MAP_BUSY_WRITER_FLUSHED] = "unsubmitted-writer-flushed",
      [PAN_MAP_BUSY_USERS_FLUSHED] = "unsubmitted-users-flushed",
      [PAN_MAP_BUSY_SUBMITTED] = "submitted-access-pending",
      [PAN_MAP_BUSY_CTX_FENCE] = "context-fence-pending",
      [PAN_MAP_BUSY_SERVER_WAIT] = "queued-semaphore-wait-pending",
   };

   if ((unsigned)why >= PAN_MAP_BUSY_WHY_COUNT)
      return "?";
   return names[why];
}

/* 一次报忙或一段读回等待时的读数 */
struct pan_map_wait_note {
   enum pan_map_busy_why why;
   /* 访问记录里没到点的项数（读映射只看各项的写点，写映射看读点） */
   uint32_t pending;
   /* 第一项没到点的是不是本上下文的提交 */
   bool first_self;
   /* 第一项要等的点与它那条栅栏的当前读数；pending 为 0 时都为 0 */
   uint64_t point;
   uint64_t current;
   /* 本上下文已交出的最后一个点与本上下文提交栅栏的当前读数 */
   uint64_t ctx_point;
   uint64_t ctx_value;
   /* 交出之后本上下文里还没交出、仍用着这块 BO 的批数 */
   uint32_t unsubmitted;
   /* 本上下文最近一次提交在 GPU 上排在它前面的等待：别的上下文的点数、分页点
    * （0 = 没等）与分页栅栏的当前读数。已交出的点不走时，看是不是排在一个没到点
    * 的 GPU 等待后面 */
   uint32_t gpu_waits;
   uint64_t paging_point;
   uint64_t paging_value;
};

/* 从访问记录的各项取 pending 与第一项。points[i] 是第 i 项要等的点
 * （pan_bo_sync_entry_point），current[i] 是它那条栅栏的读数，self[i] 表示这一项
 * 是不是本上下文。到点的判法同 pan_bo_sync_point_reached：点 0 恒到，饱和值不算
 * 到（设备丢失）。 */
static inline void
pan_map_wait_note_records(struct pan_map_wait_note *n, uint32_t count,
                          const uint64_t *points, const uint64_t *current,
                          const bool *self)
{
   n->pending = 0;
   n->first_self = false;
   n->point = 0;
   n->current = 0;
   for (uint32_t i = 0; i < count; i++) {
      const bool reached =
         points[i] == 0 ||
         (current[i] != PAN_MAP_WAIT_TDR_VALUE && current[i] >= points[i]);

      if (reached)
         continue;
      if (n->pending++ == 0) {
         n->first_self = self[i];
         n->point = points[i];
         n->current = current[i];
      }
   }
}

/* 第一项是本上下文时，它要等的点在不在本上下文已交出的范围里："yes" = 已交给
 * GPU（等的是 GPU 或内核）；"no" = 记录里有还没交出的点（驱动自己的错）；别的
 * 上下文的点看不到那一侧交到哪里，写 "other-context"；没有没到点的项写 "-"。 */
static inline const char *
pan_map_wait_note_submitted(const struct pan_map_wait_note *n)
{
   if (n->pending == 0)
      return "-";
   if (!n->first_self)
      return "other-context";
   return n->point <= n->ctx_point ? "yes" : "no";
}

/* 报忙说明（不含换行），返回 snprintf 的返回值 */
static inline int
pan_map_wait_note_format(char *buf, size_t size,
                         const struct pan_map_wait_note *n)
{
   return snprintf(
      buf, size,
      "busy=%s pending=%u first=%s point=%" PRIu64 " current=%" PRIu64
      "%s submitted=%s ctx-submitted=%" PRIu64 " ctx-fence=%" PRIu64
      "%s unsubmitted-batches=%u last-submit-gpu-waits=%u paging-point=%" PRIu64
      " paging-fence=%" PRIu64 "%s",
      pan_map_busy_why_name(n->why), n->pending,
      n->pending == 0 ? "-" : (n->first_self ? "self" : "other"), n->point,
      n->current, n->current == PAN_MAP_WAIT_TDR_VALUE ? "(TDR)" : "",
      pan_map_wait_note_submitted(n), n->ctx_point, n->ctx_value,
      n->ctx_value == PAN_MAP_WAIT_TDR_VALUE ? "(TDR)" : "", n->unsubmitted,
      n->gpu_waits, n->paging_point, n->paging_value,
      n->paging_value == PAN_MAP_WAIT_TDR_VALUE ? "(TDR)" : "");
}

/* 同一次读回等待里，第 segment 段（从 1 数）等满时写不写"还在等"一行：只在第 1、
 * 2、4、8… 段写。挂住 30 s 写 4 行（2、4、8、16 s），不占满日志；第 0 段不存在。 */
static inline bool
pan_map_wait_log_due(uint32_t segment)
{
   return segment != 0u && (segment & (segment - 1u)) == 0u;
}

/* 一段等待回来、没等到时是不是等满了这一段：等待原语在设备丢失或出错时提前回来，
 * 不到半段；到了半段以上按"段满"算，接着等下一段。 */
static inline bool
pan_map_wait_segment_full(uint64_t waited_ns, uint64_t segment_ns)
{
   return waited_ns >= segment_ns / 2u;
}

/* 分段等待的回调。驱动（pan_resource_wddm.c 的 panfrost_ptr_map_wait_readback）与主机
 * 单测用同一个循环 pan_map_wait_segmented。 */
struct pan_map_wait_ops {
   /* 等一段（相对纳秒）。true = 到点；false = 没等到（段满、设备丢失或出错） */
   bool (*wait)(void *ctx, uint64_t segment_ns);
   /* 单调时钟（纳秒） */
   uint64_t (*now_ns)(void *ctx);
   /* 写一行：reached 为假时是第 segment 段等满的"还在等"，为真时是写过之后到点
    * （segment = 等满的段数）；waited_ns 是从开始等到现在的时长 */
   void (*report)(void *ctx, bool reached, uint32_t segment, uint64_t waited_ns);
};

/* 不设上限的分段等待：每段 PAN_MAP_WAIT_SEGMENT_MS，段满接着等，第 1、2、4、8…
 * 段等满时 report 一次，写过之后到点再 report 一次。没等满一段就回来（设备丢失或
 * 等待出错）返回 false，与一次等到底的失败结果相同。返回 true = 到点。 */
static inline bool
pan_map_wait_segmented(const struct pan_map_wait_ops *ops, void *ctx)
{
   const uint64_t segment_ns = (uint64_t)PAN_MAP_WAIT_SEGMENT_MS * 1000000u;
   const uint64_t start = ops->now_ns(ctx);
   uint32_t segment = 0;
   bool noted = false;

   for (;;) {
      const uint64_t t0 = ops->now_ns(ctx);

      if (ops->wait(ctx, segment_ns)) {
         if (noted)
            ops->report(ctx, true, segment, ops->now_ns(ctx) - start);
         return true;
      }
      if (!pan_map_wait_segment_full(ops->now_ns(ctx) - t0, segment_ns))
         return false;
      segment++;
      if (pan_map_wait_log_due(segment)) {
         ops->report(ctx, false, segment, ops->now_ns(ctx) - start);
         noted = true;
      }
   }
}

/* 读回等待的一行（不含换行）。reached 为假时是第 segment 段等满的"还在等"行，为真
 * 时是写过"还在等"之后到点的一行（segment = 等满的段数）。对象用资源指针、等的 BO
 * 的分配句柄、字节数与格式名标识。返回 snprintf 的返回值。 */
static inline int
pan_map_wait_line(char *buf, size_t size, bool reached, uint32_t segment,
                  uint64_t waited_ms, const void *rsrc, uint32_t alloc,
                  uint64_t bytes, const char *format,
                  const struct pan_map_wait_note *n)
{
   char note[PAN_MAP_WAIT_NOTE_MAX];

   pan_map_wait_note_format(note, sizeof(note), n);
   if (reached)
      return snprintf(buf, size,
                      "panfrost: read-back map CPU wait reached after %" PRIu64
                      " ms (%u full segment(s) of %u ms): rsc=%p alloc=0x%x "
                      "bytes=%" PRIu64 " format=%s; %s",
                      waited_ms, segment, PAN_MAP_WAIT_SEGMENT_MS, rsrc,
                      (unsigned)alloc, bytes, format ? format : "?", note);
   return snprintf(buf, size,
                   "panfrost: read-back map CPU wait still pending: segment %u, "
                   "waited %" PRIu64 " ms (segments of %u ms, a line at 1, 2, 4, "
                   "8... segments; the wait goes on): rsc=%p alloc=0x%x bytes=%"
                   PRIu64 " format=%s; %s",
                   segment, waited_ms, PAN_MAP_WAIT_SEGMENT_MS, rsrc,
                   (unsigned)alloc, bytes, format ? format : "?", note);
}

#endif /* PAN_RESOURCE_MAP_FAIL_H */
