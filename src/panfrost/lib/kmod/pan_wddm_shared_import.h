/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * rk3588gpu-win：pan_wddm kmod 后端的共享资源 API：按 NT / 全局句柄打开并导入
 * 共享分配、统一导入入口、键控互斥、共享分配与按 NT 句柄共享。各段的用途与
 * 约定见下面各自的说明。
 */

#pragma once

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include <stdbool.h>
#include <stdint.h>

#include "pan_kmod.h"

/*
 * rk3588gpu-win：共享资源按 NT 句柄打开并导入为不拥有的 BO（实现在
 * pan_wddm_kmod.c）。
 *
 * 用途：Vulkan 驱动把一张 D3D11 共享纹理（MISC_SHARED_NTHANDLE）导入成
 * 一块 BO，要同时知道它的线性布局。D3DKMT 层没有"只问大小"的入口，所以
 * 打开动作在这里做完：Query → Open → 核对两级私有数据 → 按分配句柄导入。
 *
 * 返回的 BO 不拥有底层分配：最后一次 pan_kmod_bo_put 关本进程打开得到的
 * 资源句柄，连同这次打开另外拿到的键控互斥与同步对象句柄（带键控互斥的
 * 资源才有，两个句柄按进程各算各的，关资源不代关）D3D 侧的分配归创建方。
 * 同一进程里已导入过同一分配时，本次打开多余的三个句柄在导入后立即关掉，
 * 复用已有 BO。CPU 映射照旧懒走 Lock2，GPU 地址由调用方自己映射。
 *
 * nt_handle      = 对方进程给过来的 NT 句柄（本进程已 DuplicateHandle 或继承）
 * expected_size  = 调用方以为的字节数；0 = 以私有数据里的尺寸为准（RKG_
 *                  ALLOC_PRIV2.Size）。非 0 且与私有数据不符时拒绝
 * out_surf       = 可选（NULL 可以不给）核对过的表面描述，含导入的行距
 *
 * 失败返回 NULL，并写一行原因：句柄、哪一次调用、返回码，或核对不过的字段
 * 与其实际值。两种情况不返回：dev 不是 wddm 后端、nt_handle 为空——都只写
 * 日志。
 *
 * 为什么单独成头：共享导入 API 单独成头（从 pan_wddm_xport.h 拆出），Gallium 的
 * pan_bo.c、pan_resource.c 只包含本头；pan_wddm_xport.h 末尾包含本头，原有包含方
 * （panvk、d3d12 等）照旧可用。本头不引 Windows 头（名字用 UTF-16 的指针，平台
 * 中立写法放得下），只依赖 pan_kmod.h 与标准头。
 *
 * 未上板：[推断] D3DKMTOpenResourceFromNtHandle 会回填资源级私有数据
 * （pResourcePrivateDriverData）。开发板一旦不回填，本函数按"核对不过"拒绝，
 * 日志里的字段名足以区分。
 */
struct pan_wddm_shared_surf {
   uint32_t width;        /* 像素 */
   uint32_t height;       /* 像素 */
   uint32_t pitch;        /* 字节，256 B 对齐（RKG_SURF_PRIV.Pitch） */
   uint32_t format;       /* DXGI_FORMAT 原值 */
   uint32_t bind_flags;   /* D3D10_DDI_BIND_* 原值 */
   uint32_t misc_flags;   /* D3D10_DDI_RESOURCE_MISC_* 原值 */
   uint64_t size;         /* 分配字节数（RKG_ALLOC_PRIV2.Size） */
   uint64_t modifier;     /* DRM_FORMAT_MOD_LINEAR = 0 */
};

struct pan_kmod_bo *
pan_wddm_kmod_bo_import_shared_nt_handle(struct pan_kmod_dev *dev,
                                         void *nt_handle, uint64_t expected_size,
                                         struct pan_wddm_shared_surf *out_surf);

/*
 * 按全局共享句柄打开 D3D 用户态驱动建的共享资源。D3D10 的
 * D3D10_RESOURCE_MISC_SHARED 与 D3D9Ex 的 pSharedHandle 给出的都是 32 位的旧式
 * 全局句柄（D3D10 没有 NT 句柄标志）先 D3DKMTQueryResourceInfo 问长度，再
 * D3DKMTOpenResource2 打开，核对两级私有数据后导入成不拥有底层分配的 BO，交回
 * 表面描述与 NT 句柄入口同形。
 *
 * 句柄不是进程句柄，任何路径都不 CloseHandle；调用方把 D3D10、D3D9Ex 接口给出
 * HANDLE 截成 32 位，高 32 位不为 0 的由调用方拒绝。打开没有键控互斥与同步
 * 对象的出参；带键控互斥的资源按运行时私有数据里的两个全局句柄另外打开，记在
 * BO 上、释放时关掉，不带的两项为 0。拒绝与失败写句柄、调用名、NTSTATUS 与字段
 * 取值。
 */
