/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * rk3588gpu-win：panvk 原生 WDDM 后端（pan_kmod_ops 的 Windows 实现）对外接口。
 *
 * 设计要点：pan_kmod_ops 逐函数映射到 D3DKMT 调用；VidMm 选 VA；后端选择走
 * pan_kmod.c 的 PAN_WDDM 分支；F_EXCLUSIVE 恒不置。指定 BaseAddress、双映射、
 * QueueCount>1 与 WBS 已在开发板确认。
 *
 * 设备一致性：is_io_coherent 照上游 panthor 后端按内核报的 selected_coherency 取，
 * 见 pan_wddm_kmod_io_coherent。
 *
 * 接口刻意不引入 windows.h/d3dkmthk.h：LUID 一律打包成 uint64（内存序 == LUID
 * 8 字节原样：低 32 位 = LowPart、高 32 位 = HighPart），D3DKMT 的全部细节
 * 留在 pan_wddm_kmod.c。这样 panvk/ 侧只依赖本头，不需要把主仓库 driver/ 的
 * 共享契约头加进 vulkan 的 include 路径。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#include "lib/kmod/pan_kmod.h"
/* rk3588gpu-win：VM 时间线快照的返回类型（不引 Windows 头，约定同本文件） */
#include "pan_wddm_fence.h"
/* 提交时的标记数据（前端、PanVK 与 kmod 共用的纯 C 头） */
#include "pan_wddm_markers.h"
/* rk3588gpu-win：D3D 用户态驱动前端直接调用的几个入口（找显示适配器、呈现时长、
 * 修剪驻留、共享私有数据核对、硬件队列呈现）在窄头；定义方经本头取到同一份原型 */
#include "pan_wddm_kmod_frontend.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const struct pan_kmod_ops pan_wddm_kmod_ops;

/*
 * GPU_INFO.selected_coherency 的"不一致"取值，与内核驱动 rk3588gpu_uapi.h 的
 * RKGPU_PANTHOR_GPU_COHERENCY_NONE、Linux panthor 的 DRM_PANTHOR_GPU_COHERENCY_NONE
 * 相同（pan_wddm_kmod.c 用编译期断言核对）。本头不含 driver/ 的契约头，所以在这里
 * 另写一份。
 */
#define PAN_WDDM_GPU_COHERENCY_NONE 31u

/*
 * 设备是否 IO 一致，照上游 panthor kmod：内核选的一致性协议不是 NONE 即为一致。
 * RK3588 的设备树 gpu 节点没有 dma-coherent，panthor 与本项目的内核驱动都选
 * NONE，所以本平台取假。上游只在驱动版本 1.7才置这一位；本后端经 GPU_INFO
 * 已经收到同布局的 selected_coherency，不按版本判。
 */
static inline bool
pan_wddm_kmod_io_coherent(uint32_t selected_coherency)
{
   return selected_coherency != PAN_WDDM_GPU_COHERENCY_NONE;
}

/*
 * 内核驱动的 RKGPU_CAP_BO_WB_MMAP 能力位（rk3588gpu_uapi.h，1ull << 4）的镜像。
 * 本头不含 driver/ 的契约头，所以在另写一份，pan_wddm_kmod.c 用编译期断言核对。
 *
 * 这一位置起来表示：光圈段上的分配可以按私有标志 RKG_ALLOC_PRIV_F_CPU_CACHED
 * 建，内核按 DXGK_ALLOCATIONINFO.FlagsWddm2.Cached 报，于是 D3DKMTLock2 给出的
 * CPU 映射是可缓存内存而不是写合并。一致性不靠 VidMm：WDK 只写缓存分配在非一致
 * 段上由视频内存管理器在"适当的时候"清处理器缓存，而常驻的光圈段映射没有那个时机
 * （开发板上视频解码首帧就读到旧内容），所以由内核对可缓存分配按地址做，入口是下面
 * 那一位的 Escape 0xE12。两位必须同时看到才报可缓存映射，理由见
 * pan_wddm_kmod_supported_bo_flags。
 */
#define PAN_WDDM_KMD_CAP_BO_WB_MMAP (1ull << 4)

/*
 * 内核驱动的 RKGPU_CAP_BO_CPU_SYNC 能力位（rk3588gpu_uapi.h，1ull << 8）的镜像：
 * 内核接了 WDDM 段的 Escape 0xE12（按地址的缓存维护），用户可以把自己映射里的一段
 * 地址交给内核做 clean / clean + invalidate。
 */
#define PAN_WDDM_KMD_CAP_BO_CPU_SYNC (1ull << 8)

/*
 * 本后端支持的 BO 标志。EXECUTABLE/NO_MMAP/GPU_UNCACHED 三项与上游 panthor kmod
 * 在驱动版本 1.7 之前的取值相同。
 *
 * WB_MMAP 与 WB_MMAP_COHERENT 两位要内核的两位能力同时报出才置：WB_MMAP 表示"这
 * 块 BO 的 CPU 映射是可缓存内存"（内核按 Cached 建分配），BO_CPU_SYNC 表示"用户态
 * 有地方请内核按地址清缓存"（Escape 0xE12）。只有前一位的包在开发板上把整条
 * Vulkan 线弄坏过：可缓存映射有了，维护却没人做，视频解码首帧就读到旧内容
 * 。没有这两位时 CPU 映射仍是写合并，用户态也就不开带
 * HOST_CACHED 的内存类型——那种类型要求真的 CPU 缓存维护。
 */
static inline uint32_t
pan_wddm_kmod_supported_bo_flags(uint64_t kmd_caps)
{
   uint32_t flags = PAN_KMOD_BO_FLAG_EXECUTABLE | PAN_KMOD_BO_FLAG_NO_MMAP |
                    PAN_KMOD_BO_FLAG_GPU_UNCACHED;
   const uint64_t cached_caps = PAN_WDDM_KMD_CAP_BO_WB_MMAP |
                                PAN_WDDM_KMD_CAP_BO_CPU_SYNC;

   if ((kmd_caps & cached_caps) == cached_caps) {
      flags |= PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT;
   }

   return flags;
}

/*
 * CPU 与 GPU 一致性的判别实验开关：环境变量 PAN_WDDM_COHERENCY_DIAG，取值是逗号
 * 分隔的标志名（分隔符与 util/u_debug.c 的 parse_debug_string 相同：逗号、空格、
 * 换行）。各个标志各自独立，每次只开一个，才能把复现率的变化归到一种机制上：
 *   desc_uncached  PanVK 命令缓冲的描述符池改用 PAN_KMOD_BO_FLAG_GPU_UNCACHED，
 *                  区分"GPU L2 里的旧脏行写回覆盖了 CPU 的写入"；
 *   submit_dsb     每次 D3DKMTSubmitCommand 与 D3DKMTSubmitCommandToHwQueue 之前
 *                  执行 DSB SY，区分"写合并写入在提交时尚未到达内存"；
 *   zeroed         建分配后读 D3DKMT_CREATEALLOCATIONFLAGS.Zeroed 并计数，区分
 *                  "系统给的新页没有清零"；
 *   pool_poison    PanVK 归所有者管理的内存池（命令缓冲的各个池）每取得一个后备块，
 *                  在交给调用者之前把整块填成哨兵值（panvk_pool_poison.h），区分
 *                  "GPU 读了池里没有初始化的内存"：哨兵是从不映射的地址，被当作
 *                  指针时页错误的地址本身就指明池与块内偏移；
 *   heap_chunks8   分块堆的初始块数由 PANVK_CSF_TILER_INITIAL_CHUNKS 改为 8，使
 *                  普通负载运行期间不发生堆增长，区分"故障以堆增长为前提"。
 *   heap_chunks3、heap_chunks4、heap_chunks5
 *                  同上，初始块数取 3、4 或 5：块数与缺省配置增长一次之后相同（3）
 *                  或多一块、两块（4、5），但没有增长这件事，用来区分"增长事件本身"
 *                  与"块数恰好够用、最后一块接近用完"。几项同开时取最大的块数。
 *   tiling_wait_all
 *                  只写日志，不改变行为：v10 结束分块（panvk_vX_cmd_draw.c 的
 *                  flush_tiling）延迟的 vt_end 与同步对象自增缺省就等全部迭代
 *                  记分板槽，防止后续快渲染通道在下一槽抢先推进 VT 同步对象序号
 *                  或换槽漏等旧分块作业。名字与解析保留，便于对照旧包日志。
 *   frag_end_wait_all
 *                  只写日志，不改变行为：发片元作业时（panvk_vX_cmd_draw.c 的
 *                  issue_fragment_jobs）结束片元作业、释放描述符环与遮挡查询这几处
 *                  延迟操作，缺省就等全部迭代记分板槽。上一遍的片元作业还在读多边形
 *                  列表时，它用的块会被下一遍的分块器重写。这个名字留着，是为了让旧
 *                  驱动包的日志仍能归因到同一项。只作用于 PAN_ARCH 小于 11 的直接
 *                  等待（本板的 Mali-G610）。
 *   frag_sync_log
 *                  PanVK 在队列同步对象数组之后的一行（csf/panvk_frag_diag.h）
 *                  记下等分块完成的门限、等完之后读到的顶点与分块同步对象序号与
 *                  两侧的遍号，供 KMD 的 pfdump 读出来，
 *                  区分"门限的进度号偏低，片元作业在本遍分块完成之前就开始了"。
 *                  只写诊断记录，不改变任何等待与信号。
 *   frag_plist_snap
 *                  片元流等完分块之后、发出片元作业之前，把这一遍的平铺器上下文
 *                  （128 字节）与它的分块指针表开头 128 字节抄进同步对象数组之后的
 *                  8 槽环（csf/panvk_frag_diag.h 的 panvk_frag_plist_snap_*），供 KMD 的
 *                  pfdump 与出错时的内存逐字对照，区分"片元作业开始时分块指针表
 *                  就已是旧内容"与"开始之后才被改写"。只读这两段、只写诊断记录，
 *                  不改变任何等待与信号。
 *   frag_start_delay
 *                  与 frag_plist_snap 对照的空转：片元流等完分块之后、发出片元
 *                  作业之前，做两倍于快照的读写往返，源与目的都在同步对象数组那块
 *                  分配里，不读平铺器上下文与分块指针表（csf/panvk_frag_diag.h 的
 *                  panvk_frag_diag_start_delay）。区分"快照压住页错误靠的是片元作业
 *                  晚开始"与"靠的是经命令流读了这两段"。与 frag_plist_snap 同开时
 *                  不做空转，只做快照。不改变任何等待与信号。
 *   vt_sync_system
 *                  顶点与分块流在结束分块之后、给片元流的同步对象加一的那次同步
 *                  操作，作用域由 CSG 改为 SYSTEM（csf/panvk_vX_cmd_draw.c 的
 *                  flush_tiling）加一之前先把这一遍分块的结果写到系统一级可见。
 *                  frag_start_delay 证明片元作业晚开始就不出页错误，这一项判
 *                  "片元流等到信号时分块结果还没写到片元作业看得见的地方"。改变的
 *                  只是这一次信号的作用域，等待与次序不变。
 *   heap_max<N>    分块堆的块上限由 PANVK_CSF_TILER_MAX_CHUNKS（64）改为 N（十进制，
 *                  8..127），数值项、不占标志位（pan_wddm_coherency_diag_heap_max）。
 *                  ISS-VK-CMD-GFX-T560 的一次性探针：取 16 让每帧多走几次增量渲染、
 *                  放大出错率；取 127 让负载不走增量渲染。上限 127 不超出内核每进程
 *                  256 MiB 的内核对象预留区（2 MiB 一块）。越界或不是数字时不生效，
 *                  由调用方写一行警告；heap_max<数字> 不算未知名字。
 *   oom_order_old、oom_order_a
 *                  PanVK 的 tiler OOM 异常处理程序（csf/panvk_vX_exception_handler.c
 *                  的 cs_emit_tiler_oom_handler）交接时的次序，ISS-VK-CMD-GFX-T560 的
 *                  板上对照。缺省（两项都不写）是修复后的次序 b：每个平铺器描述符
 *                  先把多边形列表与两个完成块指针写 0、等存储写完、失效其它缓存并
 *                  等它做完，最后才 FINISH_FRAGMENT 交还块。oom_order_old 取修复之前的
 *                  次序（先 FINISH_FRAGMENT 再写 0，循环后失效其它缓存，中间不等
 *                  存储），逐条不变；oom_order_a 在 old 的基础上只在循环后那次失效
 *                  之前等存储写完，同上游 panvk eaf68f744b。两项都写时按 old
 *                  （pan_wddm_coherency_diag_oom_order）。处理程序在建逻辑设备时
 *                  生成，选中的次序写在 "wddm: coherency diag:" 一行的末尾。
 * 不认 parse_debug_string 的 "all"：同时打开几项就分不清是哪一项起的作用。
 * 未设或为空时各项都关，代码路径与没有这个开关时相同。进程级：kmod 在第一次建设备
 * 时读一次，之后改环境变量不生效。
 */
