/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * pan_wddm_kmod.c 按职责拆出的 VM 模块：进程级 GPU VA 记账与预留窗口、VM 创建/销毁、
 * 分页映射/解除映射、分页 fence 记账与 VM 时间线（panthor 私有导出），以及分配 VA 辅助。
 * 内容自原 pan_wddm_kmod.c L480-538、L4493-5617、L7163-7268 原样搬移（wddm_nt_ok 移入 priv.h）。
 */

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>     /* calloc/free：进程级 VA 共享记账 */
#include <string.h>

#include "c11/threads.h"    /* mtx_plain：VA 共享记账锁与 VM 时间线锁 */

/* 平台类型、共享契约头、pan_kmod.h、pan_wddm_kmod.h 与驻留管理头都经私有头取 */
#include "pan_wddm_kmod_priv.h"
#include "pan_kmod_backend.h"   /* pan_kmod_vm_init、pan_kmod_dev_alloc/free */
#include "pan_wddm_fence.h"   /* VM 时间线的 monitored fence 原语 */
/* 传输表：PAN_WDDM_NT_ENTRY_ABSENT（传输没有预留入口） */
#include "pan_wddm_xport.h"
#include "pan_wddm_kmod_video_paging.h"   /* pan_wddm_kmod_video_forget_paging_fence */

/* 整窗的选址范围 [PAN_WDDM_VA_WINDOW_BASE, PAN_WDDM_VA_WINDOW_LIMIT) 至少要放得下
 * 一个窗，且上界不超过 512 GiB（见 PAN_WDDM_VA_WINDOW_LIMIT 的说明） */
static_assert(PAN_WDDM_VA_WINDOW_BASE + PAN_WDDM_VA_WINDOW_SIZE <=
                 PAN_WDDM_VA_WINDOW_LIMIT &&
              PAN_WDDM_VA_WINDOW_LIMIT <= 512ull * 1024 * 1024 * 1024,
              "GPU VA windows must stay inside the first 512 GiB");

/* 进程级的链表头。静态初始化可用：Windows 下 simple_mtx_t 是 { uint32_t val }
 * 且 SIMPLE_MTX_INITIALIZER 为 0（util/simple_mtx.h，futex = WaitOnAddress） */
static simple_mtx_t va_shares_lock = SIMPLE_MTX_INITIALIZER;
static struct pan_wddm_va_share *va_shares;

/* 已经退回 [1 GiB, 4 GiB) 的适配器（记账键，见 wddm_va_share_key）。退路在每个
 * 进程里只走一次，池销毁之后也要记住：否则同进程销毁又新建的逻辑设备会再去试
 * 4 GiB 以上。由 va_shares_lock 保护 */
#define PAN_WDDM_VA_FALLBACK_MAX 8
static uint64_t va_fallback_keys[PAN_WDDM_VA_FALLBACK_MAX];
static uint32_t va_fallback_n;

/* 调用方持 va_shares_lock */
static bool
wddm_va_fallback_listed(uint64_t key)
{
   for (uint32_t i = 0; i < va_fallback_n; i++) {
      if (va_fallback_keys[i] == key)
         return true;
   }
   return false;
}

/* 调用方持 va_shares_lock */
static void
wddm_va_fallback_add(uint64_t key)
{
   if (wddm_va_fallback_listed(key))
      return;
   if (va_fallback_n == PAN_WDDM_VA_FALLBACK_MAX) {
      mesa_loge("pan_wddm_kmod: the fallback table is full; adapter "
                "key=0x%" PRIX64 " is not recorded and may try addresses "
                "above 4 GiB again", key);
      return;
   }
   va_fallback_keys[va_fallback_n++] = key;
}

static void
wddm_va_fallback_record(uint64_t key)
{
   simple_mtx_lock(&va_shares_lock);
   wddm_va_fallback_add(key);
   simple_mtx_unlock(&va_shares_lock);
}

/* 本进程在本适配器上是否已经退回 [1 GiB, 4 GiB)。还没有池
 * 时也照样成立：退路一旦走过就一直有效。
 * 用户 VA 区间的报告（wddm_dev_query_user_va_range）靠它决定报哪一段 */
bool
pan_wddm_va_share_uses_legacy(uint64_t key)
{
   bool legacy;

   simple_mtx_lock(&va_shares_lock);
   legacy = wddm_va_fallback_listed(key);
   simple_mtx_unlock(&va_shares_lock);
   return legacy;
}

/* ---- VM：CreatePagingQueue + Map/Free + 分页 fence（#12/#14） ---- */


/* 映射失败是否因为内存不足：主机内存（STATUS_NO_MEMORY）或显存
 * （STATUS_GRAPHICS_NO_VIDEO_MEMORY）。这类失败是暂时的，不说明预留里不能映射
 * [SDK: shared/ntstatus.h STATUS_NO_MEMORY、STATUS_GRAPHICS_NO_VIDEO_MEMORY] */
static inline bool
wddm_nt_no_memory(NTSTATUS nt)
{
   return nt == (NTSTATUS)0xC0000017L || nt == (NTSTATUS)0xC01E0100L;
}

/* VidMm 的 Free 按块释放：base 必须是一块预留或一块独立映射的起点，整块放掉，
 * Size 不核对（比块小、比块大都整块放）base 不是块的起点回 0xC000000D。
 * 预留区里的映射不是独立的块，不能用它解除
 */
NTSTATUS
pan_wddm_free_va(struct pan_wddm_kmod_dev *wdev, uint64_t base, uint64_t size)
{
   D3DKMT_FREEGPUVIRTUALADDRESS f = {
      .hAdapter = wdev->hAdapter,
      .BaseAddress = base,
      .Size = size,
   };

   return PAN_WDDM_CALL(wdev, free_gpu_virtual_address, &f);
}

/* NO_ACCESS 预留 [base, base + size)；base 为 0 时由 VidMm 选址（BaseAddress
 * 0，MinimumAddress/MaximumAddress 也留 0）。hAdapter 那一档开发板验过
 *
 * 回调传输的 dev 上 hAdapter 恒 0，运行时会
 * 按它为本次调用填内核句柄（见 pan_wddm_xport_d3dddi.c 的
 * rt_reserve_gpu_virtual_address）。*out_va 是 VidMm 回填的起点 */
static NTSTATUS
wddm_reserve_va(struct pan_wddm_kmod_dev *wdev, uint64_t base, uint64_t size,
                uint64_t *out_va)
{
   D3DDDI_RESERVEGPUVIRTUALADDRESS r;
   NTSTATUS nt;

   memset(&r, 0, sizeof(r));
   r.hAdapter = wdev->hAdapter;
   r.BaseAddress = base;
   r.Size = size;
   r.ReservationType = D3DDDIGPUVIRTUALADDRESS_RESERVE_NO_ACCESS;
   nt = PAN_WDDM_CALL(wdev, reserve_gpu_virtual_address, &r);
   *out_va = r.VirtualAddress;
   return nt;
}

/* 本设备的传输层有没有 GPU 地址预留入口。见 pan_wddm_kmod.h 的声明注。 */
bool
pan_wddm_kmod_dev_has_gpu_va_reserve(const struct pan_kmod_dev *dev)
{
   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return false;

   return to_wddm_dev(dev)->xport->reserve_gpu_virtual_address != NULL;
}

enum pan_wddm_kmod_xport_kind
pan_wddm_kmod_dev_xport_kind(const struct pan_kmod_dev *dev)
{
   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return PAN_WDDM_KMOD_XPORT_NONE;

   const uint32_t kind = to_wddm_dev(dev)->xport->kind;
   return kind != PAN_WDDM_KMOD_XPORT_NONE ? (enum pan_wddm_kmod_xport_kind)kind
                                           : PAN_WDDM_KMOD_XPORT_OTHER;
}

/* 只有 GPU 地址的平铺资源（身份分配）预留一段、建一块不建 CPU
 * 映射的分配。见 pan_wddm_kmod.h 的声明注。调用方在段里做块/段的页表更新，
 * 这里不做映射：资源建立时先把段留出来，映射由后续的块到地址段负责。
 *
 * 失败时逐项写原因（对象、size 与字段值），已成功的预留一律放掉。 */
struct pan_kmod_bo *
pan_wddm_kmod_bo_alloc_gpu_va(struct pan_kmod_dev *dev, uint64_t size,
                              uint64_t *out_va)
{
   struct pan_wddm_kmod_dev *wdev;
   struct pan_kmod_bo *bo;
   uint64_t aligned, va = 0;
   NTSTATUS nt;

   if (!out_va) {
      mesa_loge("pan_wddm_kmod: GPU-address-only allocation refused (out_va=NULL)");
      return NULL;
   }
   *out_va = 0;

   if (!dev || dev->ops != &pan_wddm_kmod_ops) {
      mesa_loge("pan_wddm_kmod: GPU-address-only allocation refused (dev=%p), "
                "not a WDDM device", (void *)dev);
      return NULL;
   }

   wdev = to_wddm_dev(dev);
   if (!size) {
      mesa_loge("pan_wddm_kmod: GPU-address-only allocation refused (size=0)");
      return NULL;
   }

   if (!wdev->xport->reserve_gpu_virtual_address) {
      mesa_loge("pan_wddm_kmod: GPU-address-only allocation refused (size=%" PRIu64
                "), this transport has no reserve_gpu_virtual_address entry",
                size);
      return NULL;
   }

   /* 段按 64 KiB 向上取整：预留起点要 64 KiB 对齐，段也不跨资源 */
   aligned = ALIGN_POT(size, PAN_WDDM_RESV_ALIGN);

   /* BaseAddress 0 = 由 VidMm 选址，段内映射由调用方按块另算 */
   nt = wddm_reserve_va(wdev, 0, aligned, &va);
   if (!pan_wddm_nt_ok(nt) || !va) {
      /* 受理了却没回地址也按失败：调用方拿不到段，后面无法映射。起点 0 时
       * 没有可以按起点放掉的预留 */
      mesa_loge("pan_wddm_kmod: D3DKMTReserveGpuVirtualAddress for a "
                "GPU-address-only allocation failed (size=%" PRIu64
                " aligned=%" PRIu64 ", nt=0x%08lX, returned va=0x%" PRIX64 ")",
                size, aligned, (unsigned long)nt, va);
      return NULL;
   }

   /* 分配不建 CPU 映射；size 用整段长度，映射能覆盖整个预留段 */
   bo = pan_kmod_bo_alloc(dev, NULL, aligned,
                          PAN_KMOD_BO_FLAG_NO_MMAP |
                             PAN_KMOD_BO_FLAG_GPU_VA_ONLY);
   if (!bo) {
      mesa_loge("pan_wddm_kmod: GPU-address-only allocation failed to create the "
                "WDDM allocation (size=%" PRIu64 ", va=0x%" PRIX64 "); the "
                "reservation is released", aligned, va);
      pan_wddm_free_va(wdev, va, aligned);
      return NULL;
   }

   to_wddm_bo(bo)->va_reserve_start = va;
   to_wddm_bo(bo)->va_reserve_size = aligned;
   *out_va = va;
   return bo;
}

