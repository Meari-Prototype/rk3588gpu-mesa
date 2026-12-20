/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * pan_wddm_kmod.c 按职责拆出的页表更新模块：平铺资源的 GPU 地址更新（中立操作到 DDI 转换、
 * 立即映射/解除映射退路、回调与 KMT 两路、VM 状态查询与时间戳查询）。
 * 内容自原 pan_wddm_kmod.c L6441-7136 原样搬移。
 */

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#ifdef _WIN32
/* 顶层 meson.build 已在命令行定义 WIN32_LEAN_AND_MEAN；加守卫以免宏重定义告警 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>       /* _getpid：预算采样行的进程号 */
#include <winternl.h>      /* NTSTATUS（d3dkmthk.h 用它但自己不定义） */
#include <d3dkmthk.h>
#else
/* Linux 来宾档：类型由 ABI 头提供，不包含 Windows SDK 头 */
#include "pan_wddm_abi_dev.h"
#include "pan_wddm_abi_alloc.h"
#include "pan_wddm_abi_sync.h"
#include <unistd.h>        /* getpid：预算采样行的进程号 */
#endif

#include <assert.h>
#include <errno.h>      /* 让出阈值环境变量解析的 ERANGE；errno 返回码 */
#include <inttypes.h>
#include <stdio.h>      /* snprintf：拼导入成功那一行的前缀 */
#include <stdlib.h>     /* strtoull：解析让出阈值环境变量 */
#include <string.h>

#include "rk3588gpu_wddm.h"   /* Escape 信封/码表、RKG_ALLOC_PRIV2、RKG_PROT_*、QAI 头 */
#include "rk3588gpu_uapi.h"   /* rkgpu_panthor_dev_query 与 DEV_QUERY 四类结构 */
/* 两个 Windows 前端共用的共享描述块（只读包含）VK 导入档按它判"布局由描述块
 * 承担"，有合格描述块时头部字段一个都不核 */
#include "pan_wddm_shared_desc.h"
/* 可共享分配的运行时私有数据（导出时写 D3D12 认得的一份，按全局句柄打开时
 * 从中取键控互斥） */
#include "pan_wddm_rt_priv.h"
#include "pan_wddm_keyed_mutex_status.h"
#include "pan_wddm_rt_version.h"

#include "util/macros.h"
#include "util/os_misc.h"   /* os_get_option：让出阈值的环境变量 */
#include "util/os_time.h"   /* OS_TIMEOUT_INFINITE */
#include "c11/threads.h"    /* 已让出的 BO 被批次引用的线程本地记录 */

#include "pan_kmod.h"
#include "pan_kmod_backend.h"
#include "pan_wddm_kmod.h"
#include "pan_wddm_fence.h"   /* VM 时间线的 monitored fence 原语 */
/* 设备结构 pan_wddm_kmod_dev 与 to_wddm_dev 在私有头里，与
 * pan_wddm_kmod_submit.c（组/提交/tiler heap）共用；本文件的 bo/vm 结构
 * 与 to_wddm_bo/to_wddm_vm 只有本文件用，定义在下面 */
#include "pan_wddm_kmod_priv.h"
/* 置错误态的那一次补读设备状态的日志拼行（纯函数） */
#include "pan_wddm_devstate_log.h"
/* 传输表（struct pan_wddm_xport）与 KMT 传输实例声明 */
#include "pan_wddm_xport.h"
#include "pan_wddm_kmod_video.h"   /* pan_wddm_kmod_video_dev_destroyed */
#include "pan_wddm_kmod_video_paging.h"   /* pan_wddm_kmod_video_forget_paging_fence */
/* 分配日志（ETW）的登记记录与事件——每个 BO 一条记录。
 * Linux 来宾没有 ETW（也无法链接 advapi32），包含与调用都在 Windows 档。 */
#ifdef _WIN32
#include "pan_wddm_umdetw.h"
#endif

/* ---- 页表更新（平铺资源的 GPU 地址更新，D11-OPT-TGVA） ---- */

/* 中立操作 → D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION。KMT、回调与 dxcore 三个
 * 传输共用这一份转换：字段含义照 WDK 的该结构。MAP 的
 * DriverProtection 固定 0（驱动未用驱动侧保护），保护位只从 MapProtect /
 * Unmap 搬。 */
