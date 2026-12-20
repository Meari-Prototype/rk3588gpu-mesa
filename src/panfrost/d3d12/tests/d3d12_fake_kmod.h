/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-DXIL-HOOK
 *
 * 单测共用的假 kmod 设备：一张假的 pan_wddm 传输表加一个记录 free 的分配器，
 * 用 pan_wddm_kmod_dev_create_with_xport 建出真的 kmod 设备。只给 meson 单测用，
 * 不进任何产品库。
 *
 * 两张传输表：escape_xport 只实现 escape（建预设设备够用）；full_xport 另实现
 * 建拆逻辑设备与上传着色器用到的 VM、分配、CPU 映射与驻留入口。
 *
 * 状态都在 struct d3d12_fake_kmod 里，一份状态一套表：回调经传输上下文与分配器
 * 的 priv 找回它。结构里有 1 MiB 的假映射区，按静态或堆对象放，不要放栈上。
 */

#ifndef D3D12_FAKE_KMOD_H
#define D3D12_FAKE_KMOD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lib/kmod/pan_wddm_xport.h"

/* 开发板实测的适配器 LUID（kmtprobe enum 的 luid=0x00000000004455BA） */
#define D3D12_FAKE_KMOD_ADAPTER_LUID 0x00000000004455BAull

/* 建预设设备时用掉 5 次 Escape（GPU_INFO / CSIF / TIMESTAMP / GROUP_PRIORITIES，外加取 caps 的
 * VERSION 一次：kmod 据它的 RKGPU_CAP_BO_WB_MMAP 决定报不报可缓存的 BO 标志；假应答全 0，即不报） */
#define D3D12_FAKE_KMOD_DEV_QUERY_ESCAPES 5

struct d3d12_fake_kmod {
   /* 为真时按 DEV_QUERY 的类型填开发板实测的应答（建物理设备要它才知道 GPU
    * 型号）；为假时保持全 0，物理设备在查 GPU 型号处停下（"Unknown gpu_id"）。 */
   bool props;

   /* 传输与分配器的记账。frees 记分配器的每一次 free；kmod 的分配器也分配 VM
    * 与 BO 对象，frees 的总数不能直接当"销毁了几个 kmod 设备"用，要盯住一个
    * 设备时把它放进 watched_dev，看 watched_frees。 */
   int escapes;
   int frees;
   const void *freed_dev;
   const void *watched_dev;
   int watched_frees;

   /* allocs 与 alloc_frees 分别记 create_allocation2 建成的分配数与
    * destroy_allocation2 销毁的分配数，拆完之后两者相等 = 内核分配没有泄漏。
    * 分配句柄不在本结构里编号：同一进程可以有多台假设备，句柄须在进程内唯一，
    * 由 d3d12_fake_kmod.c 的 fake_create_allocation2 一侧的计数器发。 */
   int allocs;
   int alloc_frees;

   /* 驻留回调（make_resident）被调的次数：kmod 第一次映射内部 BO 时调一次，
    * 驻留归运行时的 BO（PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY）不调。 */
   int make_residents;

   /* Lock2 回的假 CPU 映射与分页队列的 fence 存储。真内核的映射按页对齐，
    * PanVK 因此只把块内偏移按 64 字节取整、对映射内的单元写 16 字节对齐的
    * 指令；32 位进程里这个数组若只按 8 字节对齐，这种写会触发对齐异常，所以
    * 按 64 字节对齐。 */
   uint64_t fence_mem;
   _Alignas(64) uint8_t map_mem[1 << 20];

   /* 分页点开关：为真时映射与驻留返回 paging_fence_value 作 PagingFenceValue，
    * 本 VM 因此记下一个未完成的分页点；为假（缺省）时仍返回 0，映射与驻留的
    * 行为与改动前相同。fence_mem 是假分页队列的已完成值，用例直接写它。 */
   bool paging_pending;
   uint64_t paging_fence_value;

   /* Escape 0xC42 呈现时长查询的应答：present_duration_calls 记收到几次；
    * present_duration_nt 非 0 时按通道失败回它（运行时回调的返回码），
    * present_duration_status 非 0 时按信封拒绝回它（内核拒绝）；两者都为 0 时把
    * 两个回答与原因码填进载荷。缺省全 0：reason 0（支持）、两个回答都是 0。 */
   int present_duration_calls;
   uint32_t present_duration_nt;
   uint32_t present_duration_status;
   uint32_t present_duration_smaller;
   uint32_t present_duration_larger;
   uint32_t present_duration_reason;

   struct pan_wddm_xport escape_xport;
   struct pan_wddm_xport full_xport;
   struct pan_kmod_allocator allocator;
};

/* 清零状态并填好两张传输表与分配器。每次用一套新状态前调一次。 */
void
d3d12_fake_kmod_init(struct d3d12_fake_kmod *fk);

/* 用给定的传输表建预设 kmod 设备（LUID 取开发板实测值）。xport 取 fk 里的
 * escape_xport 或 full_xport。失败返回 NULL。建成的设备归调用方，交给物理设备
 * 之后由那条销毁路径回收。 */
struct pan_kmod_dev *
d3d12_fake_kmod_build_dev(struct d3d12_fake_kmod *fk,
                          const struct pan_wddm_xport *xport);

#endif /* D3D12_FAKE_KMOD_H */
