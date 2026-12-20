/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

/*
 * panvk_video.h --
 *     Vulkan 视频解码在 PanVK 一侧的公共头：物理设备读到的视频事实、本模块的
 *    编码格式号与就绪位常量。
 *
 *    事实由 panvk_video_facts.cpp 在物理设备初始化时经已打开的 WDDM kmod 设备
 *    读一次（节点映射、四个专利开关、一次 0xE08 VIDEO_STATE、RK_VK_VIDEO），此后
 *    只读不改。判定全部在 panvk_video_rules.h 的纯函数里，本头只放数据形状。
 *
 *    编码格式号与公共层 VideoCaps.h 的前六行同值（vcore_c.h 的 VcoreCCodec），
 *    因此 profile 计划的 rows 数组可以直接按本枚举取。就绪位按编码格式各一位，
 *    六种解码格式与两种编码格式都已置位（见下面的 PANVK_VIDEO_CODECS_READY 与
 *    PANVK_VIDEO_CODECS_ENC_READY）。
 *
 *    设备级视频对象（struct panvk_video_device）与任意 VkDeviceMemory 的 32 位
 *    视频地址也在本头：对象的定义只在 Windows 档给出（视频代码只在这一档编），
 *    其余档只见到前向声明。
 */

#ifndef PANVK_VIDEO_H
#define PANVK_VIDEO_H

#include <stdbool.h>
#include <stdint.h>

#include "rockchip/vcore/vcore_c.h"

#include "vulkan/vulkan_core.h"

/* 设备级视频对象的定义（下面的 PANVK_VIDEO_DEVICE_IMPL 一段）要 kmod 视频头的
 * 命令缓冲与日志回调结构。那一段只给实现文件与主机单测看：头本身被其它架构的
 * 源文件包含，那些源文件没有契约头的包含路径。 */
#if defined(PANVK_VIDEO_DEVICE_IMPL) && defined(_WIN32)
#include "util/simple_mtx.h"

#include "kmod/pan_wddm_kmod_video_core.h"

/* 会话对象以 struct vk_video_session 为首成员（见下面的 struct panvk_video_session），
 * 定义要完整。运行时的头，C 与 C++ 都能包含。 */
#include "vk_video.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* 物理设备的 kmod 设备（pan_kmod.h）：事实读取只需它的指针。 */
struct pan_kmod_dev;

struct panvk_device;
struct panvk_device_memory;
struct panvk_video_device;
struct panvk_video_device_queue_ops;
struct panvk_video_queue;
struct panvk_video_task;
struct panvk_video_dec_host;
struct vk_sync_wait;
struct vk_sync_signal;

/* 适配器键的四个开关：两个解码与两个编码。次序与 panvk_video_rules.h 的
 * enum panvk_video_switch_idx 相同。 */
#define PANVK_VIDEO_SWITCH_COUNT 4

/* 本模块要报的解码 profile 行（与 VcoreCCodec 的前六项同值）：H.264、HEVC Main、
 * HEVC Main10、VP9 profile 0、VP9 profile 2、AV1 Main。数值直接取公共层的编码
 * 格式号，profile 计划的 rows 下标与之相同。 */
enum panvk_video_codec {
   PANVK_VIDEO_CODEC_H264 = VCORE_C_CODEC_H264,
   PANVK_VIDEO_CODEC_H265_MAIN = VCORE_C_CODEC_HEVC_MAIN,
   PANVK_VIDEO_CODEC_H265_MAIN10 = VCORE_C_CODEC_HEVC_MAIN10,
   PANVK_VIDEO_CODEC_VP9_PROFILE0 = VCORE_C_CODEC_VP9_PROFILE0,
   PANVK_VIDEO_CODEC_VP9_PROFILE2 = VCORE_C_CODEC_VP9_PROFILE2,
   PANVK_VIDEO_CODEC_AV1_MAIN = VCORE_C_CODEC_AV1_MAIN,
   PANVK_VIDEO_CODEC_COUNT = 6,
};

/* 一个编码格式的就绪位。 */
#define PANVK_VIDEO_CODEC_BIT(codec) (1u << (unsigned)(codec))
#define PANVK_VIDEO_CODECS_ALL 0x3fu

/* 全部解码格式的就绪位。六种都已置，每一位对应一种格式的换算与执行接点；
 * 是否上报仍按能力的门槛判（见 panvk_video_rules.h）。 */
