/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * TLS（线程栈）尺寸与按核分区的主机单测（panvk_tls_layout.h）。
 *
 * 开发板 vkgeom 细分组的第一项提交后设备丢失，内核驱动报读页错误，地址越过
 * 本进程 GPU 地址窗口的上界。这里用开发板的原值核对：
 *   - 每线程栈的取整与 libpanfrost 的 pan_get_total_stack_size 逐值相同；
 *   - 每核实例数与上游相同，取 libpanfrost 的 2048；整块大小与
 *     pan_get_total_stack_size 相同；
 *   - 按 libpanfrost 的每核实例数（2048），TLS 块正是内核日志里的 0x9800000
 *     字节，两个出错地址都在块外；按 2048 换算核号是 32，按每线程 8 KiB 换算
 *     栈偏移超出 tls_size：两种都解释不了这两个地址；
 *   - 按每核 4096 个实例分配时两个地址落在块内，但这只是多分了块，不是硬件
 *     分区数的证据；
 *   - 覆盖成 2048 个实例时那块 TLS 的位置与出错该次相同，四个核号的分区都在
 *     块内，与开发板"限定 16 号核、2048 个实例没有页错误"一致；
 *   - D3D12 光追探针在 32 位进程里分配失败的那块（0x26000000 字节）按此取法的
 *     拆分，以及按上游取法的大小；
 *   - RK_VK_TLS_INSTANCES_PER_CORE 与 RK_VK_TESS_DIAG 的解析。
 * 不建设备，不发命令。
 */
// 文档：VK-GTS-TESS-TLS

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "kmod/pan_kmod.h"
#include "pan_desc.h"
#include "pan_encoder.h"
#include "pan_props.h"

#include "panvk_tls_layout.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 本开发板 GPU 参数，取自内核驱动的启动日志：shader_present 0x50005，线程寄存器
 * "thread 00000800 00000400 00000400 04010000"（开发板实测）。换算同
 * pan_wddm_kmod.c：TLS 实例数取每核线程数。 */
static struct pan_kmod_dev_props
board_props(void)
{
   return (struct pan_kmod_dev_props){
      .shader_present = 0x50005,
      .max_threads_per_core = 0x800,
      .max_tasks_per_core = 0x04010000 >> 24,
      .max_threads_per_wg = 0x400,
      .max_tls_instance_per_core = 0x800,
   };
}

/* 预编译细分器内核的 tls_size，取自 mesa/pregen/libpan_shaders_v10.c 里
 * panlib_tess_tri_0_default 与 panlib_tess_quad_0_default 的程序信息 */
#define TESS_TRI_TLS_SIZE  3600u
#define TESS_QUAD_TLS_SIZE 6032u

/* 开发板 RK_VK_TESS_DIAG=1 的行里报出的同一对取值。该次细分器内核按边下标读
 * 上下文，私有数组少 256 与 960 字节。读线程栈页错误该次的换算用这一对 */
#define BOARD_TESS_TRI_TLS_SIZE 3328u

/* 出错该次提交的 TLS 块：内核日志里 vkEndCommandBuffer 时建的分配，ARM64 与
 * x64 两个进程都映射在 [0x1F1A00000, 0x1FB200000)（开发板实测） */
#define BOARD_TLS_BASE 0x1F1A00000ull
#define BOARD_TLS_SIZE 0x9800000ull

/* 两次页错误的地址：ARM64 进程（vm 24）与 x64 进程（vm 25），都是读、
 * exception 0xc1（开发板实测） */
static const uint64_t board_faults[] = {0x2020C6C00ull, 0x2020C3000ull};

/* 本进程 GPU 地址窗口的上界（开发板实测：reserved GPU VA window
 * [0x100000000, 0x200000000)） */
#define BOARD_VA_END 0x200000000ull

static void
test_stack_bytes(void)
{
   static const uint32_t sizes[] = {
      0,    1,    15,    16,    17,    255,   256,   257,   1024,
      1025, 2048, 3328,  3600,  4095,  4096,  4097,  5008,  6032,
      8192, 8193, 16384, 32767,
   };

   for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
      uint32_t ours = panvk_tls_stack_bytes(sizes[i]);
      unsigned ref = pan_get_total_stack_size(sizes[i], 1, 1);

      CHECK(ours == ref, "tls_size %u: %u bytes per thread, libpanfrost %u",
            sizes[i], ours, ref);
   }

   CHECK(panvk_tls_stack_bytes(TESS_TRI_TLS_SIZE) == 4096, "tri %u",
         panvk_tls_stack_bytes(TESS_TRI_TLS_SIZE));
   CHECK(panvk_tls_stack_bytes(TESS_QUAD_TLS_SIZE) == 8192, "quad %u",
         panvk_tls_stack_bytes(TESS_QUAD_TLS_SIZE));
}

static void
test_instances(void)
{
   struct pan_kmod_dev_props props = board_props();
   uint32_t base = pan_query_thread_tls_alloc(&props);

   CHECK(base == 2048, "libpanfrost instances %u", base);

   /* 不设覆盖值时取 libpanfrost 的取值，与上游 emit_tls 相同，不多分 */
   CHECK(panvk_tls_instances_per_core(0, base) == base, "default %u",
         panvk_tls_instances_per_core(0, base));

   /* RK_VK_TLS_INSTANCES_PER_CORE 的取值原样使用，覆盖解析接受的两端各一次 */
   static const uint32_t overrides[] = {1, 2048, 4096, 8192,
                                        PANVK_TLS_INSTANCES_ENV_MAX};
   for (unsigned i = 0; i < sizeof(overrides) / sizeof(overrides[0]); i++) {
      CHECK(panvk_tls_instances_per_core(overrides[i], base) == overrides[i],
            "override %u: %u", overrides[i],
            panvk_tls_instances_per_core(overrides[i], base));
   }
}

