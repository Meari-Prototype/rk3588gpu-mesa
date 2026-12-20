/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-SYNC

/*
 * PanVK 在 WDDM 上的同步类型表：建 vk_wddm_sync 的几个类型、按约束的次序登记给
 * 物理设备，物理设备销毁时释放。
 *
 * 单独成编译单元的原因：vk_wddm_sync.h 在 Windows 档会把 windows.h 与 d3dkmthk.h
 * 带进包含它的编译单元，panvk_physical_device.h 是全驱动共用的头，不能带进这些
 * 定义。物理设备只存不透明指针 struct panvk_wddm_sync_glue *，分配、填充与销毁都在
 * 本文件。windows.h 的宏（min、max 等）用 WIN32_LEAN_AND_MEAN 与 NOMINMAX 关掉
 * （必须先于任何可能引入 windows.h 的头）。
 *
 * Linux 来宾档（构建打开 panthor-linux-guest）也编本文件的类型表部分：
 * vk_wddm_sync 只经 pan_wddm_fence 原语与传输进内核，不直接调 Windows 接口。
 *
 * Win32 的 calibrated timestamps 两个入口也放在这里（要 QueryPerformanceCounter，
 * 本文件是 PanVK 里允许包含 windows.h 的共用编译单元）；这两个入口只在 Windows
 * 档编。
 */

/* meson 已全局 -D 这两个宏，加守卫免 -Wmacro-redefined（decode_common.c 同改） */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <math.h>
#endif

#include <stdlib.h>

#include "panvk_device.h"
#ifdef _WIN32
#include "panvk_entrypoints.h"
#endif
#include "panvk_physical_device.h"

#include "vk_sync_binary.h"
#ifdef _WIN32
#include "vk_util.h"
#endif
#include "vk_wddm_sync.h"

/* 类型按值存放：调用方按值持有 struct vk_wddm_sync_type、登记 &held.base，回调
 * 靠 container_of(sync->type, …) 取回 get_kmod_dev，不能只复制 base。二值包装
 * 同样按值存（dozen 的 dzn_instance::sync_binary_type 同一做法
 * [参考: ext-src/mesa-main/src/microsoft/vulkan/dzn_device.c:1926]） */
struct panvk_wddm_sync_glue {
   struct vk_wddm_sync_type wddm;       /* 时间线（monitored fence） */
   struct vk_sync_binary_type binary;   /* 二值包装（vk_sync_binary.c:117-141） */
#ifdef _WIN32
   /* 栅栏类型（计数值的奇偶编码，带 Win32 句柄回调）。只在 Windows 档登记：其余
    * 档的类型没有 Win32 回调，也报不出句柄类型 */
   struct vk_wddm_sync_type fence;
#endif
};

/* 类型自带的 CPU 等待回调（包装前的原函数）。下面的包装先转给它，再把"这一次等
 * 失败了"记进设备（panvk_device.h 的 panvk_device_note_wait_failure），供
 * panvk_device_check_status 决定要不要查内核状态。
 *
 * 存成文件级静态而不是放进 glue：包装只能拿到 vk_device，而从设备反查物理设备的
 * glue（to_panvk_physical_device 的 container_of）依赖"物理设备真的嵌在
 * panvk_physical_device 里"；主机单测（vk_wddm_sync_fence_test）用独立的
 * struct vk_physical_device 假设备调同一套类型回调，反查会指到假对象之外。
 * 类型工厂每次返回同一份原函数指针，多次建设备时赋值是幂等的。 */
static VkResult (*wddm_wait_many_orig)(struct vk_device *device,
                                       uint32_t wait_count,
                                       const struct vk_sync_wait *waits,
                                       enum vk_sync_wait_flags wait_flags,
                                       uint64_t abs_timeout_ns);
#ifdef _WIN32
static VkResult (*fence_wait_many_orig)(struct vk_device *device,
                                       uint32_t wait_count,
                                       const struct vk_sync_wait *waits,
                                       enum vk_sync_wait_flags wait_flags,
                                       uint64_t abs_timeout_ns);
#endif

/* vk_wddm_sync 的 pan_kmod_dev 来源：逻辑设备的 pan_kmod_dev。原语层经它取传输表
 * 与 hDevice；不只交 hDevice，因为回调传输下 hDevice 恒为 0，进内核要走传输表 */
