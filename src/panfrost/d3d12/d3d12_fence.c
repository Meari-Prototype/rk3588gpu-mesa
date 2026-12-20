/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 栅栏对象的实现（模块文档 rk3588gpu-win/docs/d3d12/queues/fences/）。
 *
 * 栅栏由运行时自己建、自己用：运行时把两个 GPU 地址（栅栏值与监视值）与标志交给
 * 驱动保存，GPU 侧的信号与等待由运行时在队列的上下文上发出，CPU 等待与时钟校准也
 * 由运行时经内核完成。本文件实现三个设备核心表项（算私有内存大小、建栅栏、拆栅栏）
 * 与命令队列表的两项（信号、等待）。栅栏对象就地构造在运行时给的私有内存里，本模块
 * 不另行分配，也不建内核对象。
 *
 * 建栅栏只校验与保存：FenceCount 须为 1（本驱动只有一个节点），Flags 只收 NONE 与
 * BOTTOM_OF_PIPE。信号与等待只校验队列与栅栏句柄，不改 PhysicalAdapterMask。每个
 * 栅栏占一个同步对象计数，拆栅栏时减回。
 *
 * 日志：每个拒绝写出对象、字段与取值，按"只写一次再计数"登记。栅栏建成与销毁在
 * 第一次写关键行，之后只在详细日志开关下写：应用会建大量栅栏。信号与等待每台设备
 * 第一次调用写一行收到的值，供开发板上核对运行时交来的参数。
 *
 * 文档：D12-QUE-FENCE
 */

#include "d3d12_fence.h"

#include <string.h>

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"

/* 栅栏对象的魔数。建出时置上，拆掉时清掉；pfnDestroyFence 与查询函数据此判断对象
 * 是否建出。取 "FENC" 的 ASCII 值。 */
#define D3D12_FENCE_MAGIC 0x46454E43u

/* 头文件里定义过的 Flags 位：只有 NONE 与 BOTTOM_OF_PIPE。 */
#define D3D12_FENCE_FLAGS_KNOWN                                              \
   ((unsigned)(D3D12DDI_FENCE_FLAG_NONE | D3D12DDI_FENCE_FLAG_BOTTOM_OF_PIPE))

/* 栅栏对象：字段对模块外不透明。两个地址与标志原样保存，驱动不读写它们指向的
 * 内存。 */
struct d3d12_fence {
   uint32_t magic;
   struct d3d12_device *dev;
   D3D12DDI_GPU_VIRTUAL_ADDRESS fence_value;
   D3D12DDI_GPU_VIRTUAL_ADDRESS monitored_value;
   D3D12DDI_FENCE_FLAGS flags;
};

/* 每台设备第一次信号与等待各写一行收到的值。设备对象不归本模块，按设备指针记在
 * 一个小表里；表满之后不再写。表用一把锁保护：运行时可能从多个线程发信号与等待。 */
#define D3D12_FENCE_DEVICE_SLOTS 16

struct d3d12_fence_device_log {
   const struct d3d12_device *dev;
   bool signal_logged;
   bool wait_logged;
};

static struct d3d12_fence_device_log fence_device_log[D3D12_FENCE_DEVICE_SLOTS];
static unsigned fence_device_log_count;
static SRWLOCK fence_device_log_lock = SRWLOCK_INIT;

/* 这台设备的这类调用是不是第一次。第一次返回 true 并记下；表满返回 false（不写行）。
 * 设备指针为空时返回 false。 */
static bool
fence_first_call(const struct d3d12_device *dev, bool signal)
{
   bool first = false;
   unsigned i;

   if (dev == NULL)
      return false;

   AcquireSRWLockExclusive(&fence_device_log_lock);
   for (i = 0; i < fence_device_log_count; i++) {
      if (fence_device_log[i].dev == dev)
         break;
   }
   if (i == fence_device_log_count) {
      if (fence_device_log_count < D3D12_FENCE_DEVICE_SLOTS) {
         fence_device_log[i].dev = dev;
         fence_device_log[i].signal_logged = false;
         fence_device_log[i].wait_logged = false;
         fence_device_log_count++;
      } else {
         /* 表满：不记也不再写，避免日志被重复行占满。 */
         i = D3D12_FENCE_DEVICE_SLOTS;
      }
   }
   if (i < D3D12_FENCE_DEVICE_SLOTS) {
      bool *flag = signal ? &fence_device_log[i].signal_logged
                          : &fence_device_log[i].wait_logged;

      if (!*flag) {
         *flag = true;
         first = true;
      }
   }
   ReleaseSRWLockExclusive(&fence_device_log_lock);
   return first;
}