#define PAN_WDDM_COHERENCY_DIAG_ENV           "PAN_WDDM_COHERENCY_DIAG"
#define PAN_WDDM_COHERENCY_DIAG_DESC_UNCACHED (1u << 0)
#define PAN_WDDM_COHERENCY_DIAG_SUBMIT_DSB    (1u << 1)
#define PAN_WDDM_COHERENCY_DIAG_ZEROED        (1u << 2)
#define PAN_WDDM_COHERENCY_DIAG_POOL_POISON   (1u << 3)
#define PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS8  (1u << 4)
#define PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS3  (1u << 5)
#define PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS4  (1u << 6)
#define PAN_WDDM_COHERENCY_DIAG_TILING_WAIT_ALL (1u << 7)
#define PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS5  (1u << 8)
#define PAN_WDDM_COHERENCY_DIAG_FRAG_END_WAIT_ALL (1u << 9)
#define PAN_WDDM_COHERENCY_DIAG_FRAG_SYNC_LOG  (1u << 10)
#define PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP (1u << 11)
#define PAN_WDDM_COHERENCY_DIAG_FRAG_START_DELAY (1u << 12)
#define PAN_WDDM_COHERENCY_DIAG_VT_SYNC_SYSTEM (1u << 13)
#define PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_OLD  (1u << 14)
#define PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_A    (1u << 15)

/* oom_order_old、oom_order_a 选出的 tiler OOM 处理程序交接次序。取值与 PanVK 的
 * enum panvk_tiler_oom_order 相同（panvk_vX_exception_handler.c 用编译期断言核对），
 * 本头不含 PanVK 的头，所以另写一份 */
#define PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_B   0u
#define PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_A   1u
#define PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_OLD 2u

/* 标志字选出的交接次序（纯函数）：都没写回 b（缺省），只写 oom_order_a 回 a，写了
 * oom_order_old 回 old（不论另一项） */
static inline unsigned
pan_wddm_coherency_diag_oom_order(uint32_t flags)
{
   if (flags & PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_OLD)
      return PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_OLD;
   if (flags & PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_A)
      return PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_A;
   return PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_B;
}

/* 交接次序的名字："b"、"a"、"old"（日志用） */
static inline const char *
pan_wddm_coherency_diag_oom_order_name(unsigned order)
{
   switch (order) {
   case PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_A:
      return "a";
   case PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_IS_OLD:
      return "old";
   default:
      return "b";
   }
}

/* heap_chunks8 打开时分块堆的初始块数 */
#define PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS 8u

/* 标志字里 heap_chunks<n> 各项给出的初始块数；都没开时回 0（用缺省值） */
static inline unsigned
pan_wddm_coherency_diag_heap_chunks(uint32_t flags)
{
   if (flags & PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS8)
      return PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS;
   if (flags & PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS5)
      return 5;
   if (flags & PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS4)
      return 4;
   if (flags & PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS3)
      return 3;
   return 0;
}

/* 标志名与标志位的对照表（解析与日志共用）。*count 回项数。
 * log_only 为真表示这个名字只为旧驱动包的日志保留：它要等的东西已经是缺省做法，
 * 解析与日志照旧，不再改变生成的命令流。 */
struct pan_wddm_coherency_diag_name {
   const char *name;
   uint32_t flag;
   bool log_only;
};

static inline const struct pan_wddm_coherency_diag_name *
pan_wddm_coherency_diag_names(unsigned *count)
{
   static const struct pan_wddm_coherency_diag_name names[] = {
      { "desc_uncached", PAN_WDDM_COHERENCY_DIAG_DESC_UNCACHED, false },
      { "submit_dsb", PAN_WDDM_COHERENCY_DIAG_SUBMIT_DSB, false },
      { "zeroed", PAN_WDDM_COHERENCY_DIAG_ZEROED, false },
      { "pool_poison", PAN_WDDM_COHERENCY_DIAG_POOL_POISON, false },
      { "heap_chunks8", PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS8, false },
      { "heap_chunks3", PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS3, false },
      { "heap_chunks4", PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS4, false },
      { "tiling_wait_all", PAN_WDDM_COHERENCY_DIAG_TILING_WAIT_ALL, true },
      { "heap_chunks5", PAN_WDDM_COHERENCY_DIAG_HEAP_CHUNKS5, false },
      { "frag_end_wait_all", PAN_WDDM_COHERENCY_DIAG_FRAG_END_WAIT_ALL, true },
      { "frag_sync_log", PAN_WDDM_COHERENCY_DIAG_FRAG_SYNC_LOG, false },
      { "frag_plist_snap", PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP, false },
      { "frag_start_delay", PAN_WDDM_COHERENCY_DIAG_FRAG_START_DELAY, false },
      { "vt_sync_system", PAN_WDDM_COHERENCY_DIAG_VT_SYNC_SYSTEM, false },
      { "oom_order_old", PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_OLD, false },
      { "oom_order_a", PAN_WDDM_COHERENCY_DIAG_OOM_ORDER_A, false },
   };

   *count = sizeof(names) / sizeof(names[0]);
   return names;
}

/* flags 里置位的各项是不是都只为日志保留（都不改变生成的命令流），且至少置了一项。
 * 调用方据此写日志：名字与解析还在，但它要等的东西已经是缺省做法。 */
static inline bool
pan_wddm_coherency_diag_log_only(uint32_t flags)
{
   unsigned name_count;
   const struct pan_wddm_coherency_diag_name *names =
      pan_wddm_coherency_diag_names(&name_count);
   uint32_t log_only_mask = 0;

   for (unsigned i = 0; i < name_count; i++) {
      if (names[i].log_only)
         log_only_mask |= names[i].flag;
   }

   return flags != 0 && (flags & ~log_only_mask) == 0;
}

/* heap_max<N>：块上限的取值范围与名字前缀 */
#define PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_PREFIX "heap_max"
#define PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_MIN    8u
#define PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_MAX    127u

/* 一个名字（s 起 n 个字节，不以 0 结尾）是不是 heap_max 打头：不是回 false。是时
 * *digits 回前缀之后是不是一串十进制数字（至少一位），*value 回它的值（超过 999 时
 * 按 1000，已在范围之外） */
static inline bool
pan_wddm_coherency_diag_heap_max_name(const char *s, size_t n, bool *digits,
                                      unsigned *value)
{
   const size_t plen = sizeof(PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_PREFIX) - 1;
   unsigned v = 0;

   *digits = false;
   *value = 0;
   if (n < plen || strncmp(s, PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_PREFIX, plen) != 0)
      return false;
   if (n == plen)
      return true;
   for (size_t i = plen; i < n; i++) {
      if (s[i] < '0' || s[i] > '9')
         return true;
      v = v * 10u + (unsigned)(s[i] - '0');
      if (v > 999u)
         v = 1000u;
   }
   *digits = true;
   *value = v;
   return true;
}

/*
 * heap_max<N> 给出的分块堆块上限（纯函数）：开关串里有 heap_max<十进制>、N 在
 * PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_MIN..MAX 时回 N（写了几个取最后一个合法的）；
 * 没写回 0。N 越界、前缀之后不是数字或为空时那一项不生效，*bad 置真（bad 可为
 * NULL），由调用方写警告。NULL 与空串回 0。
 */
static inline unsigned
pan_wddm_coherency_diag_heap_max(const char *s, bool *bad)
{
   unsigned result = 0;

   if (bad != NULL)
      *bad = false;
   if (s == NULL)
      return 0;
   while (*s) {
      const size_t n = strcspn(s, ", \n");
      bool digits;
      unsigned v;

      if (n == 0) {
         s++;
         continue;
      }
      if (pan_wddm_coherency_diag_heap_max_name(s, n, &digits, &v)) {
         if (digits && v >= PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_MIN &&
             v <= PAN_WDDM_COHERENCY_DIAG_HEAP_MAX_MAX)
            result = v;
         else if (bad != NULL)
            *bad = true;
      }
      s += n;
   }
   return result;
}

/* 解析结果。first_unknown 指进输入串，长度为 first_unknown_len，不以 0 结尾 */
struct pan_wddm_coherency_diag_parsed {
   uint32_t flags;
   uint32_t unknown_count;
   const char *first_unknown;
   uint32_t first_unknown_len;
};

/*
 * 解析开关取值（纯函数）。NULL 与空串回全 0。不能识别的名字不置位，只计数并记下
 * 第一个，由调用方写警告。名字区分大小写，与 parse_debug_string 相同。
 */