static struct pan_kmod_dev *
panvk_wddm_sync_get_kmod_dev(struct vk_device *vk_dev)
{
   return to_panvk_device(vk_dev)->kmod.dev;
}

/* CPU 等待的结果记进设备：非成功（超时、设备丢失）时只增一个计数，下一个
 * panvk_device_check_status 据此去查内核状态；成功时不动（那里就不查）。
 * 记的是这一次等待的结果，不是"当前有错"：查过之后设备状态若不坏，计数停在那里。 */
static VkResult
panvk_wddm_note_wait_result(struct vk_device *vk_dev, VkResult result)
{
   if (unlikely(result != VK_SUCCESS))
      panvk_device_note_wait_failure(to_panvk_device(vk_dev));

   return result;
}

/* 时间线类型的 CPU 等待包装：等完把结果记进设备 */
static VkResult
panvk_wddm_sync_wait_many_noted(struct vk_device *vk_dev, uint32_t wait_count,
                                const struct vk_sync_wait *waits,
                                enum vk_sync_wait_flags wait_flags,
                                uint64_t abs_timeout_ns)
{
   assert(wddm_wait_many_orig != NULL);
   return panvk_wddm_note_wait_result(
      vk_dev, wddm_wait_many_orig(vk_dev, wait_count, waits, wait_flags,
                                  abs_timeout_ns));
}

#ifdef _WIN32
/* 栅栏类型的 CPU 等待包装（vkWaitForFences、vkQueueWaitIdle 用的就是这一条） */
static VkResult
panvk_wddm_fence_wait_many_noted(struct vk_device *vk_dev, uint32_t wait_count,
                                 const struct vk_sync_wait *waits,
                                 enum vk_sync_wait_flags wait_flags,
                                 uint64_t abs_timeout_ns)
{
   assert(fence_wait_many_orig != NULL);
   return panvk_wddm_note_wait_result(
      vk_dev, fence_wait_many_orig(vk_dev, wait_count, waits, wait_flags,
                                   abs_timeout_ns));
}
#endif

struct panvk_wddm_sync_glue *
panvk_wddm_sync_glue_create(const struct vk_sync_type *out_types[3])
{
   struct panvk_wddm_sync_glue *glue = calloc(1, sizeof(*glue));

   if (!glue)
      return NULL;

   glue->wddm = vk_wddm_sync_get_type(panvk_wddm_sync_get_kmod_dev);
   wddm_wait_many_orig = glue->wddm.base.wait_many;
   glue->wddm.base.wait_many = panvk_wddm_sync_wait_many_noted;
   glue->binary = vk_sync_binary_get_type(&glue->wddm.base);
   /* 次序有约束：
    * - 时间线排第 0 项：队列的内部同步与 utrace 按 supported_sync_types[0]
    *   取时间线类型（csf/panvk_vX_gpu_queue.c）。
    * - Windows 档栅栏类型排在二值包装之前：运行时按次序为栅栏选第一个满足
    *   BINARY | CPU_WAIT | CPU_RESET 的类型（vk_fence.h 的
    *   vk_win32_fence_select_type），不带导出信息的栅栏也要选到能导入 Win32
    *   句柄的类型，否则永久导入被拒。无参考，本驱动的设计：dozen 的表是
    *   dzn_sync_type、二值包装、dummy 三项，dzn_sync_type 不带 BINARY 与
    *   CPU_RESET，栅栏落到没有 Win32 导入回调的二值包装上
    *   [参考: ext-src/mesa-main/src/microsoft/vulkan/dzn_device.c:1163-1167、
    *   dzn_sync.c:311-319]；这里另设带 Win32 回调的栅栏类型并排在二值包装之前，
    *   任何栅栏都能永久导入。二值信号量
    *   要 GPU_WAIT，栅栏类型不带，仍选二值包装。vkQueueWaitIdle 的内部二值同步
    *   取第一个 BINARY | CPU_WAIT 类型，也是栅栏类型，按奇偶编码信号与等待。 */
   out_types[0] = &glue->wddm.base;
#ifdef _WIN32
   glue->fence = vk_wddm_fence_get_type(panvk_wddm_sync_get_kmod_dev);
   fence_wait_many_orig = glue->fence.base.wait_many;
   glue->fence.base.wait_many = panvk_wddm_fence_wait_many_noted;
   out_types[1] = &glue->fence.base;
   out_types[2] = &glue->binary.sync;
#else
   out_types[1] = &glue->binary.sync;
   out_types[2] = NULL;
#endif
   return glue;
}