void
d3d12_fence_reset_log_for_test(void)
{
   AcquireSRWLockExclusive(&fence_device_log_lock);
   memset(fence_device_log, 0, sizeof(fence_device_log));
   fence_device_log_count = 0;
   ReleaseSRWLockExclusive(&fence_device_log_lock);
}

SIZE_T
d3d12_fence_private_size(void)
{
   return sizeof(struct d3d12_fence);
}

SIZE_T APIENTRY
d3d12_fence_calc_private_size(D3D12DDI_HDEVICE hDevice,
                              const D3D12DDIARG_CREATE_FENCE *pArgs)
{
   (void)hDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null fence desc",
                     "pfnCalcPrivateFenceSize: invalid argument: pArgs is NULL, "
                     "return 0");
      return 0;
   }
   return d3d12_fence_private_size();
}

HRESULT APIENTRY
d3d12_fence_create(D3D12DDI_HDEVICE hDevice, D3D12DDI_HFENCE hFence,
                   const D3D12DDIARG_CREATE_FENCE *pArgs)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_fence *fence;
   const D3D12DDI_FENCE *desc;
   unsigned flags;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateFence: invalid argument: hDevice is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hFence.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null fence private memory",
                     "pfnCreateFence: invalid argument: hFence.pDrvPrivate is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   fence = (struct d3d12_fence *)hFence.pDrvPrivate;
   /* 先清零：失败路径上运行时可能仍会调 pfnDestroyFence，零值让它什么也不做。 */
   memset(fence, 0, sizeof(*fence));

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null fence desc",
                     "pfnCreateFence: invalid argument: pArgs is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (pArgs->FenceCount != 1) {
      D3D12_LOG_ONCE("fence count",
                     "pfnCreateFence: invalid argument: FenceCount=%u is not 1 "
                     "(this driver has one node), return E_INVALIDARG "
                     "(0x80070057)",
                     pArgs->FenceCount);
      return E_INVALIDARG;
   }
   if (pArgs->Fences == NULL) {
      D3D12_LOG_ONCE("null fence array",
                     "pfnCreateFence: invalid argument: Fences is NULL while "
                     "FenceCount is 1, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   desc = &pArgs->Fences[0];
   flags = (unsigned)desc->Flags;
   if ((flags & ~D3D12_FENCE_FLAGS_KNOWN) != 0) {
      D3D12_LOG_ONCE("fence flags",
                     "pfnCreateFence: invalid argument: Flags=0x%x has unknown "
                     "bits, return E_INVALIDARG (0x80070057)", flags);
      return E_INVALIDARG;
   }

   fence->magic = D3D12_FENCE_MAGIC;
   fence->dev = dev;
   fence->fence_value = desc->FenceValue.BaseAddress;
   fence->monitored_value = desc->FenceMonitoredValue.BaseAddress;
   fence->flags = desc->Flags;
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SYNC_OBJECT, 1);

   /* 建成的行只在第一次写关键行，之后只在详细日志开关下写：应用会建大量栅栏。
    * 两个地址按原值写出：打开的共享栅栏是另一个进程的内核对象，运行时交给驱动的
    * 地址可能为 0，这一行供开发板上分辨（按 NoGPUAccess 建的栅栏），为 0 时同一
    * 行写一句原因。 */
   {
      const bool unmapped =
         fence->fence_value == 0 || fence->monitored_value == 0;

      d3d12_log_first("pfnCreateFence", "created",
                      "pfnCreateFence: fence %p created: fence value 0x%llx, "
                      "monitored value 0x%llx, flags 0x%x, FenceValue=0x%llx "
                      "MonitoredValue=0x%llx%s",
                      (void *)fence, (unsigned long long)fence->fence_value,
                      (unsigned long long)fence->monitored_value, flags,
                      (unsigned long long)fence->fence_value,
                      (unsigned long long)fence->monitored_value,
                      unmapped
                         ? ": the runtime did not map a GPU address for this "
                           "fence"
                         : "");
   }
   return S_OK;
}