/* VA 是否落在本 VM 分到的子区间里，或落在本 VM 按需增配的数据窗
 * [data_windows[i], +4 GiB) 里。vm_map 的 UNPROVEN 判定与 vm_bind 的 UNMAP
 * 分流（pan_wddm_diag.c）都经这里，因此新增数据窗内的映射与解除按预留区走，
 * 不再被当成独立的块 Free */
/* 找 [va, va + size) 所属的预留区段并把起止写回 *out_start / *out_size：首窗
 * 的显式堆区间，或本 VM 某个按需增配的数据窗；都不覆盖回 false。日志按实际
 * 命中的窗口打印，不再一律写首窗区间 */
static bool
wddm_vm_resv_range(const struct pan_wddm_kmod_vm *wvm, uint64_t va,
                   uint64_t size, uint64_t *out_start, uint64_t *out_size)
{
   if (wvm->resv.size && va >= wvm->resv.start && size <= wvm->resv.size &&
       va - wvm->resv.start <= wvm->resv.size - size) {
      if (out_start)
         *out_start = wvm->resv.start;
      if (out_size)
         *out_size = wvm->resv.size;
      return true;
   }

   const uint32_t n = p_atomic_read(&wvm->resv.n_data_windows);

   for (uint32_t i = 0; i < n && i < PAN_WDDM_VA_DATA_WINDOW_MAX; i++) {
      const uint64_t ws = wvm->resv.data_windows[i];

      if (ws && va >= ws && size <= PAN_WDDM_VA_WINDOW_SIZE &&
          va - ws <= PAN_WDDM_VA_WINDOW_SIZE - size) {
         if (out_start)
            *out_start = ws;
         if (out_size)
            *out_size = PAN_WDDM_VA_WINDOW_SIZE;
         return true;
      }
   }
   return false;
}

bool
pan_wddm_vm_resv_covers(const struct pan_wddm_kmod_vm *wvm, uint64_t va,
                    uint64_t size)
{
   return wddm_vm_resv_range(wvm, va, size, NULL, NULL);
}

/* 给一个新 VM 分子区间：先用放回的整段里最大的一块（放回的段按当初分出它的
 * 规则定大小——第一个 VM 是 PAN_WDDM_VA_GRANT_FIRST 定值，之后的是取一半——
 * 整段给出），没有再从未分的余量里取一半。
 * 余量的一半小于 PAN_WDDM_VA_GRANT_MIN 时整段给出去（不切出用不上的碎段）
 * 余量为 0 时失败。调用方持 share->lock */
static bool
wddm_va_share_grant_alloc(struct pan_wddm_va_share *share, uint64_t *out_start,
                          uint64_t *out_size)
{
   unsigned best = share->free_n;

   for (unsigned i = 0; i < share->free_n; i++) {
      if (best == share->free_n ||
          share->free_grants[i].size > share->free_grants[best].size)
         best = i;
   }
   if (best < share->free_n) {
      *out_start = share->free_grants[best].start;
      *out_size = share->free_grants[best].size;
      share->free_grants[best] = share->free_grants[--share->free_n];
      return true;
   }

   const uint64_t rem = share->start + share->size - share->rem_start;
   uint64_t grant = rem / 2;

   if (grant < PAN_WDDM_VA_GRANT_MIN)
      grant = rem;
   if (!grant)
      return false;
   *out_start = share->rem_start;
   *out_size = grant;
   share->rem_start += grant;
   return true;
}

/* 子区间放回：塞进表里，按起点排序后合并相邻的段，最高一段与余量相接时并回
 * 余量。调用方持 share->lock */
static void
wddm_va_share_grant_return(struct pan_wddm_va_share *share, uint64_t start,
                           uint64_t size)
{
   if (!size)
      return;
   if (share->free_n == ARRAY_SIZE(share->free_grants)) {
      /* 防御：每段不小于 PAN_WDDM_VA_GRANT_MIN 时到不了这里（见
       * PAN_WDDM_VA_FREE_MAX 注）。真满了只能丢掉这一段 */
      mesa_loge("pan_wddm_kmod: the returned GPU VA range table is full; "
                "[0x%" PRIX64 ", +0x%" PRIX64 ") is dropped", start, size);
      return;
   }

   share->free_grants[share->free_n].start = start;
   share->free_grants[share->free_n].size = size;
   share->free_n++;

   for (unsigned i = share->free_n - 1; i > 0; i--) {
      if (share->free_grants[i - 1].start <= share->free_grants[i].start)
         break;
      const uint64_t s = share->free_grants[i - 1].start;
      const uint64_t z = share->free_grants[i - 1].size;

      share->free_grants[i - 1] = share->free_grants[i];
      share->free_grants[i].start = s;
      share->free_grants[i].size = z;
   }

   unsigned j = 0;

   for (unsigned i = 1; i < share->free_n; i++) {
      if (share->free_grants[j].start + share->free_grants[j].size ==
          share->free_grants[i].start)
         share->free_grants[j].size += share->free_grants[i].size;
      else
         share->free_grants[++j] = share->free_grants[i];
   }
   share->free_n = j + 1;

   if (share->free_n) {
      const unsigned top = share->free_n - 1;

      if (share->free_grants[top].start + share->free_grants[top].size ==
          share->rem_start) {
         share->rem_start = share->free_grants[top].start;
         share->free_n--;
      }
   }
}

/* 从链表里摘除一份共用预留。调用方持 va_shares_lock */
static void
wddm_va_share_unlink_locked(struct pan_wddm_va_share *share)
{
   if (!share->unlinked) {
      struct pan_wddm_va_share **p = &va_shares;

      while (*p && *p != share)
         p = &(*p)->next;
      if (*p) {
         *p = share->next;
         share->unlinked = true;
      }
   }
}

/* 从链表里摘除一份共用预留（放掉预留之后）。调用方不持 share->lock，也不持
 * va_shares_lock */
static void
wddm_va_share_unlink(struct pan_wddm_va_share *share)
{
   simple_mtx_lock(&va_shares_lock);
   wddm_va_share_unlink_locked(share);
   simple_mtx_unlock(&va_shares_lock);
}

/* 找一个已经预留、没有设备在用的整窗；没有就回 -1。调用方持 share->lock */
static int
wddm_va_share_free_window(const struct pan_wddm_va_share *share)
{
   for (uint32_t i = 0; i < share->n_windows; i++) {
      if (share->window_start[i] && !share->window_owner[i])
         return (int)i;
   }
   return -1;
}

/* 找一个空表项（已释放的窗留下的槽位，window_start == 0）；没有回 -1。
 * 调用方持 share->lock。数据窗销毁时把它占的表项清空，这个函数让后面的新窗
 * 复用该表项，n_windows 不会因为反复申请/归还而涨到 PAN_WDDM_VA_WINDOW_MAX
 * 泄漏槽位 */
static int
wddm_va_share_empty_slot(const struct pan_wddm_va_share *share)
{
   for (uint32_t i = 0; i < share->n_windows; i++) {
      if (!share->window_start[i])
         return (int)i;
   }
   return -1;
}

/* 本池是否已经持有起点为 ws 的整窗。调用方持 share->lock */
static bool
wddm_va_share_holds(const struct pan_wddm_va_share *share, uint64_t ws)
{
   for (uint32_t i = 0; i < share->n_windows; i++) {
      if (share->window_start[i] == ws)
         return true;
   }
   return false;
}

/* 区间不空闲时 VidMm 回的状态码：STATUS_UNSUCCESSFUL。开发板实测：KMT 传输按
 * BaseAddress 预留一段已被预留的区间回 0xC0000001；回调传输同一情形由运行时
 * 回 E_FAIL，传输层折回 0xC0000001（pan_wddm_xport_d3dddi.c 的 rt_hr_listed）。
 * 回调传输上折算表里没有的 HRESULT 按原值交回（rt_reserve_gpu_virtual_address），
 * 不会是这个值，选址不把它当成区间不空闲 */
#define PAN_WDDM_NT_RANGE_BUSY ((NTSTATUS)0xC0000001L)

/* 4 GiB 以上可选的整窗个数：窗口 4 GiB 对齐，整窗落在 [4 GiB, 512 GiB) 里 */
#define PAN_WDDM_VA_WINDOW_SLOTS \
   ((PAN_WDDM_VA_WINDOW_LIMIT - PAN_WDDM_VA_WINDOW_BASE) / PAN_WDDM_VA_WINDOW_SIZE)

enum pan_wddm_win_probe {
   PAN_WDDM_WIN_PROBE_OK,        /* *out_ws 已向 VidMm 预留 */
   PAN_WDDM_WIN_PROBE_FAILED,    /* 4 GiB 以上不能预留，已写一行原因，调用方进退路 */
   PAN_WDDM_WIN_PROBE_ABSENT,    /* 运行时没有给预留回调 */
   PAN_WDDM_WIN_PROBE_REMOVED,   /* 设备已移除，已写一行原因 */
};

/* 本池之外有人已经占了某个整窗、本池改用更高一窗的次数（进程内，所有池合计）。
 * 只在第一次与每 64 次写一行 */
static uint32_t va_window_skip_events;

/* 按需增配数据窗预留失败的次数（进程内所有池合计）：窗口池被占满时每设备每次
 * 尝试都会逐个试 127 个位置，日志只在第 1 次与每 64 次写一行，不刷屏 */
static uint32_t va_data_window_fail_events;

/* 为一个新整窗选址并向 VidMm 预留。
 *
 * 选址次序按 pfnReserveGpuVirtualAddressCb 的规则定：给了 BaseAddress 时 VidMm
 * 只用这一段，与已有区间相交即失败；BaseAddress 为 0 时 VidMm 在
 * MinimumAddress～MaximumAddress 里自选一段，只保证整段落在范围内，不承诺对齐。
 * 整窗必须 4 GiB 对齐（堆整段落在一个 4 GiB 窗口里，见 PAN_WDDM_VA_WINDOW_SIZE
 * 说明），因此不交给 VidMm 选址，而是从 4 GiB按 4 GiB 的步长逐个给出
 * BaseAddress，取第一个预留成功的窗。
 *
 * 同一进程里的地址空间不只本池在用：另一个用户态驱动（例如 D3D12 用户态驱动的
 * 内部逻辑设备与 Vulkan 驱动）、或同一驱动里记账键不同的另一份池，各自从 4 GiB
 * 开窗，彼此的窗口表互不可见。VidMm 是唯一的仲裁者：某一窗回"区间不空闲"
 * （PAN_WDDM_NT_RANGE_BUSY）就试下一窗。本池自己持有的窗不再去试。
 *
 * 其余失败码不说明换一窗就能成功，按原来的做法整进程退回 [1 GiB, 4 GiB)；
 * 设备已移除时不进退路；回调缺失时按"传输没有预留入口"处理。给了 BaseAddress
 * 却落在别处的预留放掉，按区间不空闲处理。所有窗都不空闲时同样退回。
 * 调用方持 share->lock、va_shares_lock */
static enum pan_wddm_win_probe
wddm_va_share_probe_window(struct pan_wddm_kmod_dev *wdev,
                           struct pan_wddm_va_share *share, uint64_t *out_ws,
                           bool data_window)
{
   uint64_t first_busy = 0, last_ws = 0, got = 0;
   NTSTATUS first_nt = 0, nt = 0;
   uint32_t tried = 0, busy = 0;

   for (uint64_t k = 0; k < PAN_WDDM_VA_WINDOW_SLOTS; k++) {
      const uint64_t ws = PAN_WDDM_VA_WINDOW_BASE + k * PAN_WDDM_VA_WINDOW_SIZE;

      if (wddm_va_share_holds(share, ws))
         continue;

      got = 0;
      nt = wddm_reserve_va(wdev, ws, PAN_WDDM_VA_WINDOW_SIZE, &got);
      tried++;
      last_ws = ws;
      if (nt == PAN_WDDM_NT_ENTRY_ABSENT)
         return PAN_WDDM_WIN_PROBE_ABSENT;
      /* 设备已移除时的失败不说明 4 GiB 以上不能预留：不进退路，也不把本适配器
       * 记成退回（记了之后本进程在这个适配器上新建的设备都只有 3 GiB 的堆）
       * 也不再试下一窗 */
      if (!pan_wddm_nt_ok(nt) && pan_wddm_kmod_nt_on_removed(wdev, nt)) {
         mesa_loge("pan_wddm_kmod: D3DKMTReserveGpuVirtualAddress [0x%" PRIX64
                   ", 0x%" PRIX64 ") failed on a removed device (nt=0x%08lX); "
                   "the VM is not created and the reservation scheme of this "
                   "process stays unchanged",
                   ws, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE),
                   (unsigned long)nt);
         return PAN_WDDM_WIN_PROBE_REMOVED;
      }
      if (pan_wddm_nt_ok(nt) && got == ws) {
         if (busy) {
            const uint32_t n = ++va_window_skip_events;

            if (n == 1 || n % 64 == 0)
               mesa_logi("pan_wddm_kmod: GPU VA window [0x%" PRIX64 ", 0x%"
                         PRIX64 ") is not free in this process (nt=0x%08lX), "
                         "another driver or VA pool holds it; reserved [0x%"
                         PRIX64 ", 0x%" PRIX64 ") instead after %u busy "
                         "window(s) (%u such event(s) in this process)",
                         first_busy,
                         (uint64_t)(first_busy + PAN_WDDM_VA_WINDOW_SIZE),
                         (unsigned long)first_nt, ws,
                         (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE), busy, n);
         }
         *out_ws = ws;
         return PAN_WDDM_WIN_PROBE_OK;
      }
      /* 给了 BaseAddress 却落在别处时放掉，不留一块没人管的预留 */
      if (pan_wddm_nt_ok(nt) && got)
         pan_wddm_free_va(wdev, got, PAN_WDDM_VA_WINDOW_SIZE);
      if (!pan_wddm_nt_ok(nt) && nt != PAN_WDDM_NT_RANGE_BUSY)
         break;
      if (!busy) {
         first_busy = ws;
         first_nt = nt;
      }
      busy++;
   }

   if (data_window) {
      /* 按需增配数据窗失败：已有首窗与别的 VM 的原样保留，不退路、不只因为
       * 这一次就放弃 4 GiB 以上的地址空间；调用方回退走原来的堆。日志第 1 次
       * 与每 64 次写一行（调用方 panvk 侧另有退避，不每次分配都来试） */
      const uint32_t n = ++va_data_window_fail_events;

      if (n == 1 || n % 64 == 0) {
         if (busy)
            mesa_logw("pan_wddm_kmod: no free GPU VA window above 4 GiB for a "
                      "data window: %u of %u window(s) tried were busy (first [0x%"
                      PRIX64 ", 0x%" PRIX64 ") nt=0x%08lX), last [0x%" PRIX64
                      ", 0x%" PRIX64 ") nt=0x%08lX va=0x%" PRIX64 "; keeping the "
                      "windows already held and the reservation scheme (%u time(s); "
                      "logged first and every 64)",
                      busy, tried, first_busy,
                      (uint64_t)(first_busy + PAN_WDDM_VA_WINDOW_SIZE),
                      (unsigned long)first_nt, last_ws,
                      (uint64_t)(last_ws + PAN_WDDM_VA_WINDOW_SIZE),
                      (unsigned long)nt, got, n);
         else
            mesa_logw("pan_wddm_kmod: D3DKMTReserveGpuVirtualAddress [0x%" PRIX64
                      ", 0x%" PRIX64 ") for a data window failed (nt=0x%08lX, "
                      "returned va=0x%" PRIX64 "); keeping the windows already "
                      "held and the reservation scheme (%u time(s); logged first "
                      "and every 64)",
                      last_ws, (uint64_t)(last_ws + PAN_WDDM_VA_WINDOW_SIZE),
                      (unsigned long)nt, got, n);
      }
      return PAN_WDDM_WIN_PROBE_FAILED;
   }

   if (busy)
      mesa_loge("pan_wddm_kmod: D3DKMTReserveGpuVirtualAddress above 4 GiB "
                "failed: %u of %u window(s) tried were not free (first [0x%"
                PRIX64 ", 0x%" PRIX64 ") nt=0x%08lX), the last tried [0x%" PRIX64
                ", 0x%" PRIX64 ") returned nt=0x%08lX va=0x%" PRIX64 "; this "
                "process falls back to the [0x%" PRIX64 ", 0x%" PRIX64 ") "
                "reservation and stops trying windows above 4 GiB",
                busy, tried, first_busy,
                (uint64_t)(first_busy + PAN_WDDM_VA_WINDOW_SIZE),
                (unsigned long)first_nt, last_ws,
                (uint64_t)(last_ws + PAN_WDDM_VA_WINDOW_SIZE),
                (unsigned long)nt, got, (uint64_t)PAN_WDDM_USER_VA_START,
                (uint64_t)PAN_WDDM_USER_VA_END);
   else
      mesa_loge("pan_wddm_kmod: D3DKMTReserveGpuVirtualAddress [0x%" PRIX64
                ", 0x%" PRIX64 ") above 4 GiB failed (nt=0x%08lX, returned "
                "va=0x%" PRIX64 "); this process falls back to the [0x%" PRIX64
                ", 0x%" PRIX64 ") reservation and stops trying windows above "
                "4 GiB",
                last_ws, (uint64_t)(last_ws + PAN_WDDM_VA_WINDOW_SIZE),
                (unsigned long)nt, got, (uint64_t)PAN_WDDM_USER_VA_START,
                (uint64_t)PAN_WDDM_USER_VA_END);
   return PAN_WDDM_WIN_PROBE_FAILED;
}

/* 本 VM 取一个整窗：先复用本池放回的窗，没有再按
 * wddm_va_share_probe_window 的次序开一个新窗。窗口表记的是实际预留到的起点，
 * 释放与"窗里还有没有映射"都按它，不按下标推算。
 * 返回 1 = 拿到（本 VM 的 resv 已填好、
 * vm_count 已加一）0 = 4 GiB 以上的预留失败，已写完一行原因，调用方改走退路
 * 并记下本适配器不再试；-1 = 窗口用尽（建 VM 应当失败）-2 = 运行时没有给预留
 * 回调（PAN_WDDM_NT_ENTRY_ABSENT），调用方按"传输没有预留入口"处理：不预留、
 * 不进退路、不使建 VM 失败；-3 = 设备已移除，预留失败，已写完一行原因，建 VM
 * 应当失败，不进退路。调用方持 share->lock、va_shares_lock，本函数自己
 * 不开锁 */
static int
wddm_va_share_take_window(struct pan_wddm_kmod_dev *wdev,
                          struct pan_wddm_kmod_vm *wvm,
                          struct pan_wddm_va_share *share)
{
   int idx = wddm_va_share_free_window(share);
   const bool reused = idx >= 0;
   uint64_t ws = 0;

   if (idx >= 0) {
      ws = share->window_start[idx];
   } else {
      /* 先看有没有已释放的槽位（数据窗归还时清空了表项），有就复用、
       * n_windows 不增长，不泄漏窗口表项 */
      idx = wddm_va_share_empty_slot(share);
      if (idx < 0) {
         if (share->n_windows == PAN_WDDM_VA_WINDOW_MAX) {
            if (!share->exhausted_logged)
               mesa_loge("pan_wddm_kmod: all %u GPU VA windows of this process "
                         "are in use; no window left for another logical device "
                         "(each window is 4 GiB, the first starts at 0x%" PRIX64
                         ")",
                         (unsigned)PAN_WDDM_VA_WINDOW_MAX,
                         (uint64_t)PAN_WDDM_VA_WINDOW_BASE);
            share->exhausted_logged = true;
            return -1;
         }
         idx = (int)share->n_windows;
      }

      switch (wddm_va_share_probe_window(wdev, share, &ws, false)) {
      case PAN_WDDM_WIN_PROBE_ABSENT:
         return -2;
      case PAN_WDDM_WIN_PROBE_REMOVED:
         return -3;
      case PAN_WDDM_WIN_PROBE_FAILED:
         return 0;
      case PAN_WDDM_WIN_PROBE_OK:
         break;
      }
      share->window_start[idx] = ws;
      if ((uint32_t)idx == share->n_windows)
         share->n_windows++;
   }

   /* 池里还没有成功的映射：第一次映射在锁里验证，失败且没有别的 VM 在用时
    * 按退路放掉整池（wddm_vm_map 按 UNPROVEN 状态判）。不置这个状态的话，
    * 预留区里的 UNMAP 会被当成没有预留、按起点 Free 回 0xC000000D */
   if (p_atomic_read(&share->state) == PAN_WDDM_VM_RESV_NONE)
      p_atomic_set(&share->state, PAN_WDDM_VM_RESV_UNPROVEN);

   share->window_owner[idx]++;
   share->vm_count++;
   const uint32_t ordinal = ++share->joined_total;

   wvm->resv.share = share;
   wvm->resv.window = (uint32_t)idx + 1;
   wvm->resv.start = ws + PAN_WDDM_VA_WINDOW_BOTTOM;
   wvm->resv.size = PAN_WDDM_VA_WINDOW_HEAP;
   if (reused)
      mesa_logi("pan_wddm_kmod: reused the GPU VA window [0x%" PRIX64 ", 0x%"
                PRIX64 ") for logical device %u; its VA heap is [0x%" PRIX64
                ", 0x%" PRIX64 ")", ws, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE),
                ordinal, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_BOTTOM),
                (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE));
   else
      mesa_logi("pan_wddm_kmod: reserved GPU VA window [0x%" PRIX64 ", 0x%"
                PRIX64 ") for logical device %u; its VA heap is [0x%" PRIX64
                ", 0x%" PRIX64 ")", ws, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE),
                ordinal, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_BOTTOM),
                (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE));
   return 1;
}

/* 为已有 VM 按需增配一个数据窗：从共用池的窗口表里取一个空槽（已释放的槽位
 * 优先复用，其次追加），按 wddm_va_share_probe_window 的次序向 VidMm 预留
 * 一个 4 GiB 整窗并记到该 VM 的 data_windows 数组里。调用方持 va_shares_lock
 * 与 share->lock。返回 pan_kmod_vm_add_va_window 的口径（0 / 失败码），失败
 * 不改动已有的首窗与其它窗 */
static int
wddm_va_share_take_data_window(struct pan_wddm_kmod_dev *wdev,
                               struct pan_wddm_kmod_vm *wvm,
                               struct pan_wddm_va_share *share,
                               uint64_t *out_start, uint64_t *out_size)
{
   uint64_t ws = 0;
   int idx;

   if (wvm->resv.n_data_windows >= PAN_WDDM_VA_DATA_WINDOW_MAX)
      return PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED;

   idx = wddm_va_share_empty_slot(share);
   const bool append = idx < 0;

   if (append) {
      if (share->n_windows == PAN_WDDM_VA_WINDOW_MAX)
         return PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED;
      idx = (int)share->n_windows;
   }

   switch (wddm_va_share_probe_window(wdev, share, &ws, true)) {
   case PAN_WDDM_WIN_PROBE_ABSENT:
      return PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED;
   case PAN_WDDM_WIN_PROBE_REMOVED:
      return PAN_KMOD_VM_ADD_WINDOW_FAILED;
   case PAN_WDDM_WIN_PROBE_FAILED:
      return PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED;
   case PAN_WDDM_WIN_PROBE_OK:
      break;
   }

   share->window_start[idx] = ws;
   share->window_owner[idx] = 1;
   if (append)
      share->n_windows++;
   if (p_atomic_read(&share->state) == PAN_WDDM_VM_RESV_NONE)
      p_atomic_set(&share->state, PAN_WDDM_VM_RESV_UNPROVEN);

   const uint32_t n = wvm->resv.n_data_windows;

   wvm->resv.data_windows[n] = ws;
   p_atomic_set(&wvm->resv.n_data_windows, n + 1);

   *out_start = ws;
   *out_size = PAN_WDDM_VA_WINDOW_SIZE;
   mesa_logi("pan_wddm_kmod: reserved GPU VA data window #%u [0x%" PRIX64
             ", 0x%" PRIX64 ") for VM; its first-window heap stays [0x%" PRIX64
             ", 0x%" PRIX64 ")",
             n + 1, ws, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE),
             wvm->resv.start, (uint64_t)(wvm->resv.start + wvm->resv.size));
   return 0;
}

/* 放掉本池还留着的整窗（第一次映射失败时的退路）。调用方持 share->lock。
 * 返回第一个失败的回码，全成功回 0 */
static NTSTATUS
wddm_va_share_drop_windows(struct pan_wddm_kmod_dev *wdev,
                           struct pan_wddm_va_share *share)
{
   NTSTATUS first = 0;

   for (uint32_t i = 0; i < share->n_windows; i++) {
      NTSTATUS nt;

      if (!share->window_start[i])
         continue;
      nt = pan_wddm_free_va(wdev, share->window_start[i], PAN_WDDM_VA_WINDOW_SIZE);
      if (nt != 0 && first == 0)
         first = nt;
      share->window_start[i] = 0;
      share->window_owner[i] = 0;
   }
   return first;
}

/* 进程级 GPU VA 记账的键：LUID 非 0 时用 LUID（KMT 传输、Vulkan 逻辑设备）
 * LUID 为 0（回调传输的运行时设备没有 LUID）时用运行时适配器句柄，避免同进程里
 * 两个运行时适配器上的设备并进同一份地址池。传输没有这一项时用 0（限制见
 * device-memory/README.md） */
uint64_t
pan_wddm_va_share_key(const struct pan_wddm_kmod_dev *wdev)
{
   if (wdev->luid)
      return wdev->luid;
   if (wdev->xport->va_share_key)
      return wdev->xport->va_share_key(wdev->xctx);
   return 0;
}

/* 不带 AUTO_VA 的 VM 取自己的 VA 堆（起的进程级记账，
 * 每个设备一个 4 GiB 以上的整窗）同适配器（记账键）的池还没有就建一份；
 * 池没退回时取一个整窗，退回后按 [1 GiB, 4 GiB) 切分分一段。
 * 返回 false 只在两种预留都分尽时（建 VM 应当失败，比"照建但地址必撞"诚实）
 * 预留失败不致命，写一行原因后照旧不预留（与  相同）。
 * 运行时没有给预留回调时按"传输没有预留入口"处理：不预留、不进退路、不使
 * 建 VM 失败。
 * 建池、并链与预留调用都在链表锁里：两个 VM 同时当"第一个"时后一个的预留
 * 会失败并落到不预留的退路，而不是各自预留同一段 */
static bool
wddm_vm_share_join(struct pan_wddm_kmod_dev *wdev, struct pan_wddm_kmod_vm *wvm)
{
   struct pan_wddm_va_share *share;
   const uint64_t key = pan_wddm_va_share_key(wdev);
   uint64_t grant_start = 0, grant_size = 0;
   uint32_t ordinal = 0;
   bool attached = false;

   /* 传输没有预留入口时直接不预留（自定义假表才走得到；KMT、dxcore 与回调
    * 传输都接了这一项）。D3D 用户态驱动的 VM 带 AUTO_VA，本来也不并进这里 */
   if (!wdev->xport->reserve_gpu_virtual_address)
      return true;

   simple_mtx_lock(&va_shares_lock);
   for (share = va_shares; share; share = share->next) {
      if (share->key == key)
         break;
   }
   if (!share) {
      share = calloc(1, sizeof(*share));
      if (!share) {
         simple_mtx_unlock(&va_shares_lock);
         mesa_loge("failed to allocate a pan_wddm_va_share object; "
                   "explicit-VA maps go on without a reservation");
         return true;
      }
      share->key = key;
      simple_mtx_init(&share->lock, mtx_plain);
      share->next = va_shares;
      va_shares = share;
   }

   simple_mtx_lock(&share->lock);

   /* 整窗：本进程还没退回时先试这一段 */
   if (!wddm_va_fallback_listed(key)) {
      int r = wddm_va_share_take_window(wdev, wvm, share);

      if (r == -2 || r == -3) {
         /* -2：运行时没有给预留回调，不预留、不进退路，VM 照建。-3：设备已
          * 移除，建 VM 失败。两种都不留空池在链表里 */
         const bool vm_ok = r == -2;

         if (share->vm_count == 0) {
            struct pan_wddm_va_share **pp = &va_shares;

            while (*pp && *pp != share)
               pp = &(*pp)->next;
            if (*pp)
               *pp = share->next;
            simple_mtx_unlock(&share->lock);
            simple_mtx_unlock(&va_shares_lock);
            simple_mtx_destroy(&share->lock);
            free(share);
            return vm_ok;
         }
         simple_mtx_unlock(&share->lock);
         simple_mtx_unlock(&va_shares_lock);
         return vm_ok;
      }
      if (r < 0) {
         simple_mtx_unlock(&share->lock);
         simple_mtx_unlock(&va_shares_lock);
         return false;
      }
      if (r > 0) {
         simple_mtx_unlock(&share->lock);
         simple_mtx_unlock(&va_shares_lock);
         return true;
      }
      /* r == 0：4 GiB 以上的预留失败，已经写完原因，接着走下面的退路 */
      wddm_va_fallback_add(key);
   }

   /* 退路（正常运行走不到；整段预留与切分的做法不变）
    * 整段预留 [1 GiB, 4 GiB) 已有时并进同一段分一段子区间，没有时整段预留、
    * 本 VM 按定值分走 2.5 GiB。用 share->size 判"整段已有"：退路生效前
    * share->state 可能已是 ACTIVE（前面几窗的映射成功过），不能拿状态当判据 */
   if (share->size) {
      share->vm_count++;
      ordinal = ++share->joined_total;
      attached = wddm_va_share_grant_alloc(share, &grant_start, &grant_size);
      if (attached) {
         const uint64_t share_start = share->start;
         const uint64_t share_end = share->start + share->size;

         simple_mtx_unlock(&share->lock);
         simple_mtx_unlock(&va_shares_lock);
         wvm->resv.share = share;
         wvm->resv.window = 0;
         wvm->resv.start = grant_start;
         wvm->resv.size = grant_size;
         mesa_logi("pan_wddm_kmod: logical device %u reuses the GPU VA "
                   "reservation [0x%" PRIX64 ", 0x%" PRIX64 ") already held "
                   "by this process; its VA heap is [0x%" PRIX64
                   ", 0x%" PRIX64 ")", ordinal, share_start, share_end,
                   grant_start, grant_start + grant_size);
         return true;
      }
      /* 整段已分完：每次都使建 VM 失败。不能落到下面重新预留整段——那次预留
       * 必然失败（这一段本进程已经预留着），失败后 VM 照建却没有子区间，
       * 堆取用户 VA 区间报的整段 [1 GiB, 4 GiB)，与已分给其他逻辑设备的子区间
       * 重叠，显式地址映射会互相覆盖。原因行只写第一次，行里写明此后同样失败、
       * 不再写行 */
      {
         const uint64_t share_start = share->start;
         const uint64_t share_end = share->start + share->size;
         const uint32_t in_use = share->vm_count - 1;
         const bool first = !share->fallback_exhausted_logged;

         share->vm_count--;
         share->joined_total--;
         share->fallback_exhausted_logged = true;
         simple_mtx_unlock(&share->lock);
         simple_mtx_unlock(&va_shares_lock);
         if (first)
            mesa_loge("pan_wddm_kmod: the GPU VA reservation [0x%" PRIX64
                      ", 0x%" PRIX64 ") of this process has no free range left "
                      "for another logical device (%u logical devices hold "
                      "all of it); the VM is not created, and later VM "
                      "creations on this reservation fail the same way "
                      "without another line",
                      share_start, share_end, in_use);
         return false;
      }
   }

   /* 退路的整段还没有（或刚被放掉）整段预留，本 VM 按定值分子区间 */
   {
      const uint64_t start = PAN_WDDM_USER_VA_START;
      const uint64_t size = PAN_WDDM_USER_VA_END - PAN_WDDM_USER_VA_START;
      uint64_t got = 0;
      NTSTATUS nt = wddm_reserve_va(wdev, start, size, &got);

      if (pan_wddm_nt_ok(nt) && got == start) {
         share->start = start;
         share->size = size;
         share->vm_count++;
         share->joined_total++;
         grant_size = MIN2(size, PAN_WDDM_VA_GRANT_FIRST);
         grant_start = start;
         share->rem_start = start + grant_size;
         /* 前面几窗的映射已经验证过时保持 ACTIVE；没验证过才要验这一次 */
         if (p_atomic_read(&share->state) == PAN_WDDM_VM_RESV_NONE)
            p_atomic_set(&share->state, PAN_WDDM_VM_RESV_UNPROVEN);
         simple_mtx_unlock(&share->lock);
         simple_mtx_unlock(&va_shares_lock);
         wvm->resv.share = share;
         wvm->resv.window = 0;
         wvm->resv.start = grant_start;
         wvm->resv.size = grant_size;
         mesa_logi("pan_wddm_kmod: reserved GPU VA [0x%" PRIX64 ", 0x%" PRIX64
                   ") for the driver-managed VA heap; automatic placements of "
                   "other devices in this process stay outside it (logical "
                   "device %u gets [0x%" PRIX64 ", 0x%" PRIX64 "))",
                   start, start + size, share->joined_total, grant_start,
                   grant_start + grant_size);
         return true;
      } else if (pan_wddm_nt_ok(nt) && got) {
         /* 给了 BaseAddress 却落在别处：放掉，不留一块没人管的预留 */
         pan_wddm_free_va(wdev, got, size);
      }
      if (share->vm_count == 0) {
         /* 没有任何 VM 引用（两条预留都失败）摘链并释放，不留一个空池 */
         struct pan_wddm_va_share **pp = &va_shares;

         while (*pp && *pp != share)
            pp = &(*pp)->next;
         if (*pp)
            *pp = share->next;
         simple_mtx_unlock(&share->lock);
         simple_mtx_unlock(&va_shares_lock);
         simple_mtx_destroy(&share->lock);
         free(share);
      } else {
         simple_mtx_unlock(&share->lock);
         simple_mtx_unlock(&va_shares_lock);
      }
      mesa_loge("pan_wddm_kmod: D3DKMTReserveGpuVirtualAddress [0x%" PRIX64
                ", 0x%" PRIX64 ") failed (nt=0x%08lX, returned va=0x%" PRIX64
                "); explicit-VA maps go on without a reservation and may collide "
                "with automatic placements of other devices in this process",
                start, start + size, (unsigned long)nt, got);
   }
   return true;
}

/* 按显式地址或 AUTO 映射。预留还没验证过（UNPROVEN）时在锁里映射：第一次
 * 成功置 ACTIVE；第一次失败且没有别的 VM 在用（vm_count == 1）时放掉那段预留、
 * 按原参数重试一次，之后不再预留；别的 VM 在用就保住预留、失败仍然上报
 * （vm_bind 的映射失败行有原因）。设备已移除或内存不足的失败不说明预留里不能
 * 映射：保住预留、状态仍为 UNPROVEN，失败仍然上报。ACTIVE 与 NONE 不加锁。
 * 放掉的是 4 GiB 以上的整窗时，顺带把本进程标记为退回
 * [1 GiB, 4 GiB)（share->legacy），之后建的逻辑设备走退路 */
NTSTATUS
pan_wddm_vm_map(struct pan_wddm_kmod_dev *wdev, struct pan_wddm_kmod_vm *wvm,
            D3DDDI_MAPGPUVIRTUALADDRESS *m, bool auto_va)
{
   const D3DDDI_MAPGPUVIRTUALADDRESS in = *m;
   struct pan_wddm_va_share *share = wvm->resv.share;
   NTSTATUS nt;
   bool dropped = false;

   if (auto_va || !share ||
       p_atomic_read(&share->state) != PAN_WDDM_VM_RESV_UNPROVEN ||
       !pan_wddm_vm_resv_covers(wvm, in.BaseAddress,
                            (uint64_t)in.SizeInPages * PAN_WDDM_PAGESIZE))
      return PAN_WDDM_CALL(wdev, map_gpu_virtual_address, m);

   simple_mtx_lock(&share->lock);
   nt = PAN_WDDM_CALL(wdev, map_gpu_virtual_address, m);
   if (p_atomic_read(&share->state) == PAN_WDDM_VM_RESV_UNPROVEN) {
      if (pan_wddm_nt_ok(nt) && m->VirtualAddress) {
         p_atomic_set(&share->state, PAN_WDDM_VM_RESV_ACTIVE);
      } else if (!pan_wddm_nt_ok(nt) && pan_wddm_kmod_nt_on_removed(wdev, nt)) {
         /* 设备已移除：这次失败不说明预留里不能映射。预留与状态原样留着，
          * 不放窗口、不把本适配器记成退回；失败由调用方上报 */
      } else if (!pan_wddm_nt_ok(nt) && wddm_nt_no_memory(nt)) {
         /* 内存不足：同上，预留与状态原样留着，下一次显式映射再验证；失败由
          * 调用方上报。放掉整窗会让本进程此后建的逻辑设备一直用 [1 GiB, 4 GiB)，
          * 内存不足消失之后也回不去。这一行每个进程只写第一次 */
         static uint32_t oom_logged;

         if (p_atomic_inc_return(&oom_logged) == 1)
            mesa_logw("pan_wddm_kmod: the first D3DKMTMapGpuVirtualAddress "
                      "inside the reserved GPU VA failed with out of memory "
                      "(nt=0x%08lX, va=0x%" PRIX64 ", pages=%" PRIu64 "); the "
                      "reservation is kept and the next explicit map checks it "
                      "again; the same reason is only counted after this",
                      (unsigned long)nt, in.BaseAddress,
                      (uint64_t)in.SizeInPages);
      } else if (share->vm_count == 1) {
         NTSTATUS resv_nt;

         if (wvm->resv.window) {
            const uint32_t idx = wvm->resv.window - 1;
            const uint64_t ws = share->window_start[idx];

            /* 本 VM 的窗口先记成空闲，随后整池一起放掉 */
            share->window_owner[idx] = 0;
            resv_nt = wddm_va_share_drop_windows(wdev, share);
            /* 整池的窗（含按需增配的数据窗）都放掉了：本 VM 的数据窗表也清空，
             * 之后的映射按无预留的独立块走、解除走 Free，与首窗同口径 */
            p_atomic_set(&wvm->resv.n_data_windows, 0);
            memset(wvm->resv.data_windows, 0, sizeof(wvm->resv.data_windows));
            mesa_loge("pan_wddm_kmod: the first D3DKMTMapGpuVirtualAddress inside "
                      "the GPU VA window [0x%" PRIX64 ", 0x%" PRIX64 ") above "
                      "4 GiB failed (nt=0x%08lX, va=0x%" PRIX64 ", pages=%" PRIu64
                      "); released the windows (nt=0x%08lX) and retried without a "
                      "reservation; this process falls back to the [0x%" PRIX64
                      ", 0x%" PRIX64 ") reservation of UMC-KMOD-DEV.T2",
                      ws, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE),
                      (unsigned long)nt,
                      in.BaseAddress, (uint64_t)in.SizeInPages,
                      (unsigned long)resv_nt, (uint64_t)PAN_WDDM_USER_VA_START,
                      (uint64_t)PAN_WDDM_USER_VA_END);
         } else {
            resv_nt = pan_wddm_free_va(wdev, share->start, share->size);
            mesa_loge("pan_wddm_kmod: the first D3DKMTMapGpuVirtualAddress inside "
                      "the reserved GPU VA [0x%" PRIX64 ", 0x%" PRIX64 ") failed "
                      "(nt=0x%08lX, va=0x%" PRIX64 ", pages=%" PRIu64 "); released "
                      "the reservation (nt=0x%08lX) and retried without it",
                      share->start, share->start + share->size, (unsigned long)nt,
                      in.BaseAddress, (uint64_t)in.SizeInPages,
                      (unsigned long)resv_nt);
         }
         p_atomic_set(&share->state, PAN_WDDM_VM_RESV_NONE);
         dropped = true;
         *m = in;
         nt = PAN_WDDM_CALL(wdev, map_gpu_virtual_address, m);
      }
   }
   simple_mtx_unlock(&share->lock);

   /* 预留已放掉：从链表摘除，后面的 VM 不再并进来；本 VM 仍持引用（vm_count
    * 不变），销毁时放掉结构。放掉的是 4 GiB 以上的整窗时还要记下本适配器已经
    * 退回 [1 GiB, 4 GiB)：之后建的逻辑设备走整段预留与切分的退路，不再试 4 GiB 以上 */
   if (dropped) {
      if (wvm->resv.window)
         wddm_va_fallback_record(share->key);
      wddm_va_share_unlink(share);
   }

   return nt;
}

/* 解除预留区里的一段映射：按 NoAccess、hAllocation 0 重新映射这一段，放回
 * Invalid 态（Map 文档允许这种用法）。Free 对它回 0xC000000D，见 wddm_free_va。
 * 开发板：NoAccess 回 0、分页 fence 为 0；那一段仍属预留，VidMm 自动选址不选进来，
 * 之后能再映射；内核收到的是把这些页表项写成无效
 *
 * 也不能 Free 之后再预留回去：预留的起点要 64 KiB 对齐，PanVK 的映射按 4 KiB
 * 对齐。
 * 设备已移除时这次调用失败（开发板实测回 0xC00002B6），按已解除返回 0 */
NTSTATUS
pan_wddm_vm_resv_unmap(struct pan_wddm_kmod_dev *wdev, struct pan_wddm_kmod_vm *wvm,
                   uint64_t va, uint64_t size, UINT64 *fence)
{
   static uint32_t fail_count;
   D3DDDI_MAPGPUVIRTUALADDRESS m;
   NTSTATUS nt;
   uint32_t n;

   /* 本次解除落在哪个预留窗口（首窗显式堆或某个数据窗）：日志按实际命中的
    * 区间打印，不误写首窗区间 */
   uint64_t range_start = wvm->resv.start;
   uint64_t range_size = wvm->resv.size;

   (void)wddm_vm_resv_range(wvm, va, size, &range_start, &range_size);

   memset(&m, 0, sizeof(m));
   m.hPagingQueue = wvm->hPagingQueue;
   m.BaseAddress = va;
   m.SizeInPages = size / PAN_WDDM_PAGESIZE;
   m.Protection.NoAccess = 1;
   nt = PAN_WDDM_CALL(wdev, map_gpu_virtual_address, &m);
   if (pan_wddm_nt_ok(nt)) {
      *fence = m.PagingFenceValue;
      if (!p_atomic_xchg(&wvm->resv.unmap_logged, 1))
         mesa_logi("pan_wddm_kmod: unmaps inside the reserved GPU VA [0x%" PRIX64
                   ", 0x%" PRIX64 ") go back to no-access with "
                   "D3DKMTMapGpuVirtualAddress (first: va=0x%" PRIX64
                   ", pages=%" PRIu64 ", nt=0x%08lX, paging fence %" PRIu64
                   "); the ranges stay reserved",
                   range_start, range_start + range_size, va,
                   (uint64_t)(size / PAN_WDDM_PAGESIZE), (unsigned long)nt,
                   (uint64_t)m.PagingFenceValue);
      return nt;
   }

   *fence = 0;
   /* 设备已移除：地址空间随设备作废，这一段无事可做，按已解除返回 */
   if (pan_wddm_kmod_removed_release(wdev, PAN_WDDM_RELEASE_UNMAP, nt, va, size))
      return 0;

   n = p_atomic_inc_return(&fail_count);
   if (n == 1 || n == 10 || (n % 100) == 0)
      mesa_loge("pan_wddm_kmod: unmapping GPU VA [0x%" PRIX64 ", +0x%" PRIX64
                ") inside the reserved range [0x%" PRIX64 ", 0x%" PRIX64
                ") failed: D3DKMTMapGpuVirtualAddress with Protection.NoAccess "
                "returned nt=0x%08lX (%u times)",
                va, size, range_start, range_start + range_size,
                (unsigned long)nt, (unsigned)n);
   return nt;
}

struct pan_kmod_vm *
pan_wddm_vm_create(struct pan_kmod_dev *dev, uint32_t flags, uint64_t va_start,
               uint64_t va_range)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   struct pan_wddm_kmod_vm *wvm;
   D3DKMT_CREATEPAGINGQUEUE pq;
   NTSTATUS nt;

   wvm = pan_kmod_dev_alloc(dev, sizeof(*wvm));
   if (!wvm) {
      pan_wddm_log_host_alloc_failure("pan_wddm_kmod_vm", sizeof(*wvm));
      return NULL;
   }

   /* 每进程 VA 空间由 dxgkrnl 隐式建（#12）这里的 VM 对象只承载
    * 分页队列（Map/MakeResident 的同步对象载体，kmtsmoke k） */
   memset(&pq, 0, sizeof(pq));
   pq.hDevice = wdev->hDevice;
   pq.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
   pq.PhysicalAdapterIndex = 0;
   nt = PAN_WDDM_CALL(wdev, create_paging_queue, &pq);
   if (nt != 0) {
      mesa_loge("D3DKMTCreatePagingQueue failed (nt=0x%08lX)", (unsigned long)nt);
      pan_kmod_dev_free(dev, wvm);
      return NULL;
   }

   wvm->hPagingQueue = pq.hPagingQueue;
   wvm->hQueueSync = pq.hSyncObject;
   wvm->fence_cpu = (volatile UINT64 *)pq.FenceValueCPUVirtualAddress;

   /* WDDM 无独立 VM 句柄（每进程一张 VM），handle 恒 0。va_start/va_range 只用于
    * 不带 AUTO_VA 的 VM：调用方自己从这一段取显式 VA。这一段进程级
    * 共用，每个 VM 取一个 4 GiB 对齐、位于 4 GiB 以上的整窗
    * （wddm_vm_share_join），显式 VA 的堆区间由
    * pan_wddm_kmod_vm_explicit_va_range 取回；窗口用尽或退路分完时建 VM 失败 */
   pan_kmod_vm_init(&wvm->base, dev, 0, flags, PAN_PGSIZE_4K | PAN_PGSIZE_2M);

   /* VM 时间线的锁（TRACK_ACTIVITY 才有，panthor_kmod.c 同款；fence/点值由 zalloc 清零） */
   if (flags & PAN_KMOD_VM_FLAG_TRACK_ACTIVITY)
      simple_mtx_init(&wvm->sync.lock, mtx_plain);

   if (!(flags & PAN_KMOD_VM_FLAG_AUTO_VA) && va_start && va_range &&
       !wddm_vm_share_join(wdev, wvm)) {
      /* 预留分完：PanVK 的堆没有区间可用，建 VM 失败（日志在 join 里写过） */
      if (flags & PAN_KMOD_VM_FLAG_TRACK_ACTIVITY)
         simple_mtx_destroy(&wvm->sync.lock);
      {
         D3DDDI_DESTROYPAGINGQUEUE dq = { .hPagingQueue = wvm->hPagingQueue };
         NTSTATUS pq_nt = PAN_WDDM_CALL(wdev, destroy_paging_queue, &dq);

         if (pq_nt != 0 &&
             !pan_wddm_kmod_removed_release(wdev, PAN_WDDM_RELEASE_PAGING_QUEUE,
                                            pq_nt, wvm->hPagingQueue, 0))
            mesa_loge("D3DKMTDestroyPagingQueue failed (nt=0x%08lX)",
                      (unsigned long)pq_nt);
      }
      pan_kmod_dev_free(dev, wvm);
      return NULL;
   }

   return &wvm->base;
}

void
pan_wddm_vm_destroy(struct pan_kmod_vm *vm)
{
   struct pan_wddm_kmod_vm *wvm = to_wddm_vm(vm);
   struct pan_wddm_kmod_dev *vm_wdev = to_wddm_dev(vm->dev);
   /* 遗留的 GPU 映射不逐个解除（PanVK 拆 priv_bo 时已经解除过；预留区里漏下的
    * 随下面整段预留放掉，其余进程退出时 dxgkrnl 最后的处理，kmtsmoke Teardown
    *  同形态只拆分页队列） */
   D3DDDI_DESTROYPAGINGQUEUE dq = { .hPagingQueue = wvm->hPagingQueue };
   NTSTATUS nt;

   /* 视频提交的待等分页点里可能还有本 VM 分页栅栏的点（持有 VM 的一方经
    * pan_wddm_kmod_video_note_paging 交进去）。视频命令缓冲可以比 VM 晚拆（D3D12
    * 设备先拆逻辑设备、后拆设备级的视频命令缓冲），拆分页队列之后栅栏的已完成值
    * 映射不再可读，所以先删掉这些点。 */
   pan_wddm_kmod_video_forget_paging_fence(vm->dev, (uint32_t)wvm->hQueueSync);
   nt = PAN_WDDM_CALL(vm_wdev, destroy_paging_queue, &dq);

   if (nt != 0 &&
       !pan_wddm_kmod_removed_release(vm_wdev, PAN_WDDM_RELEASE_PAGING_QUEUE, nt,
                                      wvm->hPagingQueue, 0))
      mesa_loge("D3DKMTDestroyPagingQueue failed (nt=0x%08lX)", (unsigned long)nt);

   /* 共用记账的引用减一：最后一个 VM 销毁时才放掉预留（不放的话同进程下一个
    * 逻辑设备预留不到）。每个设备持一个 4 GiB 以上的整窗：
    * 不是最后一个时只把窗口放回池里（保留向 VidMm 的预留，下一个设备直接复用，
    * 不写日志）最后一个销毁时逐个整段 Free，VidMm 连同里面还没解除的映射一起
    * 放掉；分页队列已拆也仍然成功。
    * 退路的整段预留同样在最后一个销毁时放掉。
    * 放不掉只写一行，进程退出时 dxgkrnl 收回 */
   if (wvm->resv.share) {
      struct pan_wddm_va_share *share = wvm->resv.share;
      struct pan_wddm_kmod_dev *wdev = to_wddm_dev(vm->dev);
      bool last;

      /* 引用归零与摘链在同一段链表锁里做：建 VM 的一侧在链表锁里查这份池并
       * 加入（wddm_vm_share_join），归零之后、摘链之前放开过锁的话，另一个
       * 线程会加入一份马上被释放的池，之后它的映射与销毁读写的都是已释放的
       * 内存 */
      simple_mtx_lock(&va_shares_lock);
      simple_mtx_lock(&share->lock);
      share->vm_count--;
      last = share->vm_count == 0;
      if (wvm->resv.window) {
         const uint32_t idx = wvm->resv.window - 1;

         if (share->window_owner[idx])
            share->window_owner[idx]--;
      }
      if (last) {
         for (uint32_t i = 0; i < share->n_windows; i++) {
            NTSTATUS resv_nt;

            if (!share->window_start[i])
               continue;
            mesa_logi("pan_wddm_kmod: the last logical device using the GPU VA "
                      "window [0x%" PRIX64 ", 0x%" PRIX64 ") of this process was "
                      "destroyed; releasing it", share->window_start[i],
                      (uint64_t)(share->window_start[i] + PAN_WDDM_VA_WINDOW_SIZE));
            resv_nt = pan_wddm_free_va(wdev, share->window_start[i],
                                   PAN_WDDM_VA_WINDOW_SIZE);
            if (resv_nt != 0)
               mesa_loge("pan_wddm_kmod: releasing the GPU VA window [0x%"
                         PRIX64 ", 0x%" PRIX64 ") failed (nt=0x%08lX)",
                         share->window_start[i],
                         (uint64_t)(share->window_start[i] + PAN_WDDM_VA_WINDOW_SIZE),
                         (unsigned long)resv_nt);
            else
               mesa_logi("pan_wddm_kmod: released the GPU VA window [0x%"
                         PRIX64 ", 0x%" PRIX64 ") together with any mappings "
                         "still inside it", share->window_start[i],
                         (uint64_t)(share->window_start[i] + PAN_WDDM_VA_WINDOW_SIZE));
            share->window_start[i] = 0;
            share->window_owner[i] = 0;
         }
         if (share->state != PAN_WDDM_VM_RESV_NONE && share->size) {
            NTSTATUS resv_nt;

            mesa_logi("pan_wddm_kmod: the last logical device using the GPU VA "
                      "reservation [0x%" PRIX64 ", 0x%" PRIX64 ") of this "
                      "process was destroyed; releasing it", share->start,
                      share->start + share->size);
            resv_nt = pan_wddm_free_va(wdev, share->start, share->size);
            if (resv_nt != 0)
               mesa_loge("pan_wddm_kmod: releasing the GPU VA reservation [0x%"
                         PRIX64 ", 0x%" PRIX64 ") failed (nt=0x%08lX)",
                         share->start, share->start + share->size,
                         (unsigned long)resv_nt);
            else
               mesa_logi("pan_wddm_kmod: released the GPU VA reservation [0x%"
                         PRIX64 ", 0x%" PRIX64 ") together with any mappings "
                         "still inside it", share->start,
                         share->start + share->size);
         }
         p_atomic_set(&share->state, PAN_WDDM_VM_RESV_NONE);
      } else {
         /* 不是最后一个：首窗留在池里给后面的设备复用；本 VM 按需增配的数据窗
          * 归它独占，立即向 VidMm 放掉整窗并清空表项，槽位可被后面的新窗复用
          * （不泄漏窗口表项） */
         const uint32_t n_win = p_atomic_read(&wvm->resv.n_data_windows);

         for (uint32_t j = 0; j < n_win && j < PAN_WDDM_VA_DATA_WINDOW_MAX; j++) {
            const uint64_t ws = wvm->resv.data_windows[j];

            if (!ws)
               continue;
            for (uint32_t i = 0; i < share->n_windows; i++) {
               NTSTATUS resv_nt;

               if (share->window_start[i] != ws)
                  continue;
               resv_nt = pan_wddm_free_va(wdev, ws, PAN_WDDM_VA_WINDOW_SIZE);
               if (resv_nt != 0)
                  mesa_loge("pan_wddm_kmod: releasing the GPU VA data window [0x%"
                            PRIX64 ", 0x%" PRIX64 ") failed (nt=0x%08lX)",
                            ws, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE),
                            (unsigned long)resv_nt);
               else
                  mesa_logi("pan_wddm_kmod: released the GPU VA data window [0x%"
                            PRIX64 ", 0x%" PRIX64 ") of the destroyed VM "
                            "together with any mappings still inside it",
                            ws, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE));
               share->window_start[i] = 0;
               share->window_owner[i] = 0;
               break;
            }
         }
         p_atomic_set(&wvm->resv.n_data_windows, 0);
         memset(wvm->resv.data_windows, 0, sizeof(wvm->resv.data_windows));

         if (wvm->resv.window == 0 && share->size)
            wddm_va_share_grant_return(share, wvm->resv.start, wvm->resv.size);
      }
      if (last)
         wddm_va_share_unlink_locked(share);
      simple_mtx_unlock(&share->lock);
      simple_mtx_unlock(&va_shares_lock);

      if (last) {
         simple_mtx_destroy(&share->lock);
         free(share);
      }
   }

   /* 锁对称地拆；fence 懒建过才毁（PanVK 的 VM 不建）destroy 回 NTSTATUS 原值，日志归调用方 */
   if (vm->flags & PAN_KMOD_VM_FLAG_TRACK_ACTIVITY)
      simple_mtx_destroy(&to_wddm_vm(vm)->sync.lock);
   if (to_wddm_vm(vm)->sync.fence.handle) {
      NTSTATUS sync_nt = pan_wddm_fence_destroy(vm->dev, &to_wddm_vm(vm)->sync.fence);

      if (sync_nt != 0)
         mesa_loge("D3DKMTDestroySynchronizationObject failed (nt=0x%08lX)",
                   (unsigned long)sync_nt);
   }

   pan_kmod_dev_free(vm->dev, to_wddm_vm(vm));
}

/* rk3588gpu-win：本设备当前是否具备按需增配 4 GiB 数据窗的能力。无预留入口
 * （传输没接入口）、运行时回调缺失（ENTRY_ABSENT，探测一次 4 GiB 整窗预留并
 * 立即放掉来辨认）、本适配器已退回 [1 GiB, 4 GiB) 单窗、或设备已移除时为
 * false。区间被别的池/驱动占着（RANGE_BUSY）说明 VidMm 有预留能力，算 true。
 * 结果缓存在 wdev->va_extend_cap 里（ENTRY_ABSENT 与能扩窗两种结论是永久的；
 * 遗留退路判断每次现查） */
bool
pan_wddm_dev_can_add_va_windows(struct pan_kmod_dev *dev)
{
   struct pan_wddm_kmod_dev *wdev;
   uint64_t got = 0;
   NTSTATUS nt;
   int32_t cached;

   if (!dev || dev->ops != &pan_wddm_kmod_ops)
      return false;
   wdev = to_wddm_dev(dev);

   if (!wdev->xport->reserve_gpu_virtual_address)
      return false;
   if (pan_wddm_va_share_uses_legacy(pan_wddm_va_share_key(wdev)))
      return false;

   cached = p_atomic_read(&wdev->va_extend_cap);
   if (cached)
      return cached == 1;

   nt = wddm_reserve_va(wdev, PAN_WDDM_VA_WINDOW_BASE,
                        PAN_WDDM_VA_WINDOW_SIZE, &got);
   if (nt == PAN_WDDM_NT_ENTRY_ABSENT) {
      p_atomic_set(&wdev->va_extend_cap, 2);
      return false;
   }
   if (!pan_wddm_nt_ok(nt) && pan_wddm_kmod_nt_on_removed(wdev, nt))
      return false;
   if (pan_wddm_nt_ok(nt) && got)
      pan_wddm_free_va(wdev, got, PAN_WDDM_VA_WINDOW_SIZE);

   if (pan_wddm_nt_ok(nt) || nt == PAN_WDDM_NT_RANGE_BUSY) {
      p_atomic_set(&wdev->va_extend_cap, 1);
      return true;
   }
   return false;
}

/* rk3588gpu-win：为同一个 VM 按需再预留一个 4 GiB 数据窗。首窗（显式 VA 堆
 * 区间）完全不动；新窗从同一进程/适配器的共用窗口表里取，归本 VM 独占，
 * 销毁时归还。退路模式（[1 GiB, 4 GiB) 单窗）、没有预留入口、池不参与共用
 * 预留（包括设备已把整池放掉的退路）时返回 UNSUPPORTED 且不改动任何状态；
 * 窗口表满或暂时没有可预留的窗返回 EXHAUSTED，同样不破坏已有首窗。 */
int
pan_wddm_vm_add_va_window(struct pan_kmod_vm *vm, uint64_t *out_start,
                          uint64_t *out_size)
{
   struct pan_wddm_kmod_vm *wvm;
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_va_share *share;
   uint64_t key;
   int ret;

   if (!vm || !out_start || !out_size ||
       vm->dev->ops != &pan_wddm_kmod_ops)
      return PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED;

   *out_start = 0;
   *out_size = 0;
   wvm = to_wddm_vm(vm);
   wdev = to_wddm_dev(vm->dev);
   share = wvm->resv.share;

   /* 没有预留入口（运行时没有给回调）或本 VM 不在整窗里（AUTO_VA、预留失败
    * 不预留、退路 [1 GiB, 4 GiB) 的单窗子区间）：没有共用整窗池可扩 */
   if (!wdev->xport->reserve_gpu_virtual_address || !share ||
       wvm->resv.window == 0 || wvm->resv.size != PAN_WDDM_VA_WINDOW_HEAP)
      return PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED;

   if (wvm->resv.n_data_windows >= PAN_WDDM_VA_DATA_WINDOW_MAX)
      return PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED;

   key = pan_wddm_va_share_key(wdev);

   /* 与建 VM / 销毁 VM / 退路放窗同一把链表锁 → share 锁的次序；共享窗口表的
    * 读改都在两把锁内，跨设备/跨池并发申请不会拿到同一个位置（VidMm 仲裁 +
    * 本池的 holds 跳过已持有的窗） */
   simple_mtx_lock(&va_shares_lock);
   simple_mtx_lock(&share->lock);
   if (share->unlinked || wddm_va_fallback_listed(key) ||
       p_atomic_read(&share->state) == PAN_WDDM_VM_RESV_NONE)
      ret = PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED;
   else
      ret = wddm_va_share_take_data_window(wdev, wvm, share, out_start,
                                           out_size);
   simple_mtx_unlock(&share->lock);
   simple_mtx_unlock(&va_shares_lock);
   return ret;
}

/* 按给定起点为 VM 预留一个数据窗（pan_wddm_vm_add_va_window_at 的主体）：前提
 * 与 wddm_va_share_take_data_window 相同，窗由调用方指定而不是探测。调用方持
 * va_shares_lock 与 share->lock。返回 pan_kmod_vm_add_va_window_at 的口径。 */
static int
wddm_va_share_take_data_window_at(struct pan_wddm_kmod_dev *wdev,
                                  struct pan_wddm_kmod_vm *wvm,
                                  struct pan_wddm_va_share *share, uint64_t ws)
{
   uint64_t got = 0;
   NTSTATUS nt;
   int idx;

   if (wvm->resv.n_data_windows >= PAN_WDDM_VA_DATA_WINDOW_MAX)
      return PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED;

   /* 本池已持有这一窗（别的 VM 的首窗或数据窗，或池里留着给下一台设备复用的
    * 首窗）：不能再交给这个 VM */
   if (wddm_va_share_holds(share, ws))
      return PAN_KMOD_VM_ADD_WINDOW_BUSY;

   /* 表满时不向 VidMm 发起预留（与 wddm_va_share_take_data_window 相同） */
   idx = wddm_va_share_empty_slot(share);
   const bool append = idx < 0;

   if (append) {
      if (share->n_windows == PAN_WDDM_VA_WINDOW_MAX)
         return PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED;
      idx = (int)share->n_windows;
   }

   /* 回码的折算照 wddm_va_share_probe_window：区间不空闲（别的池或别的驱动占
    * 着）是 BUSY；运行时没有预留回调是 UNSUPPORTED；设备已移除与其余失败是
    * FAILED；成功却落在别处时放掉，按 BUSY。 */
   nt = wddm_reserve_va(wdev, ws, PAN_WDDM_VA_WINDOW_SIZE, &got);
   if (nt == PAN_WDDM_NT_ENTRY_ABSENT)
      return PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED;
   if (!pan_wddm_nt_ok(nt)) {
      if (pan_wddm_kmod_nt_on_removed(wdev, nt))
         return PAN_KMOD_VM_ADD_WINDOW_FAILED;
      return nt == PAN_WDDM_NT_RANGE_BUSY ? PAN_KMOD_VM_ADD_WINDOW_BUSY
                                          : PAN_KMOD_VM_ADD_WINDOW_FAILED;
   }
   if (got != ws) {
      if (got)
         pan_wddm_free_va(wdev, got, PAN_WDDM_VA_WINDOW_SIZE);
      return PAN_KMOD_VM_ADD_WINDOW_BUSY;
   }

   share->window_start[idx] = ws;
   share->window_owner[idx] = 1;
   if (append)
      share->n_windows++;
   if (p_atomic_read(&share->state) == PAN_WDDM_VM_RESV_NONE)
      p_atomic_set(&share->state, PAN_WDDM_VM_RESV_UNPROVEN);

   const uint32_t n = wvm->resv.n_data_windows;

   wvm->resv.data_windows[n] = ws;
   p_atomic_set(&wvm->resv.n_data_windows, n + 1);

   mesa_logi("pan_wddm_kmod: reserved GPU VA data window #%u [0x%" PRIX64
             ", 0x%" PRIX64 ") at the requested address for VM (replay at a "
             "given GPU address); its first-window heap stays [0x%" PRIX64
             ", 0x%" PRIX64 ")",
             n + 1, ws, (uint64_t)(ws + PAN_WDDM_VA_WINDOW_SIZE),
             wvm->resv.start, (uint64_t)(wvm->resv.start + wvm->resv.size));
   return 0;
}

/* rk3588gpu-win：按给定起点为同一个 VM 预留一个 4 GiB 数据窗（D3D12 按 GPU 地址
 * 回放：抓帧进程里的应用堆落在某个数据窗里，回放进程要在同一地址上重建）。前提
 * 检查与 pan_wddm_vm_add_va_window 相同；window_start 必须 4 GiB 对齐、整窗落在
 * [PAN_WDDM_VA_WINDOW_BASE, PAN_WDDM_VA_WINDOW_LIMIT) 里，否则回 FAILED。销毁路径
 * 按 data_windows 放窗，不用另改。 */
int
pan_wddm_vm_add_va_window_at(struct pan_kmod_vm *vm, uint64_t window_start,
                             uint64_t *out_size)
{
   struct pan_wddm_kmod_vm *wvm;
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_va_share *share;
   uint64_t key;
   int ret;

   if (!vm || !out_size || vm->dev->ops != &pan_wddm_kmod_ops)
      return PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED;

   *out_size = 0;
   wvm = to_wddm_vm(vm);
   wdev = to_wddm_dev(vm->dev);
   share = wvm->resv.share;

   if (!wdev->xport->reserve_gpu_virtual_address || !share ||
       wvm->resv.window == 0 || wvm->resv.size != PAN_WDDM_VA_WINDOW_HEAP)
      return PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED;

   if ((window_start & (PAN_WDDM_VA_WINDOW_SIZE - 1)) != 0 ||
       window_start < PAN_WDDM_VA_WINDOW_BASE ||
       window_start > PAN_WDDM_VA_WINDOW_LIMIT - PAN_WDDM_VA_WINDOW_SIZE)
      return PAN_KMOD_VM_ADD_WINDOW_FAILED;

   if (wvm->resv.n_data_windows >= PAN_WDDM_VA_DATA_WINDOW_MAX)
      return PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED;

   key = pan_wddm_va_share_key(wdev);

   /* 锁次序与 pan_wddm_vm_add_va_window 相同 */
   simple_mtx_lock(&va_shares_lock);
   simple_mtx_lock(&share->lock);
   if (share->unlinked || wddm_va_fallback_listed(key) ||
       p_atomic_read(&share->state) == PAN_WDDM_VM_RESV_NONE)
      ret = PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED;
   else
      ret = wddm_va_share_take_data_window_at(wdev, wvm, share, window_start);
   simple_mtx_unlock(&share->lock);
   simple_mtx_unlock(&va_shares_lock);

   if (ret == 0)
      *out_size = PAN_WDDM_VA_WINDOW_SIZE;
   return ret;
}

/* rk3588gpu-win：取这个 VM 的显式 VA 堆区间。进出同用：调用方先把
 * pan_kmod_vm_create 传的 va_start / va_range 填进 *io_start / *io_size，
 * VM 参与进程级共用预留时改写成分到的子区间；不参与（AUTO_VA、预留失败退回
 * 不预留、传输没有预留入口）时原样返回。PanVK 建逻辑设备后用它初始化自己的
 * util_vma_heap，多个逻辑设备的堆因此互不重叠 */
void
pan_wddm_kmod_vm_explicit_va_range(struct pan_kmod_vm *vm, uint64_t *io_start,
                                   uint64_t *io_size)
{
   struct pan_wddm_kmod_vm *wvm;

   if (!vm || !io_start || !io_size || vm->dev->ops != &pan_wddm_kmod_ops)
      return;

   wvm = to_wddm_vm(vm);
   if (!wvm->resv.share)
      return;

   *io_start = wvm->resv.start;
   *io_size = wvm->resv.size;
}

/* rk3588gpu-win：vm_bind 末尾把本批 Map/MakeResident 的最大分页点单调记入
 * wvm->paging_pending（cmpxchg 重试，无锁：bind 可从多线程进，取 max 幂等）。
 * WDK 口径（d3dukmdt.h，D3DDDI_MAKERESIDENT.PagingFenceValue）
 * 分页 fence 是"提交使用这些资源的命令之前"要同步的点——不要求 CPU 在映射时
 * 就等；提交路径用 pan_wddm_kmod_vm_paging_point 取点、并进 GPU 侧等待 */
void
pan_wddm_vm_record_paging_fence(struct pan_wddm_kmod_vm *wvm, UINT64 value)
{
   uint64_t old = p_atomic_read(&wvm->paging_pending);

   while (old < value) {
      uint64_t seen = p_atomic_cmpxchg(&wvm->paging_pending, old, value);

      if (seen == old)
         break;
      old = seen;
   }
}



/* ---- VM 时间线（接口注见 pan_wddm_kmod.h）语义照 panthor_kmod.c（vm_sync_*）
 * 非 shared 分支，但时间线对象是懒建的 monitored fence 而非内核 syncobj——点值全在 UMD
 * 记账，内核调用只有 fence 建毁 + 提交层的 GPU 等/信号。同一 VM 上有几个提交上下文时读数
 * 按各组的完成顺序前进，到点不代表前序全部完成，所以本后端不在 BO 上记 VM 时间线的读写点，
 * BO 的空闲由提交方按上下文记账（gallium/drivers/panfrost/pan_bo_sync.h）。
 */

/* 懒建时间线 fence（须持 sync.lock；初值 = last_point 只为防御记账错位）。建成后句柄
 * 终生不换（TDR 饱和也不重建， 值快照的前提）建失败下次再试，并留一行日志 */
static bool
wddm_vm_sync_fence_ensure(struct pan_wddm_kmod_vm *wvm)
{
   if (wvm->sync.fence.handle)
      return true;

   int ret = pan_wddm_fence_create(wvm->base.dev, wvm->sync.last_point, &wvm->sync.fence);
   if (ret != 0) {
      mesa_loge("failed to create the vm timeline fence (ret=%d)", ret);
      wvm->sync.fence = (struct pan_wddm_fence){0};
      return false;
   }

   return true;
}

/* 完整快照（pan_wddm_kmod.h 追加导出）GPU 等/信号与 ctx fence 都要三件套 */
bool
pan_wddm_kmod_vm_sync_snapshot(struct pan_kmod_vm *vm, struct pan_wddm_fence *out)
{
   struct pan_wddm_kmod_vm *wvm = to_wddm_vm(vm);
   bool ok;

   assert(vm->flags & PAN_KMOD_VM_FLAG_TRACK_ACTIVITY);
   simple_mtx_lock(&wvm->sync.lock);
   ok = wddm_vm_sync_fence_ensure(wvm);
   *out = wvm->sync.fence;
   simple_mtx_unlock(&wvm->sync.lock);
   return ok;
}

uint32_t
panthor_kmod_vm_sync_handle(struct pan_kmod_vm *vm)
{
   struct pan_wddm_fence fence;

   return pan_wddm_kmod_vm_sync_snapshot(vm, &fence) ? fence.handle : 0;
}

/* rk3588gpu-win：查"当前待同步的分页点"——vm_bind 不再 CPU 等分页 fence 后，
 * 提交路径（gallium pan_csf.c 的 csf_submit_batch 与 csf_init_context 的 init 批
 * ——后者由  验收补、PanVK panvk_queue_submit_ioctl 与 init_subqueue 的 init
 * CS）在 SubmitCommand 之前用它取 {分页 fence, 点} 并进 GPU 侧等待
 * （pan_wddm_fence_wait_from_gpu）PanVK bind 队列在 CPU 发 signal 前用它 CPU 等
 * （验收补，WBS 下 GPU 队列可能先于 bind 查点，见 panvk_vX_bind_queue.c）。true = 有点要等（*out_fence =
 * 分页队列的 monitored fence 三件套、*out_point = 待同步点，CPU 直读判过未完成）
 * false = 不用等（从没有过分页，或 fence 当前值已过点——不重复等；*out_fence
 * 已填、*out_point 不动，调用方先清零即可直接并进"值 0 跳过"的等待集）。
 * 快照无锁：fence 三件套（hQueueSync / fence_cpu）在 wddm_vm_create 后不变；
 * 与并发的 vm_bind 取 max 之间只漏"更晚的新点"，而新映射不可能出现在本批已
 * 建好的 CS 流里，恰好不用等（稀疏绑定例外：VA 先于映射存在、CS 里早已引用，
 * WBS 下 GPU 批可先提交后绑定——由 PanVK bind 队列发 signal 前 CPU 等点兜住，
 *  验收）。TDR/设备移除时读到饱和值（>= 点）回 false，
 * 提交自身会以 -ENODEV 失败，语义与原语的快路径一致 */
bool
pan_wddm_kmod_vm_paging_point(struct pan_kmod_vm *vm,
                              struct pan_wddm_fence *out_fence,
                              uint64_t *out_point)
{
   struct pan_wddm_kmod_vm *wvm = to_wddm_vm(vm);
   uint64_t point = p_atomic_read(&wvm->paging_pending);

   *out_fence = (struct pan_wddm_fence){
      .handle = wvm->hQueueSync,
      .cpu_va = wvm->fence_cpu,
   };

   if (!point || pan_wddm_fence_read(out_fence) >= point)
      return false;

   *out_point = point;
   return true;
}

uint64_t
panthor_kmod_vm_sync_lock(struct pan_kmod_vm *vm)
{
   struct pan_wddm_kmod_vm *wvm = to_wddm_vm(vm);

   assert(vm->flags & PAN_KMOD_VM_FLAG_TRACK_ACTIVITY);
   simple_mtx_lock(&wvm->sync.lock);
   wddm_vm_sync_fence_ensure(wvm);
   return wvm->sync.last_point;
}

void
panthor_kmod_vm_sync_unlock(struct pan_kmod_vm *vm, uint64_t new_sync_point)
{
   struct pan_wddm_kmod_vm *wvm = to_wddm_vm(vm);

   assert(vm->flags & PAN_KMOD_VM_FLAG_TRACK_ACTIVITY);
   assert(new_sync_point >= wvm->sync.last_point);

   /* panthor 还断言"新点已挂 fence"（panthor_kmod.c）GPU 信号由提交层在 unlock 前发，无从查，不搬 */
   wvm->sync.last_point = new_sync_point;
   simple_mtx_unlock(&wvm->sync.lock);
}

#endif /* PAN_WDDM */