void
panvk_wddm_sync_glue_destroy(struct panvk_wddm_sync_glue *glue)
{
   free(glue);
}

#ifdef _WIN32
/* ---- Windows 上的 VK_KHR/EXT_calibrated_timestamps ----
 * runtime 的通用实现只认 CLOCK_MONOTONIC(_RAW) 作主机域，_WIN32 下一个都取不到
 * （vk_device.c:807），vk_device_init 断言（:259）——panvk_CreateDevice 已把这两个
 * 扩展从 vk_device_init 面前藏起来（见 panvk_physical_device.c），这里接管两个
 * 入口：主机域 = QUERY_PERFORMANCE_COUNTER（值为 QueryPerformanceCounter 原始刻度，
 * 规范要求与 QPC API 同单位），DEVICE 域沿用 device->vk.get_timestamp
 * （panvk_device_get_timestamp → pan_kmod_query_timestamp → WDDM escape
 * RKGPU_PANTHOR_DEV_QUERY_TIMESTAMP_INFO，KMD engine.c 已实现；escape 失败回 0）。
 * 放在本 TU 是因为要 windows.h（本文件是 panvk 唯一允许带 windows.h 的共享 TU）。 */

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetPhysicalDeviceCalibrateableTimeDomainsKHR(
   VkPhysicalDevice physicalDevice, uint32_t *pTimeDomainCount,
   VkTimeDomainKHR *pTimeDomains)
{
   VK_OUTARRAY_MAKE_TYPED(VkTimeDomainKHR, out, pTimeDomains, pTimeDomainCount);

   vk_outarray_append_typed(VkTimeDomainKHR, &out, p)
      *p = VK_TIME_DOMAIN_DEVICE_KHR;
   vk_outarray_append_typed(VkTimeDomainKHR, &out, p)
      *p = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;

   return vk_outarray_status(&out);
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_GetCalibratedTimestampsKHR(
   VkDevice _device, uint32_t timestampCount,
   const VkCalibratedTimestampInfoKHR *pTimestampInfos, uint64_t *pTimestamps,
   uint64_t *pMaxDeviation)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   const uint64_t device_period =
      (uint64_t)ceilf(device->vk.physical->properties.timestampPeriod);
   uint64_t max_clock_period = 0;
   LARGE_INTEGER freq, begin, end;
   VkResult result = VK_SUCCESS;

   /* QPC 频率开机后恒定，XP 起不会失败 */
   QueryPerformanceFrequency(&freq);

   /* 采样尽量贴紧（vk_common_GetCalibratedTimestampsKHR 同口径）：QPC 作校准域，
    * 首尾各取一次，QPC 域直接回 begin（不计自身周期） */
   QueryPerformanceCounter(&begin);
   for (uint32_t i = 0; i < timestampCount; i++) {
      switch (pTimestampInfos[i].timeDomain) {
      case VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR:
         pTimestamps[i] = (uint64_t)begin.QuadPart;
         break;
      case VK_TIME_DOMAIN_DEVICE_KHR:
         if (vk_device_get_timestamp(&device->vk, VK_TIME_DOMAIN_DEVICE_KHR,
                                     &pTimestamps[i]) != VK_SUCCESS)
            result = VK_ERROR_FEATURE_NOT_PRESENT;
         max_clock_period = MAX2(max_clock_period, device_period);
         break;
      default:
         /* 没报过的域（VUID 禁止），按 runtime 口径当失败 */
         pTimestamps[i] = 0;
         result = VK_ERROR_FEATURE_NOT_PRESENT;
         break;
      }
   }
   QueryPerformanceCounter(&end);

   if (result != VK_SUCCESS)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   /* 采样区间换成 ns（vk_time_max_deviation 的口径：区间 + 最大时钟周期）；
    * 多算一个 QPC 刻度覆盖区间时钟自身的采样误差（runtime 在 ns 域里 +1） */
   const uint64_t interval_ns =
      DIV_ROUND_UP((uint64_t)(end.QuadPart - begin.QuadPart + 1) * 1000000000ull,
                   (uint64_t)freq.QuadPart);
   *pMaxDeviation = interval_ns + max_clock_period;

   return VK_SUCCESS;
}

#endif /* _WIN32 */