#define PANVK_VIDEO_CODECS_READY                                                \
   (PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H264) |                             \
    PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H265_MAIN) |                        \
    PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_H265_MAIN10) |                      \
    PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_VP9_PROFILE0) |                     \
    PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_VP9_PROFILE2) |                     \
    PANVK_VIDEO_CODEC_BIT(PANVK_VIDEO_CODEC_AV1_MAIN))

/* 编码两种格式的就绪位：H.264 与 H.265 各一位，取上面六位之后的两位，与
 * PANVK_VIDEO_CODECS_READY 分开（那六位的取值与解码的行为都按原样不变）。 */
#define PANVK_VIDEO_CODEC_ENC_H264 (1u << 6)
#define PANVK_VIDEO_CODEC_ENC_H265 (1u << 7)

/* 当前置位的编码就绪位：两位都已置（H.264 与 H.265 的换算、参考核对与执行接点
 * 都已接上）。两位都置时驱动报两种格式的编码扩展与编码能力，编码队列族与
 * 队列扩展照报；两种格式各自报不报仍按能力的门槛（0xE08 读数、视频开关、VEPU580
 * 的节点与各标准的开关）判，门槛与就绪位是两道。两位都为 0 时扩展、编码队列族与编码
 * 能力才都不报，行为与起点相同。 */
#define PANVK_VIDEO_CODECS_ENC_READY                                            \
   (PANVK_VIDEO_CODEC_ENC_H264 |                                                \
    PANVK_VIDEO_CODEC_ENC_H265)

/* 一次适配器键开关的读数。kind 取 panvk_video_rules.h 的
 * enum panvk_video_switch_kind（与公共层 VideoCaps.h 的 SwitchKind 同值）；
 * value 是读到的 DWORD（kind 不是 ON / OFF_VALUE 时为 0）。缺省（没读到）
 * kind = MISSING、value = 0，按关。 */
struct panvk_video_switch_fact {
   uint32_t kind;
   uint32_t value;
};

/* 物理设备的一次视频事实读数。字段分四组，次序即读取的次序。 */
struct panvk_video_facts {
   /* 1. 节点映射：按节点序 1、2、3…… 查 KMTQAITYPE_NODEMETADATA 得到。
    * node_ordinal[单元号 - 1] 是该单元的节点序，0 = 没有该单元的节点；
    * nodes_read 为 0 表示没有发过查询（不是 KMT 传输），此时全 0。 */
   uint32_t node_ordinal[VCORE_C_UNIT_COUNT];
   uint32_t nodes_read;
   uint32_t nodes_queried;
   uint32_t nodes_stop_nt;

   /* 2. 四个专利开关的读数与原因（原因即 kind）。 */
   struct panvk_video_switch_fact sw[PANVK_VIDEO_SWITCH_COUNT];

   /* 3. 一次 0xE08 VIDEO_STATE 的读数。e08_ok 为真表示通道与信封都成功且内核
    * 回填不少于版本 1 的出参长度，此时后五项是读数，否则全 0；其余几个是读回
    * 时的原值。 */
   int      e08_ok;
   uint32_t e08_nt;
   uint32_t e08_status;
   uint32_t e08_backfill;
   uint32_t e08_size;
   uint32_t e08_version;
   uint32_t e08_nodes;
   uint32_t e08_video_enable;
   uint32_t e08_running;

   /* 4. RK_VK_VIDEO 的取值：env_on 为 0 时关闭全部视频能力（对照用）；不设与
    * 其它取值都不影响（env_on = 1）。env_known 为 0 表示取值不被认出，读取时
    * 写一行原因，判定仍按不影响处理。 */
   int  env_on;
   int  env_known;
   char env_text[16];

   /* 读到哪一步失败与原因（程序输出的字符串用英文）：fail_step 取 "transport"
    * （不是 KMT 传输）或 "e08"（0xE08 读不到），空串表示没有失败；fail_why 是
    * 那一步的原因行文。开关没读到不算失败：原因就是各开关的 kind。 */
   char fail_step[24];
   char fail_why[192];
};

/* 读一次视频事实。dev 是物理设备已打开的 kmod 设备；不是 KMT 传输（D3D12 的
 * 内部设备）时不读，事实为"没有视频"。out 不得为空。 */
void
panvk_video_facts_read(struct pan_kmod_dev *dev, struct panvk_video_facts *out);