static inline struct pan_wddm_coherency_diag_parsed
pan_wddm_coherency_diag_parse(const char *s)
{
   unsigned name_count;
   const struct pan_wddm_coherency_diag_name *names =
      pan_wddm_coherency_diag_names(&name_count);
   struct pan_wddm_coherency_diag_parsed r = { 0, 0, NULL, 0 };

   if (s == NULL)
      return r;

   while (*s) {
      const size_t n = strcspn(s, ", \n");
      bool known = false;

      if (n == 0) {
         s++;
         continue;
      }
      for (unsigned i = 0; i < name_count; i++) {
         if (strlen(names[i].name) == n && strncmp(names[i].name, s, n) == 0) {
            r.flags |= names[i].flag;
            known = true;
            break;
         }
      }
      if (!known) {
         bool digits;
         unsigned v;

         /* heap_max<数字> 是数值项（越界由 pan_wddm_coherency_diag_heap_max 报），
          * 不置位、不算未知 */
         known = pan_wddm_coherency_diag_heap_max_name(s, n, &digits, &v) && digits;
      }
      if (!known) {
         if (r.unknown_count++ == 0) {
            r.first_unknown = s;
            r.first_unknown_len = (uint32_t)n;
         }
      }
      s += n;
   }

   return r;
}

/*
 * 本进程打开的判别实验标志（PAN_WDDM_COHERENCY_DIAG_*）。NULL 与非 wddm 后端的
 * dev 回 0。只读，不进内核。PanVK 建命令缓冲描述符池时用它判 desc_uncached，内存池
 * 取后备块时判 pool_poison，物理设备初始化时判 heap_chunks8，逻辑设备生成 tiler OOM
 * 处理程序时判 oom_order_old 与 oom_order_a。
 */
uint32_t
pan_wddm_kmod_coherency_diag(const struct pan_kmod_dev *dev);

/* zeroed 一项的计数：建成的分配总数，以及 Zeroed 为 1、为 0 的个数 */
struct pan_wddm_zeroed_count {
   uint32_t total;
   uint32_t zeroed;
   uint32_t not_zeroed;
};

/*
 * 记一个分配的 Zeroed 读数（纯函数，调用方负责加锁）。返回值：Zeroed 为 0 时是
 * 这一次在"未清零"里的序号（从 1），调用方据此只写前几条；Zeroed 为 1 时回 0。
 */
static inline uint32_t
pan_wddm_zeroed_count_add(struct pan_wddm_zeroed_count *c, bool zeroed)
{
   c->total++;
   if (zeroed) {
      c->zeroed++;
      return 0;
   }
   return ++c->not_zeroed;
}

/*
 * 创建物理设备的 kmod dev：D3DKMTOpenAdapterFromLuid(luid) + CreateDevice +
 * Escape 0xC00 DEV_QUERY × 4（GPU_INFO/CSIF/TIMESTAMP/GROUP_PRIORITIES）填 props
 * （#1；不走 QueryAdapterInfo(UMDRIVERPRIVATE)）。
 *
 * luid == 0（LUID 不会是全零）自枚举适配器，取第一个被识别为本驱动的。
 * 失败返回 NULL（适配器不是本驱动 / KMD 引擎未起 / Escape 失败）。
 * base.fd 恒为 -1：WDDM 下 pan_kmod_dev 没有 fd 对应物。
 */
struct pan_kmod_dev *
pan_wddm_kmod_dev_create(uint64_t luid, uint32_t flags,
                         const struct pan_kmod_allocator *allocator);

/*
 * 取该 dev 的适配器 LUID（打包 uint64）。非 wddm 后端的 dev 返回 0。
 * 供 deviceLUID 填充用（G7）。
 */
uint64_t
pan_wddm_kmod_dev_get_luid64(const struct pan_kmod_dev *dev);

/*
 * 设备是否已丢失。本设备的任一内核调用回过
 * STATUS_DEVICE_REMOVED（0xC00002B6，设备已移除）或
 * STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE（0xC01E0200，系统已把设备置成错误态）
 * 即为真，之后不再变回假。两种情形下这个设备的上下文都不再执行，栅栏不再到点，
 * 只有重建设备才能继续。只读标志，不进内核。NULL 与非 wddm 后端的 dev 回假。
 */
bool
pan_wddm_kmod_dev_is_removed(const struct pan_kmod_dev *dev);

/*
 * 本设备用 bo_alloc 建出、还没有销毁的分配的字节数与块数（导入的分配不计）。
 * 分配、映射、驻留失败时的日志写这两个数；上层在自己的失败行里也可以取。
 * NULL 与非 wddm 后端的 dev 回全 0。
 */
struct pan_wddm_kmod_mem_usage {
   uint64_t bo_bytes;
   uint32_t bo_count;
};

void
pan_wddm_kmod_dev_mem_usage(const struct pan_kmod_dev *dev,
                            struct pan_wddm_kmod_mem_usage *out);

/*
 * 主动问一次内核设备还在不在：标志未置位时发一个只读的
 * Escape（0xC04 VM_GET_STATE，KMD 只读簿记、不进引擎），回 STATUS_DEVICE_REMOVED
 * 就置位。返回问完之后的标志。给长时间的 CPU 等待用：设备停掉后等待登记仍回
 * 成功、事件不再置位，只有别的调用能看出设备没了。
 */
bool
pan_wddm_kmod_dev_probe_removed(struct pan_kmod_dev *dev);

/*
 * 适配器查询（D3DKMTQueryAdapterInfo）的转发。type 是 KMTQUERYADAPTERINFOTYPE 的取值，data/size 是该类型的私有数据，
 * 由调用方按 WDK 布局填好；hAdapter 由本函数填成本设备的适配器句柄。经传输表发出，结果经 PAN_WDDM_CALL 记账。
 * 返回 NTSTATUS 原值（0 表示成功）。dev 为 NULL 或不是 wddm 后端时回 0xC000000D，不调传输；传输表没有
 * 查询入口时回 0xC00000BB（STATUS_NOT_SUPPORTED），同样不调。本头不含 windows.h，所以返回类型写 int32_t。
 * 实现在 pan_wddm_kmod_util.c（下面两个同）。
 */
int32_t
pan_wddm_kmod_query_adapter_info(struct pan_kmod_dev *dev, uint32_t type, void *data, uint32_t size);

/*
 * 发一个调用方已经填好信封头的驱动私有 Escape（D3DKMT_ESCAPE_DRIVERPRIVATE，hContext 为 0），hAdapter/hDevice 取本设备的。
 * 与 pan_wddm_kmod_esc_send 的差别：不改写信封头。返回值同上。
 */
int32_t
pan_wddm_kmod_adapter_escape(struct pan_kmod_dev *dev, void *buf, uint32_t size);

/*
 * 本设备的适配器句柄：KMT 传输下是按 LUID 打开的那个句柄，回调传输下恒为 0。dev 为 NULL 或不是 wddm 后端时回 0。
 */
uint32_t
pan_wddm_kmod_dev_get_hadapter(const struct pan_kmod_dev *dev);

/*
 * 枚举适配器：D3DKMTEnumAdapters3（IncludeComputeOnly | IncludeDisplayOnly，
 * 缺入口退回 EnumAdapters2——开发板是 MCDM compute-only）→ 逐个按 LUID
 * 打开并 QAI UMDRIVERPRIVATE 识别（应答头 magic 'QKGR'，  #1）→
 * 只对本驱动的渲染侧适配器调 cb（显示适配器一侧与间接显示设备都不交）。
 * cb 返回非 0 提前终止（当 OOM 用）。
 *
 * 返回 0 = 枚举本身成功（包括 0 个本驱动适配器）-1 = D3DKMT 枚举失败。
 * 每个适配器一个虚拟设备（vkEnumeratePhysicalDevices 一项）。
 */
typedef int (*pan_wddm_kmod_enum_cb)(uint64_t luid, void *priv);

int
pan_wddm_kmod_enumerate_adapters(pan_wddm_kmod_enum_cb cb, void *priv);

/* ------------------------------------------------------------------------
 * rk3588gpu-win：提交层（实现在 pan_wddm_kmod_submit.c）。组 = 一个 WDDM 上下文（CreateContextVirtual，私有数据
 * RKG_CTX_PRIV，wddm.h）提交 = D3DKMTSubmitCommand + RKG_SUB_PRIV
 * （wddm.h）组状态 / tiler heap = Escape 0xC0A / 0xC0B / 0xC0C。
 * 句柄一律 uint32_t（= D3DKMT_HANDLE 的原型），本头不引入 Windows 类型的
 * 约定不变。
 *
 * 返回值约定（本节全部函数通用）0 = 成功；-ENODEV = STATUS_DEVICE_REMOVED
 * （0xC00002B6，TDR 后设备判丢；据此 vk_queue_set_lost）或
 * STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE（0xC01E0200，系统已把设备置成错误态）
 * -EACCES = STATUS_ACCESS_DENIED（HIGH/RT 组优先级被 KMD 拒，wddm.h
 * —— 据此降级 MEDIUM 重试）-ENOMEM = 内核一侧内存不足
 * （STATUS_NO_MEMORY 0xC0000017、STATUS_INSUFFICIENT_RESOURCES 0xC000009A、
 * STATUS_GRAPHICS_NO_VIDEO_MEMORY 0xC01E0100：内核对象的地址预留区、内核池或
 * 显存分不出；PanVK 据此返回 VK_ERROR_OUT_OF_DEVICE_MEMORY）其余失败 = -1。
 * 失败均已 mesa_loge。
 */

/*
 * 取该 dev 的 D3DKMT hDevice。 vk_wddm_sync 的 get_hdevice 回调用它；
 * 该回调改回 pan_kmod_dev（原语层 pan_wddm_fence 经 wdev 取 hDevice，
 * in-tree 调用方 0）——函数保留：回调传输与诊断用。非 wddm 后端 /
 * NULL 返回 0（D3DKMT 句柄不为 0）。
 */
uint32_t
pan_wddm_kmod_dev_get_hdevice(const struct pan_kmod_dev *dev);

/* RKG_CTX_PRIV.QueueCount / RKG_SUB_PRIV.QueueCount 的上限（1..min(8,
 * cs_slot_count)，wddm.h； ③：开发板 cs_slot_count = 8） */
#define PAN_WDDM_MAX_GROUP_QUEUES   8u

/*
 * 组建参数 = gpu_queue.c 填 drm_panthor_group_create 的那组值；
 * vm_id 无对应（WDDM 下 hDevice 隐含进程 VM）。
 */
struct pan_wddm_group_params {
   /* PAN_KMOD_GROUP_ALLOW_PRIORITY_* 的单值位：LOW/MEDIUM → RKG_CTX_PRIO_*
    * （同值，wddm.h）HIGH/RT 原值透传，KMD 回 ACCESS_DENIED */
   enum pan_kmod_group_allow_priority_flags group_priority;

   uint32_t queue_count;   /* 1..PAN_WDDM_MAX_GROUP_QUEUES */
   struct {
      uint32_t priority;      /* 0..15（panvk 现填 1，gpu_queue.c） */
      uint32_t ringbuf_size;  /* 4 KiB..64 KiB、2 的幂（panvk 现填 64 KiB） */
   } queues[PAN_WDDM_MAX_GROUP_QUEUES];

