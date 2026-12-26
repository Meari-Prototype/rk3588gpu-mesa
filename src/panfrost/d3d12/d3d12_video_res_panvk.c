/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV、VID-D12V-RES
 *
 * 设备后端表的视频子表（d3d12_video_backend.h 的 map32 与 unmap32 两项）：把堆
 * 的分配映射到 32 位视频地址、把映射解掉。视频单元只认 4 GiB 以下的地址，映射
 * 经内核的 MapGpuVirtualAddress 做，要一条分页队列与它的同步对象；本文件按设备
 * 建一块视频命令缓冲（pan_wddm_kmod_video_cmdbuf_create），只为它的这两项，不
 * 用于提交：视频队列一包的上下文组各有自己的命令缓冲，不与它共用（拆队列与拆
 * 堆的先后不定）。命令缓冲在 map32 的第一次调用时建（设备对象存指针，堆上的锁
 * 只管堆自己，这里另用一把文件级的锁串行化检查与建立），拆物理设备之前释放
 * （d3d12_panvk_video_cmdbuf_destroy，由 d3d12_device_panvk.c 的拆除次序调用）。
 *
 * kmod 设备取自内部物理设备：kmod 设备在建设备的第 3 步交进物理设备（此后归
 * 它、随它删除），因此映射与解映射都经 physical_device 的 kmod 一项取。分配的
 * 驻留由 3D 一侧在建 BO 时完成，本文件不再驻留、也不再释放（映射是 VidMm 在
 * 32 位范围内自选起点的独立块，解映射整块放掉）。
 *
 * 映射与解映射的内核一步在 kmod 的视频一层（pan_wddm_kmod_video_core.h 的
 * pan_wddm_kmod_video_core_map32 与 pan_wddm_kmod_video.h 的
 * pan_wddm_kmod_video_unmap）：映射失败或地址为 0 都按失败，原因由单步入口写；
 * 解映射的前提是视频单元不再访问这段地址（D3D12 规定应用在 GPU 用完之前不得
 * 拆堆，调用点 d3d12_heap_destroy 在释放内存对象之前）。与 D3D11 的同一做法
 * 相同（d3d10umd 的 VideoCoreMap32 也是转给 pan_wddm_kmod_video_core_map32）。
 *
 * kmod 设备经 d3d12_device.h 的 d3d12_panvk_kmod_device 取（建好的设备上它归物理
 * 设备，建设备的第 3 步交进去的）；取不到时调用点写一行原因。本文件不包含 PanVK 的头。
 *
 * 本文件编在 libd3d12_panvk_dev 那一份静态库（src/panfrost/d3d12/meson.build），
 * 只给 D3D12 驱动用；Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查与 PanVK 一侧的接口头
 * （panvk_d3d12.h）。子表的定义与调用条件在 d3d12_video_backend.h。 */
#include "d3d12_panvk_backend.h"

#include "d3d12_video_backend.h"

/* 子表末尾六项装的执行入口：编码执行两项（d3d12_video_enc_exec.c）与 IEP2 四项
 * （d3d12_vp_iep2.c）。它们编在同一份静态库里，原型在下面三个前端头。 */
#include "d3d12_video_enc.h"
#include "d3d12_video_vp.h"
#include "d3d12_vp_hw.h"

/* kmod 的视频一层：单步入口与命令缓冲句柄。 */
#include "lib/kmod/pan_wddm_kmod_video.h"
#include "lib/kmod/pan_wddm_kmod_video_core.h"

#include <stdlib.h>
#include <string.h>

/* 命令缓冲的检查与建立、释放共用一把锁：几个堆可能同时第一次被要 32 位地址。
 * 锁是文件级的，不进设备对象：设备对象只存指针，加锁的粒度按文件划分足够
 * （一次建立只做一次内核调用，持有时间可忽略）。 */
static SRWLOCK cmdbuf_lock = SRWLOCK_INIT;