/* 放掉事实（目前没有动态内存，只清零）。物理设备销毁时调用。 */
void
panvk_video_facts_fini(struct panvk_video_facts *out);

/* ------------------------------------------------------------------ */
/* 设备级视频对象                                                       */
/* ------------------------------------------------------------------ */

#if defined(PANVK_VIDEO_DEVICE_IMPL) && defined(_WIN32)

/* 视频对象调用的内核入口。默认指向 kmod 的视频一层；主机单测把这一项换成假入口，
 * 因此映射流程本身只编一份，单测不另写一条。 */
struct panvk_video_device_ops {
   int (*cmdbuf_create)(struct pan_kmod_dev *dev,
                        struct pan_wddm_kmod_video_cmdbuf *out);
   void (*cmdbuf_destroy)(struct pan_kmod_dev *dev,
                          struct pan_wddm_kmod_video_cmdbuf *cmdbuf);
   int (*map32)(struct pan_kmod_dev *dev,
                const struct pan_wddm_kmod_video_cmdbuf *cmdbuf,
                uint32_t alloc_handle, uint64_t size_in_bytes,
                uint64_t *out_va);
   void (*unmap)(struct pan_kmod_dev *dev, uint64_t gpu_va,
                 uint64_t size_in_bytes, uint32_t paging_queue);
};

/* 失败的原因。每类只在设备上第一次出现时写一行，此后只计数：一个程序反复要同一
 * 块内存时日志不被重复行占满。 */
enum panvk_video_device_reason {
   PANVK_VIDEO_DEVICE_REASON_CMDBUF = 0,
   PANVK_VIDEO_DEVICE_REASON_MAP32,
   PANVK_VIDEO_DEVICE_REASON_VA_ZERO,
   PANVK_VIDEO_DEVICE_REASON_OFFSET_RANGE,
   PANVK_VIDEO_DEVICE_REASON_COUNT,
};

/* 视频解码队列调用的内核入口。默认指向 kmod 的视频一层与 vk_wddm_sync；主机单测把
 * 这一项换成假入口，队列的提交与工作线程只编一份，单测不另写一条。
 *
 * 与上面的映射入口分开成一张表：这张表只用得到视频上下文、组栅栏与主上下文上的
 * 等待与信号，32 位映射的那两项不在其中。 */
struct panvk_video_device_queue_ops {
   /* 在指定节点上建一角色的视频上下文、命令缓冲与监视栅栏。失败回 -1（原因已由
    * kmod 一层写出，带节点序与单元号）。 */
   int (*ctx_create)(struct pan_kmod_dev *dev, uint32_t node_ordinal,
                     uint32_t unit, struct pan_wddm_kmod_video_core_ctx *ctx,
                     const struct pan_wddm_kmod_video_core_log *log);
   void (*ctx_destroy)(struct pan_wddm_kmod_video_core_ctx *ctx);

   /* 建与拆一条组栅栏（初值由调用方给）。建失败回 -1；拆是尽力清理，返回值按
    * kmod 原语的约定（NTSTATUS 原值）不用。 */
   int (*fence_create)(struct pan_kmod_dev *dev, uint64_t initial_value,
                       struct pan_wddm_fence *out);
   int32_t (*fence_destroy)(struct pan_kmod_dev *dev,
                            const struct pan_wddm_fence *fence);
   /* CPU 信号一条栅栏到 value；失败回非 0 */
   int (*fence_cpu_signal)(struct pan_kmod_dev *dev,
                           const struct pan_wddm_fence *fence, uint64_t value);
   /* CPU 等一条栅栏到 point，不设上限。0 到点（point 0 不等）；-ENODEV 设备丢失；
    * 其它非 0 等待失败。原因行由 kmod 一层写出（where 是调用点）。 */
   int (*fence_cpu_wait)(struct pan_kmod_dev *dev,
                         const struct pan_wddm_fence *fence, uint64_t point,
                         const struct pan_wddm_kmod_video_core_log *log,
                         const char *where);
   /* CPU 等一个分片：abs_timeout_ns 到期回 -ETIMEDOUT（不表示失败），0 到点，
    * -ENODEV 设备丢失。工作线程用它把无限的分成 100 毫秒一片。 */
   int (*fence_cpu_wait_slice)(struct pan_kmod_dev *dev,
                               const struct pan_wddm_fence *fence,
                               uint64_t point, uint64_t abs_timeout_ns);

