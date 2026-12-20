/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * vk_wddm_sync.h：D3DKMT monitored fence（NoGPUAccess）上的 vk_sync 时间线
 * （rk3588gpu-win，经 panvk_wddm_sync_glue.c 接入物理设备）。范本 dzn_sync.c（同构）
 * 与 vk_drm_syncobj.c（工厂写法）。Windows 档与 Linux 来宾档
 * （构建打开 panthor-linux-guest）都编（meson 登记）。
 *
 * D3DKMT 细节下沉 lib/kmod 的 monitored fence 原语（kmod/pan_wddm_fence.h，
 * 经 xport 进内核），本头只剩 vk_sync 面。Windows 档 windows.h/d3dkmthk.h
 * 仍从这里进——panvk 里唯一允许带它的共享 TU（panvk_wddm_sync_glue.c）依赖本头，见其
 * 文件头注；Linux 来宾档没有这些头，D3DKMT 基础类型改由 pan_wddm_abi.h 提供。
 */
// 文档：VK-DEV-SYNC
#ifndef PANVK_VK_WDDM_SYNC_H
#define PANVK_VK_WDDM_SYNC_H

#include <stdbool.h>
#include <stddef.h>   /* size_t：读数文本的缓冲区长度 */
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#include <winternl.h>   /* NTSTATUS（d3dkmthk.h 用它但自己不定义；tools/kmtsmoke.c 同） */
#include <d3dkmthk.h>
#else
/* Linux 来宾档：没有 Windows SDK 头，按 Windows 64 位布局声明用到的类型
 * （D3DKMT_HANDLE、NTSTATUS 等） */
#include "kmod/pan_wddm_abi.h"
#endif

#include "vk_sync.h"