static void
test_board_sizes(void)
{
   struct pan_kmod_dev_props props = board_props();
   unsigned core_id_range;
   unsigned cores = pan_query_core_count(&props, &core_id_range);
   uint32_t stack = panvk_tls_stack_bytes(TESS_TRI_TLS_SIZE);

   CHECK(cores == 4 && core_id_range == 19, "cores %u, core_id_range %u",
         cores, core_id_range);

   /* 那两次页错误时的细分器内核是 3328 字节的栈；按 libpanfrost 的取法分配的
    * 整块与内核日志里的分配大小相同 */
   uint64_t old_size = pan_get_total_stack_size(
      BOARD_TESS_TRI_TLS_SIZE, pan_query_thread_tls_alloc(&props),
      core_id_range);
   CHECK(old_size == BOARD_TLS_SIZE, "old size 0x%" PRIx64, old_size);
   CHECK(panvk_tls_total_size(stack, 2048, core_id_range) == BOARD_TLS_SIZE,
         "2048 instances 0x%" PRIx64,
         panvk_tls_total_size(stack, 2048, core_id_range));

   /* 缺省取法：三角形域 152 MiB，四边形域 304 MiB，与 libpanfrost 的
    * pan_get_total_stack_size 逐值相同（上游 emit_tls 用它算整块） */
   uint32_t inst = panvk_tls_instances_per_core(
      0, pan_query_thread_tls_alloc(&props));
   static const uint32_t tess_tls[] = {TESS_TRI_TLS_SIZE, TESS_QUAD_TLS_SIZE};
   static const uint64_t tess_want[] = {0x9800000ull, 0x13000000ull};
   for (unsigned i = 0; i < 2; i++) {
      uint64_t ours = panvk_tls_total_size(panvk_tls_stack_bytes(tess_tls[i]),
                                           inst, core_id_range);
      uint64_t ref = pan_get_total_stack_size(
         tess_tls[i], pan_query_thread_tls_alloc(&props), core_id_range);

      CHECK(ours == tess_want[i] && ours == ref,
            "tls_size %u: 0x%" PRIx64 ", libpanfrost 0x%" PRIx64
            ", want 0x%" PRIx64,
            tess_tls[i], ours, ref, tess_want[i]);
   }

   /* 按 64 位算：覆盖值取到上限、栈取 32 KiB 时不绕回 */
   CHECK(panvk_tls_total_size(32768, PANVK_TLS_INSTANCES_ENV_MAX, 19) ==
            32768ull * 65536ull * 19ull,
         "64-bit total 0x%" PRIx64,
         panvk_tls_total_size(32768, PANVK_TLS_INSTANCES_ENV_MAX, 19));
}

static void
test_board_faults(void)
{
   struct pan_kmod_dev_props props = board_props();
   unsigned core_id_range;
   pan_query_core_count(&props, &core_id_range);
   uint32_t stack = panvk_tls_stack_bytes(TESS_TRI_TLS_SIZE);
   /* 每核 4096 个实例：libpanfrost 取值的 2 倍。这一组只用它换算那两个地址，
    * 驱动不按它分配 */
   const uint32_t inst = 4096;
   uint64_t new_size = panvk_tls_total_size(stack, inst, core_id_range);

   /* 按 4096 个实例分配时各核分区都在整块之内，最后一个核号的分区正好到块尾 */
   uint64_t mask = props.shader_present;
   while (mask) {
      unsigned core = 0;
      while (!(mask & (1ull << core)))
         core++;
      mask &= ~(1ull << core);

      uint64_t start, end;
      panvk_tls_core_region(BOARD_TLS_BASE, stack, inst, core, &start, &end);
      CHECK(start >= BOARD_TLS_BASE && end <= BOARD_TLS_BASE + new_size,
            "core %u region [0x%" PRIx64 ", 0x%" PRIx64 ")", core, start, end);
      if (core == 18) {
         CHECK(end == BOARD_TLS_BASE + new_size, "core 18 end 0x%" PRIx64,
               end);
      }
   }

   for (unsigned i = 0; i < sizeof(board_faults) / sizeof(board_faults[0]);
        i++) {
      uint64_t addr = board_faults[i];
      struct panvk_tls_location loc;

       /* 两个地址都越过地址窗口的上界，也在这块 TLS 之外 */
      CHECK(addr >= BOARD_VA_END, "fault 0x%" PRIx64 " inside the VA window",
            addr);
      CHECK(addr >= BOARD_TLS_BASE + BOARD_TLS_SIZE,
            "fault 0x%" PRIx64 " inside the old TLS block", addr);

      /* 按 2048 个实例换算，核号是 32，超出核号范围 */
      CHECK(panvk_tls_locate(BOARD_TLS_BASE, addr, stack, 2048, &loc) &&
               loc.core == 32 && loc.core >= core_id_range,
            "fault 0x%" PRIx64 " at 2048 instances: core %" PRIu64, addr,
            loc.core);

      /* 按每线程 8 KiB、2048 个实例换算，核号是 16，但栈偏移超出 tls_size */
      CHECK(panvk_tls_locate(BOARD_TLS_BASE, addr, 8192, 2048, &loc) &&
               loc.core == 16 && loc.stack_offset == 3456 &&
               loc.stack_offset >= BOARD_TESS_TRI_TLS_SIZE,
            "fault 0x%" PRIx64 " at 8 KiB stacks: core %" PRIu64
            ", stack offset %" PRIu64,
            addr, loc.core, loc.stack_offset);

      /* 按 4096 个实例换算：16 号核（本开发板有），栈偏移 1728 小于 tls_size，线程
       * 槽是 64 线程工作组的首个线程，地址在这块之内。这一组换算只能说明多分的
       * 块容得下这两个地址，不能反推硬件的分区数：开发板限定 16 号核、改用
       * 2048 个实例时没有页错误。 */
      CHECK(panvk_tls_locate(BOARD_TLS_BASE, addr, stack, inst, &loc),
            "fault 0x%" PRIx64 " below the TLS base", addr);
      CHECK(loc.core == 16 && (props.shader_present & (1ull << loc.core)),
            "fault 0x%" PRIx64 ": core %" PRIu64, addr, loc.core);
      CHECK(loc.stack_offset == 1728 &&
               loc.stack_offset < BOARD_TESS_TRI_TLS_SIZE,
            "fault 0x%" PRIx64 ": stack offset %" PRIu64, addr,
            loc.stack_offset);
      CHECK(loc.thread == (i == 0 ? 1728 : 768) && loc.thread % 64 == 0,
            "fault 0x%" PRIx64 ": thread %" PRIu64, addr, loc.thread);
      CHECK(addr < BOARD_TLS_BASE + new_size,
            "fault 0x%" PRIx64 " outside the new TLS block", addr);

      uint64_t start, end;
      panvk_tls_core_region(BOARD_TLS_BASE, stack, inst, 16, &start, &end);
      CHECK(addr >= start && addr < end,
            "fault 0x%" PRIx64 " outside core 16 [0x%" PRIx64 ", 0x%" PRIx64
            ")",
            addr, start, end);

      printf("fault 0x%" PRIx64 ": core %" PRIu64 ", stack offset %" PRIu64
             ", thread %" PRIu64 " at %u instances per core\n",
             addr, loc.core, loc.stack_offset, loc.thread, inst);
   }

   /* 基址之下的地址不换算 */
   struct panvk_tls_location loc;
   CHECK(!panvk_tls_locate(BOARD_TLS_BASE, BOARD_TLS_BASE - 16, stack, inst,
                           &loc),
         "address below the base");
}