void APIENTRY
d3d12_fence_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HFENCE hFence)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_fence *fence;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyFence: invalid argument: hDevice is NULL, the "
                     "fence is not destroyed");
      return;
   }
   if (hFence.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null fence private memory",
                     "pfnDestroyFence: invalid argument: hFence.pDrvPrivate is "
                     "NULL, the fence is not destroyed");
      return;
   }
   fence = (struct d3d12_fence *)hFence.pDrvPrivate;
   if (fence->magic != D3D12_FENCE_MAGIC) {
      D3D12_LOG_ONCE("fence not created",
                     "pfnDestroyFence: fence %p was not created (magic 0x%08x), "
                     "the fence is not destroyed",
                     (void *)fence, fence->magic);
      return;
   }

   d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_SYNC_OBJECT, 1);

   d3d12_log_first("pfnDestroyFence", "destroyed",
                   "pfnDestroyFence: fence %p destroyed: fence value 0x%llx, "
                   "monitored value 0x%llx",
                   (void *)fence, (unsigned long long)fence->fence_value,
                   (unsigned long long)fence->monitored_value);

   fence->magic = 0;
}

/* ---- 命令队列表的信号与等待 ------------------------------------------------ */

/* 信号与等待共用的校验与首次日志。entry 是入口名（"pfnSignalFence" 或
 * "pfnWaitForFence"），signal 选记哪一类首次调用。两个入口都不改
 * PhysicalAdapterMask：它是输出，本驱动只有一个节点，运行时按多 GPU 的情形填写。 */
static void
fence_operation(const char *entry, D3D12DDI_HCOMMANDQUEUE hQueue,
                D3D12DDIARG_FENCE_OPERATION *pOperation, bool signal)
{
   struct d3d12_queue *queue;
   struct d3d12_fence *fence;

   if (hQueue.pDrvPrivate == NULL) {
      d3d12_log_once(entry, "null queue",
                     "%s: invalid argument: hQueue.pDrvPrivate is NULL, the "
                     "operation is not recorded", entry);
      return;
   }
   queue = (struct d3d12_queue *)hQueue.pDrvPrivate;
   if (!d3d12_queue_is_created(queue)) {
      d3d12_log_once(entry, "queue not created",
                     "%s: queue %p was not created, the operation is not "
                     "recorded", entry, (void *)queue);
      return;
   }
   if (pOperation == NULL) {
      d3d12_log_once(entry, "null operation",
                     "%s: invalid argument: pOperation is NULL, the operation "
                     "is not recorded", entry);
      return;
   }
   if (pOperation->Fence.pDrvPrivate == NULL) {
      d3d12_log_once(entry, "null fence",
                     "%s: invalid argument: Fence.pDrvPrivate is NULL, the "
                     "operation is not recorded", entry);
      return;
   }
   fence = (struct d3d12_fence *)pOperation->Fence.pDrvPrivate;
   if (!d3d12_fence_is_created(fence)) {
      d3d12_log_once(entry, "fence not created",
                     "%s: fence %p was not created, the operation is not "
                     "recorded", entry, (void *)fence);
      return;
   }

   if (fence_first_call(fence->dev, signal)) {
      d3d12_log("%s: queue %p fence %p: value %llu, physical adapter mask 0x%x",
                entry, (void *)queue, (void *)fence,
                (unsigned long long)pOperation->Value,
                (unsigned)pOperation->PhysicalAdapterMask);
   }
}

void APIENTRY
d3d12_fence_signal(D3D12DDI_HCOMMANDQUEUE hQueue,
                   D3D12DDIARG_FENCE_OPERATION *pOperation)
{
   fence_operation("pfnSignalFence", hQueue, pOperation, true);
}

void APIENTRY
d3d12_fence_wait(D3D12DDI_HCOMMANDQUEUE hQueue,
                 D3D12DDIARG_FENCE_OPERATION *pOperation)
{
   fence_operation("pfnWaitForFence", hQueue, pOperation, false);
}

bool
d3d12_fence_is_created(const struct d3d12_fence *fence)
{
   return fence != NULL && fence->magic == D3D12_FENCE_MAGIC;
}

D3D12DDI_GPU_VIRTUAL_ADDRESS
d3d12_fence_value_address(const struct d3d12_fence *fence)
{
   return d3d12_fence_is_created(fence) ? fence->fence_value : 0;
}

D3D12DDI_GPU_VIRTUAL_ADDRESS
d3d12_fence_monitored_address(const struct d3d12_fence *fence)
{
   return d3d12_fence_is_created(fence) ? fence->monitored_value : 0;
}

D3D12DDI_FENCE_FLAGS
d3d12_fence_flags(const struct d3d12_fence *fence)
{
   return d3d12_fence_is_created(fence) ? fence->flags
                                        : (D3D12DDI_FENCE_FLAGS)0;
}
