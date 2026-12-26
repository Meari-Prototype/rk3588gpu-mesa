/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_DEVICE_H
#define PANVK_DEVICE_H

#include <inttypes.h>
#include <stdint.h>

#include "vk_debug_utils.h"
#include "vk_device.h"
#include "vk_meta.h"

#include "panvk_blend.h"
#include "panvk_dispatch_split.h"
#include "panvk_instance.h"
#include "panvk_macros.h"
#include "panvk_mempool.h"
#include "panvk_physical_device.h"
#include "panvk_utrace_perfetto.h"
#include "panvk_va_budget.h"
#include "panvk_va_replay.h"

#include "kmod/pan_kmod.h"
#ifdef PAN_WDDM
#include "lib/kmod/pan_wddm_fence.h"
#endif
#include "util/log.h"
#include "util/perf/u_trace.h"

#include "util/simple_mtx.h"
#include "util/u_atomic.h"
#include "util/u_call_once.h"
#include "util/u_printf.h"
#include "util/vma.h"

/* On JM hardware, we need to allocate a buffer depending on vertex count.
 *
 * As a result, for indirect and indexed draw we allocate a large buffer with
 * alloc on fault set.
 *
 * The size of that buffer is calculated assuming a max of 2 millions vertices
 * and 18 attributes per vertex (16 user attributes, 2 specials)
 */

#define PANVK_JM_MAX_VERTICES_INDIRECT                (2000000)
#define PANVK_JM_MAX_PER_VTX_ATTRIBUTES_INDIRECT_SIZE (18 * 4)

/* rk3588gpu-win：几何着色器的设备级 heap，64 MiB。上游用 128 MiB，本板 GPU
 * 系统内存段的提交上限只有 256 MiB，取与 gallium 每批相同的 64 MiB。 */
#define PANVK_POLY_HEAP_SIZE (64 * 1024 * 1024)

struct panvk_precomp_cache;
struct panvk_device_draw_context;
struct panvk_passthrough_gs_key;
struct panvk_polygon_mode_gs_key;
struct panvk_polygon_mode_gs_layout;
struct panvk_shader;
struct hash_table;

/* rk3588gpu-win：长派发拆分（panvk_dispatch_split.h）只在 v10 的 PAN_WDDM 构建生效。
 * 其它构建里这些字段仍在、恒为关闭，录制路径因此逐条照旧 */
#ifdef PAN_WDDM
#define PANVK_DISPATCH_SPLIT_WDDM_BUILD 1
#else
#define PANVK_DISPATCH_SPLIT_WDDM_BUILD 0
#endif

#define PANVK_DISPATCH_SPLIT_SUPPORTED                                         \
   (PAN_ARCH == 10 && PANVK_DISPATCH_SPLIT_WDDM_BUILD)

/* 进程内写全文的日志行数上限：拆分行与每种"不拆"的原因各按此数，超过后只计数 */
#define PANVK_DISPATCH_SPLIT_LOG_LINES 16

/* rk3588gpu-win：速率表的两张表的项数。精确键是（着色器二进制散列，推送常量散列），
 * 同一二进制一张表存它见过的偏慢的一档。一张计算图里二进制不过几十个，推送常量
 * 组合多一些，1024 项够用；表满之后按轮换替换，不拒绝新键 */
#define PANVK_SPLIT_RATE_EXACT_CAPACITY 1024
#define PANVK_SPLIT_RATE_SHADER_CAPACITY 256

/* 线性探测最多看几项。项数远大于并发写者数，探测 8 项足够找到空位 */
#define PANVK_SPLIT_RATE_PROBES 8

struct panvk_split_rate_entry {
   uint64_t bin_hash;
   uint64_t pc_hash;
   /* 每次调用的皮秒数 */
   uint64_t ps_per_inv;
   /* 这一项已被占用。清零的项是空位，线性探测遇到它就停 */
   bool used;
};

/* 两个散列混成一个桶号：同一二进制换推送常量时落在不同的桶里 */
static inline uint32_t
panvk_split_rate_home(uint64_t bin_hash, uint64_t pc_hash, uint32_t capacity)
{
   return (uint32_t)((bin_hash ^ (pc_hash * 0x9e3779b97f4a7c15ull)) % capacity);
}

/* 找这个键的项；返回 NULL 表示表里没有 */
static inline struct panvk_split_rate_entry *
panvk_split_rate_find(struct panvk_split_rate_entry *entries, uint32_t capacity,
                      uint64_t bin_hash, uint64_t pc_hash)
{
   const uint32_t home = panvk_split_rate_home(bin_hash, pc_hash, capacity);

   for (uint32_t i = 0; i < PANVK_SPLIT_RATE_PROBES; i++) {
      struct panvk_split_rate_entry *e = &entries[(home + i) % capacity];

      if (!e->used)
         return NULL;

      if (e->bin_hash == bin_hash && e->pc_hash == pc_hash)
         return e;
   }

   return NULL;
}

/*
 * 取这个键的项，没有时占一项。新占的项 ps_per_inv 清零，调用方据此知道这是第一次
 * 学到这个键。
 *
 * 探测范围里没有空位时按轮换计数器替换一项：表满之后新的着色器仍能进表，代价是顶掉
 * 一项旧的速率，那一项下一次出现时按缺省速率估一次。
 */
static inline struct panvk_split_rate_entry *
panvk_split_rate_reserve(struct panvk_split_rate_entry *entries,
                         uint32_t capacity, uint32_t *victim,
                         uint64_t bin_hash, uint64_t pc_hash)
{
   const uint32_t home = panvk_split_rate_home(bin_hash, pc_hash, capacity);

   for (uint32_t i = 0; i < PANVK_SPLIT_RATE_PROBES; i++) {
      struct panvk_split_rate_entry *e = &entries[(home + i) % capacity];

      if (!e->used) {
         *e = (struct panvk_split_rate_entry){
            .bin_hash = bin_hash,
            .pc_hash = pc_hash,
            .ps_per_inv = 0,
            .used = true,
         };
         return e;
      }

      if (e->bin_hash == bin_hash && e->pc_hash == pc_hash)
         return e;
   }

   struct panvk_split_rate_entry *e = &entries[*victim % capacity];

   *victim += 1;
   *e = (struct panvk_split_rate_entry){
      .bin_hash = bin_hash,
      .pc_hash = pc_hash,
      .ps_per_inv = 0,
      .used = true,
   };
   return e;
}

/* 队列族的种类。族号与种类分开：报给应用的族号按"报出的种类依次编号"给，种类的
 * 次序固定为 GPU、VIDEO_DECODE、VIDEO_ENCODE、BIND，不报的种类不占族号（族表见
 * panvk_queue_family_table_build）。族号与这里的数值仅在报出的种类使编号发生位移时
 * 才不相等（例如解码不报而编码报时，族 1 是编码族，编码的种类编号却是 3）；两个
 * 视频族都报时，族号与这里的数值相同。按族号分支的位置一律先用
 * panvk_queue_family_kind 换成种类。GPU 恒是族 0，不随编号位移而变；D3D12 内部
 * 设备只建 GPU 族的队列，那一处按 PANVK_QUEUE_FAMILY_GPU 建，不受编号影响。
 *
 * 数值仍按各目标的排列给：Windows 上稀疏绑定不报，视频解码族紧接 GPU，
 * GPU = 0、VIDEO_DECODE = 1、BIND = 2；其它目标没有视频代码，GPU = 0、BIND = 1、
 * VIDEO_DECODE = 2。视频编码族接在视频解码族之后、各族最大值之上取 3（写在最后，
 * 后面的 COUNT 才能顺着它数）。入口层与视频层按种类取值判断的位置、以及解码工作流
 * 的单测，都按这些数值给族号，改动其中一项要一并改。 */
enum panvk_queue_family {
#ifdef _WIN32
   PANVK_QUEUE_FAMILY_GPU = 0,
   PANVK_QUEUE_FAMILY_VIDEO_DECODE = 1,
   PANVK_QUEUE_FAMILY_BIND = 2,
   PANVK_QUEUE_FAMILY_VIDEO_ENCODE = 3,
#else
   PANVK_QUEUE_FAMILY_GPU = 0,
   PANVK_QUEUE_FAMILY_BIND = 1,
   PANVK_QUEUE_FAMILY_VIDEO_DECODE = 2,
   PANVK_QUEUE_FAMILY_VIDEO_ENCODE = 3,
#endif
   PANVK_QUEUE_FAMILY_COUNT,
};

/* 一族报不报（属性表、族表与主机单测共用）：GPU 恒报；BIND 随 sparse_binding
 * （物理设备报出的 sparseBinding），为真时报出——Windows 上稀疏绑定打开时 BIND
 * 族与 GPU 族一同报出。视频解码族随已报出的格式（video_codecs 非 0）。视频编码
 * 族不在这里判，它随编码就绪位，见 panvk_queue_family_table_build。
 * family 取上面的枚举。 */
static inline bool
panvk_queue_family_reported(unsigned family, bool sparse_binding,
                            uint32_t video_codecs)
{
   switch (family) {
   case PANVK_QUEUE_FAMILY_GPU:
      return true;
   case PANVK_QUEUE_FAMILY_BIND:
      return sparse_binding;
   case PANVK_QUEUE_FAMILY_VIDEO_DECODE:
      return video_codecs != 0;
   default:
      return false;
   }
}

/* 按"报不报"算一张族表（定义在 panvk_physical_device.c）：种类按 GPU、
 * VIDEO_DECODE、VIDEO_ENCODE、BIND 的次序走一遍，报出的依次占族号，不报的不占。
 * video_codecs 是已报出的解码格式位（panvk_video_reported_codecs 的结果），
 * video_encode_ready 是编码就绪位是否有一位。返回报出的族数，也是应用的族号个数。 */
uint32_t
panvk_queue_family_table_build(struct panvk_queue_family_table *table,
                               bool sparse_binding, uint32_t video_codecs,
                               bool video_encode_ready);

/* 族号换算成种类（定义在 panvk_physical_device.c）：设备内按族号分支的位置先调它，
 * 之后只按种类判断。index 超出报出的族数时返回 PANVK_QUEUE_FAMILY_COUNT，并在同一
 * 原因第一次出现时写一行日志。没运行 panvk_physical_device_init 的物理设备（离线假
 * 设备）没有族表，此时族号即种类编号，按它返回。 */
enum panvk_queue_family
panvk_queue_family_kind(const struct panvk_physical_device *pdev,
                        uint32_t index);

/* 视频能力的计划与查询（定义在 panvk_video_physical.c）。物理设备的队列族属性与
 * 三个视频查询入口与主机单测共用这几个函数；就绪位由调用方给出，物理设备传解码与
 * 编码两组的并集（PANVK_VIDEO_CODECS_READY | PANVK_VIDEO_CODECS_ENC_READY），主机
 * 单测按各格式传入值。解码只用低六位，编码只用第六、七位，两组不重叠。 */

/* 已报出的编码格式位（PANVK_VIDEO_CODEC_BIT 的组合）：报告计划叠就绪位与
 * RK_VK_VIDEO 之后为真的那些行。0 表示这一个格式都不报，视频族、扩展、特性与
 * 查询结果状态都不报。 */
uint32_t
panvk_video_reported_codecs(const struct panvk_video_facts *facts,
                            uint32_t ready_mask);

/* 队列族报的编解码操作位：按已报出的格式取。解码的四个操作取低六位；编码的两个
 * 操作取就绪位的第六、七位（PANVK_VIDEO_CODEC_ENC_H264/H265），与解码六位不重叠。
 * 调用方按族种类传解码或编码的那一组。 */
VkVideoCodecOperationFlagsKHR
panvk_video_codec_operations(uint32_t reported_codecs);

/* 已报出的编码格式位（PANVK_VIDEO_CODEC_ENC_H264/_H265 的组合）：两个编码格式各按
 * panvk_video_enc_rules.h 的门槛（0xE08、VEPU580 节点、开关、就绪位、RK_VK_VIDEO）
 * 判一遍，成立的置位。0 表示一种编码格式都不报：不报编码扩展与编码队列族，编码
 * 查询一律拒绝，驱动行为与起点相同。ready_mask 取编码的两位就绪位；物理设备传
 * PANVK_VIDEO_CODECS_ENC_READY，主机单测按各格式传入值。 */
uint32_t
panvk_video_enc_reported_codecs(const struct panvk_video_facts *facts,
                                uint32_t ready_mask);

/* 一个编码 profile 的能力查询：先判本硬件收不收这个 profile，再核 pNext 上有没有
 * VkVideoEncodeCapabilitiesKHR 与格式自己的能力结构，最后判这个格式报不报；报时填
 * VkVideoCapabilitiesKHR 与 pNext 上的两个编码能力结构。不受理、缺结构与不报时返回
 * 视频 profile 的错误码，*reason 写原因短词。 */
VkResult
panvk_video_enc_capabilities(const struct panvk_video_facts *facts,
                             uint32_t ready_mask,
                             const VkVideoProfileInfoKHR *profile,
                             VkVideoCapabilitiesKHR *caps, const char **reason);

/* 一个编码 profile 的质量级别属性查询：质量级别只收 0；profile 不受理、缺格式的
 * 质量级别属性结构、级别不在范围内或格式不报时返回视频 profile 的错误码，*reason
 * 写原因短词。 */
VkResult
panvk_video_enc_quality_level_properties(
   const struct panvk_video_facts *facts, uint32_t ready_mask,
   const VkPhysicalDeviceVideoEncodeQualityLevelInfoKHR *info,
   VkVideoEncodeQualityLevelPropertiesKHR *props, const char **reason);

/* 一个 profile 的能力查询：先判本硬件与运行时对 profile 组合的约束，再按报告计划
 * 判这个格式报不报，报时填 VkVideoCapabilitiesKHR 与 pNext 上对应编码的结构。
 * 不报时返回 VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR，*reason 写原因短词。 */
VkResult
panvk_video_capabilities(const struct panvk_video_facts *facts,
                         uint32_t ready_mask,
                         const VkVideoProfileInfoKHR *profile,
                         VkVideoCapabilitiesKHR *caps, const char **reason);

/* 一组 profile 的视频图像格式列表的结果。 */
enum panvk_video_format_list_status {
   PANVK_VIDEO_FORMAT_LIST_OK = 0,       /* *format 有效 */
   PANVK_VIDEO_FORMAT_LIST_NO_PROFILE,   /* 没有 profile 列表或它为空：0 个格式 */
   PANVK_VIDEO_FORMAT_LIST_REFUSED,      /* 某个 profile 不受理：*result 是错误码 */
   PANVK_VIDEO_FORMAT_LIST_USAGE_REFUSED, /* imageUsage 不是本硬件收的视频用途 */
   PANVK_VIDEO_FORMAT_LIST_EMPTY,        /* 各 profile 的格式不一致：0 个格式 */
};

/* 一组 profile 与一个 imageUsage 换成一份视频图像格式。多个 profile 时格式必须
 * 相同（8 位与 10 位混用、编码与 10 位解码混用时取交集为空）。报出的格式还要在它的
 * 格式特性里带上所报用途对应的视频位（编码两位只挂在 NV12 上），撑不住时同样回
 * 0 个格式。编码 DPB 的用途只有 DPB 一种，且只列一个 profile。*reason 写原因短词。 */
enum panvk_video_format_list_status
panvk_video_formats_for_profiles(const struct panvk_video_facts *facts,
                                 uint32_t ready_mask,
                                 const VkVideoProfileInfoKHR *profiles,
                                 uint32_t profile_count,
                                 VkImageUsageFlags image_usage,
                                 VkFormat *format, VkResult *result,
                                 const char **reason);

/* 填一条 VkVideoFormatPropertiesKHR。format 不是本硬件收的视频格式时返回 0。 */
int
panvk_video_format_entry(VkFormat format, VkImageUsageFlags image_usage,
                         VkVideoFormatPropertiesKHR *props);

/* 一个格式按视频图像格式查询应带的视频特性位（解码输出、解码 DPB、编码输入、
 * 编码 DPB），由 vkGetPhysicalDeviceFormatProperties2 并入最优与线性 tiling 的
 * 特性。不是本硬件的视频格式或没有报出相应格式时返回 0。 */
VkFormatFeatureFlags2
panvk_video_format_features(const struct panvk_video_facts *facts,
                            uint32_t ready_mask, VkFormat format);

/* 图像格式查询里的视频用途：usage 含解码或编码位时要核 pNext 上的
 * VkVideoProfileListInfoKHR，以及列出的是否都是报出的 profile。不是视频用途时
 * 直接返回 VK_SUCCESS，查询的其余部分照旧。拒绝时写一行原因。 */
VkResult
panvk_video_check_image_format(const struct panvk_physical_device *physical_device,
                               uint32_t ready_mask,
                               VkImageUsageFlags image_usage,
                               VkImageCreateFlags image_flags,
                               const void *pNext, const char **reason);

struct panvk_device_queue_family {
   struct vk_queue **queues;
   int queue_count;
};

/* 基数排序的目标在第一次构建加速结构或查询大小时建（见
 * panvk_vX_acceleration_structure.c），这里只放指针，不包含它的定义。 */
struct radix_sort_vk;

struct panvk_device {
   struct vk_device vk;

   struct {
      simple_mtx_t lock;
      struct util_vma_heap heap;
      /* rk3588gpu-win：堆的区间与已用量峰值，分配失败的诊断行和设备销毁时的
       * 汇总行要用。已用量 = size - heap.free_size，不另记 */
      uint64_t start;
      uint64_t size;
      uint64_t peak;
      /* 第二本账：运行时在建设备时要求预留的范围（D3D12 按 GPU 地址回放用）。
       * 这些范围的地址只经 panvk_as_alloc_at 取，取址与释放按地址判定用哪本账，
       * 判定与堆操作在 panvk_va_replay.h。预留池建成空堆，预留时把范围从主堆挪
       * 进来；replay 表记录范围的起点与终点，只在建设备时写，之后只读。 */
      struct util_vma_heap pool;
      struct panvk_va_replay_table replay;

      /* rk3588gpu-win：独立数据地址堆（应用数据专用：Vulkan 的
       * vkAllocateMemory 与 D3D12 运行时交下的应用堆）。heap 与上面的首窗
       * 内部堆分开：初始为空，首次分配或装不下时向 kmod 按需申请一个新的
       * 4 GiB 整窗（pan_kmod_vm_add_va_window），灌进 data_heap 后重试；kmod
       * 处于退路 [1 GiB, 4 GiB) 单窗或申请失败时回退走上面的 as.heap 并记下
       * data.unsupported。D3D12 回放按地址开的数据窗
       * （panvk_as_add_data_window_at）也灌进这里，窗里的预留范围挪进 pool。
       * 内部对象（priv_bo、shader binary、WLS/TLS、descriptor pool 等）与
       * D3D12 驱动自建的堆始终只从 as.heap 分配，4 GiB 同窗约束红线因此不受
       * 影响；D3D12 内部逻辑设备经 Vulkan API（vkAllocateMemory）建的内部缓冲
       * （例如变换反馈的空槽缓冲）是普通应用内存，会落进数据窗，它们不是
       * 着色器或 WLS，不受同窗约束。窗口数组/容量/峰值统计在 data 里。 */
      struct util_vma_heap data_heap;
      struct panvk_data_heap data;
      /* 建逻辑设备时取一次 pan_kmod_dev_can_add_va_windows：它第一次调用时会
       * 向 VidMm 预留再放掉一个窗，不能在 as.lock 里调。D3D12 前端的地址统计
       * （panvk_as_stats）据此报单个数据窗的长度。 */
      bool data_can_grow;
   } as;

   /* rk3588gpu-win：显存分配失败按种类计数，每类只在第一次写原因行 */
   struct {
      uint32_t count[PANVK_ALLOC_FAIL_KIND_COUNT];
   } alloc_diag;

   /* rk3588gpu-win：长派发的拆分。enabled 在建设备时按编译期能力与六个开关定下，录制
    * 派发时只读它：不生效的情形（RK_VK_SPLIT=0、v10 以外、非 PAN_WDDM 构建）由
    * 此恒为 false，录制的命令流与提交逐条不变。
    *
    * 统计是原子计数：命令缓冲可以由多个线程同时录制。拆分行与每种"不拆"的原因
    * 由对应的计数决定是否已经写过全文。 */
   struct {
      bool enabled;

      /* enabled 且时间戳频率非 0：可以实测每次派的 GPU 时间。时间戳频率为 0 的
       * 设备上不写时间戳，速率只能按缺省值估 */
      bool timing;

      struct panvk_split_config cfg;

      /* 速率表。查询与更新都在 split.lock 里：命令缓冲可以由多个线程同时录制、
       * 同时回收 */
      simple_mtx_t lock;
      struct panvk_split_rate_entry exact[PANVK_SPLIT_RATE_EXACT_CAPACITY];
      struct panvk_split_rate_entry shader[PANVK_SPLIT_RATE_SHADER_CAPACITY];
      /* 表满时的轮换替换位置，按项号递增 */
      uint32_t exact_victim;
      uint32_t shader_victim;

      /* 按着色器二进制散列累计的派发次数、调用数与 GPU 时间：销毁设备时写前 10 名。
       * 只在读回实测值时更新（split.timing 为 false 时表恒为空），读取也在
       * split.lock 里 */
      struct panvk_split_shader_table shader_top;

      struct {
         /* 生效时录制的直接与间接派发次数 */
         uint32_t dispatches;
         /* 拆成多片或先切段的派发次数 */
         uint32_t split_dispatches;
         /* 累计录制的片数 */
         uint32_t pieces;
         /* 切段次数 */
         uint32_t cuts;
         /* 估计超过目标但拆不开（不够一轮并发）的次数 */
         uint32_t below_wave;
         /* 拆了但每片仍超过目标（受一轮并发下限或片数上限）的次数 */
         uint32_t capped;
         /* 间接派发的次数：不拆，按一整段计入累计 */
         uint32_t indirect;
         /* 没有实测值、估时不超过目标而单独成段并实测的派发次数。不计入
          * split_dispatches，它之前的切段计入 cuts */
         uint32_t unmeasured;
         /* 二级命令缓冲里的派发次数：不拆 */
         uint32_t secondary;
         /* 实测到耗时的派发次数与学到的速率条数 */
         uint32_t measured;
         uint32_t rates_learned;
         /* 分不到时间戳内存、因而没有实测的片与派发次数：派发仍然录制，速率学不到 */
         uint32_t measure_skipped;
         /* 按着色器的耗时表满、替换掉别的着色器的次数：为 0 时前 10 名完整 */
         uint32_t top_replaced;
         /* 已写过全文的拆分行数 */
         uint32_t split_lines;
      } stats;
   } split;

   struct {
      struct pan_kmod_vm *vm;
      struct pan_kmod_dev *dev;
      struct pan_kmod_allocator allocator;

      /* 这个逻辑设备自己按 LUID 另开的内核设备归它，拆除时销毁。物理设备的
       * kmod 设备由调用方预设时，逻辑设备沿用那一个，这里为 false：设备归
       * 物理设备，本逻辑设备不销毁它。 */
      bool dev_owned;
   } kmod;

   struct panvk_priv_bo *tiler_heap;
   struct panvk_priv_bo *indirect_varying_buffer;
   struct panvk_priv_bo *sample_positions;

   struct {
      struct panvk_priv_bo *handlers_bo;
      uint32_t handler_stride;
   } tiler_oom;

   struct vk_meta_device meta;

   /* 加速结构构建一侧的状态：基数排序的目标，第一次构建或查询大小时建，锁保护。
    * decode_cmd 是工具可视化的解码入口（panvk_vX_acceleration_structure.c，按架构
    * 编译），设备建成时填：D3D12 一侧的录制代码不按架构编译，经这个指针调它。 */
   struct {
      simple_mtx_t lock;
      struct radix_sort_vk *radix_sort;
      void (*decode_cmd)(VkCommandBuffer commandBuffer,
                         VkAccelerationStructureKHR acceleration_structure,
                         VkDeviceAddress dst_address, VkDeviceSize dst_remaining);
   } accel_struct;

   struct {
      struct panvk_pool rw;
      struct panvk_pool rw_nc;
      struct panvk_pool exec;
      /* rk3588gpu-win：设备三池的带栅栏判定 BO 缓存（见 panvk_mempool.c，
       * 每池高水位 16 块 / 64 MiB）。池在最后使用者释放后把块收回这里，
       * 借出前确认归还时刻的栅栏点已到。 */
      struct panvk_bo_pool rw_bo_pool;
      struct panvk_bo_pool rw_nc_bo_pool;
      struct panvk_bo_pool exec_bo_pool;
   } mempools;

   /* 最近一次 CPU 等待的结果。wait_failures 由 panvk_wddm_sync_glue.c 的两条等待
    * 回调在返回非成功（超时、设备丢失）时只增；device_check_status 只在它比
    * checked_wait_failures 新、或者已经有错误标记时才查内核状态，成功等待不再每帧
    * 读内核（见 csf/panvk_vX_gpu_queue.c 与 panvk_vX_device.c 的说明）。
    * 两个数只增不减：多线程同时记与查时最多多查一次，不会漏掉一次失败。 */
   struct {
      uint32_t wait_failures;
      uint32_t checked_wait_failures;
   } status_check;

   struct {
      util_once_flag blackhole_once;
      struct pan_kmod_bo *blackhole;
      /* 黑洞 BO 无法创建时应当返回的错误码。只建一次、不重试，所以存在这里，
       * 之后每次用到黑洞的调用都返回同一个原因 */
      VkResult blackhole_error;

#ifdef PAN_WDDM
      /* 排页表更新的专用内核上下文：一条队列、4 KiB 的命令环，不提交命令。
       * 页表更新回调必须给一个渲染上下文与它的监视栅栏，而绑定队列与建立稀疏
       * 对象时都没有 GPU 队列的上下文可用，所以第一次需要时建一个，之后复用。
       *
       * 设备由 vk_zalloc 清零，锁的零值与 SIMPLE_MTX_INITIALIZER 相同，不需要
       * 另做初始化。当前点只在这把锁里读写，这个上下文上的下一项工作按它的值
       * 排序。built 为真后不再重建，error 是建立结果（VK_SUCCESS 表示建成）。
       * update_error 是建成之后的页表更新失败结果：不为 VK_SUCCESS 时当前点已
       * 不可信（kmod 在 CPU 等待的模式下失败时不交回完成点），此后取这个上下文
       * 的调用直接返回它；组与栅栏仍由这个上下文持有，拆除时照拆。
       *
       * 一共两份，各有自己的组、栅栏、当前点与锁，两把锁从不同时持有：
       * - ctx：设备稀疏上下文，只给绑定队列用。上面排着应用等待信号量的 GPU
       *   等待，可能要等主机以后才信号的时间线点。
       * - create_ctx：建立稀疏驻留对象时的黑洞映射与其他不带同步点的页表更新
       *   用，上面只有页表更新，CPU 等它的完成点不会等到应用的信号量。若与
       *   ctx 共用，建对象会排在绑定队列的 GPU 等待之后，直到应用信号才返回。 */
      struct panvk_sparse_ctx {
         simple_mtx_t lock;
         bool built;
         VkResult error;
         VkResult update_error;
         uint32_t group;
         struct pan_wddm_fence fence;
         uint64_t point;
      } ctx;
      struct panvk_sparse_ctx create_ctx;
#endif
   } sparse_mem;

   /* For each subqueue, maximum size of the register dump region needed by
    * exception handlers or functions */
   uint32_t *dump_region_size;

   struct vk_device_dispatch_table cmd_dispatch;

   struct panvk_device_queue_family queue_families[PANVK_QUEUE_FAMILY_COUNT];

   /* Windows 上设备报出视频扩展时建出的设备级视频对象（panvk_video_device.c：
    * kmod 设备、事实、按需建的映射命令缓冲、日志与设备丢失回调）。没有视频能力的
    * 设备保持 NULL，普通程序的路径不变。 */
   struct panvk_video_device *video;

   struct panvk_precomp_cache *precomp_cache;

   struct {
      struct u_trace_context utctx;
#ifdef HAVE_PERFETTO
      struct panvk_utrace_perfetto utp;
#endif
      /* Timestamp + indirect data storage */
      struct util_vma_heap copy_buf_heap;
      struct panvk_priv_bo *copy_buf_heap_bo;
      simple_mtx_t copy_buf_heap_lock;
   } utrace;

   struct panvk_device_draw_context* draw_ctx;

   /* rk3588gpu-win：poly heap 不在设备上。每条 GPU 队列各持一块
    * （csf/panvk_queue.h 的 poly_heap，建队列时分配），D3D12 的多条命令队列并发
    * 画几何、细分或多边形模式时互不覆盖；设备级堆的清零与分块在多队列下会互相
    * 踩，已删，原因写进 rk3588gpu-win/docs/vulkan/gs-tess-so/geometry/design.md。命令缓冲在
    * 内核里用的堆描述符单元是命令缓冲内存里的一格，base 由命令流从子队列上下文
    * 补写。可写汇点见下面的 poly_sink。 */

   /* rk3588gpu-win：可写汇点。统计、流输出计数与 heap 溢出标志的地址都指
    * 这里；这一页清零，谁也不读。只读汇点用 PAN_SHADER_OOB_ADDRESS。 */
   struct panvk_priv_bo *poly_sink;

   /* rk3588gpu-win：内部直通几何着色器的设备级按键缓存。键是
    * struct panvk_passthrough_gs_key，值是 struct panvk_shader。录制时第一次
    * 遇到某个键才编，编的时候持锁；整个设备共用一个哈希表。 */
   struct {
      simple_mtx_t lock;
      struct hash_table *ht;
   } passthrough_gs;

   /* rk3588gpu-win：多边形模式几何着色器的设备级按键缓存，用法与
    * passthrough_gs 相同（键定长，见 panvk_polygon_mode_gs.h）。 */
   struct {
      simple_mtx_t lock;
      struct hash_table *ht;

      /* 选路诊断行已经写过的状态组合，每种组合一位（序号见
       * panvk_polygon_mode_diag_slot）；持 lock 读写。 */
      uint64_t diag_logged;
   } polygon_mode_gs;

   /* rk3588gpu-win：网格准备内核的设备级缓存（生成在 panvk_nir_mesh_setup.h）。内核只有
    * 一个、没有键：两种模式由控制块的 mode 字选，同一份二进制。第一次用到时生成并
    * 编译，之后复用；查找与编译都在 mesh_setup.lock 里。 */
   struct {
      simple_mtx_t lock;
      struct panvk_shader *setup;

      /* 编译失败的结果：第一个绘制遇到时写一行原因，之后直接用这个结果返回，不再
       * 重编、不再写日志。成功时是 VK_SUCCESS。 */
      VkResult result;
   } mesh_setup;

   struct {
      struct pandecode_context *decode_ctx;
   } debug;

   struct {
      struct u_printf_ctx ctx;
      struct panvk_priv_bo *bo;
   } printf;

   union {
      struct {
         struct {
            uint8_t count;
            uint8_t iter_count;
            uint16_t all_mask;
            uint16_t all_iters_mask;
         } sb;
      } csf;
   };

   int drm_fd;

   /* 多视图渲染里的视口变换按视图取视口参数，取值与约束见 panvk_viewport_array.h。 */
   bool per_view_viewport_index;

   /* 光线追踪着色器组的句柄分配器（panvk_vX_rt_pipeline.c）。设备由 vk_zalloc2 建，
    * 初始为 0；p_atomic_inc_return 取号，首个组号是 1，0 留给"零组"（表项全 0 的
    * 记录）。同一设备的各条管线共用一个计数器，组号因此不会重复。 */
   uint32_t rt_group_handle_alloc;

#ifdef PAN_WDDM
   /* rk3588gpu-win：私有 BO 的延迟释放表。引用计数归零时若引用它的已提交工作
    * 还没完成（各队列的提交点没到），条目挂在这里等点（语义与判据见
    * panvk_priv_bo_retire.h）。建 BO 与释放时顺手回收已到点的条目。 */
   struct panvk_retire retire;

   /* 提交点的提供者（rk3588gpu-win）：由上层（D3D12 前端）在设备建好后经
    * panvk_priv_bo_set_points_provider 注册，给延迟释放表与 BO 缓存判读"各 GPU
    * 队列已提交的最大点"与"是否已完成"。零值 = 没有提供者（Vulkan 原生队列没有
    * 每队列完成时间线），BO 照旧当场销毁、缓存照旧立即复用。
    * points(ctx, out, max)：把各队列的 (key, point) 填进 out（struct
    * panvk_retire_point 数组），回填的条数；key 是提供者自己的稳定键（D3D12 是
    * 设备级队列槽地址，不随后端队列销毁失效）。done(ctx, key, point)：该点是否
    * 已完成（key 不再有效时按已完成）。 */
   struct {
      void *ctx;
      unsigned (*points)(void *ctx, void *out, unsigned max);
      bool (*done)(void *ctx, const void *key, uint64_t point);
   } gpu_points;
#endif
};

VK_DEFINE_HANDLE_CASTS(panvk_device, vk.base, VkDevice, VK_OBJECT_TYPE_DEVICE)

static inline struct panvk_device *
to_panvk_device(struct vk_device *dev)
{
   return container_of(dev, struct panvk_device, vk);
}

/*
 * 查一次派发的速率。bin_hash 为 0（拆分不生效时编出的着色器）表示没有实测值。
 *
 * 精确键的值给 panvk_split_pick_rate 的第一项，同一二进制的值给第二项。两者都为 0
 * 时调用方取缺省速率。
 */
static inline void
panvk_dispatch_rate_lookup(struct panvk_device *dev, uint64_t bin_hash,
                           uint64_t pc_hash, uint64_t *exact_ps,
                           uint64_t *shader_max_ps)
{
   *exact_ps = 0;
   *shader_max_ps = 0;

   if (!bin_hash)
      return;

   simple_mtx_lock(&dev->split.lock);

   struct panvk_split_rate_entry *exact = panvk_split_rate_find(
      dev->split.exact, PANVK_SPLIT_RATE_EXACT_CAPACITY, bin_hash, pc_hash);

   if (exact)
      *exact_ps = exact->ps_per_inv;

   struct panvk_split_rate_entry *shader = panvk_split_rate_find(
      dev->split.shader, PANVK_SPLIT_RATE_SHADER_CAPACITY, bin_hash, 0);

   if (shader)
      *shader_max_ps = shader->ps_per_inv;

   simple_mtx_unlock(&dev->split.lock);
}

/*
 * 学到一次实测值，两张表都更新，返回精确键的新值，旧值经 old_ps 返回给日志。
 *
 * 同一二进制的那一项按同一个衰减最大值规则更新：比它慢的推送常量测过之后它保持在
 * 慢的一档，比它快的不会把这一项拉低多少。选速率时这一项乘 shader_factor 使用。
 */
static inline uint64_t
panvk_dispatch_rate_learn(struct panvk_device *dev, uint64_t bin_hash,
                          uint64_t pc_hash, uint64_t measured_ps,
                          uint64_t *old_ps)
{
   simple_mtx_lock(&dev->split.lock);

   struct panvk_split_rate_entry *exact = panvk_split_rate_reserve(
      dev->split.exact, PANVK_SPLIT_RATE_EXACT_CAPACITY,
      &dev->split.exact_victim, bin_hash, pc_hash);

   *old_ps = exact->ps_per_inv;
   exact->ps_per_inv = panvk_split_rate_update(exact->ps_per_inv, measured_ps);

   const uint64_t new_ps = exact->ps_per_inv;

   struct panvk_split_rate_entry *shader = panvk_split_rate_reserve(
      dev->split.shader, PANVK_SPLIT_RATE_SHADER_CAPACITY,
      &dev->split.shader_victim, bin_hash, 0);

   shader->ps_per_inv =
      panvk_split_rate_update(shader->ps_per_inv, measured_ps);

   simple_mtx_unlock(&dev->split.lock);

   return new_ps;
}

/* 内部池与驱动私有 BO 的可缓存映射：用户态能自己做缓存维护（DRM 一侧的
 * util_has_cache_ops() 为真）时保留调用方给的位；用户态没有缓存指令（Windows 与
 * ARM64 的 _WIN32 档，见 util/cache_ops.h）时一律剥掉 WB_MMAP 与 WB_MMAP_COHERENT，
 * 用写合并映射。判据就是 pan_kmod_can_sync_bo_map_from_userland 那一份。
 *
 * 只给驱动内部的池与私有 BO 用（panvk_mempool 的各子队列池、cs_pool、desc_pool、
 * 队列私有 BO 等）。可缓存映射在用户态没有维护指令时，每一次读回与每一次提交都要
 * 经内核的同步 Escape（WDDM 的 0xE12）把这一段交出去，内部池的数据既不需要跨帧
 * 读回、也不会被应用直接映射，剥掉之后这些调用整条消失；写合并映射的可见性由
 * 内核/分配属性负责，与现有的 rw_nc 池同一套（那里的回收点已经在用）。
 *
 * 应用显式请求 VK_MEMORY_PROPERTY_HOST_CACHED_BIT 的 VkDeviceMemory 不走这里
 * （panvk_device_memory.c 只调 panvk_device_adjust_bo_flags）：那是应用自己的
 * 缓存维护约定，保留可缓存映射。 */
static inline uint32_t
panvk_internal_bo_flags(bool can_sync_from_userland, uint32_t bo_flags)
{
   if (can_sync_from_userland)
      return bo_flags;

   return bo_flags &
          ~(PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT);
}

/* CPU 等待返回非成功（超时或设备丢失）时记一笔：device_check_status 只在记过失败、
 * 且还没有查过这一次之后才查内核。只增的计数，多线程同时调用安全。 */
static inline void
panvk_device_note_wait_failure(struct panvk_device *device)
{
   p_atomic_inc_return(&device->status_check.wait_failures);
}

static inline uint32_t
panvk_device_adjust_bo_flags(const struct panvk_device *device,
                             uint32_t bo_flags)
{
   struct panvk_physical_device *pdev =
      to_panvk_physical_device(device->vk.physical);

   /* Dumping of GPU buffers messes up with CPU caches by loading buffers
    * into cachelines which are sometimes assumed to be invalidated by the
    * rest of the code. We could explicitly invalidate after a dump, but
    * this is simpler to just disable cached-mappings when PANVK_DEBUG="dump".
    * Tracing has the same fundamental issue, but we'll take care of that
    * at the desc/CS pools level.
    */
   const bool allow_wb_mmap =
      (pdev->kmod.dev->props.supported_bo_flags & PAN_KMOD_BO_FLAG_WB_MMAP) &&
      !PANVK_DEBUG(DUMP) && !PANVK_DEBUG(NO_WB_MMAP);

   if (!allow_wb_mmap) {
      bo_flags &= ~PAN_KMOD_BO_FLAG_WB_MMAP;
      /* 可缓存且一致的那一位只在可缓存映射成立时才成立 */
      bo_flags &= ~PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT;
   }

   if (PANVK_DEBUG(DUMP) || PANVK_DEBUG(TRACE))
      bo_flags &= ~PAN_KMOD_BO_FLAG_NO_MMAP;

   if (!(device->kmod.dev->props.supported_bo_flags &
         PAN_KMOD_BO_FLAG_GPU_UNCACHED))
      bo_flags &= ~PAN_KMOD_BO_FLAG_GPU_UNCACHED;

   return bo_flags;
}

/* 内部池与驱动私有 BO 的最终标志：先按设备能力与实际映射属性收敛（上面那个
 * 函数），再按用户态有没有缓存维护剥掉可缓存映射（理由见 panvk_internal_bo_flags）。 */
static inline uint32_t
panvk_device_adjust_internal_bo_flags(const struct panvk_device *device,
                                      uint32_t bo_flags)
{
   return panvk_internal_bo_flags(
      pan_kmod_can_sync_bo_map_from_userland(device->kmod.dev),
      panvk_device_adjust_bo_flags(device, bo_flags));
}

static inline uint64_t
panvk_get_gpu_page_size(const struct panvk_device *device)
{
   return (uint64_t)1 << (ffsll(device->kmod.vm->pgsize_bitmap) - 1);
}

static inline uint64_t
panvk_as_alloc(struct panvk_device *device, uint64_t size, uint64_t alignment)
{
   simple_mtx_lock(&device->as.lock);
   uint64_t address = util_vma_heap_alloc(&device->as.heap, size, alignment);
   if (address) {
      uint64_t used = device->as.size - device->as.heap.free_size;
      if (used > device->as.peak)
         device->as.peak = used;
   }
   simple_mtx_unlock(&device->as.lock);
   return address;
}

/* 数据堆扩窗回调：向 kmod 为当前 VM 再预留一个 4 GiB 数据窗。返回约定见
 * panvk_va_window_grow_fn；kmod 的 UNSUPPORTED（退路单窗/非 WDDM/没有预留
 * 入口）映射成 PANVK_DATA_WINDOW_UNSUPPORTED，其余失败保持负值。 */
static inline int
panvk_as_grow_data_window(void *data, uint64_t *out_start, uint64_t *out_size)
{
   struct panvk_device *device = (struct panvk_device *)data;
   int ret = pan_kmod_vm_add_va_window(device->kmod.vm, out_start, out_size);

   if (ret == 0)
      return 0;
   return ret == PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED
             ? PANVK_DATA_WINDOW_UNSUPPORTED
             : (ret < 0 ? ret : -1);
}

/* rk3588gpu-win：应用数据的 VA 分配（独立数据堆 device->as.data_heap）。调用方
 * 是 Vulkan 的 vkAllocateMemory 与 D3D12 运行时交下的应用堆（panvk_d3d12_memory.c
 * 的 APP_DATA 一支）。首次分配或数据堆装不下时向 kmod 按需申请新的 4 GiB 整窗
 * 灌进来重试；退路区间或申请额外窗失败时回退走原 as.heap（同窗内部堆）。取址次序
 * 是纯函数 panvk_va_alloc_app（panvk_va_budget.h），这里在 as.lock 下调它，日志在
 * 锁外按状态变化写。*out_source（可为 NULL）交回地址来自哪本账：DATA、退回首窗时
 * FIRST、取不到时 NONE。
 * 内部对象（priv_bo、shader、WLS/TLS、descriptor pool 等）与 D3D12 驱动自建的堆不调
 * 本函数，仍只从 as.heap 分配，保持 4 GiB 同窗红线。 */