void
pan_wddm_update_va_op_to_ddi(const struct pan_kmod_va_update_op *in,
                             D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION *out)
{
   const uint64_t alloc_size =
      in->map.alloc_size ? in->map.alloc_size : in->va.size;

   memset(out, 0, sizeof(*out));
   out->OperationType =
      (D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION_TYPE)in->type;

   switch (in->type) {
   case PAN_KMOD_VA_UPDATE_MAP:
      out->Map.BaseAddress = in->va.start;
      out->Map.SizeInBytes = in->va.size;
      out->Map.hAllocation = (D3DKMT_HANDLE)in->map.bo->handle;
      out->Map.AllocationOffsetInBytes = in->map.offset;
      out->Map.AllocationSizeInBytes = alloc_size;
      break;

   case PAN_KMOD_VA_UPDATE_MAP_PROTECT:
      out->MapProtect.BaseAddress = in->va.start;
      out->MapProtect.SizeInBytes = in->va.size;
      out->MapProtect.hAllocation = (D3DKMT_HANDLE)in->map.bo->handle;
      out->MapProtect.AllocationOffsetInBytes = in->map.offset;
      out->MapProtect.AllocationSizeInBytes = alloc_size;
      out->MapProtect.Protection.Write = in->protect.write;
      out->MapProtect.Protection.Execute = in->protect.execute;
      out->MapProtect.Protection.Zero = in->protect.zero;
      out->MapProtect.Protection.NoAccess = in->protect.no_access;
      out->MapProtect.DriverProtection = in->protect.driver_protection;
      break;

   case PAN_KMOD_VA_UPDATE_UNMAP:
      out->Unmap.BaseAddress = in->va.start;
      out->Unmap.SizeInBytes = in->va.size;
      out->Unmap.Protection.Zero = in->protect.zero;
      out->Unmap.Protection.NoAccess = in->protect.no_access;
      break;

   case PAN_KMOD_VA_UPDATE_COPY:
      out->Copy.SourceAddress = in->copy.source;
      out->Copy.SizeInBytes = in->va.size;
      out->Copy.DestAddress = in->va.start;
      break;
   }
}

/* 目的 / 源地址是否落在段里（段非空）。 */
static bool
wddm_va_update_covers(const struct pan_kmod_va_range *range, uint64_t start,
                      uint64_t size)
{
   return range->size && start >= range->start && size <= range->size &&
          start - range->start <= range->size - size;
}

/* 页表更新的拒绝与失败日志：同一原因只写第一次全文，之后只计数
 * （"拒绝要写原因"）。计数不加锁，多线程下偶尔
 * 多写一行，不影响判读。 */
static unsigned va_log_bad_call;        /* 指针参数为空 */
static unsigned va_log_bad_device;      /* 不是 WDDM 设备 */
static unsigned va_log_ops_null;        /* 操作数组为空 */
static unsigned va_log_context;         /* 上下文或监视栅栏为 0 */
static unsigned va_log_op;              /* 操作参数不合法 */
static unsigned va_log_wrap;            /* 完成栅栏回绕 */
static unsigned va_log_both_modes;      /* no_cpu_wait 与 do_not_wait 同时为真 */
static unsigned va_log_wait_fallback;   /* 退路前等渲染栅栏失败 */
static unsigned va_log_wait_prev;       /* 等上一块失败 */

/* 没有更新入口与更新调用回错两种原因，按模式各一个计数器：缺省模式退回立即
 * 映射，另两种模式不退回、已排出的块留在队列里，结局不同；共用一个计数器时，
 * 先出现的一种会压掉另一种的原因行。下标见 enum wddm_va_mode。 */
enum wddm_va_mode {
   WDDM_VA_MODE_CPU_WAIT,    /* 缺省 */
   WDDM_VA_MODE_NO_CPU_WAIT, /* no_cpu_wait */
   WDDM_VA_MODE_DO_NOT_WAIT, /* do_not_wait */
   WDDM_VA_MODE_COUNT,
};
static unsigned va_log_no_entry[WDDM_VA_MODE_COUNT]; /* 传输没有更新入口 */
static unsigned va_log_fail[WDDM_VA_MODE_COUNT];     /* 更新调用回错 */
static unsigned va_log_wait_done;       /* 等最后完成点失败 */
static unsigned va_log_map_fail;        /* 立即映射失败 */
static unsigned va_log_resident_fail;   /* MakeResident 失败 */
static unsigned va_log_unmap_zero;      /* 退路无法回到零态 */
static unsigned va_log_unmap_fail;      /* 立即解除失败 */
static unsigned va_log_paging_wait;     /* 等分页栅栏失败 */