   uint64_t compute_mask;    /* ⊆ shader_present */
   uint64_t fragment_mask;   /* ⊆ shader_present */
   uint64_t tiler_mask;      /* ⊆ tiler_present（低 32 位写 AllowOther） */
   uint32_t max_compute_cores;
   uint32_t max_fragment_cores;
   uint32_t max_tiler_cores;
};

/*
 * CreateContextVirtual（NodeOrdinal 0、ClientHint UNKNOWN、Flags 0、
 * pPrivateDriverData = 整块 RKG_CTX_PRIV；EngineAffinity 先 0x1，回
 * INVALID_PARAMETER 再试 0——kmtsmoke CreateCtx  开发板验过的形态）。
 * 成功 → *out_hcontext = 上下文句柄（组的身份：提交/get_state/destroy 用它）。
 * 参数检查之后的失败返回时 *out_hcontext 为 0。
 */
int
pan_wddm_kmod_group_create(struct pan_kmod_dev *dev,
                           const struct pan_wddm_group_params *params,
                           uint32_t *out_hcontext);

/* D3DKMTDestroyContext（kmtsmoke ）。失败只 mesa_loge（无回滚可做） */
void
pan_wddm_kmod_group_destroy(struct pan_kmod_dev *dev, uint32_t hcontext);

/*
 * rk3588gpu-win：组 id → D3D 运行时的上下文 HANDLE（pfnCreateContextVirtualCb 的
 * 原始出参，指针宽，不截断）。D3D UMD 前端要它填 DXGIDDICB_PRESENT.hContext
 * （pfnPresentCb 把呈现包排在该上下文的队列里，排在此前已提交的渲染之后）。
 * 只有回调传输（pan_wddm_kmod_dev_create_from_rt 建的 dev）有；NULL dev、
 * 非 wddm 后端、KMT 传输、hcontext 为 0 / 未登记 / 已 group_destroy 都回 NULL。
 * 返回值是 HANDLE，本头不引 Windows 类型，写成 void *。
 */
void *
pan_wddm_kmod_group_runtime_handle(const struct pan_kmod_dev *dev,
                                   uint32_t hcontext);

/*
 * 取一个组的第 0 条硬件队列（呈现只用这一条；D3D 的组
 * 队列数为 1）。系统打开硬件调度、组有硬件队列记录时返回 true 并写
 * *out_hwqueue（64 位原值，回调侧是指针宽 HANDLE）。只读，不取号。
 * 未打开、组已拆、参数无效返回 false。D3D 前端由运行时上下文 HANDLE 反查出
 * 组号后调用，见 pan_wddm_xport_d3dddi_group_hw_queue。
 */
bool
pan_wddm_kmod_group_hw_queue(struct pan_kmod_dev *dev, uint32_t hcontext,
                             uint64_t *out_hwqueue);

/*
 * 带进度值的呈现（WDDM 2.4.2 的 pfnSubmitPresentBltToHwQueueCb）在组的
 * 硬件队列上取号并提交。present 收到队列句柄（64 位原值）与按提交的取号规则
 * 取到的进度值，由它调用运行时的呈现回调；返回 0 表示系统接受了这次呈现，
 * 非 0 表示拒绝（取值由调用方定，本函数只判是否为 0）。
 *
 * 取号、present 与存回计数器在设备 hwq_lock 的同一个临界区里完成，规则与
 * 提交相同：返回 0 之后才把进度值存回该队列的计数器；拒绝时计数器保持原值，
 * 下一次提交或呈现仍从栅栏的当前值取号。原因：系统拒绝的呈现不会把进度栅栏
 * 推进到这个值，计数器若已记下它，之后在这条队列上等它的 GPU 信号等的就是
 * 一个到不了的值。同一队列上的提交与呈现因此按进度值排序。
 *
 * present 在锁内被调用，不得再调本设备的提交、栅栏或建拆组函数。
 * 返回 true 表示 present 被调过（结果经 arg 带出）未打开、组已拆或没有
 * 队列、参数无效时返回 false 且不调 present。
 * present 的类型 pan_wddm_hwq_present_fn 在 pan_wddm_kmod_frontend.h（前端经 xport 的
 * 同名入口传进来的是同一个类型）。
 */
bool
pan_wddm_kmod_group_hw_queue_present(struct pan_kmod_dev *dev,
                                     uint32_t hcontext,
                                     pan_wddm_hwq_present_fn present,
                                     void *arg);

/* pan_wddm_queue_stream.flags：RKG_SUB_F_EMPTY_SYNC 最后的处理位（wddm.h：
 * stream_size = 0 + 该位 = 空流同步点。  的上下文级等待/信号落地后
 * 正常路径用不到，保留最后的处理） */
#define PAN_WDDM_STREAM_F_EMPTY_SYNC   0x1u

/*
 * 一条子队列提交（= drm_panthor_queue_submit 去掉 syncs——等待/信号走
 * vk_wddm_sync_gpu_wait/gpu_signal 的上下文级排序点）。
 * latest_flush 由用户态传 0（wddm.h：bit24..30 必须 0）。0 表示用户态没有
 * 取号：内核驱动在收下提交时读 LATEST_FLUSH 寄存器代取，同一次提交的各条流用
 * 同一个值；读不到寄存器时保持 0，作业开始前无条件清缓存。
 */
struct pan_wddm_queue_stream {
   uint64_t stream_addr;  /* CS 流 GPU VA（64 B 对齐，KMD 提交侧核） */
   uint32_t queue_index;  /* < group_create 的 queue_count */
   uint32_t stream_size;  /* 字节 */
   uint32_t flags;        /* PAN_WDDM_STREAM_F_* */
};

/*
 * 一次 SubmitCommand 携带 streams[0..stream_count)（RKG_SUB_PRIV.Queues 数组，
 * 等价 panthor GROUP_SUBMIT 的 queue_submits[]，wddm.h； ③：
 * 一次 8 条流开发板验过）。D3DKMT_SUBMITCOMMAND.Commands/CommandLength 填
 * streams[0] 的流（dxgkrnl 不解释内容，KMD 用 RKG_SUB_QUEUE.StreamAddr，
 * kmtsmoke ）。
 *
 * 系统打开硬件调度时改为每条流一次 D3DKMTSubmitCommandToHwQueue：私有数据
 * 只带一条子队列（QueueCount = 1），按流的 queue_index 选组里的硬件队列，
 * 进度栅栏值在取号的同一个临界区里填进 HwQueueProgressFenceId；组内多流在
 * 各自的队列上并行执行。此时 PAN_WDDM_STREAM_F_EMPTY_SYNC 不生效（该入口
 * 要求私有数据的 Flags 为 0，且不接受空流）。未打开时一次 SubmitCommand，
 * 结构与改动前逐字节相同。
 */
int
pan_wddm_kmod_group_submit(struct pan_kmod_dev *dev, uint32_t hcontext,
                           uint32_t stream_count,
                           const struct pan_wddm_queue_stream *streams);

/*
 * 与 pan_wddm_kmod_group_submit 相同，另带一次提交的标记数据 markers。markers
 * 为空（NULL）时与 pan_wddm_kmod_group_submit 逐字节相同。非空时先核一遍：
 *   - log_type 只认 NONE（0）与 BATCHED（3）。BATCHED 要求 batch_count 不小于
 *     1、batches 非空、history_buffer_count 等于 batch_count、history_buffers
 *     非空，且每项低位个数非 0 时低位数组非空；NONE 要求其余全 0。
 * 不合格时丢弃标记、仍然提交（不丢 GPU 工作），写一行原因（字段与取值），
 * 同一原因只写第一次、之后计数。另外两种丢弃：
 *   - 系统打开了硬件调度（与下面的选路同一判据）仍然走硬件队列一路，丢弃
 *     标记，写一行原因——该提交入口没有标记字段；
 *   - 传输表的 submit_command_markers 为空（KMT、dxcore 与离线三个传输不接）
 *     仍然走 submit_command，丢弃标记，写一行原因（传输名）。
 * 其余情况经传输的 submit_command_markers 把 MarkerLogType、RenderCBSequence、
 * 批量标记数组与历史缓冲句柄填进 D3DDDICB_SUBMITCOMMAND（回调传输接；D3D12
 * 传输转给它）。数组与结构由调用方持有，pfnSubmitCommandCb 同步返回之前
 * 一直有效；kmod 与 PanVK 不保存它们。错误返回值与 pan_wddm_kmod_group_submit
 * 相同。
 */
int
pan_wddm_kmod_group_submit_markers(
   struct pan_kmod_dev *dev, uint32_t hcontext, uint32_t stream_count,
   const struct pan_wddm_queue_stream *streams,
   const struct pan_wddm_submit_markers *markers);

/*
 * WrittenPrimaries 的上限 [SDK: shared/d3dukmdt.h 的
 * D3DDDI_MAX_WRITTEN_PRIMARIES 16]；回调传输按 SDK 的值另核一次。
 */
#define PAN_WDDM_MAX_WRITTEN_PRIMARIES 16u

/*
 * 与 pan_wddm_kmod_group_submit_markers 相同，另带本次提交写到的可显示分配
 * （翻页模型交换链的后备缓冲与主表面）的句柄，填进 NumPrimaries /
 * WrittenPrimaries。GPU 虚拟地址的提交不带分配列表，系统靠这张小表让写入排在
 * 显示一侧（dwm 合成或翻页）用完这块分配之后；D3D11 由用户态驱动按
 * D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE 填，每次写这块表面的提交都要带
 * [SDK: um/d3dumddi.h 的 D3DDDICB_SUBMITCOMMAND.NumPrimaries / WrittenPrimaries]。
 *   - primaries 为空或 primary_count 为 0：与 pan_wddm_kmod_group_submit_markers
 *     逐字节相同；
 *   - primary_count 大于 PAN_WDDM_MAX_WRITTEN_PRIMARIES：回 -EINVAL、不提交，
 *     写一行原因（调用方先按上限截断）
 *   - 打开硬件调度时每条流的队列提交都带同一张表（不知道哪条流写了它）。
 */
int
pan_wddm_kmod_group_submit_primaries(
   struct pan_kmod_dev *dev, uint32_t hcontext, uint32_t stream_count,
   const struct pan_wddm_queue_stream *streams,
   const struct pan_wddm_submit_markers *markers,
   const uint32_t *primaries, uint32_t primary_count);

/*
 * 可显示分配的标记。前端建资源时对带 MISC_DISPLAYABLE_SURFACE 的资源调一次
 * pan_wddm_kmod_bo_set_displayable；标记跟着分配走，运行时轮换资源身份不影响。
 * pan_wddm_kmod_bo_written_primary 对标过的 BO 回它的分配句柄，其余（含空指针、
 * 非 WDDM 的 BO）回 0。
 */
void
pan_wddm_kmod_bo_set_displayable(struct pan_kmod_bo *bo);

