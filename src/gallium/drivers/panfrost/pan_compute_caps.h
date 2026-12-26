/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 计算工作组上限：按架构算出的三个数，panfrost 屏与单测共用。
 *
 * pan_screen.c 的 panfrost_init_compute_caps 用本文件的函数填 pipe_compute_caps；
 * src/gallium/drivers/panfrost/pan_compute_caps_test.c 直接调它与开发板 Vulkan 驱动的报值
 * 对照。把取值放进头文件里的纯函数，是为了让两边用同一份判定。
 *
 * 取值依据：
 *   - arch >= 6（Bifrost 及更新，本机是 Mali-G610、arch 10）：一组 1024 个线程。
 *     硬件的每组线程上限是 1024，开发板 panvk 报 maxComputeWorkGroupInvocations 1024、
 *     maxComputeWorkGroupSize 1024 x 1024 x 1024
 *     （开发板实测）；panvk 直接把 kmod 的 props.max_threads_per_wg 填进这两个字段
 *     （src/panfrost/vulkan/panvk_vX_physical_device.c 的 get_physical_device_properties），
 *     WDDM 后端该值取 GPU_INFO 的 thread_max_workgroup_size
 *     （src/panfrost/lib/kmod/pan_wddm_kmod.c 的 wddm_dev_query_props）。
 *   - arch < 6（Midgard）：一组 128 个线程，且每个方向不超过 128。寄存器用满时硬件
 *     只支持 64 个线程；管线规范的最小值是 128，所以报 128，由编译器限制受影响
 *     内核的寄存器分配。更大的每组线程数在 Midgard 上行为不可预测。
 *   - 共享内存 32 KiB：MALI_LOCAL_STORAGE 的 wls_size 可到 (7 << 30) 字节，panvk 把它
 *     封在 32 KiB，因为这块内存本身落在全局内存上
 *    （src/panfrost/vulkan/panvk_vX_physical_device.c 的 get_physical_device_properties）；
 *     开发板报 32768（开发板实测）。
 */
// 文档：CMP-FEAT、D11-CS-LIMIT
#ifndef PAN_COMPUTE_CAPS_H
#define PAN_COMPUTE_CAPS_H

struct pan_compute_limits {
   /* 每个方向的工作组大小上限，对应 pipe_compute_caps::max_block_size */
   unsigned max_block_size[3];
   /* 一个工作组的总线程上限，对应 pipe_compute_caps::max_threads_per_block */
   unsigned max_threads_per_block;
   /* 一个工作组的共享内存上限（字节），对应 pipe_compute_caps::max_local_size */
   unsigned max_local_size;
};

static inline struct pan_compute_limits
pan_compute_limits_for_arch(unsigned arch)
{
   /* 1024：arch >= 6 的硬件上限，与开发板 Vulkan 驱动的报值一致。
    * 128：Midgard 的上限，理由见文件头注。 */
   const unsigned threads = arch >= 6 ? 1024 : 128;

   return (struct pan_compute_limits){
      .max_block_size = { threads, threads, threads },
      .max_threads_per_block = threads,
      .max_local_size = 32768,
   };
}

#endif /* PAN_COMPUTE_CAPS_H */