   /* 在 hcontext 上把一条栅栏 GPU 信号到 value、GPU 等到 value。失败回非 0。 */
   int (*fence_gpu_signal)(struct pan_kmod_dev *dev, uint64_t hcontext,
                           const struct pan_wddm_fence *fence, uint64_t value);
   int (*fence_gpu_wait)(struct pan_kmod_dev *dev, uint64_t hcontext,
                         uint32_t count, const struct pan_wddm_fence *fences,
                         const uint64_t *values);

   /* 应用给出的等待与信号（vk_wddm_sync 的两项：二值包装在内部换算成当前点）。 */
   VkResult (*app_gpu_wait)(uint64_t hcontext, uint32_t count,
                            const struct vk_sync_wait *waits);
   VkResult (*app_gpu_signal)(uint64_t hcontext,
                              const struct vk_sync_signal *signal);

   /* 工作线程执行一段的任务（见 panvk_video_queue.h 的 panvk_video_worker_execute） */
   int (*task_execute)(struct panvk_video_queue *queue,
                       const struct panvk_video_task *task);
};

/* 设备级的视频对象：一台逻辑设备只有一个。没有报出视频扩展的设备不建（指针为
 * NULL），因此普通程序的路径不变。
 *
 * 命令缓冲只为 32 位映射要一条分页队列与它的同步对象，不用于提交；第一次映射时
 * 才建，失败不缓存。日志与设备丢失回调交给 kmod 的视频一层，视频上下文、提交与
 * 等待的入口也用它。 */
struct panvk_video_device {
   struct panvk_device *device;
   struct pan_kmod_dev *kmod;

   /* 物理设备读到的事实：建对象时拷一份，此后只读 */
   struct panvk_video_facts facts;

   struct {
      simple_mtx_t lock;
      struct pan_wddm_kmod_video_cmdbuf cmdbuf;
      bool created;
   } cmdbuf;

   /* kmod 视频一层的日志与设备丢失回调 */
   struct pan_wddm_kmod_video_core_log log;

   /* 内核入口，缺省是 kmod 的真实入口（主机单测换成假入口） */
   const struct panvk_video_device_ops *ops;

   /* 视频解码队列的内核入口：建立视频队列时取这一项，为 NULL 时取
    * panvk_video_queue.c 的缺省表。主机单测在建设备对象之后、建队列之前换上假入口。 */
   const struct panvk_video_device_queue_ops *queue_ops;

   /* 每类失败原因的计数，见 enum panvk_video_device_reason */
   uint32_t fail_counts[PANVK_VIDEO_DEVICE_REASON_COUNT];
};

/* ------------------------------------------------------------------ */
/* 视频解码会话                                                         */
/* ------------------------------------------------------------------ */

/* 一个会话里按 DXVA 表面号放的 10 位紧凑参考面个数：表面号是 7 位（公共层
 * VideoDecoderState.h 的 SURFACE_COUNT 与 VCODEC_H264_SURFACE_COUNT 都是 128）。 */
#define PANVK_VIDEO_SURFACE_COUNT 128u

/* 公共层的存放区与紧凑面表跟在本对象之后（见 panvk_video_session.c 的取址）。 */
struct panvk_video_gpu_block;

/* 一个 Vulkan 视频解码会话。首成员必须是 struct vk_video_session：运行时的会话
 * 状态、对象基类与句柄换算全部沿用（vk_video_session_init / _finish）。其余各项是
 * PanVK 自己的：
 *   · codec 是公共层的编码格式号（VCORE_C_CODEC_*），建块与执行按它分；
 *   · width、height、output_dxgi 是建块与执行用的编码尺寸与公共层的输出格式
 *     （NV12 或 P010）；
 *   · dec 是公共层对象（VideoCoreDecoder）的存放区，compact 是 10 位紧凑参考面表，
 *     两者都跟在对象之后，由 panvk_video_session.c 按对齐算出；
 *   · lock 只在工作线程执行一帧与拆会话之间互斥；
 *   · queue 是执行时绑定的视频解码队列（第一次执行时填：会话可以在没有
 *     视频队列的设备上建，执行不会发生）；
 *   · node_home / node_job 是公共层只当句柄用的角色值：node_home 恒为
 *     SHADOW_MAIN，node_job 在 AV1 时是 SHADOW_AUX、其余与 node_home 相同；
 *   · enc 是编码会话部分（panvk_video_enc.h 的结构），解码会话为 NULL。编码会话
 *     不建公共层对象，其编码状态与解码状态分别在 enc 与 dec 之后。
 *
 * 会话由应用线程建与拆；拆时应用保证没有在途使用。 */
