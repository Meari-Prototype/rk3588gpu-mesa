/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 间接内存拷贝（VK_KHR_copy_memory_indirect）的主机单测：
 *   1. 命令流算组数（csf/panvk_copy_mem_indirect.h）：内存里放一条 64 位的
 *      大小，用主机上的命令流求值器（tests/panvk_cs_eval.h）逐条执行算组数的
 *      指令，核对 JOB_SIZE_X、Y、Z。大小为 0、4、16、1024、0xFFFFFFFC、
 *      0x1_0000_0000 与 0x1_0000_0004；后两个的高 32 位不为 0，只取低 32 位的
 *      最小值会错成 4 或 0，因此这一项有守卫力。大小取自探针 vkcompute -copyind
 *      的 copyind_sizes 一组（4～1048588）与上游对 64 位大小的处理。
 *   2. 块偏移覆盖（libpan_copy.h 的 panlib_copy_mem_indirect_block_offset）：按
 *      libpan_copy.cl 的循环模拟全部线程（64 线程一组、16 字节一块、不足 16 字节
 *      按 4 字节），核对每个字节都被写到、写的总次数与脚本算出的相同。大小的
 *      集合是 copyind_sizes 一组，组数取 1、按用例 1 算出的组数、上限 16。
 *   3. 阶段映射：计算子队列的阶段掩码含 COPY_INDIRECT，顶点/分块与片元两条
 *      子队列不含。子队列掩码的换算（vk_stages_to_subqueue_mask）直接按这个
 *      函数算，由代码核对。
 *   4. 动态组数补写进推常量（csf/panvk_precomp_num_wg.h）：推常量按 CPU 打包
 *      时的样子放好（组数三个字是 panlib_dynamic_csf 的 0，参数区是命令地址），
 *      命令流先算组数、再补写、再发作业；发作业的那一刻核对推常量里的组数等于
 *      JOB_SIZE_X、Y、Z，参数区与 printf 地址不变，并用读回的组数模拟内核线程 0
 *      的循环，核对循环次数。另核对不补写（组数为 0）时循环到上限仍不结束，即
 *      开发板的现象。
 *
 * 期望值由脚本算出，不手算。
 *
 * 说明：不足 16 字节的块夹到 size - chunk 时尾部与上一块重叠，所以尾部最多被
 * 写两次（内容相同），不是每字节恰好一次。上游的内核就是这样取的（
 * panlib_copy_mem_indirect_block_offset），这里核对的是全部覆盖与写次数。
 */
// 文档：VK-CMD-COMP

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "genxml/cs_builder.h"

/* 这个头里有几个只给驱动源文件用的 static 函数，本测只调
 * panvk_get_subqueue_stages 与 vk_stages_to_subqueue_mask。未用函数的告警在
 * 编译单元末尾报出，因此对整个文件关掉。 */
#ifdef __clang__
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include "csf/panvk_cmd_buffer.h"

#include "csf/panvk_copy_mem_indirect.h"
#include "csf/panvk_precomp_num_wg.h"
#include "libpan_copy.h"
#include "libpan_dgc.h"
#include "libpan_shaders.h"

#include "panvk_cs_eval.h"

/* 求值器的内存地址与构造器容量。 */
#define SIZE_ADDR 0x00001000u
#define PUSH_ADDR 0x00002000u
#define BUILDER_REGS 96u
#define MAX_OUTPUT_SIZE 256u

/* 覆盖模拟用的静态缓冲：最大一条 1048588 字节加一块 16 字节。 */
#define MAX_COVER_SIZE (1048592u + 16u)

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

/* 建一条算组数的命令流：暂存 0 号对存大小的地址，2 号对存读回的大小。
 * push_addr 不为 0 时接着把组数补写进该处的推常量、再发一次计算作业，次序与
 * 驱动 dispatch_precomp 里动态组数一支相同；4 号对存推常量的地址。 */
static unsigned
build_stream(uint64_t *out, uint64_t size_addr, uint64_t push_addr)
{
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = BUILDER_REGS,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer buffer = {
      .cpu = out,
      .gpu = 0x0,
      .capacity = MAX_OUTPUT_SIZE,
   };

   memset(out, 0, MAX_OUTPUT_SIZE * sizeof(*out));
   cs_builder_init(&b, &conf, buffer);

   panvk_copy_mem_indirect_emit_wg_count(&b, size_addr, cs_reg64(&b, 66),
                                         cs_reg64(&b, 68));
   if (push_addr != 0) {
      panvk_precomp_emit_dyn_num_workgroups(&b, push_addr, cs_reg64(&b, 70));
      cs_run_compute(&b, 1, MALI_TASK_AXIS_X, (struct cs_shader_res_sel){0});
   }

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

/* 第 1 项：命令流从 64 位大小算出的组数。 */
static void
test_wg_count(void)
{
   /* 期望值取自 calc.py 的 "wg count" 一节。 */
   static const struct {
      uint64_t size;
      uint32_t wg;
   } cases[] = {
      { 0x0ull, 0 },
      { 0x4ull, 4 },
      { 0x10ull, 16 },
      { 0x400ull, 16 },
      { 0xFFFFFFFCull, 16 },
      { 0x100000000ull, 16 },
      { 0x100000004ull, 16 },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      uint64_t out[MAX_OUTPUT_SIZE];
      uint32_t words[2] = {
         (uint32_t)cases[i].size,
         (uint32_t)(cases[i].size >> 32),
      };

      const unsigned count = build_stream(out, SIZE_ADDR, 0);
      CHECK(count > 0, "size=0x%" PRIx64 ": 构造器拒绝了命令流",
            cases[i].size);
      if (count == 0)
         continue;

      struct panvk_cs_eval eval;
      panvk_cs_eval_init(&eval);
      CHECK(panvk_cs_eval_add_mem(&eval, SIZE_ADDR, words, sizeof(words)),
            "size=0x%" PRIx64 ": 登记大小的内存失败", cases[i].size);
      if (!panvk_cs_eval_run(&eval, out, count)) {
         printf("FAIL size=0x%" PRIx64 ": 求值器停止：%s\n", cases[i].size,
                eval.error == NULL ? "(无原因)" : eval.error);
         failures++;
         continue;
      }

      CHECK(eval.regs[MALI_COMPUTE_SR_JOB_SIZE_X] == cases[i].wg,
            "size=0x%" PRIx64 ": JOB_SIZE_X 期望 %u，实际 %u", cases[i].size,
            cases[i].wg, eval.regs[MALI_COMPUTE_SR_JOB_SIZE_X]);
      CHECK(eval.regs[MALI_COMPUTE_SR_JOB_SIZE_Y] == 1,
            "size=0x%" PRIx64 ": JOB_SIZE_Y 期望 1，实际 %u", cases[i].size,
            eval.regs[MALI_COMPUTE_SR_JOB_SIZE_Y]);
      CHECK(eval.regs[MALI_COMPUTE_SR_JOB_SIZE_Z] == 1,
            "size=0x%" PRIx64 ": JOB_SIZE_Z 期望 1，实际 %u", cases[i].size,
            eval.regs[MALI_COMPUTE_SR_JOB_SIZE_Z]);
   }
}

/* 第 2 项：按内核的循环模拟全部线程，核对覆盖与写次数。 */
static void
test_block_coverage(void)
{
   /* 期望值取自 calc_cov_table.py 生成的表：大小、组数、写入总次数。
    * 组数是 1、min(大小, 16) 与 16 三者去重。 */
   static const struct {
      uint64_t size;
      uint32_t groups;
      uint64_t writes;
   } cases[] = {
      { 4u, 1u, 4u },
      { 4u, 4u, 4u },
      { 4u, 16u, 4u },
      { 8u, 1u, 8u },
      { 8u, 8u, 8u },
      { 8u, 16u, 8u },
      { 12u, 1u, 12u },
      { 12u, 12u, 12u },
      { 12u, 16u, 12u },
      { 16u, 1u, 16u },
      { 16u, 16u, 16u },
      { 20u, 1u, 32u },
      { 20u, 16u, 32u },
      { 60u, 1u, 64u },
      { 60u, 16u, 64u },
      { 1020u, 1u, 1024u },
      { 1020u, 16u, 1024u },
      { 4096u, 1u, 4096u },
      { 4096u, 16u, 4096u },
      { 65540u, 1u, 65552u },
      { 65540u, 16u, 65552u },
      { 1048588u, 1u, 1048592u },
      { 1048588u, 16u, 1048592u },
   };
   static uint8_t coverage[MAX_COVER_SIZE];

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const uint64_t size = cases[i].size;
      const uint32_t groups = cases[i].groups;
      const uint32_t chunk =
         size >= PANLIB_COPY_MEM_INDIRECT_CHUNK_SIZE
            ? PANLIB_COPY_MEM_INDIRECT_CHUNK_SIZE
            : 4;
      const uint64_t stride = (uint64_t)groups *
                              PANLIB_COPY_MEM_INDIRECT_WG_SIZE * chunk;

      CHECK(size <= MAX_COVER_SIZE, "size=%" PRIu64 " 超出覆盖缓冲", size);
      if (size > MAX_COVER_SIZE)
         continue;

      memset(coverage, 0, size);

      for (uint64_t gid = 0;
           gid < (uint64_t)groups * PANLIB_COPY_MEM_INDIRECT_WG_SIZE; gid++) {
         uint64_t off = gid * chunk;

         for (; off < size; off += stride) {
            const uint64_t o =
               panlib_copy_mem_indirect_block_offset(off, size, chunk);

            for (uint64_t b = o; b < o + chunk; b++)
               coverage[b]++;
         }
      }

      uint64_t writes = 0;
      uint64_t uncovered = 0;

      for (uint64_t b = 0; b < size; b++) {
         writes += coverage[b];
         if (coverage[b] == 0)
            uncovered++;
      }

      CHECK(writes == cases[i].writes,
            "size=%" PRIu64 " groups=%u: 写入总次数期望 %" PRIu64
            "，实际 %" PRIu64,
            size, groups, cases[i].writes, writes);
      CHECK(uncovered == 0,
            "size=%" PRIu64 " groups=%u: 有 %" PRIu64 " 个字节没被写到", size,
            groups, uncovered);
   }
}

/* 第 3 项：阶段映射。 */
static void
test_stage_mapping(void)
{
   const VkPipelineStageFlags2 compute =
      panvk_get_subqueue_stages(PANVK_SUBQUEUE_COMPUTE);
   const VkPipelineStageFlags2 vt =
      panvk_get_subqueue_stages(PANVK_SUBQUEUE_VERTEX_TILER);
   const VkPipelineStageFlags2 frag =
      panvk_get_subqueue_stages(PANVK_SUBQUEUE_FRAGMENT);

   CHECK((compute & VK_PIPELINE_STAGE_2_COPY_INDIRECT_BIT_KHR) != 0,
         "计算子队列的阶段掩码缺 COPY_INDIRECT");
   CHECK((vt & VK_PIPELINE_STAGE_2_COPY_INDIRECT_BIT_KHR) == 0,
         "顶点/分块子队列的阶段掩码含 COPY_INDIRECT");
   CHECK((frag & VK_PIPELINE_STAGE_2_COPY_INDIRECT_BIT_KHR) == 0,
         "片元子队列的阶段掩码含 COPY_INDIRECT");
}

/* 第 4 项用的推常量：CPU 打包的一整块，sysvals 之后是拷贝内核的参数。 */
#define PUSH_BYTES                                                             \
   (BIFROST_PRECOMPILED_KERNEL_ARGS_OFFSET +                                   \
    sizeof(struct panlib_copy_mem_indirect_args))
#define CMD_ADDR 0x102000040ull
#define PRINTF_ADDR 0x1FF000000ull

/* 模拟循环的上限，远大于期望的最大次数（16 MiB 一条命令时 1024 次）。 */
#define LOOP_LIMIT 65536u

/* 内核线程 0 的循环次数（libpan_copy.cl 的 panlib_copy_mem_indirect：从偏移 0
 * 起，步长 = 组数 × 64 × 块）。到 limit 还没结束时回 limit。 */
static uint64_t
kernel_thread0_iterations(uint64_t size, uint32_t num_groups, uint64_t limit)
{
   const uint32_t chunk = size >= PANLIB_COPY_MEM_INDIRECT_CHUNK_SIZE
                             ? PANLIB_COPY_MEM_INDIRECT_CHUNK_SIZE
                             : 4;
   const uint64_t stride =
      (uint64_t)num_groups * PANLIB_COPY_MEM_INDIRECT_WG_SIZE * chunk;
   uint64_t n = 0;

   for (uint64_t off = 0; off < size && n < limit; off += stride)
      n++;

   return n;
}

/* 发作业那一刻推常量里的组数。 */
struct dyn_launch {
   const uint8_t *push;
   uint32_t num_wg[3];
   unsigned launches;
};

static bool
record_launch(struct panvk_cs_eval *eval, uint32_t opcode, uint32_t ip,
              void *data)
{
   struct dyn_launch *launch = data;

   (void)ip;
   if (opcode != MALI_CS_OPCODE_RUN_COMPUTE) {
      eval->error = "the stream launched a job that is not RUN_COMPUTE";
      return false;
   }

   memcpy(launch->num_wg, launch->push + PANVK_PRECOMP_NUM_WG_OFFSET,
          sizeof(launch->num_wg));
   launch->launches++;
   return true;
}