struct pan_kmod_bo *
pan_wddm_kmod_bo_import_shared_global_handle(struct pan_kmod_dev *dev,
                                             uint32_t global_handle,
                                             struct pan_wddm_shared_surf *out_surf);

/*
 * 共享资源的三种打开来源（NT 句柄、全局句柄、按名字）与扩充后的
 * 打开入口（实现在 pan_wddm_kmod.c）。
 *
 * 与上面的 NT 句柄入口是同一套步骤：Query 问长度 → Open 拿本进程的三个句柄 →
 * 核对两级私有数据 → 导入为打开档 BO。差别：
 *   - 全局句柄走 D3DKMTQueryResourceInfo + D3DKMTOpenResource2。该打开没有键控
 *     互斥的两个出参（D3DKMT_OPENRESOURCE 结构里没有这两个字段）资源的运行时
 *     私有数据标了键控互斥时，按其中的两个全局句柄调 D3DKMTOpenKeyedMutex2 与
 *     D3DKMTOpenSynchronizationObject，打开得到的句柄与 NT 路径一样交回
 *     （pan_wddm_rt_priv.h）打开失败时整个导入失败。
 *   - 按名字时先用 D3DKMTOpenNtHandleFromName 取本进程的 NT 句柄，再走 NT 路径；
 *     该 NT 句柄在函数返回前关掉（成功与失败都关），不留在 BO 上。
 *   - 私有数据的核对分三档：NT_IMPORT（只收线性、单 mip、单层，D3D11 建的共享
 *     纹理与交换链图像的路）、D3D_OPEN（D3D 用户态驱动打开，多 mip、多层放行）、
 *     VK_IMPORT（Vulkan 按任意句柄导入：资源级私有数据里有合格描述块（长度不小于
 *     56 + sizeof(struct pan_wddm_shared_desc) 且 pan_wddm_shared_desc_check 通过）
 *     时头部字段一个都不核、只核分配级，布局交给调用方按描述块判；头部 56 字节
 *     全 0 时同样只核分配级；头部有效而没有合格描述块时核行距非 0 且 256 字节
 *     对齐、单采样、Modifier == 0，多级 mip 与多层放行；头部非 0 又无效时拒绝）。
 *
 * out 交回资源级私有数据全文（含头部与描述块，上限 PAN_WDDM_SHARED_PRIV_MAX）、
 * 分配级私有数据副本与这次打开拿到的键控互斥与同步对象句柄；out 可以为 NULL，
 * 那时只交回 BO。资源级私有数据不是可信输入：每一处拒绝都写对象、字段与取值。
 */
enum pan_wddm_shared_priv_mode {
   WDDM_SHARED_PRIV_NT_IMPORT = 0,  /* Vulkan、OpenCL 按 NT 句柄导入 */
   WDDM_SHARED_PRIV_D3D_OPEN,       /* D3D 用户态驱动打开共享资源 */
   WDDM_SHARED_PRIV_VK_IMPORT,      /* Vulkan 按任意句柄导入（接受全 0 的头部，或有效头部加合格描述块） */
};

/* 两级私有数据与资源级私有数据长度的上限。只用来挡明显不对的输入
 * （RKG_SURF_PRIV 56 B、另接 144 B 描述块，D3D11 建的只有头部），不按它推布局。 */
#define PAN_WDDM_SHARED_PRIV_MAX 4096u

/* 分配级私有数据（RKG_ALLOC_PRIV2）的字节数，与主仓库契约头的
 * sizeof(RKG_ALLOC_PRIV2) 相同（driver/rk3588gpu_wddm.h 有编译期断言）。 */
#define PAN_WDDM_SHARED_ALLOC_PRIV_BYTES 48u

enum pan_wddm_shared_src_type {
   PAN_WDDM_SHARED_SRC_NT_HANDLE = 0,  /* 本进程已有的 NT 句柄（DuplicateHandle 或继承） */
   PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE,  /* 全局共享句柄（IDXGIResource::GetSharedHandle） */
   PAN_WDDM_SHARED_SRC_NAME,           /* 共享对象名（UTF-16） */
};