struct panvk_video_session {
   struct vk_video_session vk;

   enum panvk_video_codec codec;
   uint32_t width;
   uint32_t height;
   uint32_t output_dxgi;

   struct panvk_device *device;
   struct panvk_video_device *video; /* 没报视频扩展的设备为 NULL */
   struct panvk_video_queue *queue;  /* 执行时绑定 */

   void *node_home;
   void *node_job;

   void *dec;                        /* 公共层对象的存放区（跟在对象之后） */
   struct panvk_video_gpu_block **compact; /* 紧凑面表（跟在对象之后） */

   void *enc; /* 编码会话部分的状态，解码会话为 NULL（见 panvk_video_enc.h） */

   simple_mtx_t lock;
   bool initialized;                 /* 第一次 RESET 之后为真 */
   bool bad;                         /* 重建失败，后续帧报 ERROR */
};

#endif /* _WIN32 */

#if defined(_WIN32)
/* 以下只供主机单测：换掉下一个建会话用的接点表（NULL 恢复生产的一份），以及
 * 一个最小的逻辑设备对象（没有视频对象、没有队列族实例与 kmod 设备），只为让
 * 会话的入口取到 device->vk.alloc 与 device->video。生产代码不调用。
 * 实现在 panvk_video_session.c（只在 Windows 档编）。 */
void
panvk_video_session_test_host(const struct panvk_video_dec_host *host);

VkDevice
panvk_video_session_test_device_create(void);

/* 置设备丢失位（不走上报：单测没有实例与物理设备的日志链）。 */
void
panvk_video_session_test_device_set_lost(VkDevice device);

void
panvk_video_session_test_device_destroy(VkDevice device);
#endif

/* 按已报出的格式建设备级视频对象（实现在 Windows 档）。ready_mask 取已做完的
 * 格式位（物理设备传
 * PANVK_VIDEO_CODECS_READY，主机单测按各格式传入值）：报出的格式一位也没有时不建，
 * 设备上保持 NULL。只在逻辑设备建好 kmod 设备与 VM 之后调用。 */
VkResult
panvk_video_device_create(struct panvk_device *device, uint32_t ready_mask);

/* 拆设备级视频对象：先拆命令缓冲（它在队列拆完之后、关 kmod 设备之前释放），再
 * 放对象。设备没有视频对象时什么都不做。 */
void
panvk_video_device_destroy(struct panvk_device *device);

/* 一块 VkDeviceMemory 的 32 位视频地址：第一次被要时把整个 BO 映射一次，此后
 * 直接返回。offset 是内存对象里的偏移（图像或缓冲在分配里的起点），返回值是
 * 映射起点加偏移。
 *
 * 成功返回非 0 的地址；失败返回 0，并在该设备上按原因写第一次的一行日志。失败
 * 不缓存：下一次调用重新映射。地址加偏移越过 4 GiB 时回 0，日志写出地址、偏移
 * 与和。映射按内存对象串行化（内存对象的锁），不持设备锁。
 *
 * 映射的前提由调用方保证：分配已驻留（PanVK 在第一次 GPU 映射时驻留），且视频
 * 单元此刻不访问这块分配。没有视频对象的设备上回 0（这类设备不会走到视频路径）。 */
uint64_t
panvk_video_memory_map32(struct panvk_device *device,
                         struct panvk_device_memory *mem, uint64_t offset);

/* 解掉这块内存的 32 位映射（没映射过时什么都不做，不调内核）。vkFreeMemory 在
 * 释放 BO 之前调用：映射是分配的一块独立地址，BO 放掉之后地址不再归它。解映射
 * 的前提与 map32 相同——视频单元已不再访问它（Vulkan 规定应用不得释放仍被提交
 * 使用的内存，且调用方已在 CPU 上等到最后一个作业）；设备已丢失时仍然解映射
 * （视频单元已停），"有等不到的在途作业"由 kmod 自己判定并保留地址。 */
void
panvk_video_memory_unmap32(struct panvk_device *device,
                           struct panvk_device_memory *mem);

#ifdef __cplusplus
}
#endif

#endif /* PANVK_VIDEO_H */