/* 一个操作的参数检查。失败时给出出错的字段与取值，由调用方写一行原因。 */
static bool
wddm_va_update_op_ok(const struct pan_kmod_va_update *update,
                     const struct pan_kmod_va_update_op *op,
                     const char **field, uint64_t *value)
{
   uint64_t alloc_span;

   *field = "OperationType";
   *value = (uint64_t)op->type;
   /* 负值也是表外取值：退路的 else 分支只把 MAP / MAP_PROTECT 当映射，
    * 放过去会按空分配解引用。 */
   if ((int)op->type < 0 || op->type > PAN_KMOD_VA_UPDATE_MAP_PROTECT)
      return false;

   *field = "BaseAddress";
   *value = op->va.start;
   if (op->va.size == 0 ||
       (op->va.start & (PAN_WDDM_PAGESIZE - 1)) ||
       (op->va.size & (PAN_WDDM_PAGESIZE - 1)) ||
       op->va.start > UINT64_MAX - op->va.size)
      return false;
   if (!wddm_va_update_covers(&update->segment, op->va.start, op->va.size))
      return false;

   switch (op->type) {
   case PAN_KMOD_VA_UPDATE_MAP:
   case PAN_KMOD_VA_UPDATE_MAP_PROTECT:
      *field = "hAllocation";
      *value = op->map.bo ? op->map.bo->handle : 0;
      if (!op->map.bo)
         return false;

      *field = "AllocationOffsetInBytes";
      *value = op->map.offset;
      if ((op->map.offset & (PAN_WDDM_PAGESIZE - 1)) ||
          (op->map.alloc_size & (PAN_WDDM_PAGESIZE - 1)))
         return false;

      *field = "AllocationSizeInBytes";
      *value = op->map.alloc_size;
      if (op->map.alloc_size > op->va.size ||
          (op->map.alloc_size && op->va.size % op->map.alloc_size))
         return false;

      alloc_span = op->map.alloc_size ? op->map.alloc_size : op->va.size;
      *field = "AllocationOffsetInBytes + AllocationSizeInBytes";
      *value = op->map.offset + alloc_span;
      if (op->map.offset > UINT64_MAX - alloc_span ||
          op->map.offset + alloc_span > op->map.bo->size)
         return false;
      break;

   case PAN_KMOD_VA_UPDATE_UNMAP:
      break;

   case PAN_KMOD_VA_UPDATE_COPY:
      *field = "SourceAddress";
      *value = op->copy.source;
      if ((op->copy.source & (PAN_WDDM_PAGESIZE - 1)) ||
          op->copy.source > UINT64_MAX - op->va.size)
         return false;
      if (!wddm_va_update_covers(&update->copy_source, op->copy.source,
                                 op->va.size))
         return false;
      break;
   }
   return true;
}

/* 等渲染上下文把监视栅栏信号到 value。value 为 0 时不等（没有可等的点）。 */
static int
wddm_va_update_wait_render(struct pan_wddm_kmod_dev *wdev,
                           const struct pan_kmod_va_update *update,
                           uint64_t value)
{
   struct pan_wddm_fence fence = {
      .handle = update->fence_handle,
      /* 等待只读这块映射；结构里的字段不是 const，去掉 const 传给等待。 */
      .cpu_va = (volatile uint64_t *)update->fence_cpu_va,
   };

   if (!value)
      return 0;
   return pan_wddm_fence_wait_from_cpu(&wdev->base, 1, &fence, &value, false,
                                       OS_TIMEOUT_INFINITE);
}

/* 等分页队列的栅栏到 point（立即映射后要用）。 */
static int
wddm_va_update_wait_paging(struct pan_wddm_kmod_dev *wdev,
                           struct pan_wddm_kmod_vm *wvm, uint64_t point)
{
   struct pan_wddm_fence fence = {
      .handle = wvm->hQueueSync,
      .cpu_va = wvm->fence_cpu,
   };

   if (!point)
      return 0;
   return pan_wddm_fence_wait_from_cpu(&wdev->base, 1, &fence, &point, false,
                                       OS_TIMEOUT_INFINITE);
}