/* 一次打开的来源。三个类型互斥，按 type 只读对应的一项。 */
struct pan_wddm_shared_src {
   enum pan_wddm_shared_src_type type;
   void *nt_handle;             /* PAN_WDDM_SHARED_SRC_NT_HANDLE */
   uint32_t global_handle;      /* PAN_WDDM_SHARED_SRC_GLOBAL_HANDLE */
   const uint16_t *name;        /* PAN_WDDM_SHARED_SRC_NAME：UTF-16（Windows 的 wchar_t） */
};

/* 一次打开交回的内容。资源级私有数据按长度复制一份，调用方按不可信输入自己核
 * 描述块；head_valid 为假表示头部 56 字节全 0（此时 surf 只有 size 有效）。 */
struct pan_wddm_shared_import {
   struct pan_kmod_bo *bo;        /* 与返回值同一块 BO */
   struct pan_wddm_shared_surf surf;
   bool head_valid;               /* 资源级前 56 字节是有效的 RKG_SURF_PRIV */
   uint32_t res_priv_size;
   uint8_t res_priv[PAN_WDDM_SHARED_PRIV_MAX];
   uint32_t alloc_priv_size;
   uint8_t alloc_priv[PAN_WDDM_SHARED_ALLOC_PRIV_BYTES];
   uint32_t h_keyed_mutex;        /* 键控互斥句柄，0 = 资源不带；归这块 BO */
   uint32_t h_sync_object;        /* 同步对象句柄，0 = 资源不带；归这块 BO */
};

struct pan_kmod_bo *
pan_wddm_kmod_bo_import_shared(struct pan_kmod_dev *dev,
                               const struct pan_wddm_shared_src *src,
                               uint64_t expected_size,
                               enum pan_wddm_shared_priv_mode mode,
                               struct pan_wddm_shared_import *out);

/* 显式关掉按导入资源拿到的键控互斥与同步对象两个句柄，之后最后一次放 BO 不再
 * 关它们。用于调用方在 BO 仍被引用时就要放掉互斥的场景；参数不合法、不是 wddm
 * 后端的 BO、两个句柄都是 0 时什么都不做（前两种写一行原因）。调用方持有 BO 的
 * 引用，与最后一次放不会并发。 */
void
pan_wddm_kmod_bo_close_keyed_mutex(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo);

/* 按全局句柄导入的资源带键控互斥、而导入时没有打开它的原因
 * （pan_wddm_keyed_mutex_status.h 的 enum pan_wddm_keyed_mutex_skip，按 uint32_t
 * 交回）。打开了键控互斥、资源不带、按 NT 句柄导入与非 wddm 后端的 BO 都回
 * PAN_WDDM_KM_SKIP_NONE。带键控互斥的提交被拒时，拒绝行按它写准确的原因。 */
uint32_t
pan_wddm_kmod_bo_keyed_mutex_skip(struct pan_kmod_dev *dev,
                                  const struct pan_kmod_bo *bo);

/*
 * 可共享分配与导出的原语（实现在 pan_wddm_kmod.c）。声明放在本头而不是
 * pan_wddm_kmod.h，理由同上面的导入入口：PanVK 的 panvk_device_memory.c 只包含
 * 本头，名字按 UTF-16 的 uint16_t 指针传，本头的平台中立写法放得下。
 *
 * 为什么这一步单独成入口：D3DKMT 层没有"建一个能被别人按 NT 句柄打开的资源"的
 * 单独动作，建分配时就要带 CreateResource | CreateShared（要出 NT 句柄时另加
 * NtSecuritySharing）并交出资源级私有数据；导出时 D3DKMTShareObjects 要资源句柄
 * 与必填的 OBJECT_ATTRIBUTES。两者都留在 kmod，PanVK 只给字节与名字。
 */

