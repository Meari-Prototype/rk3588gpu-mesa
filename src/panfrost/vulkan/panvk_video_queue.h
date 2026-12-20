/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video_queue.h --
 *     Vulkan 视频队列（解码与编码共用）：上下文组、三条组栅栏、一个工作线程与一次
 *     提交的五步。
 *
 *     一条视频队列由下面几件组成（与 D3D12 视频队列同一结构，少一条伴随队列：Vulkan
 *     视频队列上没有要在 GPU 上写内存的命令）：
 *
 *       · 主上下文：一个视频单元的节点（解码取 VDPU381，编码取 VEPU580）。只排应用
 *         的 GPU 等待、GPU 信号段起点 P、GPU 等段完成 X 与应用的 GPU 信号，不提交
 *         作业；
 *       · 影子上下文：解码在 VDPU381 一个（H.264、H.265、VP9）、VDPU981 一个（AV1，
 *         节点在时）；编码在 VEPU580 一个。作业只从工作线程提交到这里；
 *       · 三条监视栅栏 P、X、A：值都取段号 k（从 1 起）。P 由主上下文上的 GPU 信号；
 *         X 由工作线程在 CPU 上信号；A 排在主上下文上第 ⑤ 步之后，本段的每一条应用
 *         信号都排进之后才由 GPU 信号到 k，因此 A ≥ k 表示\"这一段对应用可见的部分
 *         都已经排上并执行\"（见下面工作线程一侧）；
 *       · 一个工作线程：CPU 等 P ≥ k（分片 100 毫秒，每片之后核设备是否丢失），
 *         执行这一段的任务，CPU 信号 X = k，然后等 A ≥ k（同一上限：主上下文走到
 *         本段的应用信号是应用拿回本段的唯一通路，它不来时再等下去没有任何一件事
 *         能改变它）；
 *       · 一条内部 GPU 队列（码流拷贝与内部着色器，见后续的工作线程一侧，不在本头）。
 *
 *     角色表按队列的种类选（见 enum panvk_video_queue_kind）：种类由建队列时应用给
 *     的族号换算，两个种类的上下文组共用本节列出的其余部分，五步提交、段号、工作
 *     线程与拆除次序都只编一份。
 *
 *     段号只由提交线程取（Vulkan 规定同一条队列的提交由应用串行化），因此下一次的
 *     值不需要原子操作；工作线程只读任务里的段号，按先进先出次序信号 X。
 *
 *     本头只在 Windows 档有意义（视频代码只在这一档编）。设备与队列的内核入口写在
 *     panvk_video.h 的实现段里，因此看队列结构要先打开 PANVK_VIDEO_DEVICE_IMPL。
 *     其它目标只见到下面四个入口的声明（panvk_vX_device.c 的三个 switch 用它们）。
 */

#ifndef PANVK_VIDEO_QUEUE_H
#define PANVK_VIDEO_QUEUE_H

#include <stdbool.h>
#include <stdint.h>

#include "vulkan/vulkan_core.h"

#include "vk_queue.h"

#include "panvk_video.h"

struct panvk_device;

/* 工作线程等段起点的分片（毫秒）。每片之后核一次设备是否丢失，拆除时也靠它不再
 * 无限等下去（拆队列在设备停掉时要等工作线程结束）。 */
#define PANVK_VIDEO_QUEUE_WAIT_SLICE_MS 100