uint32_t
pan_wddm_kmod_bo_written_primary(const struct pan_kmod_bo *bo);

/*
 * Escape 0xC0A GROUP_GET_STATE：组按 D3DKMT_ESCAPE.hContext 定位（dxgkrnl
 * 把用户态句柄换算成本驱动的 RKG_CONTEXT* 再进 DDI，driver/escape.c、
 * wddm.h；不带 hContext 驱动收到 NULL 回 EINVAL），信封内
 * group_handle 保留字段填 0（非 0 拒）。出参 = uapi 的 state/fatal_queues
 * （RKGPU_PANTHOR_GROUP_STATE_*，rk3588gpu_uapi.h）。
 * 失败时返回 -ENODEV / -EACCES / -ENOMEM / -1，并写一行日志，写出失败的调用与
 * NTSTATUS。
 */
int
pan_wddm_kmod_group_get_state(struct pan_kmod_dev *dev, uint32_t hcontext,
                              uint32_t *out_state, uint32_t *out_fatal_queues);

/*
 * 与 pan_wddm_kmod_group_get_state 相同，另有两处不同：
 *   - 失败时把 NTSTATUS（通道的返回值，或通道成功时信封内的 status）写到
 *     *out_nt；成功时 *out_nt 为 0。
 *   - 返回 -ENOMEM 时不写日志，其余失败仍然写一行。
 * 用于状态未知时按未丢失返回、下一次检查重新查询的调用方：内存不足持续时每次
 * 检查都会失败，日志由调用方在第一次写出（带 *out_nt），此后只计数。
 */
int
pan_wddm_kmod_group_get_state_nt(struct pan_kmod_dev *dev, uint32_t hcontext,
                                 uint32_t *out_state,
                                 uint32_t *out_fatal_queues, uint32_t *out_nt);

/*
 * Escape 0xC41 PRESENT_BLT_REG：把 Blt 类呈现的拷贝模板登记给一个组的上下文
 * （D3DKMT_ESCAPE.hContext 是组的上下文，内核把副本存进这个上下文，随上下文销毁
 * 释放）。reg 是 rk3588gpu_uapi.h 的 RKG_PRESENT_BLT_REG（48 字节，按
 * pan_present_kit_fill_reg 填好）这里按 void 收，避免本头依赖契约头。
 *
 * 返回值：
 *   - 0：成功，*out_nt 为 0。
 *   - -EINVAL：入参不合格（dev 不是 WDDM 设备、hcontext 为 0、reg 为空、reg_size
 *     不是 48、out_nt 为空），没有发 Escape，*out_nt 为 0（out_nt 为空时不写）。
 *   - 其余：*out_nt 是通道的 NTSTATUS，或通道成功时信封内的 status（内核拒绝：
 *     例如空上下文、系统上下文、载荷不合格），按本节的 NTSTATUS 映射返回：设备
 *     已移除或处于错误态为 -ENODEV，拒绝访问为 -EACCES，内存或显存不足为
 *     -ENOMEM，其余为 -1。
 * 本函数不写日志：调用方按上下文只写第一次原因。
 */
int
pan_wddm_kmod_group_present_blt_register(struct pan_kmod_dev *dev,
                                         uint32_t hcontext, const void *reg,
                                         uint32_t reg_size, uint32_t *out_nt);

/*
 * tiler heap 建参 = gpu_queue.c 现填 drm_panthor_tiler_heap_create
 * 那组值（panvk 物理设备 csf.tiler.{chunk_size, initial_chunks,
 * max_chunks}，取值见 panvk_device_init.h；+ target_in_flight = 65535）。
 * 初始块在建堆时就占用本进程的内核对象地址预留区，预留区分不出时建堆回
 * -ENOMEM。vm_id 无对应——保留字段填 0
 * （wddm.h；进程由 hDevice → RKG_DEVICE.hKmdProcess → RKG_PROCESS.Vm
 * 定位，driver/escape.c）。
 */
struct pan_wddm_tiler_heap_params {
   uint32_t chunk_size;
   uint32_t initial_chunks;
   uint32_t max_chunks;
   uint32_t target_in_flight;
};

/* 0xC0B 出参（gpu_queue.c 写 TILER_HEAP 描述符的三个值） */
struct pan_wddm_tiler_heap_info {
   uint32_t handle;                  /* 进程内 heap id（destroy 传回它） */
   uint64_t tiler_heap_ctx_gpu_va;   /* heap ctx 的 GPU VA（实测 0x200000） */
   uint64_t first_heap_chunk_gpu_va; /* 首个 chunk 的 GPU VA（0x600000） */
};

/* Escape 0xC0B / 0xC0C（kmtprobe HeapEscCreate/Destroy  开发板验过） */
int
pan_wddm_kmod_tiler_heap_create(struct pan_kmod_dev *dev,
                                const struct pan_wddm_tiler_heap_params *params,
                                struct pan_wddm_tiler_heap_info *out);

int
pan_wddm_kmod_tiler_heap_destroy(struct pan_kmod_dev *dev, uint32_t handle);

/* ------------------------------------------------------------------------
 * rk3588gpu-win：回调传输的设备建立（实现在 pan_wddm_xport_d3dddi.c）。
 * D3D UMD（d3d10umd + Gallium panfrost 接）不能直调
 * D3DKMT：内核调用全走运行时回调（D3DDDI_DEVICECALLBACKS；开发板口径一致）。本函数以运行时给的句柄与回调表建
 * kmod dev：建 xctx → pan_wddm_kmod_dev_create_with_xport（0xC00
 * DEV_QUERY × 4 照现有次序立即运行，经 pfnEscapeCb）。PanVK 不用它（继续
 * pan_wddm_kmod_dev_create 走 KMT 传输，行为不变）。
 *
 * 参数保持本头的中立类型约定（不引 Windows 头）h_rt_adapter =
 * D3D10DDIARG_OPENADAPTER.hRTAdapter.handle（pfnEscapeCb 第一实参要它）
 * h_rt_device = D3D10DDIARG_CREATEDEVICE.hRTDevice.handle（其余回调第一
 * 实参 + Escape 的 hDevice 都填它，KMD 按 pEscape->hDevice 定位）kt_callbacks =
 * const D3DDDI_DEVICECALLBACKS*（19 个必备回调任一为 NULL → 失败 NULL）
 * adapter_callbacks = const D3DDDI_ADAPTERCALLBACKS*（可 NULL：只有 KMT
 * 枚举路径的 QueryAdapterInfo 用）。
 *
 * 语义差异（相对 KMT 传输的 dev）本 dev 走 group API（上方提交层）拿到
 * 组句柄是本传输发的 32 位 id（回调侧上下文句柄是指针宽 HANDLE 的映射，
 * dev 的 hAdapter/hDevice 恒 0（pan_wddm_kmod_dev_get_hdevice
 * 回 0）。xctx 归调用方收尾：dev 销毁（pan_kmod_dev_destroy()）之后调
 * pan_wddm_xport_d3dddi_ctx_free()（pan_wddm_xport.h）——成功时 *out_xctx
 * 给出该指针（必填：传 NULL 直接失败，否则 xctx 无从释放）。
 */
struct pan_kmod_dev *
pan_wddm_kmod_dev_create_from_rt(void *h_rt_adapter, void *h_rt_device,
                                 const void *kt_callbacks,
                                 const void *adapter_callbacks, void **out_xctx,
                                 uint32_t flags,
                                 const struct pan_kmod_allocator *allocator);

/*
 * D3D12 核心层回调表的协商版本。d3d12umddi.h 按这些版本各给一张
 * D3D12DDI_CORELAYER_DEVICECALLBACKS_XXXX 结构：四个结构前缀相同，只在尾部追加
 * 成员。0003 版到让出为止；0022 版追加建分配与拆分配；0050 版追加三项硬件队列；
 * 0062 版追加后台处理。D3D12DDIARG_CREATEDEVICE 的联合体里用哪个成员，由适配器
 * 报告给运行时的接口版本决定。
 */
enum pan_wddm_d3d12_core_cb_version {
   PAN_WDDM_D3D12_CORE_CB_0003 = 0x0003,
   PAN_WDDM_D3D12_CORE_CB_0022 = 0x0022,
   PAN_WDDM_D3D12_CORE_CB_0050 = 0x0050,
   PAN_WDDM_D3D12_CORE_CB_0062 = 0x0062,
};

/*
 * D3D12 回调传输的设备建立（实现在 pan_wddm_xport_d3d12.c）。参数的前五个与
 * pan_wddm_kmod_dev_create_from_rt 相同，另加核心层回调表与它的版本：
 *
 * h_rt_adapter   = D3D12DDIARG_OPENADAPTER.hRTAdapter.handle（pfnEscapeCb 第一实参）
 * h_rt_device    = D3D12DDIARG_CREATEDEVICE.hRTDevice.handle（设备回调表的第一
 *                  实参 + Escape 的 hDevice）
 * kt_callbacks   = const D3DDDI_DEVICECALLBACKS*（本传输经它调用的 15 个必备回调
 *                  任一为 NULL → 失败；建拆分配与上下文走核心层，不在其中）
 * adapter_callbacks = const D3DDDI_ADAPTERCALLBACKS*（可 NULL：只有 QueryAdapterInfo 用）
 * core_layer_callbacks = D3D12DDIARG_CREATEDEVICE 联合体里的那个指针
 *                  （const D3D12DDI_CORELAYER_DEVICECALLBACKS_XXXX*）
 * core_layer_version   = 枚举 pan_wddm_d3d12_core_cb_version 的取值，指明联合体里
 *                  取的是哪一版。四个版本以外、或指针为 NULL、或该版本有的项里有
 *                  NULL，都返回 NULL 并写一行原因
 *
 * 建与拆的次序：本函数建传输上下文 → 建 kmod 设备（0xC00 DEV_QUERY × 4 立即
 * 执行，经 pfnEscapeCb）→ 按硬件队列回调齐全与否处置设备状态。返回非 NULL 时
 * *out_xctx 给出传输上下文（必填：传 NULL 直接失败，否则无从释放）。拆除时先
 * pan_kmod_dev_destroy()，再 pan_wddm_xport_d3d12_ctx_free()——设备的内存释放之后
 * 才能释放传输上下文，次序与回调传输的 ctx_free 相同。
 */
struct pan_kmod_dev *
pan_wddm_kmod_dev_create_from_d3d12(void *h_rt_adapter, void *h_rt_device,
                                    const void *kt_callbacks,
                                    const void *adapter_callbacks,
                                    const void *core_layer_callbacks,
                                    uint32_t core_layer_version,
                                    void **out_xctx, uint32_t flags,
                                    const struct pan_kmod_allocator *allocator);