static inline uint64_t
panvk_as_alloc_data(struct panvk_device *device, uint64_t size,
                    uint64_t alignment, enum panvk_va_heap_source *out_source)
{
   uint32_t grown = 0;
   bool was_unsupported;
   bool now_unsupported;
   uint32_t data_windows;
   uint32_t failures_before, failures_now, grow_skip_now;
   uint64_t data_size, data_peak;
   enum panvk_va_heap_source source = PANVK_VA_SOURCE_NONE;

   simple_mtx_lock(&device->as.lock);
   was_unsupported = device->as.data.unsupported;
   failures_before = device->as.data.grow_failures;
   /* 数据堆优先；数据堆用尽/不可用时回退到同窗内部堆 as.heap（原行为） */
   uint64_t address = panvk_va_alloc_app(
      &device->as.heap, device->as.size, &device->as.peak,
      &device->as.data_heap, &device->as.data, size, alignment,
      panvk_as_grow_data_window, device, &grown, &source);
   now_unsupported = device->as.data.unsupported;
   failures_now = device->as.data.grow_failures;
   grow_skip_now = device->as.data.grow_skip;
   data_windows = device->as.data.windows;
   data_size = device->as.data.size;
   data_peak = device->as.data.peak;
   const uint64_t as_start = device->as.start;
   const uint64_t as_size = device->as.size;
   simple_mtx_unlock(&device->as.lock);

   if (grown) {
      mesa_logi("panvk: data VA heap: reserved %u new 4 GiB window(s) (now %u, "
                "total 0x%" PRIx64 " bytes, peak 0x%" PRIx64 ") for "
                "application memory (vkAllocateMemory and D3D12 application "
                "heaps); as.heap (same-window internal heap) stays "
                "[0x%" PRIx64 ", 0x%" PRIx64 ") unchanged",
                grown, data_windows, data_size, data_peak, as_start,
                as_start + as_size);
   }
   if (now_unsupported && !was_unsupported) {
      mesa_logi("panvk: data VA heap: kmod has no extra 4 GiB window for this "
                "VM (fallback single-window reservation or no reserve entry); "
                "application memory (vkAllocateMemory and D3D12 application "
                "heaps) falls back to as.heap [0x%" PRIx64 ", +0x%" PRIx64 ")",
                as_start, as_size);
   }
   if (failures_now > failures_before &&
       (failures_now == 1 || (failures_now & (failures_now - 1)) == 0)) {
      /* 非 UNSUPPORTED 的扩窗失败（窗口池耗尽/暂时失败）：已按退避跳过后续
       * grow_skip 次分配，这里只在第 1、2、4… 次失败写一行，不每次刷日志 */
      mesa_logw("panvk: data VA heap: growing a 4 GiB window failed (%u "
                "consecutive failure(s)); application memory (vkAllocateMemory "
                "and D3D12 application heaps) falls back to as.heap "
                "[0x%" PRIx64 ", +0x%" PRIx64 ") and kmod is not asked again "
                "for the next %u data allocation(s). The shared 64-window pool "
                "can be temporarily exhausted at runtime; while it is, "
                "memoryHeaps[0].size (which assumes up to %u extra data "
                "windows) may exceed the currently reachable VA",
                failures_now, as_start, as_size, grow_skip_now,
                (unsigned)PANVK_AS_DATA_WINDOW_MAX);
   }
   if (out_source)
      *out_source = source;
   return address;
}

/* 两个地址堆此刻的统计（D3D12 前端的 address_stats 与分配失败的诊断行用）：首窗
 * 的区间、已用量、峰值，数据堆的窗数、容量、已用量、峰值；最大空洞要遍历空洞
 * 链表，只在 with_largest_free 为真时算，否则写 0。在 as.lock 下取，一次取齐，
 * 两个堆的数是同一时刻的。 */
static inline void
panvk_as_stats(struct panvk_device *device, bool with_largest_free,
               struct panvk_va_stats *out)
{
   *out = (struct panvk_va_stats){0};
   simple_mtx_lock(&device->as.lock);
   panvk_va_stats_fill_first(out, device->as.start, device->as.size,
                             device->as.peak, &device->as.heap,
                             with_largest_free);
   panvk_va_stats_fill_data_opt(out, &device->as.data, &device->as.data_heap,
                                with_largest_free);
   simple_mtx_unlock(&device->as.lock);
}

/* 能不能再扩数据窗：建设备时 kmod 报过能扩（as.data_can_grow）、VM 不是 AUTO_VA、
 * 数据堆没有记下 unsupported（unsupported 在 as.lock 下读写）。 */
static inline bool
panvk_as_data_can_grow(struct panvk_device *device)
{
   bool unsupported;

   if (!device->as.data_can_grow ||
       (device->kmod.vm->flags & PAN_KMOD_VM_FLAG_AUTO_VA))
      return false;

   simple_mtx_lock(&device->as.lock);
   unsupported = device->as.data.unsupported;
   simple_mtx_unlock(&device->as.lock);
   return !unsupported;
}

/* D3D12 回放：按地址开一个数据窗，起点 window_start（4 GiB 对齐）。窗已在数据堆
 * 里时直接成功；否则调 kmod 按这个地址预留整窗，成功后灌进数据堆，计入
 * PANVK_AS_DATA_WINDOW_MAX。数据堆的窗数已满回 PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED，
 * 其余失败原样回 kmod 的 PAN_KMOD_VM_ADD_WINDOW_*（BUSY、EXHAUSTED、UNSUPPORTED、
 * FAILED）。在 as.lock 下执行（与 panvk_as_alloc_data 扩窗同一做法）。 */
static inline int
panvk_as_add_data_window_at(struct panvk_device *device, uint64_t window_start)
{
   uint64_t wz = 0;
   int ret;

   simple_mtx_lock(&device->as.lock);
   if (panvk_data_va_has_window(&device->as.data, window_start)) {
      ret = 0;
   } else if (device->as.data.windows >= PANVK_AS_DATA_WINDOW_MAX) {
      ret = PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED;
   } else {
      ret = pan_kmod_vm_add_va_window_at(device->kmod.vm, window_start, &wz);
      /* 窗数在上面判过、窗不在数据堆里，灌入不会失败 */
      if (ret == 0 &&
          !panvk_data_va_add_window(&device->as.data_heap, &device->as.data,
                                    window_start, wz))
         ret = PAN_KMOD_VM_ADD_WINDOW_FAILED;
   }
   simple_mtx_unlock(&device->as.lock);
   return ret;
}

/* 按给定地址取址：把 addr 起的 size 字节从它所属的那本账里取出，成功时返回 addr，
 * 失败时返回 0。整段落在一条预留范围里就从预留池取，整段不与任何预留范围相交就从
 * 主地址堆取，跨过预留范围的边界时失败——给定地址取不到就失败，不另找地址（与 ANV
 * 的 anv_vma_alloc 相同）。addr 为 0、size 为 0 或终点回绕时同样返回 0：那几种取值
 * util_vma_heap 是断言。
 *
 * 失败的原因由调用方按同一判定（panvk_va_replay_classify）写日志：表在建设备之后
 * 只读，取址之后重判一次结果稳定。 */
static inline uint64_t
panvk_as_alloc_at(struct panvk_device *device, uint64_t address, uint64_t size)
{
   bool allocated;

   simple_mtx_lock(&device->as.lock);
   allocated = panvk_va_replay_alloc_at(&device->as.heap, &device->as.pool,
                                        &device->as.replay, address, size);
   if (allocated) {
      uint64_t used = device->as.size - device->as.heap.free_size;
      if (used > device->as.peak)
         device->as.peak = used;
   }
   simple_mtx_unlock(&device->as.lock);
   return allocated ? address : 0;
}

/* rk3588gpu-win：显存分配失败时调用。按种类计数；某类第一次失败时写一行原因
 * 到标准错误（mesa_loge，Windows 上同时进调试器输出）。what 是池名或对象名 */
void panvk_report_alloc_failure(struct panvk_device *dev,
                                enum panvk_alloc_fail_kind kind,
                                const char *what, uint64_t size,
                                uint64_t align, int ret);

/* 建 BO，Vulkan 驱动里所有建 BO 的调用点都走这里。成功时与 pan_kmod_bo_alloc
 * 相同。失败时返回 NULL，并且：
 *   - 按 kmod 后端给出的原因计数，该原因在本设备上第一次出现时写一行原因
 *     （主机内存不足与内核拒绝的文字不同，见 panvk_format_bo_alloc_failure）；
 *   - *error 是按原因应当返回的错误码：主机分配失败是
 *     VK_ERROR_OUT_OF_HOST_MEMORY，其余是 VK_ERROR_OUT_OF_DEVICE_MEMORY。调用方
 *     把它交给 panvk_kmod_error / panvk_kmod_errorf，由它们先查内核设备是否
 *     已移除。
 * what 是池名或对象名，写进原因行。 */
struct pan_kmod_bo *panvk_kmod_bo_alloc(struct panvk_device *dev,
                                        struct pan_kmod_vm *exclusive_vm,
                                        uint64_t size, uint32_t flags,
                                        const char *what, VkResult *error);

/* rk3588gpu-win：设备销毁前调用。出过分配失败或 VA 峰值超过堆的一半时写一行
 * 汇总，其余情况不写，避免每个程序退出都多一行 */
void panvk_report_alloc_totals(struct panvk_device *dev);

/* 释放一段 GPU 地址，退回取址时的那本账：整段在一条预留范围里就回预留池，否则落在
 * 某个数据窗里就回数据堆，其余回首窗堆。分账按地址判定（纯函数
 * panvk_va_free_app），所以任何取址方都不必记"地址取自哪本账"。预留范围先判：
 * 按地址开的数据窗里的预留范围在预留池里，先判数据窗会把它们错还给数据堆。
 *
 * 表为空、没有数据窗时（Vulkan 驱动与不按地址回放的 D3D12 程序在退路单窗上）行为与
 * 加入预留池之前逐条相同。 */
static inline void
panvk_as_free(struct panvk_device *device, uint64_t address, uint64_t size)
{
   enum panvk_va_replay_class ledger;

   simple_mtx_lock(&device->as.lock);
   panvk_va_free_app(&device->as.heap, &device->as.pool, &device->as.replay,
                     &device->as.data_heap, &device->as.data, address, size,
                     &ledger);
   simple_mtx_unlock(&device->as.lock);

   /* 跨界的段不可能由本设备分出（取址与释放用同一判定）：释放方给的起点或大小与
    * 取址时不同。这一段照地址所在的堆退回（数据窗里的回数据堆，其余回首窗堆），
    * 写一行原因；同一进程只写第一次。 */
   if (ledger == PANVK_VA_REPLAY_CLASS_SPLIT)
      mesa_loge_once("panvk: freed GPU address 0x%016" PRIx64 " size 0x%016" PRIx64
                     " crosses the edge of a reserved range; the range went "
                     "back to the data heap or the first-window GPU address "
                     "heap that holds its address",
                     address, size);
}

/* 一次 kmod 调用（建 BO、导入、GPU 映射、CPU 映射）失败之后，取应当返回给应用的
 * 错误码。内核设备已被移除（整卡复位、停掉设备）时把逻辑设备标成丢失并返回
 * VK_ERROR_DEVICE_LOST；否则按 error 返回，行为与 panvk_error 相同。
 *
 * 原因：设备移除后这些调用全部失败且不会恢复。照原错误码返回时，应用收到的是
 * VK_ERROR_OUT_OF_DEVICE_MEMORY 一类的码，会按内存不足处理（重试、降低用量），
 * 得不到"设备已丢失、应当销毁重建"的结论。标成丢失之后，运行时在提交、等待与
 * 查询状态的入口也直接返回 VK_ERROR_DEVICE_LOST。
 *
 * 各调用点都用这两个宏，不各自判断。写成宏是为了让日志带调用点的文件与行号。
 * 设备已标成丢失时 vk_device_set_lost 不再写日志，只返回错误码。 */
#define panvk_kmod_error(__pdev, error)                                        \
   (pan_kmod_dev_query_removed((__pdev)->kmod.dev)                             \
       ? vk_device_set_lost(&(__pdev)->vk, "kernel device removed")            \
       : panvk_error(__pdev, error))

#define panvk_kmod_errorf(__pdev, error, ...)                                  \
   (pan_kmod_dev_query_removed((__pdev)->kmod.dev)                             \
       ? vk_device_set_lost(&(__pdev)->vk, __VA_ARGS__)                        \
       : panvk_errorf(__pdev, error, __VA_ARGS__))

#if PAN_ARCH
VkResult
panvk_per_arch(create_device)(struct panvk_physical_device *physical_device,
                              const VkDeviceCreateInfo *pCreateInfo,
                              const VkAllocationCallbacks *pAllocator,
                              VkDevice *pDevice);

void panvk_per_arch(destroy_device)(struct panvk_device *device,
                                    const VkAllocationCallbacks *pAllocator);

static inline VkResult
panvk_common_check_status(struct panvk_device *dev)
{
   return vk_check_printf_status(&dev->vk, &dev->printf.ctx);
}

VkResult panvk_per_arch(device_check_status)(struct vk_device *vk_dev);

#if PAN_ARCH >= 10
VkResult panvk_per_arch(init_tiler_oom)(struct panvk_device *device);
#endif

/* rk3588gpu-win：按 key 取内部直通几何着色器，第一次遇到时编译并放进设备级
 * 缓存。同一设备相同的键只编一次，查找与编译都在 passthrough_gs.lock 里。
 * 后台录制的两个线程可能同时遇到同一个键。失败时返回错误，调用方丢弃这次绘制。
 */
VkResult panvk_per_arch(get_passthrough_gs)(
   struct panvk_device *device, const struct panvk_passthrough_gs_key *key,
   struct panvk_shader **shader_out);

/* rk3588gpu-win：按 key 取多边形模式几何着色器，用法与 get_passthrough_gs
 * 相同（缓存是 polygon_mode_gs，键定长）。只有应用打开 fillModeNonSolid 的设备
 * 会调到这里。
 */
VkResult panvk_per_arch(get_polygon_mode_gs)(
   struct panvk_device *device, const struct panvk_polygon_mode_gs_key *key,
   struct panvk_shader **shader_out);

/* 多边形模式的换法读的图形 sysval 偏移（结构体的 offsetof，与绘制准备写的是同一
 * 处）。多边形模式几何着色器与应用几何着色器的多边形模式变体共用这一份。 */
void panvk_per_arch(polygon_mode_gs_layout)(
   struct panvk_polygon_mode_gs_layout *layout);

/* rk3588gpu-win：取网格的准备内核，第一次用到时生成并编译，之后复用（缓存是
 * mesh_setup，只有一个，不分键）。编译失败时写一行原因（设备指针与返回值）并返回
 * 错误，调用方据此丢弃这次绘制并写自己的原因。
 */
VkResult panvk_per_arch(get_mesh_setup_shader)(struct panvk_device *device,
                                               struct panvk_shader **shader_out);

/* rk3588gpu-win：内部几何着色器与网格准备内核的设备级缓存的建表与拆表，建设备与
 * 销毁设备时调用（拆表要在清显存池之前）；定义在 panvk_vX_internal_gs.c。 */
void panvk_per_arch(device_destroy_passthrough_gs)(struct panvk_device *dev);
VkResult panvk_per_arch(device_init_passthrough_gs)(struct panvk_device *dev);
void panvk_per_arch(device_destroy_polygon_mode_gs)(struct panvk_device *dev);
VkResult panvk_per_arch(device_init_polygon_mode_gs)(struct panvk_device *dev);
void panvk_per_arch(device_destroy_mesh_setup)(struct panvk_device *dev);
void panvk_per_arch(device_init_mesh_setup)(struct panvk_device *dev);
#endif

#endif