/* 一次 CPU 等待视频栅栏的总上限（毫秒）。视频栅栏的值只有三处会写出：作业槽环等的
 * 作业值由内核在作业执行完之后写，段起点 P 由主上下文上的 GPU 在应用的等待满足之后
 * 写，段的应用信号 A 由主上下文上的 GPU 在本段的 ⑤ 之后写。值没来，只可能是作业
 * 根本没有执行（例如它前面在视频上下文上排的那份等待没有完成），或者信号没有排上：
 * 这时再等下去没有任何一件事能把它变来。等满上限，等待按超时回报（见
 * panvk_video_queue.c 的 panvk_video_queue_wait_fence），队列置丢失，应用在下一次
 * 等待或提交上拿到 VK_ERROR_DEVICE_LOST，日志里留下等待点、等的值与栅栏的当前值。
 *
 * 取 10 秒，与工作线程内部 GPU 队列的等待上限（panvk_video_gpu.h 的
 * PANVK_VIDEO_GPU_WAIT_TIMEOUT_NS）同一个数：一帧在视频节点上的执行是毫秒级的，
 * 10 秒还没到点与"这一帧永远不会完成"没有区别。没有这条上限时，开发板上的表现是
 * 应用停在 vkWaitForFences 上、内核日志里既没有故障行也没有超时恢复行，整条上板切片
 * 等到步骤超时被强杀，事后分不清停在哪一个等待上。
 *
 * 应用自己的 vkWaitForFences／vkWaitSemaphores 不在这条上限里（超时由应用给），但
 * 队列置丢失之后它们必须在有限时间内返回：那条路的分片与设备丢失检查在 vk_wddm_sync
 * 一侧（vk_wddm_wait_sliced），否则已经进内核等的应用线程不会因为这里置了丢失而醒来，
 * 这一条上限就等于没有。 */
#define PANVK_VIDEO_WAIT_LIMIT_MS 10000

/* 上下文组的角色。次序即建立次序：解码队列的 MAIN 与 SHADOW_MAIN 在 VDPU381 的
 * 节点上，SHADOW_AUX 在 VDPU981 的节点上（节点在时才建）；编码队列的 MAIN 与
 * SHADOW_ENC 都在 VEPU580 的节点上。哪些角色属于一条队列由种类的角色表给
 * （见 panvk_video_queue.c 的两张表），不在这条队列上的角色其槽位不建、向它提交
 * 回 -EINVAL。本枚举的取值是槽位下标，加角色只能往后加。 */
enum panvk_video_role {
   PANVK_VIDEO_ROLE_MAIN = 0,
   PANVK_VIDEO_ROLE_SHADOW_MAIN,
   PANVK_VIDEO_ROLE_SHADOW_AUX,
   PANVK_VIDEO_ROLE_SHADOW_ENC,
   PANVK_VIDEO_ROLE_COUNT,
};

/* 队列的种类：决定上下文组用哪张角色表、主上下文落在哪个单元的节点上。种类由建
 * 队列时应用给的族号换算（panvk_queue_family_kind），两个视频族以外不归本文件管
 * （panvk_queue_create 已按种类分派）。 */
enum panvk_video_queue_kind {
   PANVK_VIDEO_QUEUE_KIND_DECODE = 0,
   PANVK_VIDEO_QUEUE_KIND_ENCODE,
   PANVK_VIDEO_QUEUE_KIND_COUNT,
};

/* 建一条视频队列。上下文组、三条组栅栏与工作线程都在这里建出：任一角色无法创建
 * 时按相反次序拆掉已建的部分，写一行原因（步名与角色）并回
 * VK_ERROR_INITIALIZATION_FAILED。队列族只在这一档报（见 panvk_queue_family_reported）。
 * 设备没有视频对象时同样拒绝（这类设备不会走到这里）。
 *
 * 种类按 create_info->queueFamilyIndex 换算：解码族建解码队列，编码族建编码队列，
 * 换算结果不是这两个族时写一行并回 VK_ERROR_INITIALIZATION_FAILED。编码族只在
 * VEPU580 有节点且编码就绪位非 0 时报出，因此走到这里而 VEPU580 没有节点时（主机
 * 单测的假设备）主上下文无法创建，同样回 VK_ERROR_INITIALIZATION_FAILED 并写一行。 */
VkResult
panvk_video_queue_create(struct panvk_device *dev,
                         const VkDeviceQueueCreateInfo *create_info,
                         uint32_t queue_idx, struct vk_queue **out_queue);

/* 拆一条视频队列。次序：停止接收 → 唤醒 → 等工作线程结束（结束前把仍在排队的
 * 段的 X 按段号顺序信号）→ 各上下文 CPU 等自己已提交的最高值（设备丢失时跳过）→
 * 三条组栅栏（A、X、P）→ 上下文逆序 → vk_queue_finish。 */