/* VM 时间线 = VM 懒建的一个 monitored fence + UMD 记账的点值，提交方每次提交把它
 * 推到新点。同一 VM 上可能有几个提交上下文，各组的执行顺序与提交顺序不一定相同，
 * 先执行完的组就先把读数推过别的组的较小的点，所以"到点 N"不代表"点 N 之前的
 * 提交全部完成"（DRM 时间线 syncobj 的语义，ref/linux/drm/dma-fence-chain.c 的
 * dma_fence_chain_signaled）。BO 的空闲因此不按它判，由提交方按每个上下文的提交
 * 栅栏记账（gallium/drivers/panfrost/pan_bo_sync.h）本后端不实现 BO 级的读写点
 * （panthor_kmod.h 的 attach/get_sync_point），op 表的 bo_wait 回失败并写原因。
 * panthor_kmod.h 的 vm_sync_* 由 pan_wddm_kmod.c 实现；PanVK 不调。取 fence 完整快照（懒建，
 * 只建一次）GPU 等/信号要三件套 {handle, cpu_va, gpu_va}；false = 建失败
 * （*out 已清零）。点值另走 panthor_kmod_vm_sync_lock/unlock。
 * 本函数（连同 panthor_kmod_vm_sync_handle）要拿 VM 锁：
 * 别在 vm_sync_lock…unlock 之间调（非递归锁，自锁死）。fence 建成后终生不换（TDR
 * 也不重建），所以在 lock 之前取一次快照即可（验收）。
 */
bool
pan_wddm_kmod_vm_sync_snapshot(struct pan_kmod_vm *vm, struct pan_wddm_fence *out);

/* 一批引用了这块 BO：BO 已让出给 VidMm 时记进本线程，本线程的下一次提交被拒
 * （pan_wddm_kmod_submit.c 的 pan_wddm_kmod_offered_submit_refused），日志写 BO 与
 * 分配句柄。BO 没有让出、或不是 WDDM 后端的 BO 时什么都不做。提交方在提交之前
 * 对批次引用的每块 BO 调一次；只是查询 BO 空闲的路径不要调，否则下一次无关的
 * 提交会被拒。 */
void
pan_wddm_kmod_note_offered_ref(struct pan_kmod_bo *bo);

/*
 * rk3588gpu-win：查本 VM 当前待同步的分页点（vm_bind 的 Map/MakeResident 记账，
 * 见 pan_wddm_kmod.c wddm_vm_record_paging_fence）。vm_bind 不再 CPU 等分页 fence
 * （WDK d3dukmdt.h：分页 fence 是"提交使用这些资源的命令之前"要同步
 * 点），提交路径（gallium csf_submit_batch / csf_init_context、PanVK
 * panvk_queue_submit_ioctl / init_subqueue）在 SubmitCommand 前调本函数、把分页点
 * 并进 GPU 侧等待（pan_wddm_fence_wait_from_gpu）PanVK bind 队列在 CPU 发
 * signal 前 CPU 等这个点（验收：GPU 队列 WBS 时可能先于 bind 查点）。
 *
 * true = 有点要等：*out_fence = 分页队列的 monitored fence 三件套（wddm_vm_create
 * 从 CreatePagingQueue 拿到的 hSyncObject / FenceValueCPUVirtualAddress，终生不变）、
 * *out_point = 待同步点（CPU 直读判过未完成）。false = 不用等（没有过分页，或
 * 已完成——不重复等；含 TDR 饱和，提交自身会 -ENODEV）*out_fence 已填、
 * *out_point 不动，调用方先清零即可直接并进"值 0 跳过"的等待集。无锁，别在
 * vm_sync_lock…unlock 之间调也没关系（不拿 VM 时间线的锁）。
 */
bool
pan_wddm_kmod_vm_paging_point(struct pan_kmod_vm *vm,
                              struct pan_wddm_fence *out_fence,
                              uint64_t *out_point);

/*
 * rk3588gpu-win：取这个 VM 的显式 VA 堆区间。进出同用：调用方先把
 * pan_kmod_vm_create 传的 va_start / va_range 填进 *io_start / *io_size，本
 * 函数在 VM 参与进程级共用预留（同一进程、同一适配器上所有 PanVK 逻辑设备
 * 共用一份向 VidMm 的整段预留）时改写成本 VM 分到的互不重叠的子区间；不参
 * 与（AUTO_VA、预留失败退回不预留、传输没有预留入口）时原样返回。
 * PanVK 建逻辑设备后用它初始化自己的 util_vma_heap（panvk_vX_device.c 里
 * 决定 VA 堆区间的那一处），多个逻辑设备的堆因此互不重叠。
 * 非 wddm 后端或 NULL 参数：什么都不改。
 */
void
pan_wddm_kmod_vm_explicit_va_range(struct pan_kmod_vm *vm, uint64_t *io_start,
                                   uint64_t *io_size);

/* ------------------------------------------------------------------------
 * 本设备的传输层有没有 reserve_gpu_virtual_address 入口。稀疏对象各占一段
 * 自己的 GPU 地址预留（见下面的 pan_wddm_kmod_bo_alloc_gpu_va），调用方要在
 * 报出稀疏绑定这类能力之前问这一项：没有入口的传输无法创建预留，也就不能做
 * 页表更新。回调传输在运行时没给 pfnReserveGpuVirtualAddressCb 时仍填有入口，
 * 由它回 PAN_WDDM_NT_ENTRY_ABSENT。
 *
 * NULL 与非 wddm 后端的 dev 回假。
 * ------------------------------------------------------------------------ */
bool
pan_wddm_kmod_dev_has_gpu_va_reserve(const struct pan_kmod_dev *dev);

/* ------------------------------------------------------------------------
 * 本设备建在哪种传输上（pan_wddm_xport.h 里的传输实例）。只读，按传输表的 kind
 * 项判断，表里没填（0）时回 OTHER，不调传输。
 *
 * 用途：各传输建上下文的前提不同，调用方据此决定能不能在任意时刻建自己的
 * 上下文。D3D12 的回调传输只在 D3D12 命令队列的区段内建得出上下文（区段外回
 * STATUS_INVALID_PARAMETER，见 pan_wddm_xport_d3d12.c），其余传输没有这一限制。
 *
 * NULL 与非 wddm 后端的 dev 回 PAN_WDDM_KMOD_XPORT_NONE；传输表由调用方自带
 * （离线传输 pan_wddm_offline.c、主机单测的假传输）时回
 * PAN_WDDM_KMOD_XPORT_OTHER。
 * ------------------------------------------------------------------------ */
enum pan_wddm_kmod_xport_kind {
   PAN_WDDM_KMOD_XPORT_NONE = 0,
   PAN_WDDM_KMOD_XPORT_KMT,    /* pan_wddm_xport_kmt：直调 D3DKMT* */
   PAN_WDDM_KMOD_XPORT_DXCORE, /* pan_wddm_xport_dxcore：Linux 来宾档 */
   PAN_WDDM_KMOD_XPORT_D3DDDI, /* pan_wddm_xport_d3dddi：D3D9/D3D11 回调 */
   PAN_WDDM_KMOD_XPORT_D3D12,  /* pan_wddm_xport_d3d12：D3D12 回调 */
   PAN_WDDM_KMOD_XPORT_OTHER,
};

enum pan_wddm_kmod_xport_kind
pan_wddm_kmod_dev_xport_kind(const struct pan_kmod_dev *dev);

/* ------------------------------------------------------------------------
 * 只有 GPU 地址的分配（平铺资源的身份分配，实现在 pan_wddm_kmod.c）。
 *
 * 建立一块 WDDM 分配并同时向 VidMm 预留一段 GPU 地址：[0, size 向上取整到
 * 64 KiB) 落在本进程的 GPU 地址空间里，由 VidMm 选址（BaseAddress 0）。
 * 分配不建 CPU 映射（PAN_KMOD_BO_FLAG_NO_MMAP）、不带可执行标志，BO 带
 * PAN_KMOD_BO_FLAG_GPU_VA_ONLY。
 *
 * 返回的 BO 只承载身份与地址：GPU 地址经 *out_va 给出，映射位置由调用方按
 * 块/段另算（页表更新见 rk3588gpu-win/docs/d3d11/optional/tile-gpuva/）。释放走
 * pan_kmod_bo_put：分配先销毁（VidMm 等已排队命令运行完），再按预留起点整段
 * Free，段内漏下的映射一起放掉。一段预留只属一块 BO，不跨资源。
 *
 * 失败返回 NULL，*out_va 为 0，并写一行原因：
 *   - 传输层没有 reserve_gpu_virtual_address 入口（回调为空）
 *   - VidMm 拒绝预留（size、nt、返回地址）
 *   - 分配建立失败（预留已放掉）。
 * ------------------------------------------------------------------------ */
struct pan_kmod_bo *
pan_wddm_kmod_bo_alloc_gpu_va(struct pan_kmod_dev *dev, uint64_t size,
                              uint64_t *out_va);

/* rk3588gpu-win：WDDM 分配句柄导入（实现在 pan_wddm_bo.c；pan_kmod.h 里
 * DRM 版 pan_kmod_bo_import 的 PAN_WDDM 变体——句柄是 D3DKMT 分配句柄不是 dmabuf fd，多带 size 与
 * 归属）。按句柄去重：同一 h_allocation 重复导入回同一个 pan_kmod_bo 并加引用
 * （dev->handle_to_bo + 锁，同 pan_kmod.c 的 DRM 分支； 定 3 禁按 hAllocation 开稠密
 * 数组），重复导入以首次的归属为准。放引用一律 pan_kmod_bo_put；最后一次放
 * 触发 bo_free、按归属销毁（owned=true 自有 = 创建方 → Deallocate2 按
 * h_rt_resource；false 借来 = 打开方 → 只 Unlock2，不销毁分配、不显式 Free
 * GPU VA）。h_allocation == 0 或 size == 0 → NULL 且不留表项。
 * 调用方须保证最后一次 pan_kmod_bo_put 落在运行时句柄仍有效时（自有：
 * hRTResource 未被运行时回收；借来：打开侧分配句柄未被运行时关），即
 * pfnDestroyResource 返回前（验收方案 4）。
 * 调用方是 gallium panfrost_bo_import（PAN_WDDM 分支）PanVK 的
 * pan_kmod_bo_import 调用点不受影响（PAN_WDDM 下仍早退回 NULL）。
 * flags 恒加 PAN_KMOD_BO_FLAG_IMPORTED；打开方能从分配私有数据判定"只能放在
 * 扫描段"时再加 PAN_KMOD_BO_FLAG_SCANOUT_ONLY（驻留管理按它取固定宽限期，
 * 自有导入改为借来时读同一个标志）分配的驻留归 D3D12 运行时管时再加
 * PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY（第一次映射不驻留）。 */
struct pan_kmod_bo *pan_kmod_bo_import_wddm(struct pan_kmod_dev *dev,
                                            uint32_t h_allocation, uint64_t size,
                                            bool owned, void *h_rt_resource,
                                            uint32_t flags);