/* 立即映射一块分配（回调不可用或回错时的退路），返回分页点。失败写原因。 */
static NTSTATUS
wddm_va_update_map_immediate(struct pan_wddm_kmod_dev *wdev,
                             struct pan_wddm_kmod_vm *wvm,
                             const struct pan_kmod_va_update_op *op,
                             uint64_t base, uint64_t span, UINT64 *out_fence)
{
   D3DDDI_MAPGPUVIRTUALADDRESS m;
   NTSTATUS nt;

   memset(&m, 0, sizeof(m));
   m.hPagingQueue = wvm->hPagingQueue;
   m.BaseAddress = base;
   m.hAllocation = (D3DKMT_HANDLE)op->map.bo->handle;
   m.OffsetInPages = op->map.offset / PAN_WDDM_PAGESIZE;
   m.SizeInPages = span / PAN_WDDM_PAGESIZE;
   if (op->type == PAN_KMOD_VA_UPDATE_MAP) {
      m.Protection.Write = 1;
      m.Protection.Execute =
         (op->map.bo->flags & PAN_KMOD_BO_FLAG_EXECUTABLE) ? 1u : 0u;
      m.DriverProtection = pan_wddm_map_driver_protection(op->map.bo->flags);
   } else {
      m.Protection.Write = op->protect.write;
      m.Protection.Execute = op->protect.execute;
      m.Protection.Zero = op->protect.zero;
      m.Protection.NoAccess = op->protect.no_access;
      m.DriverProtection = op->protect.driver_protection;
   }

   *out_fence = 0;
   nt = PAN_WDDM_CALL(wdev, map_gpu_virtual_address, &m);
   if ((nt != 0 && nt != PAN_WDDM_NT_PENDING) ||
       m.VirtualAddress != (D3DGPU_VIRTUAL_ADDRESS)base) {
      if (pan_wddm_log_now(&va_log_map_fail))
         mesa_loge("pan_wddm_kmod: immediate GPU VA map in the page table update "
                   "fallback failed (object=allocation handle=0x%x field="
                   "BaseAddress value=0x%" PRIX64 " size=0x%" PRIX64
                   " offset=0x%" PRIX64 " nt=0x%08lX returned va=0x%" PRIX64 ")",
                   op->map.bo->handle, base, span, op->map.offset,
                   (unsigned long)nt, (uint64_t)m.VirtualAddress);
      return nt ? nt : PAN_WDDM_NT_INVALID_PARAM;
   }

   /* 第一次映射时的驻留，与 vm_bind 同一个函数（驻留归运行时的 BO 不驻留）。 */
   {
      UINT64 bytes_to_trim = 0;

      nt = pan_wddm_bo_first_map_resident(wdev, wvm, op->map.bo, out_fence,
                                      &bytes_to_trim);
      if (nt != 0 && nt != PAN_WDDM_NT_PENDING) {
         if (pan_wddm_log_now(&va_log_resident_fail))
            mesa_loge("pan_wddm_kmod: D3DKMTMakeResident failed in the page table "
                      "update fallback (allocation handle=0x%x size=%" PRIu64
                      " nt=0x%08lX NumBytesToTrim=%" PRIu64 ")",
                      op->map.bo->handle, op->map.bo->size, (unsigned long)nt,
                      (uint64_t)bytes_to_trim);
         *out_fence = 0;
         return nt;
      }
   }

   *out_fence = MAX2(*out_fence, m.PagingFenceValue);
   return 0;
}

/* 立即解除一块地址（NoAccess 重新映射，仍在预留里）。Zero 态没有立即入口，
 * 写原因后拒绝。 */
static NTSTATUS
wddm_va_update_unmap_immediate(struct pan_wddm_kmod_dev *wdev,
                               struct pan_wddm_kmod_vm *wvm,
                               const struct pan_kmod_va_update_op *op,
                               UINT64 *out_fence)
{
   D3DDDI_MAPGPUVIRTUALADDRESS m;
   NTSTATUS nt;

   if (op->protect.zero) {
      if (pan_wddm_log_now(&va_log_unmap_zero))
         mesa_loge("pan_wddm_kmod: page table update fallback cannot unmap to the "
                   "zero state (object=GPU VA field=BaseAddress value=0x%" PRIX64
                   " size=0x%" PRIX64 "); the immediate path only re-maps to "
                   "NoAccess", op->va.start, op->va.size);
      return PAN_WDDM_NT_INVALID_PARAM;
   }

   memset(&m, 0, sizeof(m));
   m.hPagingQueue = wvm->hPagingQueue;
   m.BaseAddress = op->va.start;
   m.SizeInPages = op->va.size / PAN_WDDM_PAGESIZE;
   m.Protection.NoAccess = 1;
   *out_fence = 0;
   nt = PAN_WDDM_CALL(wdev, map_gpu_virtual_address, &m);
   if (nt != 0 && nt != PAN_WDDM_NT_PENDING) {
      if (pan_wddm_log_now(&va_log_unmap_fail))
         mesa_loge("pan_wddm_kmod: immediate NoAccess unmap in the page table "
                   "update fallback failed (object=GPU VA field=BaseAddress "
                   "value=0x%" PRIX64 " size=0x%" PRIX64 " nt=0x%08lX)",
                   op->va.start, op->va.size, (unsigned long)nt);
      return nt;
   }
   *out_fence = m.PagingFenceValue;
   return 0;
}

/* 退路：回调不可用或回错时按立即映射重放剩下的操作。调用前调用方已经等到
 * 最后完成的栅栏点（GPU 对旧映射的访问已结束）。MAP / MAP_PROTECT / UNMAP
 * 可重放；COPY 需要源地址的映射表，立即路径拿不到，写原因后拒绝。每个操作
 * （含它的全部重复块）映射完后等一次分页栅栏，成功返回 0。 */