void
panvk_video_queue_destroy(struct vk_queue *vk_queue);

/* vk_queue::driver_submit。取段号之后按五步排：① 主上下文 GPU 等应用的等待、
 * ② GPU 信号 P = k、③ GPU 等 X ≥ k、④ 任务入队、⑤ GPU 信号应用的信号。没有命令
 * 缓冲的提交只做 ①⑤，不取段号。取过段号之后任何一步失败仍入队这一段（任务标为
 * 不执行），由工作线程按序信号 X，然后 vk_queue_set_lost。 */
VkResult
panvk_video_queue_submit(struct vk_queue *vk_queue,
                         struct vk_queue_submit *submit);

/* 任一栅栏读到 TDR 饱和值（设备在上一次作业里丢失），或 kmod 设备已被移除，即把
 * 队列置丢失并回 VK_ERROR_DEVICE_LOST。 */
VkResult
panvk_video_queue_check_status(struct vk_queue *vk_queue);

#if defined(PANVK_VIDEO_DEVICE_IMPL) && defined(_WIN32)

#include "util/list.h"
#include "util/simple_mtx.h"

#include "c11/threads.h"

#include "kmod/pan_wddm_fence.h"
#include "kmod/pan_wddm_kmod_video_core.h"

/* 一段任务：这一段的命令缓冲指针数组的副本与段号。
 *
 * 命令缓冲在执行完之前由应用保持（Vulkan 把提交过的命令缓冲置为挂起态），因此这里
 * 只记指针、不拷命令内容，也不加引用计数。任务节点在排第一步之前分配，分配失败时
 * 队列上还没有排任何东西，也就没有段要信号 X。 */
struct panvk_video_task {
   struct list_head link;
   uint32_t segment;
   /* 不执行：取过段号之后某一步失败，或队列已丢失 */
   bool skip;
   uint32_t command_buffer_count;
   struct vk_command_buffer **command_buffers;
};

/* 一个角色的上下文：角色名、节点序、单元号与内核上下文（上下文、命令缓冲、监视
 * 栅栏）。created 为假表示这一角色不在计划里（VDPU981 没有节点），槽位留着，
 * 向它提交回 -EINVAL。 */
struct panvk_video_ctx_slot {
   enum panvk_video_role role;
   const char *name;
   uint32_t node_ordinal;
   uint32_t unit;
   bool created;
   struct pan_wddm_kmod_video_core_ctx ctx;
};

/* 每类拒绝与失败的原因。每类在队列上第一次出现时写全文，此后只计数：应用反复提交
 * 同一种不合格的内容时日志不被重复行占满。 */
enum panvk_video_queue_reason {
   PANVK_VIDEO_QUEUE_REASON_NO_DEVICE = 0,
   PANVK_VIDEO_QUEUE_REASON_FAMILY_KIND,
   PANVK_VIDEO_QUEUE_REASON_NO_MAIN_NODE,
   PANVK_VIDEO_QUEUE_REASON_CTX_CREATE,
   PANVK_VIDEO_QUEUE_REASON_FENCE_CREATE,
   PANVK_VIDEO_QUEUE_REASON_THREAD,
   PANVK_VIDEO_QUEUE_REASON_SPARSE_BIND,
   PANVK_VIDEO_QUEUE_REASON_APP_WAIT,
   PANVK_VIDEO_QUEUE_REASON_P_SIGNAL,
   PANVK_VIDEO_QUEUE_REASON_X_WAIT,
   PANVK_VIDEO_QUEUE_REASON_APP_SIGNAL,
   PANVK_VIDEO_QUEUE_REASON_ROLE_ABSENT,
   PANVK_VIDEO_QUEUE_REASON_NOT_WORKER,
   PANVK_VIDEO_QUEUE_REASON_TASK_FAILED,
   PANVK_VIDEO_QUEUE_REASON_P_WAIT,
   PANVK_VIDEO_QUEUE_REASON_X_SIGNAL,
   PANVK_VIDEO_QUEUE_REASON_FENCE_WAIT_TIMEOUT,
   PANVK_VIDEO_QUEUE_REASON_APP_FENCE_WAIT,
   PANVK_VIDEO_QUEUE_REASON_SELF_WAIT,
   PANVK_VIDEO_QUEUE_REASON_COUNT,
};