/* 按共享句柄打开之后的导入：同 pan_kmod_bo_import_wddm 的借来档（flags 0），
 * 另外在同一段 handle_to_bo.lock 内决定这次是否新建 BO。新建时 *created 为真，
 * BO 改成打开档并记下这次打开的资源、键控互斥与同步对象三个句柄（最后一次放时
 * 关掉它们）同一分配本进程已经导入过时 *created 为假，回已有的 BO 并加引用，
 * 这次打开的三个句柄归调用方关。用途：两个线程同时打开同一共享资源时，不能在
 * 锁外按引用数猜哪一方是新建的（两方都可能读到 2，都把自己的打开关掉）。
 * 失败回 NULL，*created 为假，不留表项。 */
struct pan_kmod_bo *pan_kmod_bo_import_wddm_opened(struct pan_kmod_dev *dev,
                                                   uint32_t h_allocation,
                                                   uint64_t size,
                                                   uint32_t h_resource,
                                                   uint32_t h_keyed_mutex,
                                                   uint32_t h_sync_object,
                                                   bool *created);

/* 放弃一次自有导入对分配的归属，交还调用方。用途：pan_kmod_bo_import_wddm 以
 * owned=true 导入成功、下一步失败（例如 GPU VA 映射失败）时，调用方要整体按失败
 * 处理并自己收回这块分配（前端显式 Deallocate）不放弃的话，接着那次
 * pan_kmod_bo_put 会按 h_rt_resource 再销毁一次，同一分配销毁两次。
 * 只在调用方持有唯一引用、且这块 BO 是自有导入时改为借来（之后最后一次放只
 * Unlock2），回 true；还有别的引用（同一句柄的重复导入命中，分配仍在别处使用）
 * 或不是自有导入时不改，回 false，调用方仍然 put。判断在 handle_to_bo.lock 下做，
 * 与导入命中时加引用互斥。 */
bool pan_kmod_bo_disown_wddm(struct pan_kmod_bo *bo);

/* ------------------------------------------------------------------------
 * rk3588gpu-win：WDDM 分配句柄导入（实现在 pan_wddm_bo.c）。对外入口是本头的 pan_kmod_bo_import_wddm（实现在 pan_wddm_bo.c，
 * 负责按句柄去重 / 引用计数 / handle_to_bo 表）本函数是该入口
 * 构造层（库内调用点只有它，持 dev->handle_to_bo.lock 进入）。
 * 构造出的 BO：不调 create_allocation2，CPU 映射懒走 bo_mmap/Lock2（已
 * 证打开方可用），GPU VA 映射由调用方（gallium panfrost_bo_import 的 vm_bind
 * AUTO_VA）自己做。放引用一律 pan_kmod_bo_put，最后一次放触发 bo_free、按归属
 * 销毁：owned=true（创建方，自有）→ Deallocate2 按 h_rt_resource（参考
 * D3DDDICB_DEALLOCATE2：hResource 非 NULL 时运行时忽略句柄表）false（打开方，
 * 借来）→ 只 Unlock2，不销毁分配、不显式 Free GPU VA（VA 随运行时关打开侧分配
 * 回收，见 pan_wddm_kmod.c wddm_bo_free 注； 待裁⑥、 验收改）。
 * h_rt_resource 只在 owned 时读；重复导入以首次为准，归属参数忽略（同一进程
 * 对同一句柄混用两种归属是调用方错误）。
 */
struct pan_kmod_bo *
pan_wddm_kmod_bo_import(struct pan_kmod_dev *dev, uint32_t h_allocation,
                        uint64_t size, bool owned, void *h_rt_resource,
                        uint32_t flags);

/* 记下一次导入是哪一侧（自有 / 打开来的）。由本头两个导入入口共用的 bo_import_wddm_locked（实现在 pan_wddm_bo.c）
 * 在 handle_to_bo.lock 内、每次导入（首次构造与命中加引用都算）调用，在 BO 上累加
 * 两侧的计数（rt_lock 保护）。用途：同一进程打开自己建的分配时，运行时可能回同一
 * 个分配句柄，去重按首次的归属把 BO 当自有；记下"这块 BO 也被本进程打开过"之后，
 * 创建方销毁时 pan_wddm_kmod_dev_forget_rt_resource 交还归属，最后一次放只
 * Unlock2，不再拿运行时马上回收的 hRTResource 发 Deallocate2。 */
void
pan_wddm_kmod_bo_note_import(struct pan_kmod_bo *bo, bool owned);

/* 把自有导入的 BO 改为借来：origin 由 PAN_WDDM_BO_IMPORTED_OWNED 改为
 * PAN_WDDM_BO_IMPORTED_BORROWED，h_rt_resource 清空，最后一次放只 Unlock2、不销毁
 * 分配。不是自有导入（自建、借来、按 NT 句柄打开）时不改，回 false。对外入口是
 * 本头的 pan_kmod_bo_disown_wddm（实现在 pan_wddm_bo.c；在 handle_to_bo.lock 下核引用数后调本函数）。 */
bool
pan_wddm_kmod_bo_disown(struct pan_kmod_bo *bo);

/* 把刚构造的借来档 BO 改成打开档：origin 改为 PAN_WDDM_BO_IMPORTED_OPENED，记下
 * 这次打开的资源句柄（存进 h_rt_resource）与键控互斥、同步对象句柄，最后一次放
 * 依次关掉它们。只由本头的 pan_kmod_bo_import_wddm_opened（实现在 pan_wddm_bo.c）在
 * handle_to_bo.lock 内、BO 刚插槽时调用。 */
void
pan_wddm_kmod_bo_mark_opened(struct pan_kmod_bo *bo, uint32_t h_resource,
                             uint32_t h_keyed_mutex, uint32_t h_sync_object);

/* 改自有导入 BO 销毁时交给 Deallocate2 的运行时资源句柄（h_rt_resource）。
 * 用途：D3D10/11 交换链缓冲轮换身份（pfnRotateResourceIdentities）之后，运行时
 * 把每个运行时资源句柄关联的内核分配跟着轮换，Deallocate2 按 hResource 销毁的是
 * 该句柄"当前"关联的分配（开发板实测：销毁一个轮换过的槽时，内核关掉的是这个槽
 * 当时持有的分配，不是它建出来的那块）。所以 BO 换到哪个槽，就要按那个槽的
 * 句柄销毁。只改自有导入（PAN_WDDM_BO_IMPORTED_OWNED）且 h_rt_resource 非空的
 * BO：其余归属不按资源销毁，不改，回 false；不是 wddm 后端的 BO、NULL 同样回
 * false。调用方持有 BO 的引用，与最后一次放不会并发。 */
bool
pan_wddm_kmod_bo_set_rt_resource(struct pan_kmod_bo *bo, void *h_rt_resource);

/* 读自有导入 BO 当前的销毁句柄（h_rt_resource）。不是带句柄的自有导入、不是
 * wddm 后端的 BO 或 NULL 时回 NULL。轮换时按它找出运行时把哪个槽的句柄关联到
 * 这块分配上（见 d3d10umd 的 RotateIdentity.h）。 */
void *
pan_wddm_kmod_bo_rt_resource(const struct pan_kmod_bo *bo);

/* 运行时即将回收运行时资源句柄 h_rt_resource（D3D10/11 前端在一个自有共享槽的
 * DestroyResource 返回之前调）把仍以它为销毁句柄的自有 BO 改为按句柄表销毁
 * （h_rt_resource 置空、摘出链表），每块写一行（对象、句柄、分配，限频）。这些
 * BO 是本槽销毁之后仍活着的：拷贝式轮换后留在别的槽里的，或还有别处引用、
 * 最后一次放晚于本槽销毁的。不改的话它们最后一次放时按已回收（可能已被新资源
 * 复用）的句柄发 Deallocate2。回改了的块数；不是 wddm 后端、NULL 回 0。 */
unsigned
pan_wddm_kmod_dev_forget_rt_resource(struct pan_kmod_dev *dev, void *h_rt_resource);

/* ------------------------------------------------------------------------
 * rk3588gpu-win：分配日志的属主与重命名位（实现在 pan_wddm_kmod.c）。
 *
 * 每个 BO 对应一条登记记录（pan_wddm_umdetw），记录里就是负载的六个字段。
 * 建分配与导入分配成功后自动登记（事件 1，属主 0，用途按当时的 BO 标签）
 * 释放时自动解除（事件 3）。本组函数改属主与 Renamed 位，有变化时打"事件 3
 * （旧值）+ 事件 1（新值）"：
 *   - 属主非 0（= D3D 资源句柄）时 Semantic 恒 0；
 *   - 属主 0 时 Semantic 按 BO 标签取（pan_wddm_kmod.c 的用途表）
 *   - 标签改成 BO 缓存用途时属主与 Renamed 位一起清 0（进缓存的 BO 不再属于
 *     哪个资源）。
 * 语义与负载格式见 rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"用户态驱动的分配日志"。
 *
 * 只对 wddm 后端的 dev 生效：别的后端、NULL dev、NULL bo 直接返回。
 */

/* 设属主。renamed = 这是某个资源重命名出来的新实例（置负载的 Renamed 位；
 * 只有 pan_resource.c 的换 BO 路径传 true）。 */
void
pan_wddm_kmod_bo_set_owner(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                           uint64_t h_d3d, bool renamed);

/* 读属主（0 = 内部分配，或不是 wddm 后端的 BO）。换 BO 时新 BO 要继承它。 */
uint64_t
pan_wddm_kmod_bo_owner(const struct pan_kmod_dev *dev,
                       const struct pan_kmod_bo *bo);

/* ------------------------------------------------------------------------
 * rk3588gpu-win：BO 级让出与收回（实现在 pan_wddm_kmod.c）。
 * 设计依据  / 的 U2 与决策。
 *
 * 让出 = 先丢常驻的整 BO `Lock2` 映射，再按分配句柄调传输层
 * `offer_allocations`（`D3DKMT_OFFERALLOCATIONS` / 回调 `D3DDDICB_
 * OFFERALLOCATIONS2`）。优先级由调用方给：BO 缓存钩子传
 * `D3DKMT_OFFER_PRIORITY_LOW`（内容可重画），资源级让出把运行时给的优先级
 * 原样传下来。Flags 恒 0：带映射的分配 VidMm 回 `0xC000000D`
 * 无标志的让出成功
 *
 *
 * 收回 = 调传输层 `reclaim_allocations`（`D3DKMT_RECLAIMALLOCATIONS2` / 回调
 * `D3DDDICB_RECLAIMALLOCATIONS3`）。返回 0 或 `STATUS_PENDING` 都按已受理处理，
 * 两者都带回内容结果；只有 `STATUS_PENDING` 时出参的分页 fence 是内核写的，单调
 * 并进 BO 所在 VM 的 `paging_pending`，返回 0 时不记点（原因见
 * pan_wddm_kmod_bo_reclaim 的注释）。提交前在 GPU 上等的接线由
 * `pan_wddm_kmod_vm_paging_point` 提供（pan_csf.c 的等待集读它）。
 *
 * 三条调用方必须守的约定：
 *   1. 让出前，引用该 BO、还没提交的批次要先提交。kmod 看不到批次，这一条由
 *      调用方（BO 缓存只在没有引用的 BO 上做）保证。
 *   2. 让出在调传输层之前就 Unlock2 并清掉自己缓存的映射，所以先前经
 *      pan_kmod_bo_mmap 拿到的 CPU 指针一律失效，让出成功与失败都一样。调用方
 *      必须在让出之后无条件清 panfrost 的 `bo->ptr.cpu`；失败后再用
 *      CPU 要重新 mmap，成功后还要先收回。GPU 侧两种结果都能仍然用。
 *   3. 收回前不允许把 BO 放进提交：写进批次后提交会被拒绝，日志写出 BO、分配
 *      句柄与原因。
 *
 * 重复让出 = 直接算成功、不再调内核；没让出就收回 = 直接算成功（OK）、不再调
 * 内核；让出中又被 mmap = 先收回再映射（内容可能已丢弃，只有 BO 缓存那条路径
 * 能分辨，见）。非 wddm 后端的 dev / NULL 参数一律按失败或 OK 给出，
 * 不调内核。
 */