/* 第 4 项：动态组数补写进推常量。 */
static void
test_dyn_num_workgroups(void)
{
   /* 大小取自探针 vkcompute -copyind：copyind_sizes 的十个、copyind_zero 的 0 与
    * copyind_bw 的 16 MiB。开发板实测（驱动包 ）：copyind_sizes 的
    * 那一次提交里计算子队列不再前进，CSG 挂起请求 907061 us 未应答（上限
    * 900000 us）后被复位，探针记 vkWaitForFences 失败；内核读到的组数是打包时
    * 的 0。组数与线程 0 的循环次数由脚本按 min(大小, 16) 与
    * ceil(大小 / (组数 × 64 × 块)) 算出。 */
   static const struct {
      uint64_t size;
      uint32_t wg;
      uint64_t iters;
   } cases[] = {
      { 4u, 4u, 1u },
      { 8u, 8u, 1u },
      { 12u, 12u, 1u },
      { 16u, 16u, 1u },
      { 20u, 16u, 1u },
      { 60u, 16u, 1u },
      { 1020u, 16u, 1u },
      { 4096u, 16u, 1u },
      { 65540u, 16u, 5u },
      { 1048588u, 16u, 65u },
      { 0u, 0u, 0u },
      { 16777216u, 16u, 1024u },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const uint64_t size = cases[i].size;
      uint64_t out[MAX_OUTPUT_SIZE];
      uint32_t words[2] = { (uint32_t)size, (uint32_t)(size >> 32) };
      uint64_t push64[DIV_ROUND_UP(PUSH_BYTES, 8)];
      uint8_t *push = (uint8_t *)push64;

      /* 与驱动 dispatch_precomp 相同的打包：组数取网格的 count。 */
      const struct panlib_precomp_grid grid = panlib_dynamic_csf();
      struct bifrost_precompiled_kernel_sysvals sysvals;
      const struct panlib_copy_mem_indirect_args args = { CMD_ADDR };

      memset(&sysvals, 0, sizeof(sysvals));
      sysvals.num_workgroups.x = grid.count[0];
      sysvals.num_workgroups.y = grid.count[1];
      sysvals.num_workgroups.z = grid.count[2];
      sysvals.printf_buffer_address = PRINTF_ADDR;
      memset(push64, 0, sizeof(push64));
      bifrost_precompiled_kernel_prepare_push_uniforms(push, &args, sizeof(args),
                                                       &sysvals);

      /* 打包后的组数是 0，不补写时内核就读这个值，循环不结束。 */
      uint32_t packed[3];
      memcpy(packed, push + PANVK_PRECOMP_NUM_WG_OFFSET, sizeof(packed));
      CHECK(packed[0] == 0 && packed[1] == 0 && packed[2] == 0,
            "size=%" PRIu64 ": 打包后的组数期望 0,0,0，实际 %u,%u,%u", size,
            packed[0], packed[1], packed[2]);
      CHECK(kernel_thread0_iterations(size, packed[0], LOOP_LIMIT) ==
               (size == 0 ? 0 : LOOP_LIMIT),
            "size=%" PRIu64 ": 组数为 0 时的模拟循环应当到上限仍不结束", size);

      const unsigned count = build_stream(out, SIZE_ADDR, PUSH_ADDR);
      CHECK(count > 0, "size=%" PRIu64 ": 构造器拒绝了命令流", size);
      if (count == 0)
         continue;

      struct dyn_launch launch = { .push = push };
      struct panvk_cs_eval eval;
      panvk_cs_eval_init(&eval);
      eval.on_event = record_launch;
      eval.event_data = &launch;
      CHECK(panvk_cs_eval_add_mem(&eval, SIZE_ADDR, words, sizeof(words)) &&
               panvk_cs_eval_add_mem(&eval, PUSH_ADDR, push, PUSH_BYTES),
            "size=%" PRIu64 ": 登记内存失败", size);
      if (!panvk_cs_eval_run(&eval, out, count)) {
         printf("FAIL size=%" PRIu64 ": 求值器停止：%s\n", size,
                eval.error == NULL ? "(无原因)" : eval.error);
         failures++;
         continue;
      }

      CHECK(launch.launches == 1, "size=%" PRIu64 ": 发作业 %u 次，期望 1 次",
            size, launch.launches);
      CHECK(launch.num_wg[0] == cases[i].wg && launch.num_wg[1] == 1 &&
               launch.num_wg[2] == 1,
            "size=%" PRIu64 ": 发作业时推常量里的组数期望 %u,1,1，实际 %u,%u,%u",
            size, cases[i].wg, launch.num_wg[0], launch.num_wg[1],
            launch.num_wg[2]);
      CHECK(launch.num_wg[0] == eval.regs[MALI_COMPUTE_SR_JOB_SIZE_X] &&
               launch.num_wg[1] == eval.regs[MALI_COMPUTE_SR_JOB_SIZE_Y] &&
               launch.num_wg[2] == eval.regs[MALI_COMPUTE_SR_JOB_SIZE_Z],
            "size=%" PRIu64 ": 推常量里的组数与 JOB_SIZE 不同", size);

      uint64_t printf_addr;
      memcpy(&printf_addr,
             push + offsetof(struct bifrost_precompiled_kernel_sysvals,
                             printf_buffer_address),
             sizeof(printf_addr));
      CHECK(printf_addr == PRINTF_ADDR,
            "size=%" PRIu64 ": printf 地址被改成 0x%" PRIx64, size, printf_addr);
      CHECK(memcmp(push + BIFROST_PRECOMPILED_KERNEL_ARGS_OFFSET, &args,
                   sizeof(args)) == 0,
            "size=%" PRIu64 ": 内核参数区被改写", size);

      const uint64_t iters =
         kernel_thread0_iterations(size, launch.num_wg[0], LOOP_LIMIT);
      CHECK(iters == cases[i].iters,
            "size=%" PRIu64 ": 线程 0 的循环次数期望 %" PRIu64 "，实际 %" PRIu64
            "（%" PRIu64 " 即不结束）",
            size, cases[i].iters, iters, (uint64_t)LOOP_LIMIT);
   }
}

int
main(void)
{
   test_wg_count();
   test_block_coverage();
   test_stage_mapping();
   test_dyn_num_workgroups();

   if (failures != 0) {
      printf("%d checks failed\n", failures);
      return 1;
   }

   printf("panvk_copy_mem_indirect: all checks passed\n");
   return 0;
}