#include "kmod/pan_wddm_fence.h"   /* fence 原语（头本身不引 Windows 头） */
#ifdef __cplusplus
extern "C" {
#endif

/* 一个 vk_wddm_sync = 一个 monitored fence（64 位单调计数器，初值可非 0）；
 * 快照三件套（句柄/CPU VA/GPU VA）在 struct pan_wddm_fence。kmod_dev =
 * init 时从类型工厂记下的 pan_kmod_dev：原语层经它取传输表与 hDevice
 * （GPU 等/信号的入口没有 vk_device 入参，也从这里拿）。
 *
 * 导出与导入（Windows 档）：类型带 import/export/set_win32_export_params 三个回调
 * （vk_sync.h 的 vk_sync_type），因此时间线信号量的可导入导出类型是
 * OPAQUE_WIN32 与 D3D12_FENCE（互为同一类 monitored fence 句柄）。导出参数由
 * set_win32_export_params 在 vkCreateSemaphore 里收下，并当场用它调
 * D3DKMTShareObjects（安全属性与名字的生命周期只到那次调用结束）；得到的 NT
 * 句柄留在本对象上，交给应用的是 DuplicateHandle 出的副本，finish 时关掉留存的
 * 那一份。那次导出失败（例如名字已被别的对象占用）时 set_win32_export_params
 * 回错，vkCreateSemaphore 与 vkCreateFence 随之失败 */
struct vk_wddm_sync {
   struct vk_sync base;
   struct pan_kmod_dev *kmod_dev;
   struct pan_wddm_fence fence;
   /* 本进程经同步 CPU 信号/复位已确认提交的最小单调计数值。Hyper-V 来宾 GPU-P
      (VMBus) 上宿主对共享页的更新相对系统调用返回有微秒级异步延迟，读值时取它与
      共享页读数的较大者，避免刚提交的复位/信号被陈旧共享页读数掩盖；初值与建时
      的初值一致，导入 Win32 句柄替换载荷时清零。TDR 饱和值恒以共享页为准，见
      vk_wddm_fence_effective_value */
   uint64_t min_value;

#ifdef _WIN32
   /* 导出状态：NULL 句柄 = 还没有句柄。VkExportSemaphoreWin32HandleInfoKHR 在
      vkCreateSemaphore 时交来，其中安全属性与名字只保证到那次调用结束，因此
      set_win32_export_params 当场导出并留存句柄。export_inherit 记下
      pAttributes->bInheritHandle：交给应用的每份副本按它决定子进程能否继承；
      没给导出参数或 pAttributes 为空时为 false */
   void *export_handle;
   bool export_inherit;
#endif
};

/* 类型工厂上下文（照 vk_drm_syncobj_get_type(fd) 把上下文绑进类型；
 * 回调改回 pan_kmod_dev——原语层要的不止 hDevice 句柄，还有传输表；
 * 回调传输下 wdev->hDevice 恒 0、运行时句柄在 xctx）。
 * 约定：调用方按值持有本结构（照 panvk_physical_device.c 的 drm_syncobj_type
 * 存法）并把 &held.base 注册进 supported_sync_types——ops/助手靠 container_of(sync->type,
 * struct vk_wddm_sync_type, base) 取回回调，不要只拷走 base。 */
struct vk_wddm_sync_type {
   struct vk_sync_type base;
   struct pan_kmod_dev *(*get_kmod_dev)(struct vk_device *device);
};

/* features = TIMELINE | GPU_WAIT | CPU_WAIT | CPU_SIGNAL | WAIT_ANY | WAIT_BEFORE_SIGNAL
 * （WBS 开发板成立；BINARY 由 vk_sync_binary_get_type 包装，CPU_RESET/WAIT_PENDING/
 * GPU_MULTI_WAIT 不声明）。二值包装类型没有下面三个 Win32 回调，
 * 因此二值信号量报不出可导入导出的句柄类型（只看时间线） */
struct vk_wddm_sync_type
vk_wddm_sync_get_type(struct pan_kmod_dev *(*get_kmod_dev)(struct vk_device *device));

#ifdef _WIN32
/* 栅栏的类型（VkFence，含 OPAQUE_WIN32 句柄）：载荷与时间线同构（一个 monitored
 * fence 加同一套导出状态），两者只由 vk_sync_type 的回调区分。特征是
 * BINARY | CPU_WAIT | CPU_RESET | CPU_SIGNAL | WAIT_ANY——不带 GPU_WAIT（二值信号量
 * 不会选到它），不带 TIMELINE（时间线信号量不会选到它）。计数值按下述奇偶编码
 * 使用：奇数 = 已发信号，偶数 = 未发信号。
 *
 * 调用方把本类型排在二值包装之前，全部栅栏都选到它，任何栅栏都能永久导入
 * Win32 句柄。建法按 VK_SYNC_IS_SHAREABLE 二选一：带导出信息的栅栏建可共享对象，
 * 不带的建不共享对象。 */
struct vk_wddm_sync_type
vk_wddm_fence_get_type(struct pan_kmod_dev *(*get_kmod_dev)(struct vk_device *device));

/* 有效计数值（纯函数，不碰设备，主机单测直接调用）：共享页读数与 min_value 取大，
 * 但 TDR 饱和值（UINT64_MAX）恒原样返回，绝不因 min_value 掩盖设备丢失。 */
static inline uint64_t
vk_wddm_fence_effective_value(uint64_t hw_value, uint64_t min_value)
{
   if (hw_value == PAN_WDDM_FENCE_TDR_VALUE)
      return PAN_WDDM_FENCE_TDR_VALUE;

   return hw_value >= min_value ? hw_value : min_value;
}

/* 奇偶编码的纯函数（不碰设备，主机单测直接调用）。
 *
 * - signal：当前值 current 为偶数时目标 current + 1；为奇数时拒（已在已发信号
 *   状态）。算出的目标点是 UINT64_MAX（TDR 饱和值）时同样拒。
 * - wait：目标 = 不小于 current 的最小奇数（偶数 → +1，奇数 → 原值）。
 * - reset：current 为奇数时目标 current + 1；偶数时目标就是 current，调用方
 *   据此不排信号（*target_out == current 表示无事可做）。
 *
 * 读到 UINT64_MAX（TDR 饱和值）时不参与奇偶判断：signal 与 wait 按设备丢失
 * （VK_ERROR_DEVICE_LOST）；reset 回 VK_SUCCESS 且目标就是 current（不排信号，
 * 栅栏保持饱和值，之后的等待与查状态仍报设备丢失）。原因：vkResetFences 的
 * 返回码不含 VK_ERROR_DEVICE_LOST [规范: xml/vk.xml:15040]，设备丢失后返回码
 * 里没有它的命令仍须正常工作 [规范: chapters/devsandqueues.adoc:3489-3494]。
 * 其余失败码为
 * VK_ERROR_UNKNOWN；*target_out 只在 VK_SUCCESS 时有效。
 *
 * 编码成立的条件是规范对 VkFence 的使用规则：发信号时栅栏须未发信号且没有
 * 排队的信号，复位时须没有排队的信号，所以导入方与导出方在这两个时刻读到的
 * 计数值都是稳定的。 */
static inline VkResult
vk_wddm_fence_parity_signal(uint64_t current, uint64_t *target_out)
{
   if (current == PAN_WDDM_FENCE_TDR_VALUE)
      return VK_ERROR_DEVICE_LOST;

   if (current & 1)
      return VK_ERROR_UNKNOWN;

   if (current == PAN_WDDM_FENCE_TDR_VALUE - 1)
      return VK_ERROR_UNKNOWN;

   *target_out = current + 1;
   return VK_SUCCESS;
}

static inline VkResult
vk_wddm_fence_parity_wait(uint64_t current, uint64_t *target_out)
{
   if (current == PAN_WDDM_FENCE_TDR_VALUE)
      return VK_ERROR_DEVICE_LOST;

   *target_out = (current & 1) ? current : current + 1;
   return VK_SUCCESS;
}

static inline VkResult
vk_wddm_fence_parity_reset(uint64_t current, uint64_t *target_out)
{
   if (current == PAN_WDDM_FENCE_TDR_VALUE) {
      *target_out = current;
      return VK_SUCCESS;
   }

   *target_out = (current & 1) ? current + 1 : current;
   return VK_SUCCESS;
}
#endif /* _WIN32 */

/* 把 vk_sync 换算成 (底层 vk_wddm_sync, timeline 点)：裸时间线原样返回 value_in；vk_sync_binary
 * 包装的二值对象取当前点 binary->next_point（vk_sync_binary.c 的语义）。包装的不是
 * 本类型时报 VK_ERROR_UNKNOWN。 */
VkResult
vk_wddm_sync_resolve(struct vk_sync *sync, uint64_t value_in,
                     struct vk_wddm_sync **out, uint64_t *out_value);

/* GPU 等待：一次 WaitForSynchronizationObjectFromGpu 带全部对象（d3dkmthk.h 支持多
 * 对象；先于信号提交被接受，VidSch 扣住该上下文的后续提交）。等 0 的点 no-op 跳过。 */
VkResult
vk_wddm_sync_gpu_wait(D3DKMT_HANDLE hContext, uint32_t count,
                      struct vk_sync *const *syncs, const uint64_t *values);

/* GPU 信号：D3DKMTSignalSynchronizationObjectFromGpu */
VkResult
vk_wddm_sync_gpu_signal(D3DKMT_HANDLE hContext, struct vk_sync *sync, uint64_t value);

/* 同一提交里的多个 GPU 信号合并成一个信号包（一次 syscall）：
 * pan_wddm_fence_signal_many_from_gpu 的换算层。时间线按给定点、二值栅栏按奇偶取
 * 目标点；"已经发过信号"的二值对象跳过。 */
VkResult
vk_wddm_sync_gpu_signal_many(D3DKMT_HANDLE hContext, uint32_t count,
                             struct vk_sync *const *syncs,
                             const uint64_t *values);

/* CPU 等里“还在等”那一行的间隔（毫秒）：应用给 UINT64_MAX 时这条等待没有上限，卡住时这行
 * 说明用户态在等哪一个同步对象的哪一个值（先查是不是某次提交该发的信号没发出来）。 */
#define VK_WDDM_WAIT_REPORT_MS 10000

/* 还在等的行该不该写：第一次等满 VK_WDDM_WAIT_REPORT_MS 写一次，此后每满一次再写；片间
 * 复核失败时宁可重复写一行，也不要把间隔算成 0 而刷屏。纯函数，主机单测覆盖。
 * waited_ns 是本次等待已过的纳秒，reported_ns 是上一次写这行时的已过纳秒（没写过给 0）。 */
static inline bool
vk_wddm_wait_report_due(uint64_t waited_ns, uint64_t reported_ns)
{
   const uint64_t step = (uint64_t)VK_WDDM_WAIT_REPORT_MS * 1000000ull;

   if (waited_ns < step)
      return false;

   return (waited_ns - reported_ns) >= step;
}

/* 这条 CPU 等待从哪个入口进来。两个入口对应应用的两种对象：VkFence 是二值栅栏，等待
 * 点由奇偶换算（"不小于当前值的最小奇数"），应用自己看不到那个点；VkSemaphore 是时间
 * 线，点由应用给。两种对象在读数行里长得一样（都是 monitored fence 的句柄、值），只
 * 有这一项能分开，因此卡住时先看它。 */
enum vk_wddm_wait_source {
   VK_WDDM_WAIT_SOURCE_FENCE = 0,      /* vk_wddm_fence_wait_many（VkFence） */
   VK_WDDM_WAIT_SOURCE_SEMAPHORE = 1,  /* vk_wddm_sync_wait_many（VkSemaphore） */
   VK_WDDM_WAIT_SOURCE_COUNT,
};

/* 入口的名字（读数用）。越界回 "?"。 */
const char *
vk_wddm_wait_source_name(enum vk_wddm_wait_source source);

/* 视频队列最近一次提交走到了哪一步（快照的另一半，见 vk_wddm_sync_video_submit）。 */
enum vk_wddm_sync_video_handed {
   /* 取过段号，但主上下文上的包一步也没排上（第一步就失败了） */
   VK_WDDM_VIDEO_HANDED_NO = 0,
   /* 应用的等待、P、等 X、应用的信号与 A 都排到了主上下文上，任务已入队 */
   VK_WDDM_VIDEO_HANDED_YES = 1,
   /* 工作线程执行过这一段（影子上下文上的作业提交了） */
   VK_WDDM_VIDEO_HANDED_RAN = 2,
   /* 某一/几步失败：这一段不执行、队列已置丢失 */
   VK_WDDM_VIDEO_HANDED_FAILED = 3,
   VK_WDDM_VIDEO_HANDED_COUNT,
};

/* 视频队列最近一次带命令缓冲的提交（读数用，随"还在等"的那几行一起写出来）。
 *
 * 为什么要有这一份：卡住时切片只留标准错误输出的末 20 行，视频队列逐次提交的行留不
 * 下来；而"应用等的那个值有没有人排进过信号包"这一问，只看对象的账面（对象行的
 * pan_wddm_fence_submitted_max）分不开三种情形——(a) 驱动根本没收到带这个值的提交；
 * (b) 收到了，但那一笔提交自己要等的值也没来，它的信号包排在那个等待之后；(c) 收到
 * 了、信号包也排上了。段号、等待与信号对象的内核句柄与值、handed 三项把三种分开：
 * 与对象行印的句柄按十六进制对上，再看 handed 与等的值。
 *
 * 段号为 0 表示这个进程还没有在视频队列上提交过带命令缓冲的提交（读数行不写这一条）。
 * 只在段号、计数、指向第一条等待/信号的值——时间线长的提交（例如一帧两个场对两个参
 * 考）在行里放不下，头一条最要紧：它就是那笔提交要等的那个值。 */
struct vk_wddm_sync_video_submit {
   uint32_t segment;
   uint32_t wait_count;
   uint32_t signal_count;
   uint32_t wait_handle;    /* 第一条等待对象的 monitored fence 句柄 */
   uint64_t wait_value;
   uint32_t signal_handle;  /* 第一条信号对象的 monitored fence 句柄 */
   uint64_t signal_value;
   uint32_t handed;         /* enum vk_wddm_sync_video_handed */
};

/* 用户态的提交活动（只增不减的计数，读数用）。
 *
 * 卡住时这两个数回答"应用还在不在提交"：视频队列每收到一次带命令缓冲的提交记一次
 * submitted，工作线程每执行一段记一次 run。两个数相等且都不再增加 = 应用不再提交，停
 * 在它自己那条等待上（那就是上面两行读数要说的）；submitted 大于 run = 有段排上了没执
 * 行，等段起点 P 的那条等待有自己的上限行。没有视频队列的进程一直是 0，不影响判断。
 *
 * video_last 是最近一次提交的快照（见上）：计数说"还提不提交"，快照说"最后那一笔带了
 * 什么、走到哪一步"。写它的是视频队列（提交线程写段号与值、工作线程推进 handed），写
 * 的几项都在队列自己的互斥量里成组写；读它的那一侧（vk_wddm_sync.c 的读数行）在另一
 * 个线程上，逐项按原子读取值：取到的几项可能来自相邻的两次提交，只会让行文旧一步，不
 * 会让读数说错方向。
 *
 * 放在本文件而不是视频队列里：读数行在 vk_wddm_sync.c，它看不见上层的队列。 */
struct vk_wddm_sync_activity {
   uint32_t video_submitted;
   uint32_t video_run;
   struct vk_wddm_sync_video_submit video_last;
};

extern struct vk_wddm_sync_activity vk_wddm_sync_activity;

/* "还在等"的两行读数（纯函数，主机单测覆盖）。写进 buf、不含换行、回写出的字节数（截
 * 断时回 0，调用方按一行没写处理）。
 *
 * 摘要行说等了多久、等几个对象、全部还是任一、是哪一个入口，以及视频队列到现在为止
 * 收了几次提交、跑了几段。每个对象一行说等的值、对象的句柄与"已排进信号包的最大值"
 * （pan_wddm_fence_submitted_max）：
 *
 *   · 已排进去的最大值不小于等的值 = 有人排过这个值（应用自己的提交或 CPU 信号），栅栏
 *     却没走到它：信号排上了而没被执行，读数要往内核一侧看；
 *   · 小于等的值（含 0 = 从来没有信号排到这个对象上）= 没有任何一次提交该发这个值：
 *     看应用有没有把那一份提交发出去（摘要行的两个视频队列计数），而不是等内核。
 *
 * 句柄印的是内核对象（fence->handle），不是传进来的结构副本地址：卡住时要拿它与内核
 * 日志里的栅栏对上，栈上的地址对不上任何东西。 */
uint32_t
vk_wddm_wait_summary_text(char *buf, size_t size, uint32_t count, bool wait_any,
                          enum vk_wddm_wait_source source, uint64_t waited_ns);

uint32_t
vk_wddm_wait_object_text(char *buf, size_t size, uint32_t index,
                         const struct pan_wddm_fence *fence, uint64_t value);

/* 视频队列最近一次提交（vk_wddm_sync_activity 的 video_last）的读数行，接在对象行之后
 * （同一条 CPU 等待的第三行）。写进 buf、不含换行，回写出的字节数；还没有提交过（段号
 * 为 0）或放不下时回 0，调用方按一行没写处理。
 *
 * 行文：`the video queue's last submission is segment %u: the application waits %u value(s)
 * (first: object 0x%x >= %llu) and signals %u value(s) (first: object 0x%x = %llu); <handed>`
 * <handed> 取 vk_wddm_video_handed_name 的说法：停在驱动里（包没到内核，NO）、包已排在主
 * 上下文上（YES）、工作线程跑过这一段（RAN）、某一步失败（FAILED）
 *
 * 与对象行一起看：等的句柄与信号句柄相同、等的值不大于信号的值、而 handed 是 NO 或
 * YES —— 那一笔的信号包排在这一笔自己的等待之后（同一个主上下文按序执行），谁也不会
 * 先走，这就是卡住的形态（应用把同一个对象在同一笔提交里既等又信号，Vulkan 要求这个
 * 信号由此前提交过的操作给出）。句柄对不上 = 那一笔提交与该对象无关，卡点在别处。 */
uint32_t
vk_wddm_wait_submit_text(char *buf, size_t size,
                         const struct vk_wddm_sync_video_submit *last);

/* handed 的名字（读数用）。越界回 "?"。 */
const char *
vk_wddm_video_handed_name(uint32_t handed);

/* 一个 vk_sync 的 monitored fence 快照（时间线信号量与 VkFence 两类都认）；不是本驱动
 * 的 WDDM 类型时回 NULL。读数用：视频队列只拿到应用给的 vk_sync，要把它的内核句柄与值
 * 写进"排上／送出"两行与 video_last。只读，不改任何状态，也不建任何东西。 */
const struct pan_wddm_fence *
vk_wddm_sync_fence_of(const struct vk_sync *sync);

#ifdef __cplusplus
}
#endif

#endif /* PANVK_VK_WDDM_SYNC_H */