/* 收回的结果。取值与 D3DDDI_RECLAIM_RESULT 相同（传输层原样回填），
 * 方便调用方直接照 DDI 的三态判 [SDK: shared/d3dukmdt.h 的 D3DDDI_RECLAIM_RESULT]：
 * OK = 内容完好；DISCARDED = VidMm 已丢弃内容；NOT_COMMITTED = 分配已无提交量
 * [推断]。收回失败单列一项，此时 BO 仍算已让出。 */
enum pan_wddm_kmod_reclaim_result {
   PAN_WDDM_KMOD_RECLAIM_OK = 0,
   PAN_WDDM_KMOD_RECLAIM_DISCARDED = 1,
   PAN_WDDM_KMOD_RECLAIM_NOT_COMMITTED = 2,
   PAN_WDDM_KMOD_RECLAIM_FAILED = 3,
};

/* 只改状态时的让出结果：NEW = 这次刚变成已让出；ALREADY = 本来就让出；FAILED =
 * 参数不合法或不是 WDDM 后端。取值只为让调用方区分要不要回滚。 */
enum pan_wddm_kmod_offer_mark_result {
   PAN_WDDM_KMOD_OFFER_MARK_NEW = 0,
   PAN_WDDM_KMOD_OFFER_MARK_ALREADY = 1,
   PAN_WDDM_KMOD_OFFER_MARK_FAILED = 2,
};

/* true = 让出成功（含"重复让出"）。false 只表示分配本身没让出（参数不合法、设备
 * 移除、运行时没给回调等）GPU 与 CPU 仍可仍然使用，调用方仍然渲染。但 kmod 已
 * 在让出之前 Unlock2 并清了自己的映射，所以调用方仍要在让出之后无条件清 panfrost
 * `bo->ptr.cpu`，失败后再用 CPU 要重新 mmap。
 *
 * priority = 让出优先级，取值 1～4（`D3DKMT_OFFER_PRIORITY_LOW` 到
 * `_MAXIMUM`）BO 缓存钩子传 LOW，应用的让出把运行时给的优先级原样传下来。
 * 越界值由传输层（回调传输）或 VidMm（KMT 传输）拒绝并写原因。 */
bool
pan_wddm_kmod_bo_offer(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                       unsigned priority);

/* 收回一个已让出的 BO。结果交给调用方：丢弃时内容按无效处理（不要回读）。
 * STATUS_PENDING 也按已受理处理，内容结果和 fence 有效，BO 不再算已让出；
 * 返回 0 时只有内容结果有效，出参 fence 不记。
 * 真正的失败（含没有 VM 可记分页点）才保持已让出，调用方按"内容已丢弃"处理最
 * 安全——内容可能与 VidMm 的换入赛运行。 */
enum pan_wddm_kmod_reclaim_result
pan_wddm_kmod_bo_reclaim(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo);

/* 让出已经在别处做过、只更新 BO 状态时的结果。NEW = 这次从"没让出"变成"已让出"；
 * ALREADY = 本来就让出，状态不变；FAILED = 参数不合法或不是 WDDM 后端。
 *
 * 与 pan_wddm_kmod_bo_offer 的差别只在不再调 offer_allocations：D3D12 的应用级让出
 * 由前端直调运行时的核心层回调，VidMm 那一侧已经处理过。丢映射与置状态位相同。
 * 调用方在后续步骤失败时按 NEW 回滚（调 pan_wddm_kmod_bo_mark_reclaimed）。 */
enum pan_wddm_kmod_offer_mark_result
pan_wddm_kmod_bo_mark_offered(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo);

/* 收回已经在别处做过、只更新 BO 状态：清已让出位。没让出就收回算成功、不改状态。
 * 不记 VM 的分页点：D3D12 的收回栅栏属于运行时分页队列，与 kmod 自己的内核分页
 * 队列不是同一个对象。参数不合法或不是 WDDM 后端时回 false 并写原因。 */
bool
pan_wddm_kmod_bo_mark_reclaimed(struct pan_kmod_dev *dev,
                                struct pan_kmod_bo *bo);

/* ------------------------------------------------------------------------
 * rk3588gpu-win：BO 缓存的可驱逐钩子（实现在 pan_wddm_kmod.c）。
 * 设计依据  // 的 U3。
 *
 * `pan_kmod_ops` 的 `bo_make_evictable` 接成"不小于阈值才让出"，
 * `bo_make_unevictable` 接成  的收回：收回 OK / DISCARDED /
 * NOT_COMMITTED 时回 true（BO 可用，丢弃时内容按无效处理），收回失败回 false
 * （BO 缓存的取出路径随即 panfrost_bo_free 这块 BO）。
 *
 * 阈值：环境变量 `PAN_WDDM_OFFER_MIN_BYTES`，单位字节，收十进制与 `0x`
 * 十六进制；缺省 1 MiB；设 `0` 表示不让出（回退开关）。每次判定读一次，
 * 设了之后下一次 BO 缓存放入就生效。取值与日志见模块文档
 * rk3588gpu-win/docs/d3d-umd/resources/offer-reclaim/README.md 的"BO 缓存的可驱逐钩子"。
 */

/* 让出与收回的计数器。上板时取两次差值判读。多个线程同时改，计数偶有偏差
 * （不加锁，同  的日志计数）。 */
struct pan_wddm_kmod_offer_stats {
   uint64_t offered;        /* 让出成功（含重复让出） */
   uint64_t offer_failed;   /* 让出被拒或失败，按"没让出"处理 */
   uint64_t offer_skipped;  /* 没发让出：小于阈值，或阈值为 0 */
   uint64_t reclaimed;      /* 收回成功、内容完好 */
   uint64_t discarded;      /* 收回回 DISCARDED / NOT_COMMITTED，内容按无效处理 */
   uint64_t reclaim_failed; /* 收回失败，调用方释放这块 BO */
   uint64_t reclaim_pending; /* 所有 BO 级收回中的 STATUS_PENDING 次数 */
   /* 收回成功但不是 STATUS_PENDING、出参分页栅栏值却不为 0 的次数：这个值不是
    * 内核写的（32 位运行时交回栈上的残留值），不记成分页点 */
   uint64_t reclaim_fence_ignored;
};

/* 读当前的让出阈值（字节）。0 = 不让出。不是 wddm 后端也有意义：这里只解析
 * 环境变量，不看设备。 */
uint64_t
pan_wddm_kmod_offer_min_bytes(void);

/* 读计数器快照。单测与上板诊断用。 */
void
pan_wddm_kmod_offer_stats_get(struct pan_wddm_kmod_offer_stats *out);

/* ------------------------------------------------------------------------
 * 导入共享分配的驻留管理。
 *
 * 受管对象只有"另一进程建、本进程打开的分配"（kmod 侧 origin 为
 * PAN_WDDM_BO_IMPORTED_BORROWED / _OPENED 的 BO）。设备级只对回调传输建出的
 * 设备启用（pan_wddm_kmod_dev_create_from_rt，即 D3D11 与 D3D9 前端）PanVK 的
 * KMT 设备与 D3D12 的回调传输不启用：它们不调这套修剪入口，也没有对应的
 * 提交记账，启用后会逐出仍在用的分配。设计、判定次序与日志见
 * rk3588gpu-win/docs/umd-common/kmod-win/device-memory/design.md 的"导入共享分配的驻留管理"。
 * ------------------------------------------------------------------------ */

/*
 * 一批引用了这块 BO。point 是本批的实际信号点（调用方在 VM 同步锁内取得）。
 * 受管 BO 记一次引用、移到 LRU 最新一端；不在驻留名单上或正在逐出的对象只标
 * `resident_pending`，不调内核。重新驻留由调用方随后仍在 VM 同步锁内经
 * `pan_wddm_kmod_resid_resolve_ref` 落实。不受管的 BO、非 wddm 后端、没启用驻留
 * 管理的设备：什么都不做。
 *
 * 返回 false = 参数不合法；对象正在注销时回 true。本函数不调内核，也不加对象
 * 引用，所以本批在记引用期间不可能因重新驻留失败而被拒。
 */
bool
pan_wddm_kmod_note_resid_ref(struct pan_kmod_dev *dev, struct pan_kmod_bo *bo,
                             uint64_t point);

/*
 * 落实上面记录的引用：对带 `resident_pending` 或已不在驻留名单上的受管 BO 做一次
 * `MakeResident`，返回的分页栅栏值并入该 BO 所在 VM 的分页点（提交路径随后的 GPU
 * 等待覆盖它）。调用方在 VM 同步锁内、提交之前调它；内核调用在 resid 的
 * `ops_lock` 内，驻留回调不取 VM 同步锁（锁序：VM 同步锁 → `ops_lock` → 状态
 * 锁）。返回 false = 重新驻留失败，含它的批次不能提交
 * （原因已写）。不受管的 BO、非 wddm 后端、没启用驻留管理的设备：回 true。
 */
bool
pan_wddm_kmod_resid_resolve_ref(struct pan_kmod_dev *dev,
                                struct pan_kmod_bo *bo);

/*
 * 本批的记录引用全部做完之后调一次：取一次显存预算样本（每秒最多一次）并按老化
 * 规则逐出。调用方在 VM 同步锁**释放之后**（`csf_submit_batch` 的
 * `csf_wddm_submit_finish` 之后）老化读已完成值只用 `pan_wddm_fence_read`，逐出
 * 内核调用在 `ops_lock` 内，都不需要 VM 同步锁；占住那把锁做 VidMm 调用会挡住
 * 其他提交。没启用驻留管理时什么都不做。
 */
void
pan_wddm_kmod_resid_age_batch(struct pan_kmod_dev *dev);

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM */
