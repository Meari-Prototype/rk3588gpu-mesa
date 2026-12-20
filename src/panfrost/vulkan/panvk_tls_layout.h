/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-TESS-TLS

/*
 * rk3588gpu-win：TLS（线程栈）的尺寸与按核分区的换算，以及两个环境变量的解析。只依赖
 * 标准头，主机单测直接包含本文件。
 *
 * TLS 是命令池共用的一块缓冲（csf/panvk_vX_cmd_buffer.c 的 emit_tls），布局由
 * 硬件决定：
 *   - 按核号分区。核号为 c 的着色器核用第 c 个分区，分区起点 = 基址 + c × 分区
 *     大小。核号取 shader_present 的位号，本板是 0、2、16、18。整块因此按核号
 *     范围（最高位号 + 1 = 19）分配，中间没有核的分区不会被访问。
 *   - 分区大小 = 每线程栈 × 每核 TLS 实例数。每线程栈是着色器 tls_size 按 16 字节
 *     对齐后取 2 的幂（与 libpanfrost 的 pan_get_total_stack_size 相同）。这个数
 *     只能有一个来源：描述符的 TLS Size 字段按上面的编码（16 << shift）交给硬件，
 *     整块分配也按同一个数算（panvk_tls_stack_shift／panvk_tls_decode_stack_bytes）。
 *     两处各写一份公式、差一档（每线程 8 KiB 与 16 KiB），末尾的核号（本板 16、18）
 *     分区就整个落在块外，第一个访问线程栈的线程写进没有映射的页 [开发板实测：
 *     页错误报在 18 号核，地址正好是块基址 + 18 × 分区大小 + 线程槽 144 × 16，
 *     即最后一个核号分区内栈偏移 0 的第一次访存]。
 *   - 分区内是 packed 寻址（pan_emit_tls 固定选它）：每 16 字节一行，一行里依次放
 *     各线程槽的这 16 字节。栈偏移 o、线程槽 t 的地址是
 *     分区起点 + (o / 16) × 实例数 × 16 + t × 16 + o % 16 [推断]。
 *
 * 每核 TLS 实例数决定分区大小，进而决定整块的大小，不影响着色器算出的栈偏移。
 * 取法与上游 panvk 的 emit_tls 相同：libpanfrost 的 pan_query_thread_tls_alloc，
 * v10 起没有 THREAD_TLS_ALLOC 寄存器，取每核最大线程数（THREAD_MAX_THREADS，
 * 本板 2048）。每线程 8 KiB 栈时整块 8 KiB × 2048 × 19 = 304 MiB。
 *
 * 实例数只按这一种取法，不多分余量，理由有两条：
 *   - 硬件按每核最大线程数分区有开发板实测支持：把计算作业限定在 16 号核上
 *     （pan_compute_core_mask，内核建组行 `masks c 10000`）、用 2048 个实例运行
 *     细分组，没有读线程栈的页错误；硬件若按更多的实例分区，16 号核的分区起点在
 *     块基址 + 256 MiB 处，按 2048 个实例分配的 152 MiB 那块必然越界。0 号核加
 *     2048 个实例同样没有页错误。曾按两次越过地址窗口的读页错误（0x2020C6C00、
 *     0x2020C3000）推断硬件按 4096 个实例分区，这条推断由上面的运行否定，那两个
 *     地址的来由未查明。
 *   - 块按命令池分配并保留到命令池重置或销毁，多分一倍就多占一倍：按 2 倍分配时，
 *     32 位进程在一块 608 MiB 存活期间再建一块，D3DKMTCreateAllocation2 回
 *     0xC01E0100（开发板实测，同样时序的 64 位进程不失败）。
 *
 * RK_VK_TLS_INSTANCES_PER_CORE 只供开发板上对照，不设时按上面的取法。
 */

#ifndef PANVK_TLS_LAYOUT_H
#define PANVK_TLS_LAYOUT_H

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* RK_VK_TLS_INSTANCES_PER_CORE 接受的上限。65536 个实例乘 4 KiB 栈与 19 个核号
 * 已超过 4 GiB 的 GPU 地址窗口，更大的值没有意义 */
#define PANVK_TLS_INSTANCES_ENV_MAX 65536u

/* 描述符里每线程栈的编码。LOCAL_STORAGE 的 TLS Size 字段只有 5 位，存的是
 * 「16 字节为单位的 2 的幂」的对数（genxml/v10.xml 的 TLS Size，取法见 libpanfrost
 * 的 pan_get_stack_shift），硬件按 16 << shift 给每个线程排栈、按
 * 每线程栈 × 每核实例数 分区。整块 TLS 必须按同一个数分配：两个各写一份的公式只要
 * 差一档，硬件给末尾几个核号排的栈就落到块外——本板每核 2048 个实例、核号 19 个，
 * 差一档（每线程 8 KiB 与 16 KiB）就是整块差 304 MiB、16 与 18 号核的分区起点差
 * 256 MiB，而核 18 正是 core_id_range 的最后一个核，它一访问线程栈就写在块尾之后
 * （页错误的状态里报的就是 18 号核）。 */
static inline unsigned
panvk_tls_stack_shift(uint32_t tls_size)
{
   if (tls_size == 0)
      return 0;

   /* ceil(tls_size / 16) 用 64 位算：tls_size 取到编译器上限（Bifrost 的
    * BI_VALHALL_TL_MAX_SIZE，1 << 31）时 32 位的 tls_size + 15 会绕回 */
   const uint64_t units = ((uint64_t)tls_size + 15u) >> 4;
   unsigned shift = 0;

   while ((uint64_t)1u << shift < units)
      shift++;

   return shift;
}

/* 编码还原出的每线程字节数：16 << shift。分配与描述符都以它为准，两者必须是同一个
 * 数（emit_tls 里断言）。shift 超过 27 时 16 << shift 超出 32 位，取描述符能表达的
 * 最大一档 2 GiB；编译器不会产出那么大的 tls_size，这一支只为不绕回成 16 字节 */
static inline uint32_t
panvk_tls_decode_stack_bytes(unsigned shift)
{
   if (shift > 27)
      return 1u << 31;

   return 16u << shift;
}

/* 每线程栈的字节数：tls_size 按 16 字节对齐后取 2 的幂；tls_size 为 0 时为 0
 * （描述符的 TLS Size 也是 0，即没有 TLS）。与描述符编码（pan_get_stack_shift 的
 * 16 << shift）逐值相同，也与 pan_get_total_stack_size 的每线程部分相同，单测逐值
 * 对照 */
static inline uint32_t
panvk_tls_stack_bytes(uint32_t tls_size)
{
   if (tls_size == 0)
      return 0;

   return panvk_tls_decode_stack_bytes(panvk_tls_stack_shift(tls_size));
}

/* 一块 block_bytes 的 TLS 装不装得下按描述符编码排出的布局：每核实例数 × 核号范围
 * 个分区，每个分区是每线程栈 × 每核实例数。单测逐档核它，emit_tls 在交出块之前也
 * 核一次——差一档时末尾的核号就落在块外 */
static inline bool
panvk_tls_layout_covers(uint64_t block_bytes, unsigned stack_shift,
                        uint32_t instances, uint32_t core_id_range)
{
   return block_bytes >=
          (uint64_t)panvk_tls_decode_stack_bytes(stack_shift) *
             (uint64_t)instances * (uint64_t)core_id_range;
}

/* 分配 TLS 时用的每核实例数：override 是 RK_VK_TLS_INSTANCES_PER_CORE 的取值，
 * 非 0 时用它；为 0 时用 thread_tls_alloc，即 libpanfrost 的
 * pan_query_thread_tls_alloc，各架构相同，与上游 panvk 一致，见文件头 */
static inline uint32_t
panvk_tls_instances_per_core(uint32_t override, uint32_t thread_tls_alloc)
{
   return override ? override : thread_tls_alloc;
}

/* 一个核号的分区大小。按 64 位算，超大的覆盖值不会绕回 */
static inline uint64_t
panvk_tls_core_stride(uint32_t stack_bytes, uint32_t instances)
{
   return (uint64_t)stack_bytes * instances;
}

/* 整块 TLS 的字节数 = 分区大小 × 核号范围 */
static inline uint64_t
panvk_tls_total_size(uint32_t stack_bytes, uint32_t instances,
                     uint32_t core_id_range)
{
   return panvk_tls_core_stride(stack_bytes, instances) * core_id_range;
}

/* 核号 core 的分区 [*start, *end) */
static inline void
panvk_tls_core_region(uint64_t base, uint32_t stack_bytes, uint32_t instances,
                      uint32_t core, uint64_t *start, uint64_t *end)
{
   uint64_t stride = panvk_tls_core_stride(stack_bytes, instances);

   *start = base + stride * core;
   *end = *start + stride;
}

/* 整块 TLS 装不装得进 GPU VA 堆的最大空洞。largest_free 是
 * util_vma_heap_get_max_free_continuous_size 的返回值：分配要连续的一块，可用总量
 * 虽然更多，分成几段就分配不出来（开发板上出错时可用 2.65 GiB、最大空洞 1.66 GiB，
 * 而要的那块是 2.4 GiB） */
static inline bool
panvk_tls_fits(uint64_t size, uint64_t largest_free)
{
   return size != 0 && size <= largest_free;
}

/* largest_free 里放得下的每线程栈（2 的幂，与 panvk_tls_stack_bytes 同一口径：
 * 硬件只认 16 字节 × 2^shift）。返回值小于 16 时是 0，表示连最小的一档都放不下。
 *
 * 这个数只用来写诊断行与单测：每核实例数是硬件决定的（见文件头），不能拿它换
 * 更小的块——硬件按每核最大线程数分区，实例数少了两个线程槽就会落在同一处。 */
static inline uint32_t
panvk_tls_max_stack_bytes(uint32_t instances, uint32_t core_id_range,
                          uint64_t largest_free)
{
   const uint64_t per_stack = (uint64_t)(instances ? instances : 1) *
                              (uint64_t)(core_id_range ? core_id_range : 1);
   const uint64_t fits = largest_free / per_stack;
   uint32_t stack = 16;

   if (fits < 16)
      return 0;

   while ((uint64_t)stack * 2 <= fits && stack < (1u << 30))
      stack <<= 1;

   return stack;
}

/* 整块 TLS 超过 VA 堆最大空洞时的诊断行。通用的分配失败行只写请求的总字节数
 * （"Command pool shared TLS needs 0x98000000 bytes"），读不出这个数是哪几项乘出来
 * 的；这里把每核实例数、核号范围、每线程栈与最大的着色器 tls_size 一并写出，并把
 * 这次拒绝与"可恢复"的语义写清：只有这一个命令缓冲以 VK_ERROR_OUT_OF_DEVICE_MEMORY
 * 结束，池里已有的块与之后更小的需求不受影响。shader_tls_size 是栈取整之前的字节数 */
static inline int
panvk_tls_format_refusal(char *buf, size_t buf_size, uint32_t stack_bytes,
                         uint32_t instances, uint32_t core_id_range,
                         uint32_t shader_tls_size, uint64_t size,
                         uint64_t largest_free)
{
   return snprintf(buf, buf_size,
                   "panvk: out of device memory: Command pool shared TLS needs "
                   "0x%" PRIx64 " bytes = %u instances per core (the hardware "
                   "partition count; the TLS descriptor carries no instance "
                   "count, only the stack encoding) x %u core ids "
                   "x %u bytes per thread (the largest shader tls_size of this "
                   "command buffer is %u bytes, rounded up to a power of two); "
                   "the GPU VA heap's largest free block is 0x%" PRIx64
                   " bytes, so this command buffer ends with "
                   "VK_ERROR_OUT_OF_DEVICE_MEMORY instead of asking for a block "
                   "that cannot be allocated",
                   size, instances, core_id_range, stack_bytes, shader_tls_size,
                   largest_free);
}

/* 把一个 TLS 地址按文件头的 packed 布局拆成核号、栈偏移与线程槽，供排障换算
 * 页错误地址。addr 在基址之下时返回 false */
struct panvk_tls_location {
   uint64_t core;
   uint64_t stack_offset;
   uint64_t thread;
};

static inline bool
panvk_tls_locate(uint64_t base, uint64_t addr, uint32_t stack_bytes,
                 uint32_t instances, struct panvk_tls_location *loc)
{
   uint64_t stride = panvk_tls_core_stride(stack_bytes, instances);
   uint64_t row_bytes = (uint64_t)instances * 16;

   if (addr < base || stride == 0)
      return false;

   uint64_t offset = addr - base;
   uint64_t in_core = offset % stride;

   loc->core = offset / stride;
   loc->stack_offset = (in_core / row_bytes) * 16 + in_core % 16;
   loc->thread = (in_core % row_bytes) / 16;
   return true;
}

/* ---- WLS（工作组共享内存）----------------------------------------------------
 *
 * WLS 与 TLS 是同一类按核分区：核号为 c 的着色器核用第 c 个分区，分区起点 =
 * 基址 + c × 分区大小，分区大小 = 每工作组的共享内存（硬件口径）× 每核实例数，
 * 整块按核号范围（最高位号 + 1）分配。区别在编码与来源：
 *   - 来源是着色器报的 wls_size（nir 的 shared_size），每个作业按 pan_calc_wls_instances
 *     定实例数，一块 WLS 只给一次派发用（csf/panvk_vX_cmd_dispatch.c），复用见
 *     panvk_va_budget.h 的环；
 *   - 描述符的 WLS Size Scale 字段存 logbase2(按 2 的幂取整后的每工作组字节数) + 1，
 *     硬件按 1 << (scale - 1) 得回每工作组的字节数；WLS Instances 字段是 log2，
 *     硬件按 2^字段 得回每核实例数（genxml/v10.xml 的 LOCAL_STORAGE）。
 * 两个字段都是「取整之后」的数，所以分配必须按取整后的数算，而且一个核号都不能少：
 * 与 TLS 一样，少了末尾的核号时那个分区整个落在块外，第一个访问共享内存的线程就
 * 写在没映射的页上（本板报在 18 号核）。分配侧的 32 位乘同样是危险的一侧：
 * libpanfrost 的 pan_calc_total_wls_size 用 unsigned 相乘，乘积超过 4 GiB 时截断，
 * 截断后的块照样发到 GPU 上。本文件的换算一律按 64 位算，派发路径在交出块之前
 * 用 panvk_wls_layout_covers 再核一次（与 TLS 的 panvk_tls_layout_covers 同口径）。
 */

/* 诊断行里各核分区的缓冲上界。核号取 shader_present 的位号，上限 64 个位；每段
 * "core 63 [0x<16 位>, 0x<16 位>)" 最多 52 字符，留 64 一个核号。诊断函数里断言核数
 * 不超过这个上界，缓冲用固定大小的数组（VLA 虽是 clang 扩展，MSVC cl 编不过） */
/* 拒绝行的缓冲上界。格式里每一项都写成因，最长的两条（TLS 与 WLS）都在 600 字节
 * 上下：512 会把尾巴截掉（测试里按原文逐字比对，截断即失败），这里留足余量 */
#define PANVK_REFUSAL_LINE_MAX    768u

#define PANVK_DIAG_MAX_CORES      64u
#define PANVK_DIAG_REGION_CHARS   64u

/* 每工作组的共享内存按硬件口径取整：不小于 128 字节、取 2 的幂。与 libpanfrost 的
 * pan_wls_adjust_size 在 [1, 2^30] 里逐值相同（单测对照）；两档不同，都不在硬件
 * 能遇到的范围：
 *   - wls_size 为 0 时这里返回 0（没有共享内存），那边返回 128（它没有 0 这一档）；
 *   - wls_size 超过 2^30 时这里停在 2^30（再大描述符的 WLS Size Scale 字段放不下，
 *     见下面的 covers），那边继续进位到 2^31 以上，编码时绕回。 */
static inline uint32_t
panvk_wls_adjusted_size(uint32_t wls_size)
{
   if (wls_size == 0)
      return 0;

   uint32_t size = 128;

   while (size < wls_size && size < (1u << 30))
      size <<= 1;

   return size;
}

/* 硬件从 WLS Instances 字段读出的每核实例数。字段是 log2（5 位），所以硬件用的是
 * 2^floor(log2(instances))：实例数不是 2 的幂时硬件按少的那一侧分区，分配按多的
 * 那一侧，安全方向是分配多、硬件少。0 个实例返回 0（没有共享内存） */
static inline uint32_t
panvk_wls_encoded_instances(uint32_t instances)
{
   uint32_t encoded = 1;

   if (instances == 0)
      return 0;

   while (encoded <= (instances >> 1))
      encoded <<= 1;

   return encoded;
}

/* 一个核号分区的字节数：每工作组共享内存（取整后）× 每核实例数。按 64 位算 */
static inline uint64_t
panvk_wls_core_stride(uint32_t wls_size, uint32_t instances)
{
   return (uint64_t)panvk_wls_adjusted_size(wls_size) * (uint64_t)instances;
}

/* 整块 WLS 的字节数 = 分区大小 × 核号范围 */
static inline uint64_t
panvk_wls_total_size(uint32_t wls_size, uint32_t instances,
                     uint32_t core_id_range)
{
   return panvk_wls_core_stride(wls_size, instances) * (uint64_t)core_id_range;
}

/* 一块 block_bytes 的 WLS 装不装得下描述符给硬件排出的布局。参数是两个「描述符
 * 口径」的数，不是着色器报的原值：
 *   - wg_bytes_encoded：pan_wls_adjust_size(wls_size)，pan_emit_tls 写进 WLS Size
 *     Scale 的就是它的 log2（硬件按 1 << (scale - 1) 得回它）；
 *   - instances_encoded：WLS Instances 字段的 log2 还原值（panvk_wls_encoded_instances），
 *     硬件按它分区。
 * 派发路径在交出池里的块之前核一次：池里的槽只增不减，正常路径必然覆盖；这一支
 * 防的是分配用了着色器的原值或别的取整（描述符说取整后的、分配按原值算），那正是
 * 末尾核号落在块外的形状（TLS 一侧同样的检查见 panvk_tls_layout_covers） */
static inline uint64_t
panvk_wls_layout_bytes(uint64_t wg_bytes_encoded, uint32_t instances_encoded,
                       uint32_t core_id_range)
{
   return wg_bytes_encoded * (uint64_t)instances_encoded *
          (uint64_t)core_id_range;
}

static inline bool
panvk_wls_layout_covers(uint64_t block_bytes, uint64_t wg_bytes_encoded,
                        uint32_t instances_encoded, uint32_t core_id_range)
{
   return block_bytes >=
          panvk_wls_layout_bytes(wg_bytes_encoded, instances_encoded,
                                 core_id_range);
}

/* 核号 core 的 WLS 分区 [*start, *end) */
static inline void
panvk_wls_core_region(uint64_t base, uint32_t wls_size, uint32_t instances,
                      uint32_t core, uint64_t *start, uint64_t *end)
{
   const uint64_t stride = panvk_wls_core_stride(wls_size, instances);

   *start = base + stride * (uint64_t)core;
   *end = *start + stride;
}

/* 把一个 WLS 地址拆成核号、分区内的实例号与实例内的偏移，供排障换算页错误地址
 * （与 panvk_tls_locate 同一用途）。addr 在基址之下或分区为 0 时返回 false */
struct panvk_wls_location {
   uint64_t core;
   uint64_t instance;
   uint64_t inner;
};

static inline bool
panvk_wls_locate(uint64_t base, uint64_t addr, uint32_t wls_size,
                 uint32_t instances, struct panvk_wls_location *loc)
{
   const uint64_t stride = panvk_wls_core_stride(wls_size, instances);
   const uint64_t per_wg = panvk_wls_adjusted_size(wls_size);

   if (addr < base || stride == 0 || per_wg == 0)
      return false;

   const uint64_t offset = addr - base;
   const uint64_t in_core = offset % stride;

   loc->core = offset / stride;
   loc->instance = in_core / per_wg;
   loc->inner = in_core % per_wg;
   return true;
}

/* 一块 WLS 装不下描述符排出的布局时的诊断行。与 TLS 的拒绝行同一格式：把
 * 每工作组字节数、每核实例数、核号范围与请求的整块大小一并写出，读得出这个数是
 * 哪几项乘出来的；这一次只让这一个命令缓冲以 VK_ERROR_OUT_OF_DEVICE_MEMORY
 * 结束，不把作业发到装不下它的块上 */
static inline int
panvk_wls_format_refusal(char *buf, size_t buf_size, uint32_t wls_size,
                         uint32_t instances_encoded, uint32_t core_id_range,
                         uint64_t size, uint64_t block_bytes)
{
   return snprintf(buf, buf_size,
                   "panvk: out of device memory: WLS of this dispatch needs "
                   "0x%" PRIx64 " bytes = %u encoded instances per core x %u "
                   "core ids x %u bytes per workgroup (the WLS Instances field "
                   "carries log2, so the hardware uses 2^floor(log2 n); the "
                   "shader's wls_size is %u bytes, rounded up to a power of "
                   "two); the block handed "
                   "over is 0x%" PRIx64 " bytes, so this command buffer ends "
                   "with VK_ERROR_OUT_OF_DEVICE_MEMORY instead of running the "
                   "jobs on a block that does not cover the last core id",
                   size, instances_encoded, core_id_range,
                   panvk_wls_adjusted_size(wls_size), wls_size, block_bytes);
}