/* 用 RK_VK_TLS_INSTANCES_PER_CORE=2048 覆盖时，三角形域那一块 TLS 又建在
 * [0x1F1A00000, +0x9800000)（开发板实测，与出错该次相同）。差 2 倍余量的判断时，
 * 把计算作业限定在 16 号核上（pan_compute_core_mask，内核建组行 `masks c 10000`）
 * 用 2048 个实例运行，三角形域没有出现读线程栈的页错误；16 号核用缺省值与 0 号核
 * 加 2048 两次也没有，三次都是同样的 440 个像素画错（开发板实测）。这一组按 2048
 * 个实例逐核核对：四个核号的分区都在这块之内，与开发板的结果一致。硬件若按
 * 4096 个实例分区，16 号核的分区起点在块基址 + 256 MiB 处，这块 152 MiB 装不下，
 * 那三次里限定 16 号核的两次必然页错误。 */
static void
test_override_run(void)
{
   uint32_t stack = panvk_tls_stack_bytes(TESS_TRI_TLS_SIZE);
   uint64_t block_end = BOARD_TLS_BASE + panvk_tls_total_size(stack, 2048, 19);

   CHECK(block_end == BOARD_TLS_BASE + BOARD_TLS_SIZE,
         "2048-instance block ends at 0x%" PRIx64, block_end);

   /* 本开发板的四个核号，取自 shader_present 0x50005 */
   static const unsigned cores[] = {0, 2, 16, 18};

   for (unsigned i = 0; i < sizeof(cores) / sizeof(cores[0]); i++) {
      uint64_t start, end;

      panvk_tls_core_region(BOARD_TLS_BASE, stack, 2048, cores[i], &start, &end);
      CHECK(end <= block_end, "core %u region [0x%" PRIx64 ", 0x%" PRIx64
            ") past block end 0x%" PRIx64,
            cores[i], start, end, block_end);
      CHECK(start < BOARD_VA_END, "core %u region starts at 0x%" PRIx64,
            cores[i], start);

      /* 细分器内核用到的每 16 字节一行都要在分区之内：最后一行、最后一个线程槽
       * 的末字节仍小于分区末尾 */
      uint64_t rows = (TESS_TRI_TLS_SIZE + 15u) / 16u;
      uint64_t last = start + (rows - 1) * 2048 * 16 + (2048 - 1) * 16 + 15;
      CHECK(last < end, "core %u: last stack byte 0x%" PRIx64
            " past the partition end 0x%" PRIx64,
            cores[i], last, end);
   }
}

/* D3D12 光追探针 -rtp 在 32 位进程里换命令池共用 TLS 时失败的该次分配（开发板
 * 实测）：D3DKMTCreateAllocation2 返回 0xC01E0100，size=637534208、flags=0x4，
 * 本设备存活 39 份分配、共 784520832 字节；panvk 的原因行写共用 TLS 要
 * 0x26000000 字节。每核按 4096 个实例分配（libpanfrost 取值的 2 倍），核号范围 19；该次的
 * 光追管线经 pfnSetPipelineStackSize 设的管线栈是 4096 字节。同一进程里此前一块
 * 同样大小的 TLS 建成了（内核日志 `created 0/1: size 26000000`）。 */
#define BOARD_RT_TLS_SIZE       637534208ull
#define BOARD_RT_PIPELINE_STACK 4096u

static void
test_board_rt_block(void)
{
   struct pan_kmod_dev_props props = board_props();
   unsigned core_id_range;
   pan_query_core_count(&props, &core_id_range);
   const uint32_t base = pan_query_thread_tls_alloc(&props);
   const uint64_t old_row = 2ull * base * core_id_range;

   CHECK(BOARD_RT_TLS_SIZE == 0x26000000ull, "board size 0x%" PRIx64,
         BOARD_RT_TLS_SIZE);

   /* 按此取法拆开：每线程栈是 8 KiB，不是管线栈的 4096 字节。每线程栈来自编出
    * 着色器的 tls_size（应用给的管线栈大小不决定分配），8 KiB 说明 tls_size 在
    * (4096, 8192] 里；管线栈若就是每线程栈，此取法的块只有 304 MiB */
   CHECK(BOARD_RT_TLS_SIZE % old_row == 0 && BOARD_RT_TLS_SIZE / old_row == 8192,
         "old split: 0x%" PRIx64 " / 0x%" PRIx64, BOARD_RT_TLS_SIZE, old_row);
   CHECK(panvk_tls_total_size(panvk_tls_stack_bytes(BOARD_RT_PIPELINE_STACK),
                              2 * base, core_id_range) == 0x13000000ull,
         "pipeline stack as thread stack: 0x%" PRIx64,
         panvk_tls_total_size(panvk_tls_stack_bytes(BOARD_RT_PIPELINE_STACK),
                              2 * base, core_id_range));

   /* tls_size 取这个区间的两端：按上游取法每块 304 MiB，与 libpanfrost 的
    * pan_get_total_stack_size 相同；两块合计等于那一块建成的 608 MiB */
   static const uint32_t tls_sizes[] = {4097, 8192};
   for (unsigned i = 0; i < 2; i++) {
      uint32_t stack = panvk_tls_stack_bytes(tls_sizes[i]);
      uint64_t ours = panvk_tls_total_size(
         stack, panvk_tls_instances_per_core(0, base), core_id_range);

      CHECK(stack == 8192, "tls_size %u: stack %u", tls_sizes[i], stack);
      CHECK(ours == 0x13000000ull &&
               ours == pan_get_total_stack_size(tls_sizes[i], base,
                                                core_id_range),
            "tls_size %u: 0x%" PRIx64, tls_sizes[i], ours);
      CHECK(2 * ours == BOARD_RT_TLS_SIZE, "two blocks 0x%" PRIx64, 2 * ours);
   }
}

/*
 * 整块 TLS 与 GPU VA 堆的最大空洞。开发板那次要的块是
 * 0x98000000 字节（每线程 64 KiB 栈 × 每核 2048 个实例 × 19 个核号），堆里已经用了
 * 0x549d8ac0、最大空洞 0x6a800000，分不出来。这里核对三件事：
 *   - 装不装得下的判定（相等算装得下，0 字节不算）；
 *   - 按最大空洞算出的"放得下的最大每线程栈"：开发板那个空洞给 32 KiB，
 *     修后的 16 KiB 因此有两倍余量；进位取 2 的幂，与硬件的 16 字节 × 2^shift 同口径；
 *   - 拒绝行写清了每核实例数、核号范围、每线程栈与最大的着色器 tls_size。
 */
static void
test_va_budget(void)
{
   const uint64_t largest = 0x6a800000ull;
   const uint64_t board = panvk_tls_total_size(65536, 2048, 19);
   const uint64_t fixed = panvk_tls_total_size(16384, 2048, 19);

   CHECK(board == 0x98000000ull, "board TLS 0x%" PRIx64, board);
   CHECK(fixed == 0x26000000ull, "fixed TLS 0x%" PRIx64, fixed);

   CHECK(panvk_tls_fits(fixed, largest), "0x%" PRIx64 " should fit", fixed);
   CHECK(!panvk_tls_fits(board, largest), "0x%" PRIx64 " should not fit", board);
   CHECK(panvk_tls_fits(largest, largest), "an exact fit is a fit");
   CHECK(!panvk_tls_fits(largest + 1, largest), "one byte over is not a fit");
   CHECK(!panvk_tls_fits(0, largest), "a zero-byte request is not a fit");
   CHECK(!panvk_tls_fits(fixed, 0), "an empty heap fits nothing");

   /* 放得下的最大一档：0x6a800000 / (2048 × 19) = 45988 字节，进位到 32768 */
   CHECK(panvk_tls_max_stack_bytes(2048, 19, largest) == 32768,
         "largest affordable stack %u",
         panvk_tls_max_stack_bytes(2048, 19, largest));
   CHECK(panvk_tls_max_stack_bytes(2048, 19, largest) >= 2 * 16384,
         "the fixed 16 KiB stack leaves less than 2x headroom");

   /* 连最小的一档（16 字节）都放不下时是 0，不是 16 */
   CHECK(panvk_tls_max_stack_bytes(2048, 19, 16 * 2048 * 19 - 1) == 0,
         "under one 16-byte stack should report 0");

   char line[PANVK_REFUSAL_LINE_MAX];

   int tls_len = panvk_tls_format_refusal(line, sizeof(line), 65536, 2048, 19,
                                         32768, board, largest);

   /* 截断会让下面这次逐字比对失败，但错误信息看不出是长度问题，所以先单独核一次 */
   CHECK(tls_len > 0 && (size_t)tls_len < sizeof(line),
         "the TLS refusal line is truncated: %d bytes, buffer %u", tls_len,
         (unsigned)sizeof(line));
   CHECK(strcmp(line,
                "panvk: out of device memory: Command pool shared TLS needs "
                "0x98000000 bytes = 2048 instances per core (the hardware "
                "partition count; the TLS descriptor carries no instance "
                "count, only the stack encoding) x 19 core ids x "
                "65536 bytes per thread (the largest shader tls_size of this "
                "command buffer is 32768 bytes, rounded up to a power of two); "
                "the GPU VA heap's largest free block is 0x6a800000 bytes, so "
                "this command buffer ends with VK_ERROR_OUT_OF_DEVICE_MEMORY "
                "instead of asking for a block that cannot be allocated") == 0,
         "line: %s", line);
   printf("TLS refusal: %s\n", line);
}

/* RK_VK_TESS_DIAG 的级别：只认单字符 1 与 2 */
static void
test_diag_env(void)
{
   static const struct {
      const char *str;
      unsigned want;
   } cases[] = {
      {NULL, 0}, {"", 0},   {"0", 0},  {"1", 1},  {"2", 2},
      {"3", 0},  {"01", 0}, {"1 ", 0}, {"12", 0}, {"x", 0},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      unsigned got = panvk_tls_parse_diag_env(cases[i].str);

      CHECK(got == cases[i].want, "\"%s\": level %u, want %u",
            cases[i].str ? cases[i].str : "(null)", got, cases[i].want);
   }
}

/* RK_VK_TLS_DIAG_ALL：只认单字符 "1"。与 RK_VK_TESS_DIAG 正交——后者决定写不写块
 * 诊断，前者决定采样不采样；把 "3" 之类的写法当无效，免得一个手误写成 "12" 时
 * 静默打开逐次日志（那会把一个进程几十万次派发全写出来） */
static void
test_diag_all_env(void)
{
   static const struct {
      const char *str;
      bool want;
   } cases[] = {
      {NULL, false}, {"", false}, {"0", false}, {"1", true},
      {"2", false},  {"3", false}, {"01", false}, {"1 ", false},
      {"11", false}, {"x", false},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      bool got = panvk_tls_parse_diag_all_env(cases[i].str);

      CHECK(got == cases[i].want, "\"%s\": %d, want %d",
            cases[i].str ? cases[i].str : "(null)", (int)got, (int)cases[i].want);
   }
}

/* 描述符的栈大小编码（16 << shift）与分配必须是同一个数。开发板 30.26.1214.1709
 * 那次：test-backend-ops 跑 51 秒后内核报一次页错误，18 号核上的着色器写
 * va 0x1fb000900；地址落在页内 0x900＝线程槽 144 × 16、栈偏移 0：这是最后一个核号
 * 分区里第一个线程的第一次线程栈访存，而那一页没有映射。两处的每线程栈只要差一档
 * （8 KiB 与 16 KiB），末尾的核号分区就整个落在块外，第一次访存就写到块尾之后。
 *
 * 这一组按描述符编码还原每线程栈，再按每核实例数与核号范围乘出布局，核对：
 *   - 编码还原的每线程大小与分配的取法（panvk_tls_stack_bytes）逐值相同，也与
 *     libpanfrost 的 pan_get_stack_shift／pan_get_total_stack_size 相同；
 *   - 覆盖 64 KiB 那一档（上一轮 vec4 排法下 llama.cpp 的两张查表 49152 字节进位成
 *     64 KiB，整块 0x98000000 就是开发板上租不到的那一块）与非 2 的幂的 tls_size
 *     （自然步长下的 12288、20480、16385 等）；
 *   - 「每线程大小 × 每核实例数 × 核号范围 ≤ 分配大小」成立，且少一档就不成立
 *     （这正是页错误那一侧的形状）。 */
static void
test_encoding_covers_allocation(void)
{
   struct pan_kmod_dev_props props = board_props();
   unsigned core_id_range;
   pan_query_core_count(&props, &core_id_range);
   const uint32_t instances = panvk_tls_instances_per_core(
      0, pan_query_thread_tls_alloc(&props));

   CHECK(instances == 2048 && core_id_range == 19,
         "board layout %u instances x %u core ids", instances, core_id_range);

   static const struct {
      uint32_t tls_size;
      uint32_t stack;
      uint64_t block;
      const char *why;
   } cases[] = {
      /* 64 KiB 那一档：两张 uint 查表按 16 字节步长（1024 + 2048）× 16 = 49152 */
      {49152, 65536, 0x98000000ull, "vec4 stride, the block the board could not get"},
      {65536, 65536, 0x98000000ull, "exactly 64 KiB"},
      /* 非 2 的幂：自然步长下同一个着色器是 1024 × 4 + 2048 × 4 = 12288 */
      {12288, 16384, 0x26000000ull, "natural stride, the block of the failing run"},
      {16384, 16384, 0x26000000ull, "exactly 16 KiB"},
      {16385, 32768, 0x4c000000ull, "one byte over 16 KiB takes the next step"},
      {8193, 16384, 0x26000000ull, "one byte over 8 KiB"},
      {8192, 8192, 0x13000000ull, "exactly 8 KiB"},
      {6032, 8192, 0x13000000ull, "tess quad kernel"},
      {3328, 4096, 0x9800000ull, "tess tri kernel on the board"},
      {20480, 32768, 0x4c000000ull, "20 KiB"},
      {17, 32, 0x130000ull, "the smallest step above one 16-byte row"},
      {16, 16, 0x98000ull, "one 16-byte row"},
      {1, 16, 0x98000ull, "a single byte still takes one 16-byte row"},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint32_t tls_size = cases[i].tls_size;
      const unsigned shift = panvk_tls_stack_shift(tls_size);
      const uint32_t decoded = panvk_tls_decode_stack_bytes(shift);
      const uint64_t block =
         panvk_tls_total_size(decoded, instances, core_id_range);

      /* 分配用的数与编码还原的数是同一个 */
      CHECK(decoded == cases[i].stack, "tls_size %u: decoded %u bytes, want %u",
            tls_size, decoded, cases[i].stack);
      CHECK(decoded == panvk_tls_stack_bytes(tls_size),
            "tls_size %u: panvk_tls_stack_bytes %u, decoded %u", tls_size,
            panvk_tls_stack_bytes(tls_size), decoded);
      CHECK(decoded == 16u << pan_get_stack_shift(tls_size),
            "tls_size %u: libpanfrost 16 << %u = %u, decoded %u", tls_size,
            pan_get_stack_shift(tls_size), 16u << pan_get_stack_shift(tls_size),
            decoded);
      CHECK(shift == pan_get_stack_shift(tls_size),
            "tls_size %u: shift %u, libpanfrost %u", tls_size, shift,
            pan_get_stack_shift(tls_size));

      /* 每线程大小 × 每核实例数 × 核号范围 = 分配大小，覆盖成立 */
      CHECK(block == cases[i].block, "tls_size %u (%s): block 0x%" PRIx64
            ", want 0x%" PRIx64,
            tls_size, cases[i].why, block, cases[i].block);
      CHECK(block == pan_get_total_stack_size(
                        tls_size, pan_query_thread_tls_alloc(&props),
                        core_id_range),
            "tls_size %u: block 0x%" PRIx64 " differs from libpanfrost", tls_size,
            block);
      CHECK(panvk_tls_layout_covers(block, shift, instances, core_id_range),
            "tls_size %u: block 0x%" PRIx64 " does not cover the layout",
            tls_size, block);

      /* 少一档的块装不下同一套布局：末尾的核号分区起点落在块外，那一侧的第一
       * 次线程栈访存就是页错误。少的这一档正是页错误那一侧的分区大小 */
      const uint64_t smaller =
         panvk_tls_total_size(decoded / 2, instances, core_id_range);
      CHECK(!panvk_tls_layout_covers(smaller, shift, instances, core_id_range),
            "tls_size %u: the block one step down 0x%" PRIx64
            " should not cover the layout",
            tls_size, smaller);

      /* 最后一档（核 18）的分区起点：装得下的块里它在块内，少一档的块里它在块外 */
      uint64_t start, end;
      panvk_tls_core_region(0, decoded, instances, core_id_range - 1, &start,
                            &end);
      CHECK(end == block && start < block,
            "tls_size %u: last core id region [0x%" PRIx64 ", 0x%" PRIx64
            ") for a block of 0x%" PRIx64,
            tls_size, start, end, block);
      CHECK(start >= smaller, "tls_size %u: last core id region starts inside "
            "the block one step down (0x%" PRIx64 " < 0x%" PRIx64 ")",
            tls_size, start, smaller);
   }

   /* 开发板那次页错误的换算：错的那一侧块按 8 KiB 分（0x13000000，19 个核号），
    * 作业的编码按 16 KiB 排，18 号核的分区起点在 0x24000000，块只有 0x13000000；
    * 页内 0x900 是 144 号线程槽的栈偏移 0 —— 地址正好是「块基址 + 18 × 分区大小
    * + 0x900」，而那一页没有映射 */
   const uint64_t short_block = panvk_tls_total_size(8192, instances, core_id_range);
   const unsigned job_shift = panvk_tls_stack_shift(12288);
   uint64_t last_start, last_end;

   CHECK(!panvk_tls_layout_covers(short_block, job_shift, instances,
                                  core_id_range),
         "an 8 KiB block should not cover a 16 KiB layout");
   panvk_tls_core_region(0, panvk_tls_decode_stack_bytes(job_shift), instances,
                        18, &last_start, &last_end);
   CHECK(last_start == 0x24000000ull && last_start >= short_block,
         "core 18 at a 16 KiB layout starts at 0x%" PRIx64 ", block 0x%" PRIx64,
         last_start, short_block);

   uint64_t fault_offset = last_start + 144 * 16;
   CHECK(fault_offset == 0x24000900ull,
         "the first access of thread slot 144 on core 18 is at 0x%" PRIx64,
         fault_offset);
   CHECK(fault_offset >= short_block,
         "that access should be past the end of the short block");

   printf("TLS encoding vs allocation: %u tls_size values checked (%u instances "
          "per core x %u core ids); the 64 KiB step is 0x98000000 and the "
          "non-power-of-two 12288 is 0x26000000; the last core id region fits "
          "only at the encoded step, 0x900 past the end of the block one step "
          "down is thread slot 144 at stack offset 0\n",
          (unsigned)(sizeof(cases) / sizeof(cases[0])), instances, core_id_range);
}