static int
wddm_va_update_fallback(struct pan_wddm_kmod_dev *wdev,
                        struct pan_wddm_kmod_vm *wvm,
                        const struct pan_kmod_va_update *update,
                        uint32_t first_op)
{
   static unsigned zero_copy_logs;
   UINT64 max_fence = 0;
   NTSTATUS nt = 0;

   for (uint32_t i = first_op; i < update->op_count; i++) {
      const struct pan_kmod_va_update_op *op = &update->ops[i];

      if (op->type == PAN_KMOD_VA_UPDATE_COPY) {
         if (p_atomic_inc_return(&zero_copy_logs) == 1)
            mesa_loge("pan_wddm_kmod: page table update fallback cannot replay "
                      "COPY (object=operation index=%u field=SourceAddress "
                      "value=0x%" PRIX64 " dest=0x%" PRIX64 " size=0x%" PRIX64
                      "); the source mapping is not in the operations",
                      i, op->copy.source, op->va.start, op->va.size);
         return -1;
      }

      if (op->type == PAN_KMOD_VA_UPDATE_UNMAP) {
         nt = wddm_va_update_unmap_immediate(wdev, wvm, op, &max_fence);
         if (nt != 0)
            return -1;
      } else {
         const uint64_t span = op->map.alloc_size ? op->map.alloc_size
                                                  : op->va.size;
         const uint64_t reps = op->va.size / span;

         for (uint64_t r = 0; r < reps; r++) {
            UINT64 fence = 0;

            nt = wddm_va_update_map_immediate(wdev, wvm, op,
                                              op->va.start + r * span, span,
                                              &fence);
            if (nt != 0)
               return -1;
            max_fence = MAX2(max_fence, fence);
         }
      }

      if (max_fence) {
         pan_wddm_vm_record_paging_fence(wvm, max_fence);
         if (wddm_va_update_wait_paging(wdev, wvm, max_fence) != 0) {
            if (pan_wddm_log_now(&va_log_paging_wait))
               mesa_loge("pan_wddm_kmod: page table update fallback could not wait "
                         "for the paging fence (object=paging queue handle=0x%x "
                         "field=PagingFenceValue value=%" PRIu64 ")",
                         (unsigned)wvm->hQueueSync, (uint64_t)max_fence);
            return -1;
         }
         max_fence = 0;
      }
   }
   return 0;
}

/* 执行一批页表更新。目的地址按段分组由调用方做，这里核对都落在 segment
 * 里；每 128 项一次系统调用，第 k 块以 N+k 为 FenceValue。三种模式（见
 * pan_kmod.h 的 struct pan_kmod_va_update）
 * - 缺省：块与块之间 CPU 等前一块的栅栏，返回前 CPU 等到完成点；传输层没有
 *   更新入口或回错时，CPU 等到最后完成的点后退回立即映射。
 * - no_cpu_wait：不在 CPU 上等任何点，Flags.DoNotWait 为 0，系统在 GPU 上按
 *   FenceValue 排序。
 * - do_not_wait：不在 CPU 上等，Flags.DoNotWait 为 1。
 * 后两种模式无法保证 GPU 空闲，没有更新入口或回错时直接拒绝并写原因，不退回。
 * 成功时 *out_done_fence 是处理到的栅栏点。后两种模式在没有更新入口或回错而
 * 返回 -1 时，*out_done_fence 仍是已排出部分的完成点（一块都没排出时等于
 * fence_value）其余返回 -1 的情形不写 *out_done_fence。 */