/* 已持 cmdbuf_lock 时取设备的命令缓冲；没有时建一块。失败返回 NULL（原因已写）。 */
static struct pan_wddm_kmod_video_cmdbuf *
video_cmdbuf_locked(struct d3d12_device *dev, struct pan_kmod_dev *kmod)
{
   struct pan_wddm_kmod_video_cmdbuf built;

   if (dev->video_cmdbuf != NULL)
      return dev->video_cmdbuf;

   if (pan_wddm_kmod_video_cmdbuf_create(kmod, &built) != 0) {
      d3d12_log_error("video map32: cannot create the video command buffer "
                      "for the paging queue and its sync object, dev=%p "
                      "kmod=%p",
                      (const void *)dev, (void *)kmod);
      return NULL;
   }

   dev->video_cmdbuf = malloc(sizeof(built));
   if (dev->video_cmdbuf == NULL) {
      pan_wddm_kmod_video_cmdbuf_destroy(kmod, &built);
      d3d12_log_error("video map32: out of host memory for the video command "
                      "buffer, dev=%p",
                      (const void *)dev);
      return NULL;
   }
   memcpy(dev->video_cmdbuf, &built, sizeof(built));
   return dev->video_cmdbuf;
}

static HRESULT
d3d12_panvk_video_map32(struct d3d12_device *dev, D3DKMT_HANDLE allocation,
                        uint64_t bytes, uint64_t *out_va32)
{
   struct pan_wddm_kmod_video_cmdbuf *cmdbuf;
   struct pan_kmod_dev *kmod;
   uint64_t va = 0;

   if (out_va32 != NULL)
      *out_va32 = 0;
   if (dev == NULL || allocation == 0 || out_va32 == NULL) {
      d3d12_log_error("video map32: invalid argument: dev=%p "
                      "hAllocation=0x%08x bytes=%llu out=%p, return "
                      "E_INVALIDARG (0x80070057)",
                      (const void *)dev, (unsigned)allocation,
                      (unsigned long long)bytes, (void *)out_va32);
      return E_INVALIDARG;
   }

   kmod = d3d12_panvk_kmod_device(dev);
   if (kmod == NULL) {
      d3d12_log_error("video map32: no kmod device: dev=%p physical device "
                      "is %p, return E_FAIL (0x80004005)",
                      (const void *)dev,
                      dev != NULL ? (const void *)dev->physical_device : NULL);
      return E_FAIL;
   }

   AcquireSRWLockExclusive(&cmdbuf_lock);
   cmdbuf = video_cmdbuf_locked(dev, kmod);
   ReleaseSRWLockExclusive(&cmdbuf_lock);
   if (cmdbuf == NULL)
      return E_FAIL;

   /* 分配已由 3D 一侧驻留；映射失败或地址为 0 都返回 -1，原因在单步入口里写。 */
   if (pan_wddm_kmod_video_core_map32(kmod, cmdbuf, allocation, bytes, &va) !=
       0) {
      d3d12_log_error("video map32: mapping hAllocation=0x%08x bytes=%llu "
                      "failed (the single-step entry wrote the reason), "
                      "return E_FAIL (0x80004005)",
                      (unsigned)allocation, (unsigned long long)bytes);
      return E_FAIL;
   }
   if (va == 0) {
      d3d12_log_error("video map32: mapping hAllocation=0x%08x bytes=%llu "
                      "returned video address 0, return E_FAIL (0x80004005)",
                      (unsigned)allocation, (unsigned long long)bytes);
      return E_FAIL;
   }

   *out_va32 = va;
   return S_OK;
}

static void
d3d12_panvk_video_unmap32(struct d3d12_device *dev, uint64_t va32,
                          uint64_t bytes)
{
   struct pan_kmod_dev *kmod = d3d12_panvk_kmod_device(dev);

   if (va32 == 0)
      return;
   if (kmod == NULL) {
      d3d12_log_error("video unmap32: no kmod device: dev=%p physical device "
                      "is %p, video address 0x%llx bytes=%llu is not unmapped",
                      (const void *)dev,
                      dev != NULL ? (const void *)dev->physical_device : NULL,
                      (unsigned long long)va32, (unsigned long long)bytes);
      return;
   }

   /* paging_queue 不使用（Free 不经分页队列），传 0：kmod 的登记表按
    * （设备, 起点）核对大小，不需要队列。 */
   pan_wddm_kmod_video_unmap(kmod, va32, bytes, 0);
}