/* 一条视频队列。（结构只给实现文件与主机单测看，见文件头的说明。） */
struct panvk_video_queue {
   struct vk_queue vk;

   struct panvk_video_device *video;

   /* 这一条队列的种类（解码或编码）：决定上下文组用哪张角色表。建队列时由族号
    * 换算一次，此后只读。 */
   enum panvk_video_queue_kind kind;

   /* 内核入口：建队列时取设备上的 queue_ops，没有时取本文件的缺省表（kmod 视频一
    * 层与 vk_wddm_sync）。主机单测在建队列之前替换设备上的这一项。 */
   const struct panvk_video_device_queue_ops *ops;

   struct {
      /* 按种类选出的角色占的槽位；不在这条队列上的角色其槽位全 0（见 created） */
      struct panvk_video_ctx_slot slot[PANVK_VIDEO_ROLE_COUNT];
      /* 计划里的角色数（没有节点的角色不占，见 created） */
      uint32_t count;
      uint32_t created;
   } ctxs;

   /* 三条组栅栏，初值都是 0。P 由主上下文上的 GPU 信号，X 由工作线程在 CPU 上信号，
    * A 由主上下文上的 GPU 在本段的 ⑤ 之后信号（值都取段号）。 */
   struct {
      struct pan_wddm_fence p;
      struct pan_wddm_fence x;
      struct pan_wddm_fence app;
      bool created;
   } fences;

   struct {
      mtx_t mutex;
      /* 提交线程 → 工作线程 */
      cnd_t push;
      /* 段号递增的先进先出：任务按取段号的次序入队、按次序出队，X 因此按序 */
      struct list_head tasks;
      /* 0 = 拆除中，不再接收。原子读写：提交线程与工作线程都看它 */
      uint32_t accepting;
      bool thread_created;
      thrd_t thread;
      /* 当前排队的任务数（拆除行与诊断用，在互斥量里读写） */
      uint32_t queued;
   } worker;

   /* 下一个要用的段号（从 1 起）。只有提交线程取它 */
   uint32_t next_segment;
   /* 工作线程已处理的任务数与已信号到的最大段号（只由工作线程读写） */
   uint32_t tasks_run;
   uint32_t x_signalled;

   struct {
      /* 每类原因的计数，见 enum panvk_video_queue_reason */
      uint32_t count[PANVK_VIDEO_QUEUE_REASON_COUNT];
      /* 写表提交失败一行的限频位：每个角色一位，同一角色只写第一次 */
      uint32_t submit_log_mask;
   } diag;
};

/* 角色的名字（日志用）。越界时回 "?"。 */
const char *
panvk_video_role_name(enum panvk_video_role role);

/* CPU 等一条视频栅栏到 point，最多等 PANVK_VIDEO_WAIT_LIMIT_MS（分片
 * PANVK_VIDEO_QUEUE_WAIT_SLICE_MS，每片之后核一次设备是否丢失）。视频解码与编码
 * 路径上的全部 CPU 等待都走这里：会话一侧等作业槽环里的一帧（公共层的选槽、视频 → 3D
 * 的收尾与两个节点之间的接力），工作线程一侧等段起点 P。
 *
 * where 是等待点的名字（进日志）。回 0 到点（point 为 0 时不等）；-ENODEV 设备丢失；
 * -ETIMEDOUT 等满上限仍未到点（原因已写、队列已置丢失）；其它非 0 是分片入口的返回
 * （原因已写）。等满上限时栅栏的值不会再来，调用方按失败处理，不要再等第二次。 */
int
panvk_video_queue_wait_fence(struct panvk_video_queue *queue,
                             const struct pan_wddm_fence *fence, uint64_t point,
                             const char *where);