int
pan_wddm_vm_update_va(struct pan_kmod_vm *vm,
                  const struct pan_kmod_va_update *update,
                  uint64_t *out_done_fence)
{
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_kmod_vm *wvm;
   const char *field;
   const char *mode;
   uint64_t value, done;
   enum wddm_va_mode mode_idx;
   bool cpu_wait;
   uint32_t i;

   if (!vm || !update || !out_done_fence) {
      if (pan_wddm_log_now(&va_log_bad_call))
         mesa_loge("pan_wddm_kmod: page table update refused (object=call "
                   "field=%s value=NULL)", !vm ? "vm" : !update ? "update"
                                               : "out_done_fence");
      return -1;
   }
   if (vm->dev->ops != &pan_wddm_kmod_ops) {
      if (pan_wddm_log_now(&va_log_bad_device))
         mesa_loge("pan_wddm_kmod: page table update refused (object=device "
                   "field=ops value=%p), not a WDDM device",
                   (void *)vm->dev->ops);
      return -1;
   }
   wdev = to_wddm_dev(vm->dev);
   wvm = to_wddm_vm(vm);

   if (update->no_cpu_wait && update->do_not_wait) {
      /* 两种模式对 Flags.DoNotWait 的取值相反，无法同时满足。 */
      if (pan_wddm_log_now(&va_log_both_modes))
         mesa_loge("pan_wddm_kmod: page table update refused (object=call "
                   "field=no_cpu_wait,do_not_wait value=1,1 segment=[0x%" PRIX64
                   ", +0x%" PRIX64 "] ops=%u): queue-only mode keeps "
                   "Flags.DoNotWait=0, do_not_wait sets it to 1",
                   (uint64_t)update->segment.start,
                   (uint64_t)update->segment.size, update->op_count);
      return -1;
   }
   cpu_wait = !update->no_cpu_wait && !update->do_not_wait;
   mode = update->do_not_wait ? "Flags.DoNotWait=1" : "no_cpu_wait=1";
   mode_idx = update->do_not_wait   ? WDDM_VA_MODE_DO_NOT_WAIT
              : update->no_cpu_wait ? WDDM_VA_MODE_NO_CPU_WAIT
                                    : WDDM_VA_MODE_CPU_WAIT;

   if (update->op_count && !update->ops) {
      if (pan_wddm_log_now(&va_log_ops_null))
         mesa_loge("pan_wddm_kmod: page table update refused (object=call "
                   "field=ops value=NULL op_count=%u)", update->op_count);
      return -1;
   }
   if (!update->hcontext || !update->fence_handle) {
      if (pan_wddm_log_now(&va_log_context))
         mesa_loge("pan_wddm_kmod: page table update refused (object=call "
                   "field=%s value=0x%" PRIX64 " segment=[0x%" PRIX64
                   ", +0x%" PRIX64 "] ops=%u), the rendering context and its "
                   "monitored fence are required",
                   !update->hcontext ? "hcontext" : "fence_handle",
                   (uint64_t)(!update->hcontext ? update->hcontext
                                                : update->fence_handle),
                   (uint64_t)update->segment.start,
                   (uint64_t)update->segment.size, update->op_count);
      return -1;
   }
   for (i = 0; i < update->op_count; i++) {
      if (!wddm_va_update_op_ok(update, &update->ops[i], &field, &value)) {
         if (pan_wddm_log_now(&va_log_op))
            mesa_loge("pan_wddm_kmod: page table update refused (object=operation "
                      "index=%u type=%u field=%s value=0x%" PRIX64
                      " segment=[0x%" PRIX64 ", +0x%" PRIX64 ")",
                      i, (unsigned)update->ops[i].type, field, value,
                      (uint64_t)update->segment.start,
                      (uint64_t)update->segment.size);
         return -1;
      }
   }

   if (update->op_count == 0) {
      *out_done_fence = update->fence_value;
      return 0;
   }

   done = update->fence_value;
   if (done > UINT64_MAX - update->op_count) {
      if (pan_wddm_log_now(&va_log_wrap))
         mesa_loge("pan_wddm_kmod: page table update refused (object=call "
                   "field=FenceValue value=%" PRIu64 " ops=%u), the completion "
                   "fence would wrap", done, update->op_count);
      return -1;
   }

   if (!wdev->xport->update_gpu_virtual_address) {
      if (cpu_wait) {
         if (pan_wddm_log_now(&va_log_no_entry[mode_idx]))
            mesa_loge("pan_wddm_kmod: transport has no page table update entry "
                      "(object=entry field=update_gpu_virtual_address value=NULL "
                      "segment=[0x%" PRIX64 ", +0x%" PRIX64 "] ops=%u fence=0x%x "
                      "value=%" PRIu64 "); falling back to immediate mappings",
                      (uint64_t)update->segment.start,
                      (uint64_t)update->segment.size, update->op_count,
                      update->fence_handle, done);
      }
      if (!cpu_wait) {
         /* 一块都没有排出：完成点仍是调用方给的同步点。 */
         *out_done_fence = done;
         if (pan_wddm_log_now(&va_log_no_entry[mode_idx]))
            mesa_loge("pan_wddm_kmod: page table update refused (object=entry "
                      "field=update_gpu_virtual_address value=NULL, %s, "
                      "segment=[0x%" PRIX64 ", +0x%" PRIX64 "] ops=%u fence=0x%x "
                      "value=%" PRIu64 "): the immediate fallback needs the GPU "
                      "idle and this mode does not wait on the CPU",
                      mode, (uint64_t)update->segment.start,
                      (uint64_t)update->segment.size, update->op_count,
                      update->fence_handle, done);
         return -1;
      }
      if (wddm_va_update_wait_render(wdev, update, done) != 0) {
         if (pan_wddm_log_now(&va_log_wait_fallback))
            mesa_loge("pan_wddm_kmod: page table update fallback could not reach "
                      "the rendering fence (object=monitored fence handle=0x%x "
                      "field=FenceValue value=%" PRIu64 ")",
                      update->fence_handle, done);
         return -1;
      }
      if (wddm_va_update_fallback(wdev, wvm, update, 0) != 0)
         return -1;
      *out_done_fence = done;
      return 0;
   }

   /* 页表更新只建映射，不驻留分配：提交更新与映射时分配都不必驻留 [参考:
    * ext-src/ms-ddi-updategpuva/
    * ne-d3dukmdt-_d3dddi_updategpuvirtualaddress_operation_type.md]，GPU 访问
    * 之前仍要驻留 [推断]。立即映射
    * 退路与 vm_bind 在第一次映射时经 wddm_bo_first_map_resident 驻留；主路径在交出
    * 第一块之前对每个映射项做同一件事（已驻留与驻留归运行时的 BO 什么都不做），
    * 分页点记入本 VM 的待等点，提交使用这些映射的工作之前在 GPU 上等它。驻留失败
    * 时一块都不交出。 */
   {
      UINT64 paging_max = 0;

      for (i = 0; i < update->op_count; i++) {
         const struct pan_kmod_va_update_op *op = &update->ops[i];
         UINT64 fence = 0, bytes_to_trim = 0;
         NTSTATUS nt;

         if (op->type != PAN_KMOD_VA_UPDATE_MAP &&
             op->type != PAN_KMOD_VA_UPDATE_MAP_PROTECT)
            continue;
         nt = pan_wddm_bo_first_map_resident(wdev, wvm, op->map.bo, &fence,
                                         &bytes_to_trim);
         if (nt != 0 && nt != PAN_WDDM_NT_PENDING) {
            if (pan_wddm_log_now(&va_log_resident_fail))
               mesa_loge("pan_wddm_kmod: D3DKMTMakeResident failed before the "
                         "page table update, no chunk is queued (object="
                         "operation index=%u allocation handle=0x%x size=%" PRIu64
                         " nt=0x%08lX NumBytesToTrim=%" PRIu64 ")",
                         i, op->map.bo->handle, op->map.bo->size,
                         (unsigned long)nt, (uint64_t)bytes_to_trim);
            return -1;
         }
         paging_max = MAX2(paging_max, fence);
      }
      if (paging_max)
         pan_wddm_vm_record_paging_fence(wvm, paging_max);
   }

   for (i = 0; i < update->op_count; i += PAN_WDDM_UPDATE_VA_MAX_OPS) {
      const uint32_t count = MIN2(PAN_WDDM_UPDATE_VA_MAX_OPS,
                                  update->op_count - i);
      struct pan_wddm_update_va_args args = {
         .hdevice = wdev->hDevice,
         .hcontext = update->hcontext,
         .ops = &update->ops[i],
         .op_count = count,
         .fence_handle = update->fence_handle,
         .fence_value = done,
         .do_not_wait = update->do_not_wait,
      };
      NTSTATUS nt;

      /* 缺省模式：上一块的分页上下文把栅栏推到 N+1 之后，下一块才交出。
       * no_cpu_wait 不等：这一块以 N+k 为 FenceValue，系统在 GPU 上等前一块
       * 把栅栏信号到 N+k 才执行它，次序由系统保证。 */
      if (cpu_wait && done != update->fence_value &&
          wddm_va_update_wait_render(wdev, update, done) != 0) {
         if (pan_wddm_log_now(&va_log_wait_prev))
            mesa_loge("pan_wddm_kmod: page table update could not wait for the "
                      "previous chunk (object=monitored fence handle=0x%x "
                      "field=FenceValue value=%" PRIu64 " ops_done=%u)",
                      update->fence_handle, done, i);
         return -1;
      }

      nt = PAN_WDDM_CALL(wdev, update_gpu_virtual_address, &args);
      if (nt == 0) {
         done++;
         continue;
      }

      if (pan_wddm_log_now(&va_log_fail[mode_idx]))
         mesa_loge("pan_wddm_kmod: page table update failed (object=segment "
                   "[0x%" PRIX64 ", +0x%" PRIX64 "] field=Operations value=0x%p "
                   "op_count=%u first_op=%u fence=0x%x FenceValue=%" PRIu64
                   " nt=0x%08lX)%s%s%s",
                   (uint64_t)update->segment.start,
                   (uint64_t)update->segment.size, (void *)update->ops, count, i,
                   update->fence_handle, done, (unsigned long)nt,
                   cpu_wait ? "" : "; ", cpu_wait ? "" : mode,
                   cpu_wait ? "; falling back to immediate mappings"
                            : ", no fallback because the immediate path needs "
                              "the GPU idle; earlier chunks stay queued");

      /* 不退回的两种模式：这一块之前的块已交给系统，分页上下文会把栅栏信号到
       * done（已排出的最后一个完成点，一块都没排出时等于 fence_value）。
       * 返回 -1 时仍交回这个点，调用方要以它为下一次的同步点，否则此后的信号
       * 值会与已排出的块重复或倒序。 */
      if (!cpu_wait) {
         *out_done_fence = done;
         return -1;
      }

      /* 退回立即映射前先等到最后完成的栅栏点：GPU 对旧映射的访问已结束。 */
      if (wddm_va_update_wait_render(wdev, update, done) != 0) {
         if (pan_wddm_log_now(&va_log_wait_fallback))
            mesa_loge("pan_wddm_kmod: page table update fallback could not reach "
                      "the rendering fence (object=monitored fence handle=0x%x "
                      "field=FenceValue value=%" PRIu64 ")",
                      update->fence_handle, done);
         return -1;
      }

      if (wddm_va_update_fallback(wdev, wvm, update, i) != 0)
         return -1;
      *out_done_fence = done;
      return 0;
   }

   if (cpu_wait && wddm_va_update_wait_render(wdev, update, done) != 0) {
      if (pan_wddm_log_now(&va_log_wait_done))
         mesa_loge("pan_wddm_kmod: page table update could not wait for the "
                   "completion fence (object=monitored fence handle=0x%x "
                   "field=FenceValue value=%" PRIu64 ")",
                   update->fence_handle, done);
      return -1;
   }
   *out_done_fence = done;
   return 0;
}