/* 建一块可共享的分配。D3DKMT_CREATEALLOCATION 带 CreateResource | CreateShared，
 * nt 为真时另置 NtSecuritySharing（只能出 NT 句柄），为假时取出内核回的全局句柄。
 * res_priv 是资源级私有数据（RKG_SURF_PRIV 头部，通常另接描述块），原样交给
 * 内核；长度必须在 sizeof(RKG_SURF_PRIV)..PAN_WDDM_SHARED_PRIV_MAX 之间。分配级
 * 私有数据、BO 标志与大小和不共享的建法相同。res_priv 在头部之后带合格的描述块
 * 时，另按描述块写 0x118 字节的运行时私有数据（pan_wddm_rt_priv.h），D3D12 的
 * OpenSharedHandle 据此把分配打开成堆或资源；描述块不带资源（大于单个缓冲上限）
 * 时不写并写一行原因，这种分配 D3D12 打不开。系统 D3D12 运行时的版本不在运行时
 * 私有数据的版本表内（或读不到）时同样不写、写一行原因，分配照建。
 *
 * 返回的 BO 归本进程所有：最后一次 pan_kmod_bo_put 按资源销毁（DestroyAllocation2
 * 带 hResource），内核一并回收它的分配与 GPU 地址。out_global_share 可为 NULL；
 * nt 为真时置 0（NT 共享不回全局句柄）。
 *
 * 失败返回 NULL 并写一行原因（大小、私有数据指针与长度、或内核返回码）。
 */
struct pan_kmod_bo *
pan_wddm_kmod_bo_alloc_shared(struct pan_kmod_dev *dev, uint64_t size,
                              uint32_t flags, bool nt, const void *res_priv,
                              uint32_t res_priv_size, uint32_t *out_global_share);

/* 把按 NT 共享建的分配共享成一个 NT 句柄（D3DKMTShareObjects，一个对象）。
 * security_attributes 是 SECURITY_ATTRIBUTES*（可为 NULL），name 是 UTF-16 对象
 * 名（可为 NULL，NULL = 匿名），access 为 Win32 访问位，0 时取 GENERIC_ALL。
 * 成功返回 0，*out_nt_handle 是本进程新得到的 NT 句柄，归调用方（应用自己关；
 * 引用同一底层资源，不转移所有权）。失败返回 -1 并写一行原因：分配句柄、建时
 * 共享方式、名字与返回码。BO 不是按 CreateShared | NtSecuritySharing 建的时
 * 拒收（全局句柄的分配导不出 NT 句柄，反向也一样）。
 */
int
pan_wddm_kmod_bo_share_nt(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                          const void *security_attributes, const uint16_t *name,
                          uint32_t access, void **out_nt_handle);

/* 取得键控互斥：h_keyed_mutex 是打开共享资源时内核交回的句柄，key 是应用给的
 * 键，timeout_ms 是应用给的最长等待（UINT32_MAX = 无限）。成功返回 0 并把
 * 内核回的 GPU 同步对象当前值写进 *out_fence；内核回遗弃一段的状态 0x80～0xBF
 * （前一个持有方没有释放就退出）时不算取得，不写 *out_fence，返回 -EOWNERDEAD，
 * 第一次写一行原因（句柄、键、状态、内核交回的值），调用方不得为它等待、发信号
 * 或释放；超时返回 -ETIMEDOUT；设备移除返回 -ENODEV；其余失败返回 -1 并写一行
 * 原因（句柄、键、返回码）。状态的归类见 pan_wddm_keyed_mutex_status.h。 */
int
pan_wddm_kmod_keyed_mutex_acquire(struct pan_kmod_dev *dev,
                                  uint32_t h_keyed_mutex, uint64_t key,
                                  uint32_t timeout_ms, uint64_t *out_fence);

/* 释放键控互斥到 key，并把 GPU 同步对象抬到 fence（取得时拿到的值加一）。成功
 * 返回 0；内核回遗弃一段的状态 0x80～0xBF（开发板实测：持有方遗弃过的互斥回
 * STATUS_ABANDONED）时同样已释放，返回该状态原值（正数），由调用方写警告；设备
 * 移除返回 -ENODEV；其余状态（失败类，以及 STATUS_TIMEOUT、STATUS_PENDING 等
 * 其余成功类非 0 状态）返回 -1 并写一行原因（句柄、键、值、返回码），此时本进程
 * 仍持有。状态的归类见 pan_wddm_keyed_mutex_status.h。 */
int
pan_wddm_kmod_keyed_mutex_release(struct pan_kmod_dev *dev,
                                  uint32_t h_keyed_mutex, uint64_t key,
                                  uint64_t fence);

/* 单测用：系统 D3D12 运行时不在运行时私有数据的版本表内的累计次数。export_skips
 * 是导出时不写运行时私有数据的次数，keyed_skips 是按全局句柄导入时不按运行时私有
 * 数据打开键控互斥的次数。两项都是每次都计、只有第一次写原因行。驱动代码不调用。 */
void
pan_wddm_kmod_rt_version_skips_for_test(unsigned *export_skips,
                                        unsigned *keyed_skips);

#endif /* PAN_WDDM */