/* 工作线程在一段里往影子上下文写表提交一帧，表的字节数由调用方给。只许在工作线程
 * 上、这一段的任务里调：别的线程调用回 -EINVAL 并写一行。角色不是影子角色、或这一
 * 角色不在本队列的计划里（解码队列的 SHADOW_AUX 在没有 VDPU981 的设备上、解码角色
 * 在编码队列上）同样回 -EINVAL 并写一行。
 *
 * table 按 const void * 收：解码的私有数据是 3088 字节（RKG_VID_SUB_PRIV_SIZE），
 * 编码一帧是 16408 字节（RKG_VID_SUB_ENC_PRIV，写表 16400 字节加用户序号），
 * table_bytes 原样交给 kmod 一层的同一个字段。解码一侧的入口
 * panvk_video_worker_submit 以解码单元的私有数据长度调本函数，语义与引入本函数之前
 * 相同。
 *
 * 提交之前把进程 VM 的分页点交给 kmod（pan_wddm_kmod_video_note_paging），再
 * pan_wddm_kmod_video_core_submit：此后本设备的每一次视频提交在分页完成之前先在
 * 视频上下文上 GPU 等它。成功回 0，本帧的栅栏值写 *out_fence；提交失败回 -1（原因已
 * 由 kmod 一层写出）；设备丢失回 -ENODEV 并把队列置丢失。 */
int
panvk_video_worker_submit_bytes(struct panvk_video_queue *queue,
                                enum panvk_video_role role,
                                const void *table, uint32_t table_bytes,
                                uint32_t frame, uint32_t slot, const char *tag,
                                uint64_t *out_fence);

/* 解码一侧的写表提交：角色的私有数据长度按单元号取（VDPU381 与 VDPU981 都是
 * 3088 字节），其余与 panvk_video_worker_submit_bytes 相同。 */
int
panvk_video_worker_submit(struct panvk_video_queue *queue,
                          enum panvk_video_role role,
                          const RKG_VID_SUB_PRIV *table, uint32_t frame,
                          uint32_t slot, const char *tag, uint64_t *out_fence);

/* 工作线程执行一段的任务。工作线程按任务的命令缓冲逐个执行，并按任务种类分派
 * 解码、编码、查询与事件。工作线程的 Mali 一侧（码流拷贝、内部着色器）同样接在
 * 这里。返回 0 表示这一段成功，非 0 表示失败（失败仍信号 X，后面的段继续执行）。 */
int
panvk_video_worker_execute(struct panvk_video_queue *queue,
                           const struct panvk_video_task *task);

/* 只供主机单测：把写表提交的内核入口换成假入口（NULL 恢复 kmod 的一层）。假入口
 * 取代 pan_wddm_kmod_video_core_submit 连它的分页点一并（主机单测没有进程 VM），
 * 收到队列、角色、表指针、字节数、帧号、槽号与格式标记，回 kmod 三层的同一组结局，
 * 成功时把本帧的栅栏值写 *out_fence（调用方随后按 kmod 的做法记进上下文的已提交
 * 最高值）。生产代码不调用。 */
typedef enum pan_wddm_kmod_video_core_outcome (*panvk_video_queue_test_submit_fn)(
   struct panvk_video_queue *queue, enum panvk_video_role role,
   const void *table, uint32_t table_bytes, uint32_t frame, uint32_t slot,
   const char *tag, uint64_t *out_fence);

void
panvk_video_queue_test_submit_hook(panvk_video_queue_test_submit_fn fn);

/* 只供主机单测：把一次等待的上限换成 limit_ms（0 恢复 PANVK_VIDEO_WAIT_LIMIT_MS）。
 * 真实的上限是 10 秒，单测用它把"值一直不来"的用例压到几十毫秒。生产代码不调用。 */
void
panvk_video_queue_test_wait_limit(uint32_t limit_ms);

#endif /* PANVK_VIDEO_DEVICE_IMPL && _WIN32 */

#endif /* PANVK_VIDEO_QUEUE_H */