const struct d3d12_video_backend d3d12_panvk_video_backend = {
   .map32 = d3d12_panvk_video_map32,
   .unmap32 = d3d12_panvk_video_unmap32,
   /* 上下文组的三项在 d3d12_video_queue_panvk.c：按计划建组、按相反次序拆组、
    * 只读查询。子表的实例在本文件，三项的定义在那一个文件，调用条件与所有权
    * 见 d3d12_video_backend.h。 */
   .group_create = d3d12_panvk_video_group_create,
   .group_destroy = d3d12_panvk_video_group_destroy,
   .group_info = d3d12_panvk_video_group_info,
   /* 执行器用的五项同在 d3d12_video_queue_panvk.c：写表提交、GPU 等与信号、
    * 读组栅栏、一段伴随段。 */
   .group_submit = d3d12_panvk_video_group_submit,
   .group_gpu_wait = d3d12_panvk_video_group_gpu_wait,
   .group_gpu_signal = d3d12_panvk_video_group_gpu_signal,
   .group_fence_read = d3d12_panvk_video_group_fence_read,
   .companion_submit = d3d12_panvk_video_companion_submit,
   /* 延后段用的四项同在 d3d12_video_queue_panvk.c：工作线程 CPU 信号与 CPU 等一条
    * 组栅栏，以及一条队列的暂存块。缺一项时执行器拒收整批；单测
    * （tests/d3d12_panvk_device_test.c）直接核对这四项非空。 */
   .group_cpu_signal = d3d12_panvk_video_group_cpu_signal,
   .group_cpu_wait = d3d12_panvk_video_group_cpu_wait,
   .scratch_create = d3d12_panvk_video_scratch_create,
   .scratch_destroy = d3d12_panvk_video_scratch_destroy,
   /* W 专用队列的两项同在那一个文件：工作线程在任务里交命令缓冲并 CPU 等完成。
    * 缺一项时工作线程拒绝提交；单测（tests/d3d12_panvk_device_test.c）直接核对这
    * 两项非空。 */
   .worker_queue_submit = d3d12_panvk_video_worker_queue_submit,
   .worker_queue_wait = d3d12_panvk_video_worker_queue_wait,
   /* VDPU121 的作业计数快照同在那一个文件：旧格式每次提交前后各读一次。没有这一
    * 项时公共层按计数不可用处理。 */
   .v121_counts = d3d12_panvk_video_v121_counts,
   /* 在组的上下文上 GPU 等一条 PanVK 队列的完成时间线（保留资源的初始化点）同在
    * 那一个文件：视频执行器在段起点用它。 */
   .group_gpu_wait_queue = d3d12_panvk_video_group_gpu_wait_queue,
   /* 编码执行两项（d3d12_video_enc_exec.c）：执行器表 ENCODE_FRAME 与
    * RESOLVE_ENCODER_METADATA 两行经它们分派，前端库不点名直调。 */
   .enc_encode_frame = d3d12_video_enc_exec_encode_frame,
   .enc_resolve_metadata = d3d12_video_enc_exec_resolve_metadata,
   /* IEP2 四项（d3d12_vp_iep2.c）：拆视频处理器与录制视频处理经它们取会话、
    * 取资源、开硬件段与拆会话，前端库不点名直调。 */
   .iep2_proc_destroy = d3d12_vp_iep2_proc_destroy,
   .iep2_session_get = d3d12_vp_iep2_session_get,
   .iep2_session_get_resources = d3d12_vp_iep2_session_get_resources,
   .iep2_seg_begin = d3d12_video_vp_iep2_seg_begin,
};

void
d3d12_panvk_video_cmdbuf_destroy(struct d3d12_device *dev)
{
   struct pan_kmod_dev *kmod;

   if (dev == NULL || dev->video_cmdbuf == NULL)
      return;

   AcquireSRWLockExclusive(&cmdbuf_lock);
   kmod = d3d12_panvk_kmod_device(dev);
   if (kmod != NULL) {
      pan_wddm_kmod_video_cmdbuf_destroy(kmod, dev->video_cmdbuf);
   } else {
      d3d12_log_error("video cmdbuf destroy: no kmod device: dev=%p, the "
                      "video command buffer is released without the kernel "
                      "objects",
                      (const void *)dev);
   }
   free(dev->video_cmdbuf);
   dev->video_cmdbuf = NULL;
   ReleaseSRWLockExclusive(&cmdbuf_lock);
}