enum panvk_tls_instances_env {
   /* 环境变量没设或为空：按 panvk_tls_instances_per_core */
   PANVK_TLS_INSTANCES_ENV_UNSET,

   /* 十进制整数，在 [1, PANVK_TLS_INSTANCES_ENV_MAX] 里 */
   PANVK_TLS_INSTANCES_ENV_OK,

   /* 其它写法：忽略并写一行原因 */
   PANVK_TLS_INSTANCES_ENV_INVALID,
};

/* 解析 RK_VK_TLS_INSTANCES_PER_CORE。只接受纯十进制数字，不接受符号、空格与
 * 后缀；*out 在 OK 时是取值，其余为 0 */
static inline enum panvk_tls_instances_env
panvk_tls_parse_instances_env(const char *str, uint32_t *out)
{
   *out = 0;

   if (str == 0 || str[0] == '\0')
      return PANVK_TLS_INSTANCES_ENV_UNSET;

   uint64_t value = 0;

   for (const char *c = str; *c; c++) {
      if (*c < '0' || *c > '9')
         return PANVK_TLS_INSTANCES_ENV_INVALID;

      value = value * 10 + (uint64_t)(*c - '0');
      if (value > PANVK_TLS_INSTANCES_ENV_MAX)
         return PANVK_TLS_INSTANCES_ENV_INVALID;
   }

   if (value == 0)
      return PANVK_TLS_INSTANCES_ENV_INVALID;

   *out = (uint32_t)value;
   return PANVK_TLS_INSTANCES_ENV_OK;
}

/* 解析 RK_VK_TESS_DIAG，返回诊断级别：不设、空或其它写法为 0；"1" 为 1；"2" 为
 * 2。只接受这两个单字符写法，"01"、"1 "、"3" 都按 0 */
static inline unsigned
panvk_tls_parse_diag_env(const char *str)
{
   if (str == 0 || str[0] == '\0' || str[1] != '\0')
      return 0;

   if (str[0] == '1')
      return 1;
   if (str[0] == '2')
      return 2;

   return 0;
}

/* 解析 RK_VK_TLS_DIAG_ALL：只认 "1"，其余（不设、空、别的写法）为 false。
 *
 * 为什么另开一个变量而不加一节 RK_VK_TESS_DIAG 的级别：tess_diag 的两级各有别的
 * 用途（级别 2 会把细分器的输出拷快照），而这里要的是「一条都不许采样掉」。两者
 * 正交，叠在一起用：RK_VK_TESS_DIAG 决定写不写块诊断，本变量决定采样不采样。
 *
 * 采样的由来与它藏起来的东西：tls_diag／wls_diag 只写前 16 次、之后每 1024 次一次，
 * 免得一个进程几十万次派发把日志淹掉。整趟 test-backend-ops 在 54 秒里就撞了页
 * 错误，那时早已过了第 16 次，后面每 1024 次才有一行——出错的那个派发交出的块
 * 大概率没有被写下来，页错误地址因此对不上任何一行。定因时把这个开关打开，每一次
 * 交块与每一次 GPU VA 分配都写一行，出现页错误之后按地址回查块区间。 */
static inline bool
panvk_tls_parse_diag_all_env(const char *str)
{
   return str != 0 && str[0] == '1' && str[1] == '\0';
}

/* 两个环境变量的取值，进程内读一次（panvk_tls_layout.c） */
struct panvk_tls_env {
   /* RK_VK_TESS_DIAG 的级别。1：每个用到 TLS 的命令缓冲结束时写一行 TLS 的地址、
    * 大小与各核分区，每笔细分直接绘制写一行各缓冲的地址与大小。2：另外在细分器
    * 执行完、rast 之前把细分器的输出拷进快照，命令缓冲重置或销毁时写出（见
    * panvk_tess_dump.h）。0：不写 */
   unsigned tess_diag;

   /* RK_VK_TLS_INSTANCES_PER_CORE：非 0 时覆盖每核 TLS 实例数，供开发板上对照 */
   uint32_t instances_override;

   /* RK_VK_TLS_DIAG_ALL=1：TLS／WLS 的块诊断与每一次 GPU VA 分配都不采样，逐次写行
    * （见 panvk_tls_parse_diag_all_env）。0：前 16 次与之后每 1024 次各一行 */
   bool diag_all;
};

const struct panvk_tls_env *panvk_tls_env(void);

#endif