/* VM 状态查询的两种原因各自计数：第一次写全文，之后每 1024 次写一行累计次数 */
static unsigned vm_state_esc_fail_logs;
static unsigned vm_state_unusable_logs;

enum pan_kmod_vm_state
pan_wddm_vm_query_state(struct pan_kmod_vm *vm)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(vm->dev);
   struct rkgpu_panthor_vm_get_state st;   /* 8 B INPLACE；vm_id 是保留字段、填 0
                                            * （KMD 经 D3DKMT_ESCAPE.hDevice →
                                            * RKG_PROCESS.Vm 定位，wddm.h） */
   uint64_t buf[(RKGPU_ESC_ARGS_OFFSET + sizeof(st) + 7) / 8];
   int32_t esc_status;
   NTSTATUS nt;

   memset(buf, 0, sizeof(buf));
   nt = pan_wddm_kmod_esc_send(wdev, 0, RKGPU_ESC_VM_GET_STATE,
                               (uint32_t)sizeof(st), buf, (uint32_t)sizeof(buf),
                               &esc_status);
   if (nt != 0 || esc_status != 0) {
      const unsigned n = p_atomic_inc_return(&vm_state_esc_fail_logs);

      if (n == 1 || (n % 1024) == 0)
         mesa_loge("pan_wddm_kmod: Escape(VM_GET_STATE) failed for vm=%p "
                   "(hDevice=0x%x): nt=0x%08lX, envelope status=0x%08lX; the "
                   "VM is reported FAULTY (failure #%u, only the first and "
                   "every 1024th are written)", (void *)vm,
                   (unsigned)wdev->hDevice, (unsigned long)nt,
                   (unsigned long)(uint32_t)esc_status, n);
      return PAN_KMOD_VM_FAULTY;
   }

   /*  上板返工 ②：参数结构在信封偏移 RKGPU_ESC_ARGS_OFFSET(32)，
    * 不是偏移 0（那里是 rkgpu_esc_hdr：magic/abi …，永远非 0 → 之前恒判
    * FAULTY，vkWaitForFences 在 GPU 已 DMA_COMPLETED 后仍报 "vm state: not
    * usable" DEVICE_LOST；group_get_state 的读法 pan_wddm_kmod_submit.c 才对） */
   memcpy(&st, (uint8_t *)buf + RKGPU_ESC_ARGS_OFFSET, sizeof(st));
   if (st.state != RKGPU_PANTHOR_VM_STATE_USABLE) {
      const unsigned n = p_atomic_inc_return(&vm_state_unusable_logs);

      if (n == 1 || (n % 1024) == 0)
         mesa_loge("pan_wddm_kmod: VM_GET_STATE reports vm=%p (hDevice=0x%x) "
                   "not usable: state=%u (USABLE is %u); the VM is reported "
                   "FAULTY (#%u, only the first and every 1024th are written)",
                   (void *)vm, (unsigned)wdev->hDevice, (unsigned)st.state,
                   (unsigned)RKGPU_PANTHOR_VM_STATE_USABLE, n);
      return PAN_KMOD_VM_FAULTY;
   }
   return PAN_KMOD_VM_USABLE;
}

uint64_t
pan_wddm_query_timestamp(const struct pan_kmod_dev *dev)
{
   struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
   struct rkgpu_panthor_timestamp_info ts;

   /* 失败时返回 0；原因由 wddm_dev_query 写出（查询类型、nt 与信封 status） */
   if (!pan_wddm_dev_query(wdev, RKGPU_PANTHOR_DEV_QUERY_TIMESTAMP_INFO,
                       &ts, (uint32_t)sizeof(ts)))
      return 0;

   return ts.current_timestamp;
}


#endif /* PAN_WDDM */