static void
test_env(void)
{
   static const struct {
      const char *str;
      enum panvk_tls_instances_env want;
      uint32_t value;
   } cases[] = {
      {NULL, PANVK_TLS_INSTANCES_ENV_UNSET, 0},
      {"", PANVK_TLS_INSTANCES_ENV_UNSET, 0},
      {"1", PANVK_TLS_INSTANCES_ENV_OK, 1},
      {"2048", PANVK_TLS_INSTANCES_ENV_OK, 2048},
      {"4096", PANVK_TLS_INSTANCES_ENV_OK, 4096},
      {"8192", PANVK_TLS_INSTANCES_ENV_OK, 8192},
      {"65536", PANVK_TLS_INSTANCES_ENV_OK, 65536},
      {"0", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
      {"65537", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
      {"99999999999999999999", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
      {"-1", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
      {"+4096", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
      {" 4096", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
      {"4096 ", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
      {"4096x", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
      {"0x1000", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
      {"abc", PANVK_TLS_INSTANCES_ENV_INVALID, 0},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint32_t value = 12345;
      enum panvk_tls_instances_env got =
         panvk_tls_parse_instances_env(cases[i].str, &value);

      CHECK(got == cases[i].want && value == cases[i].value,
            "\"%s\": status %d value %u, want %d value %u",
            cases[i].str ? cases[i].str : "(null)", (int)got, value,
            (int)cases[i].want, cases[i].value);
   }
}

/* WLS（工作组共享内存）的尺寸、按核分区与覆盖核对（panvk_tls_layout.h 的
 * panvk_wls_*）。本轮页错误落在 0x1fb000000（核 18、load-store 写、页内偏移 0），
 * 上一轮是 0x1fb000900：两个地址都在同一页上，只差线程槽（0x900 = 144 × 16），
 * 即都落在「块尾所在的页」里。按开发板的原值核对这一侧：
 *   - 每工作组的共享内存按 128 字节起、取 2 的幂，与 libpanfrost 的
 *     pan_wls_adjust_size 逐值相同；
 *   - 每核实例数在描述符里是 log2（5 位），硬件按 2^字段 分区；不是 2 的幂时
 *     硬件按少的一侧，分配按多的一侧；
 *   - 32 KiB × 16 个实例 × 19 个核号 = 0x980000 字节，与内核驱动日志里那几笔
 *     矩阵乘法的 WLS 分配尺寸相同（panvk_va_budget_test 的 SZ_MM_BIG）；
 *   - 整块按 64 位算：libpanfrost 的 pan_calc_total_wls_size 是 32 位乘，乘积
 *     超过 4 GiB 时截断，截断后的块过不了覆盖核对；
 *   - 少一个核号（18 个分区）时，18 号核的分区起点正好落在块尾，就是本轮页错误
 *     地址的形状。 */
static void
test_wls_layout(void)
{
   struct pan_kmod_dev_props props = board_props();
   unsigned core_id_range;
   unsigned cores = pan_query_core_count(&props, &core_id_range);

   CHECK(cores == 4 && core_id_range == 19, "cores %u core_id_range %u", cores,
         core_id_range);

   /* 每工作组的共享内存按 128 字节起、取 2 的幂 */
   static const struct {
      uint32_t wls_size, want;
   } adjust[] = {
      {0, 0},       {1, 128},     {127, 128},   {128, 128},
      {129, 256},   {2048, 2048}, {2049, 4096}, {32768, 32768},
      {33000, 65536},
   };

   for (unsigned i = 0; i < sizeof(adjust) / sizeof(adjust[0]); i++) {
      CHECK(panvk_wls_adjusted_size(adjust[i].wls_size) == adjust[i].want,
            "wls %u -> %u, want %u", adjust[i].wls_size,
            panvk_wls_adjusted_size(adjust[i].wls_size), adjust[i].want);

      /* 取整与 libpanfrost 逐值相同（0 除外：那边没有 0 这一档） */
      if (adjust[i].wls_size)
         CHECK(panvk_wls_adjusted_size(adjust[i].wls_size) ==
                  pan_wls_adjust_size(adjust[i].wls_size),
               "wls %u: %u vs pan_wls_adjust_size %u", adjust[i].wls_size,
               panvk_wls_adjusted_size(adjust[i].wls_size),
               pan_wls_adjust_size(adjust[i].wls_size));
   }

   /* 描述符的 WLS Instances 字段是 log2，硬件按 2^floor(log2) 分区 */
   static const struct {
      uint32_t instances, want;
   } encoded[] = {
      {0, 0}, {1, 1}, {2, 2}, {3, 2}, {4, 4}, {16, 16},
      {24, 16}, {31, 16}, {32, 32},
   };

   for (unsigned i = 0; i < sizeof(encoded) / sizeof(encoded[0]); i++) {
      CHECK(panvk_wls_encoded_instances(encoded[i].instances) ==
               encoded[i].want,
            "%u instances encode as %u, want %u", encoded[i].instances,
            panvk_wls_encoded_instances(encoded[i].instances),
            encoded[i].want);
   }

   /* 开发板那几笔矩阵乘法的 WLS：32 KiB × 16 个实例 × 19 个核号 */
   const uint32_t wls_size = 32768;
   const uint32_t instances = 16;
   const uint64_t board_wls =
      panvk_wls_total_size(wls_size, instances, core_id_range);

   CHECK(board_wls == 0x980000ull, "board WLS 0x%" PRIx64, board_wls);
   CHECK(board_wls == pan_calc_total_wls_size(wls_size, instances,
                                              core_id_range),
         "0x%" PRIx64 " vs pan_calc_total_wls_size 0x%x", board_wls,
         pan_calc_total_wls_size(wls_size, instances, core_id_range));
   CHECK(panvk_wls_core_stride(wls_size, instances) == 0x80000ull,
         "core stride 0x%" PRIx64,
         panvk_wls_core_stride(wls_size, instances));

   /* 整块按 64 位算。libpanfrost 那一份是 unsigned 相乘：16 MiB 共享内存 ×
    * 32 个实例 × 19 个核号 = 0x260000000，32 位截断成 0x60000000 */
   const uint32_t big_size = 1u << 24;
   const uint64_t big_total = panvk_wls_total_size(big_size, 32, core_id_range);
   const unsigned truncated = pan_calc_total_wls_size(big_size, 32, core_id_range);

   CHECK(big_total == 0x260000000ull, "big WLS 0x%" PRIx64, big_total);
   CHECK(truncated == 0x60000000u, "truncated 0x%x", truncated);
   const uint32_t big_wg = panvk_wls_adjusted_size(big_size);
   const uint32_t big_inst = panvk_wls_encoded_instances(32);

   CHECK(panvk_wls_layout_covers(big_total, big_wg, big_inst, core_id_range),
         "the 64-bit block 0x%" PRIx64 " does not cover its own layout",
         big_total);
   CHECK(!panvk_wls_layout_covers(truncated, big_wg, big_inst, core_id_range),
         "the 32-bit truncated block 0x%x covers the layout, so the check "
         "would not catch the truncation", truncated);

   /* 分配按着色器的原值、描述符按取整后的值：这一支就是覆盖核对要挡的形状。
    * 33000 字节取整成 65536，按原值分的块差一倍 */
   {
      const uint64_t raw_total =
         (uint64_t)33000 * 16 * (uint64_t)core_id_range;

      CHECK(!panvk_wls_layout_covers(raw_total, 65536, 16, core_id_range),
            "a block sized from the raw 33000 bytes covers the 65536 byte "
            "layout");
      CHECK(panvk_wls_layout_covers(panvk_wls_total_size(33000, 16,
                                                         core_id_range),
                                    65536, 16, core_id_range),
            "the adjusted block does not cover the adjusted layout");
   }

   /* 每个核号的分区首尾相接，最后一个核号的分区正好到块尾 */
   uint64_t mask = props.shader_present;
   uint64_t prev_end = 0;
   while (mask) {
      unsigned core = u_bit_scan64(&mask);
      uint64_t start, end;

      panvk_wls_core_region(0x100000000ull, wls_size, instances, core, &start,
                            &end);
      if (prev_end)
         CHECK(start >= prev_end, "core %u starts before the previous one "
               "ends (0x%" PRIx64 " < 0x%" PRIx64 ")", core, start, prev_end);
      prev_end = end;

      if (core == 18)
         CHECK(end == 0x100000000ull + board_wls,
               "core 18 ends at 0x%" PRIx64 ", the block ends at 0x%" PRIx64,
               end, 0x100000000ull + board_wls);
   }

   /* 少一个核号：18 个分区的块过不了覆盖核对，且 18 号核的分区起点正好在块尾
    * （本轮页错误的地址 0x1fb000000、页内偏移 0 与此同形） */
   const uint64_t short_total =
      panvk_wls_core_stride(wls_size, instances) * 18ull;
   const uint64_t short_base = 0x1fb000000ull - short_total;
   uint64_t short_start, short_end;

   CHECK(!panvk_wls_layout_covers(short_total, wls_size,
                                  panvk_wls_encoded_instances(instances),
                                  core_id_range),
         "a block of 18 core ids covers a 19 core id layout");
   CHECK(panvk_wls_layout_covers(board_wls, wls_size,
                                 panvk_wls_encoded_instances(instances),
                                 core_id_range),
         "the 0x%" PRIx64 " board block does not cover its own layout",
         board_wls);
   panvk_wls_core_region(short_base, wls_size, instances, 18, &short_start,
                         &short_end);
   CHECK(short_start == 0x1fb000000ull && short_end == short_start +
            panvk_wls_core_stride(wls_size, instances),
         "core 18 of the short block is [0x%" PRIx64 ", 0x%" PRIx64 ")",
         short_start, short_end);
   CHECK(short_start == short_base + short_total,
         "core 18 starts at 0x%" PRIx64 ", the short block ends at 0x%" PRIx64,
         short_start, short_base + short_total);

   /* 本轮与上一轮的两个地址按「块尾在 0x1fb000000 的那块 WLS」换算：都落在块尾
    * 之后（核号 19，核号范围只有 0..18），页内偏移分别是 0 与 0x900 */
   static const uint64_t faults[] = {0x1fb000000ull, 0x1fb000900ull};
   const uint64_t fault_base = 0x1fb000000ull - board_wls;

   for (unsigned i = 0; i < sizeof(faults) / sizeof(faults[0]); i++) {
      struct panvk_wls_location loc;

      CHECK(panvk_wls_locate(fault_base, faults[i], wls_size, instances, &loc),
            "fault 0x%" PRIx64 " below the WLS base", faults[i]);
      CHECK(loc.core == 19 && loc.core >= core_id_range,
            "fault 0x%" PRIx64 " decodes to core %" PRIu64, faults[i],
            loc.core);
      CHECK(loc.instance == 0, "fault 0x%" PRIx64 ": instance %" PRIu64,
            faults[i], loc.instance);
      CHECK(loc.inner == (i == 0 ? 0 : 0x900ull),
            "fault 0x%" PRIx64 ": offset 0x%" PRIx64, faults[i], loc.inner);
      printf("WLS fault 0x%" PRIx64 ": core %" PRIu64 ", instance %" PRIu64
             ", offset 0x%" PRIx64 " of the block [0x%" PRIx64 ", 0x%" PRIx64
             ")\n",
             faults[i], loc.core, loc.instance, loc.inner, fault_base,
             fault_base + board_wls);
   }

   {
      struct panvk_wls_location loc;

      /* 基址之下的地址不换算 */
      CHECK(!panvk_wls_locate(fault_base, fault_base - 16, wls_size, instances,
                              &loc),
            "address below the WLS base");
   }

   char line[PANVK_REFUSAL_LINE_MAX];

   int wls_len = panvk_wls_format_refusal(line, sizeof(line), wls_size,
                                         instances, core_id_range, board_wls,
                                         short_total);

   CHECK(wls_len > 0 && (size_t)wls_len < sizeof(line),
         "the WLS refusal line is truncated: %d bytes, buffer %u", wls_len,
         (unsigned)sizeof(line));
   CHECK(strstr(line, "WLS of this dispatch needs 0x980000 bytes") &&
            strstr(line, "16 encoded instances per core") &&
            strstr(line, "x 19 core ids") &&
            strstr(line, "x 32768 bytes per workgroup") &&
            strstr(line, "0x900000 bytes"),
         "refusal line: %s", line);
   printf("WLS refusal line: %s\n", line);
}

/* 每线程栈覆盖着色器的暂存区，因此也覆盖最深一次暂存区访存（TLS 布局的不变式，
 * 与 pan_scratch_layout.h 的暂存区口径是同一条线上的账）。
 *
 * 三条串起来：
 *   1. pan_shader_info::tls_size = nir->scratch_size（bifrost_compile.c 的
 *      `info->tls_size = nir->scratch_size;`），而 nir_lower_vars_to_scratch 保证
 *      「最深一次 load/store_scratch 的末端 ≤ scratch_size」——布局与访存偏移取同一个
 *      size/align 回调，见 bifrost_scratch_layout 的 test_deepest_access_fits；
 *   2. 描述符的 TLS Size 字段 = panvk_tls_stack_shift(tls_size)，硬件按 16 << shift
 *      排每线程栈，也就是 panvk_tls_stack_bytes(tls_size)——按 16 对齐后取 2 的幂，
 *      对任何 tls_size **只增不减**；
 *   3. 整块 TLS = 每线程栈 × 每核实例数 × 核号范围，emit_tls 交出块之前用
 *      panvk_tls_layout_covers 再核一次。
 * 于是「每线程栈 ≥ 最深一次访存的末端」恒成立。
 *
 * 反过来说：账本那一条假设（TLS 每线程只排了 1024 字节，而某次访存到了 6144）要求
 * tls_size ≥ 6145，第 2 条给出每线程栈 ≥ 8192，与 1024 矛盾 ⇒ 那一档读数不能是
 * 「块比布局小」，只能是「地址算在别的块上」。本节把这条矛盾逐值算出来。
 */
static void
test_stack_covers_scratch(void)
{
   /* tls_size 是着色器报的字节数；每线程栈是按 16 对齐后取 2 的幂 */
   static const struct {
      uint32_t tls_size;
      uint32_t stack;
      const char *why;
   } rows[] = {
      {1, 16, "smallest non-zero"},
      {752, 1024, "开发板 FLASH_ATTN_EXT 那一轮最大的 tls_size"},
      {1024, 1024, "1024 正好是一档"},
      {1025, 2048, "再多一个字节就进位"},
      {4096, 4096, "dequant_iq1_s 那一档（自然步长）"},
      {6144, 8192, "账本假设里的最深偏移：6144 要求 8192 的栈"},
      {6145, 8192, "同上，多一个字节仍是 8192"},
      {8192, 8192, "iq1s_grid_gpu_const 单独一张表"},
      {12288, 16384, "两张表合计（自然步长，上一轮修法之后）"},
      {16384, 16384, "dequant_iq2_s"},
      {49152, 65536, "两张表合计（vec4 步长，上一轮修法之前）"},
      {65536, 65536, "64 KiB 那一档"},
   };

   struct pan_kmod_dev_props props = board_props();
   unsigned core_id_range;
   pan_query_core_count(&props, &core_id_range);
   const uint32_t instances = panvk_tls_instances_per_core(
      0, pan_query_thread_tls_alloc(&props));

   CHECK(instances == 2048 && core_id_range == 19,
         "board layout %u instances x %u core ids", instances, core_id_range);

   for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
      const uint32_t stack = panvk_tls_stack_bytes(rows[i].tls_size);
      const uint64_t block =
         panvk_tls_total_size(stack, instances, core_id_range);

      CHECK(stack == rows[i].stack, "tls_size %u: stack %u, want %u (%s)",
            rows[i].tls_size, stack, rows[i].stack, rows[i].why);
      /* 只增不减：取整不能把栈缩小到装不下暂存区 */
      CHECK(stack >= rows[i].tls_size,
            "tls_size %u: stack %u does not cover it", rows[i].tls_size, stack);
      /* 每线程栈必须是描述符能编码的那一档，且整块按它算 */
      CHECK(block == (uint64_t)stack * instances * core_id_range,
            "tls_size %u: block 0x%" PRIx64, rows[i].tls_size, block);

      printf("stack: tls_size %6u -> %6u bytes per thread, block 0x%09" PRIx64
             "  %s\n", rows[i].tls_size, stack, block, rows[i].why);
   }

   /* 账本那一条假设的反证，一步算完： */
   /* (a) 每线程栈 1024 的块，能装的最深访存末端至多 tls_size = 1024（栈 ≥ tls_size） */
   CHECK(panvk_tls_stack_bytes(1024) == 1024,
         "a 1024-byte stack comes from a scratch of at most 1024 bytes");
   /* (b) 想装下 6144 的偏移，tls_size 必须 ≥ 6145，栈就 ≥ 8192 */
   CHECK(panvk_tls_stack_bytes(6144 + 1) == 8192,
         "a 6144-byte stack offset needs an 8192-byte stack");
   CHECK(panvk_tls_stack_bytes(6144) == 8192,
         "even a scratch of exactly 6144 rounds up to 8192");
   /* (c) 所以「栈 1024 + 偏移 6144」不可能；那一档的块是 19 x 2048 x 8192 */
   const uint64_t wanted =
      panvk_tls_total_size(panvk_tls_stack_bytes(6144 + 1), instances,
                           core_id_range);
   CHECK(wanted == 0x13000000ull,
         "the block such a shader needs is 0x%" PRIx64 ", not 0x2600000 (1024)", wanted);
   printf("refutation: a 6144-byte access needs tls_size >= 6145 -> stack 8192 -> "
          "block 0x%" PRIx64 ", while a 1024-byte stack gives block 0x%" PRIx64
          "\n", wanted, panvk_tls_total_size(1024, instances, core_id_range));
}

int
main(void)
{
   test_stack_bytes();
   test_instances();
   test_board_sizes();
   test_board_faults();
   test_override_run();
   test_board_rt_block();
   test_va_budget();
   test_encoding_covers_allocation();
   test_wls_layout();
   test_env();
   test_diag_env();
   test_diag_all_env();
   test_stack_covers_scratch();

   if (failures) {
      printf("panvk_tls_layout: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_tls_layout: all checks passed\n");
   return 0;
}
