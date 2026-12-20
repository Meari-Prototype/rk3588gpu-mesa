/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 长计算派发拆分决策的主机单测。
 *
 * 只测纯计算：开关的解析、一轮并发、速率的选取与更新、计划、片与长方体、时钟
 * 换算。输入取开发板实测的机器参数与三个矩阵乘的耗时，分块尺寸是按
 * llama.cpp 的惯例推断的，用例名里写明。
 *
 * 开发板实测（出处 rk3588gpu-win/docs/compute/ai-inference/perf-fixes/design.md）：
 *   - 4 个着色核（shader_present 0x50005），每核 2048 线程，每核寄存器数按
 *     "用满 64 个寄存器时线程数减半"推为 2048 × 32 = 65536 [推断]；
 *   - 生成阶段的 gate/up 矩阵向量乘 8960 个工作组、每组 16 线程，每次 2.40 ms；
 *   - 读提示词批次 512 的 gate/up 每次约 2.0 s，down 约 2.4 s。
 */
// 文档：VK-CMD-COMP

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_dispatch_split.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                            \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 本开发板的计算资源 */
#define BOARD_CORES 4u
#define BOARD_THREADS_PER_CORE 2048u
#define BOARD_REGS_PER_CORE 65536u

/* 一组开关，未设的为 NULL */
static struct panvk_split_env
env_all_unset(void)
{
   return (struct panvk_split_env){0};
}

static void
test_config_defaults(void)
{
   struct panvk_split_env env = env_all_unset();
   struct panvk_split_config cfg;
   char line[512];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   CHECK(cfg.enabled, "enabled %d", cfg.enabled);
   CHECK(cfg.target_ms == 500 && cfg.default_us == 1 &&
            cfg.max_pieces == 64 && cfg.shader_factor == 8 &&
            cfg.force_pieces == 0,
         "target %u default %u max %u factor %u force %u", cfg.target_ms,
         cfg.default_us, cfg.max_pieces, cfg.shader_factor, cfg.force_pieces);
   CHECK(strcmp(line, "split=on target_ms=500 default_us=1 max_pieces=64 "
                      "shader_factor=8 force_pieces=0") == 0,
         "line: %s", line);

   printf("config defaults: %s\n", line);
}

static void
test_config_switch(void)
{
   struct panvk_split_env env = env_all_unset();
   struct panvk_split_config cfg;
   char line[512];

   env.split = "0";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));
   CHECK(!cfg.enabled, "RK_VK_SPLIT=0 should turn the split off");
   CHECK(strncmp(line, "split=off ", 10) == 0, "line: %s", line);

   /* 只有恰好是 "0" 才关闭，"false"、"off"、空串都按打开 */
   const char *not_off[] = {"1", "false", "off", ""};
   for (unsigned i = 0; i < sizeof(not_off) / sizeof(not_off[0]); i++) {
      env.split = not_off[i];
      panvk_split_config_init(&cfg, &env, line, sizeof(line));
      CHECK(cfg.enabled, "RK_VK_SPLIT=\"%s\" should not turn the split off",
            not_off[i]);
   }

   printf("config switch: only \"0\" turns the split off\n");
}

static void
test_config_invalid(void)
{
   struct panvk_split_env env;
   struct panvk_split_config cfg;
   char line[512];

   /* 越界：目标段长 2000 毫秒超过 1900 */
   env = env_all_unset();
   env.target_ms = "2000";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));
   CHECK(cfg.enabled && cfg.target_ms == 500, "target %u", cfg.target_ms);
   CHECK(strcmp(line, "split=on target_ms=500 default_us=1 max_pieces=64 "
                      "shader_factor=8 force_pieces=0; "
                      "RK_VK_SPLIT_TARGET_MS=\"2000\" invalid "
                      "(want 10..1900), using 500") == 0,
         "line: %s", line);

   /* 不是十进制整数 */
   env = env_all_unset();
   env.default_us = "abc";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));
   CHECK(cfg.default_us == 1, "default_us %u", cfg.default_us);
   CHECK(strstr(line, "RK_VK_SPLIT_DEFAULT_US=\"abc\" invalid "
                      "(want 1..100000), using 1") != NULL,
         "line: %s", line);

   /* 空串同样不是数字 */
   env = env_all_unset();
   env.max_pieces = "";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));
   CHECK(cfg.max_pieces == 64, "max_pieces %u", cfg.max_pieces);
   CHECK(strstr(line, "RK_VK_SPLIT_MAX_PIECES=\"\" invalid (want 2..1024), "
                      "using 64") != NULL,
         "line: %s", line);

   /* 乘法倍数最小是 1，0 越界 */
   env = env_all_unset();
   env.shader_factor = "0";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));
   CHECK(cfg.shader_factor == 8, "shader_factor %u", cfg.shader_factor);

   /* 强制片数要么是 0，要么不少于 2 */
   env = env_all_unset();
   env.force_pieces = "1";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));
   CHECK(cfg.force_pieces == 0, "force_pieces %u", cfg.force_pieces);
   CHECK(strstr(line, "RK_VK_SPLIT_FORCE_PIECES=\"1\" invalid "
                      "(want 0 or 2..1024), using 0") != NULL,
         "line: %s", line);

   env = env_all_unset();
   env.force_pieces = "4";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));
   CHECK(cfg.force_pieces == 4, "force_pieces %u", cfg.force_pieces);
   CHECK(strstr(line, "invalid") == NULL, "line: %s", line);

   /* 一条非法值不会关掉整个功能 */
   printf("config invalid: kept enabled=%d, line: %s\n", cfg.enabled, line);
}

static void
test_config_invalid_many(void)
{
   struct panvk_split_env env = env_all_unset();
   struct panvk_split_config cfg;
   char line[512];

   /* 五个数值开关同时非法：说明行要逐条写全，末一条不能因截断而写不全 */
   env.target_ms = "2000";
   env.default_us = "abc";
   env.max_pieces = "1";
   env.shader_factor = "0";
   env.force_pieces = "1";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   CHECK(cfg.enabled && cfg.target_ms == 500 && cfg.default_us == 1 &&
            cfg.max_pieces == 64 && cfg.shader_factor == 8 &&
            cfg.force_pieces == 0,
         "target %u default %u max %u factor %u force %u", cfg.target_ms,
         cfg.default_us, cfg.max_pieces, cfg.shader_factor, cfg.force_pieces);

   const char *notes[] = {
      "RK_VK_SPLIT_TARGET_MS=\"2000\" invalid (want 10..1900), using 500",
      "RK_VK_SPLIT_DEFAULT_US=\"abc\" invalid (want 1..100000), using 1",
      "RK_VK_SPLIT_MAX_PIECES=\"1\" invalid (want 2..1024), using 64",
      "RK_VK_SPLIT_SHADER_FACTOR=\"0\" invalid (want 1..1024), using 8",
      "RK_VK_SPLIT_FORCE_PIECES=\"1\" invalid (want 0 or 2..1024), using 0",
   };

   for (unsigned i = 0; i < sizeof(notes) / sizeof(notes[0]); i++)
      CHECK(strstr(line, notes[i]) != NULL, "note %u missing (len %zu): %s", i,
            strlen(line), line);

   printf("config invalid x5: %s\n", line);
}

static void
test_config_values(void)
{
   struct panvk_split_env env = env_all_unset();
   struct panvk_split_config cfg;
   char line[512];

   env.target_ms = "1000";
   env.default_us = "250";
   env.max_pieces = "128";
   env.shader_factor = "4";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   CHECK(cfg.target_ms == 1000 && cfg.default_us == 250 &&
            cfg.max_pieces == 128 && cfg.shader_factor == 4,
         "target %u default %u max %u factor %u", cfg.target_ms,
         cfg.default_us, cfg.max_pieces, cfg.shader_factor);
   CHECK(strcmp(line, "split=on target_ms=1000 default_us=250 max_pieces=128 "
                      "shader_factor=4 force_pieces=0") == 0,
         "line: %s", line);

   printf("config values: %s\n", line);
}

static void
test_wave(void)
{
   /* 本开发板：4 核、每核 2048 线程、每核 65536 个寄存器 */
   uint32_t wave;

   /* gate/up 与 down 的矩阵乘着色器：用满 64 个寄存器，每组 128 线程 */
   wave = panvk_split_wave_wgs(BOARD_CORES, BOARD_THREADS_PER_CORE,
                               BOARD_REGS_PER_CORE, 64, 128);
   CHECK(wave == 32, "reg 64 local 128 -> %u", wave);

   /* 生成阶段的矩阵向量乘：每组 16 线程、寄存器数不超过 32 */
   wave = panvk_split_wave_wgs(BOARD_CORES, BOARD_THREADS_PER_CORE,
                               BOARD_REGS_PER_CORE, 28, 16);
   CHECK(wave == 512, "reg 28 local 16 -> %u", wave);

   /* 每组 1024 线程：每核 2 个工作组 */
   wave = panvk_split_wave_wgs(BOARD_CORES, BOARD_THREADS_PER_CORE,
                               BOARD_REGS_PER_CORE, 28, 1024);
   CHECK(wave == 8, "reg 28 local 1024 -> %u", wave);

   /* 每组线程数超过每核可驻留线程数时，每核仍算 1 个工作组 */
   wave = panvk_split_wave_wgs(1, 512, 65536, 32, 1024);
   CHECK(wave == 1, "one core, local 1024 -> %u", wave);

   /* 核数为 0 时按 1 个核算，仍给出每核的驻留工作组数 */
   wave = panvk_split_wave_wgs(0, 2048, 65536, 32, 128);
   CHECK(wave == 16, "no core -> %u", wave);

   printf("wave: 4 cores, 2048 threads/core, 65536 regs/core\n");
}

static void
test_rate_pick(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   struct panvk_split_rate rate = panvk_split_pick_rate(16741, 9000, &cfg);
   CHECK(rate.ps_per_inv == 16741 && rate.src == PANVK_SPLIT_RATE_EXACT,
         "exact: ps %" PRIu64 " src %s", rate.ps_per_inv,
         panvk_split_rate_src_name(rate.src));

   rate = panvk_split_pick_rate(0, 9000, &cfg);
   CHECK(rate.ps_per_inv == 72000 && rate.src == PANVK_SPLIT_RATE_SHADER,
         "shader: ps %" PRIu64 " src %s", rate.ps_per_inv,
         panvk_split_rate_src_name(rate.src));

   rate = panvk_split_pick_rate(0, 0, &cfg);
   CHECK(rate.ps_per_inv == 1000000ull &&
            rate.src == PANVK_SPLIT_RATE_DEFAULT,
         "default: ps %" PRIu64 " src %s", rate.ps_per_inv,
         panvk_split_rate_src_name(rate.src));

   /* 倍数大到溢出时饱和，不回绕成很小的值 */
   cfg.shader_factor = 1024;
   rate = panvk_split_pick_rate(0, UINT64_MAX / 2, &cfg);
   CHECK(rate.ps_per_inv == UINT64_MAX, "saturated ps %" PRIu64,
         rate.ps_per_inv);

   printf("rate pick: exact %s, shader %s, default %s\n",
          panvk_split_rate_src_name(PANVK_SPLIT_RATE_EXACT),
          panvk_split_rate_src_name(PANVK_SPLIT_RATE_SHADER),
          panvk_split_rate_src_name(PANVK_SPLIT_RATE_DEFAULT));
}

static void
test_rate_update(void)
{
   /* 实测偏小时按旧值衰减，每步减四分之一 */
   uint64_t ps = 0;

   ps = panvk_split_rate_update(ps, 1000);
   CHECK(ps == 1000, "first measurement -> %" PRIu64, ps);
   ps = panvk_split_rate_update(ps, 500);
   CHECK(ps == 750, "decay 1 -> %" PRIu64, ps);
   ps = panvk_split_rate_update(ps, 500);
   CHECK(ps == 563, "decay 2 -> %" PRIu64, ps);

   /* 实测偏大时立刻采用 */
   ps = panvk_split_rate_update(ps, 5000);
   CHECK(ps == 5000, "slow measurement -> %" PRIu64, ps);

   /* 旧值不会衰减到 0 以下 */
   ps = panvk_split_rate_update(4, 0);
   CHECK(ps == 3, "small old value -> %" PRIu64, ps);

   printf("rate update: 1000, then 500 twice -> 750, 563\n");
}

static void
test_clock(void)
{
   /* 24 MHz 与 1 GHz 下 10 秒的时钟数都不溢出 */
   CHECK(panvk_split_ticks_to_ns(240000000ull, 24000000ull) == 10000000000ull,
         "24 MHz, 10 s");
   CHECK(panvk_split_ticks_to_ns(10000000000ull, 1000000000ull) ==
            10000000000ull,
         "1 GHz, 10 s");

   /* 余数单独换算，误差不超过 1 ns */
   CHECK(panvk_split_ticks_to_ns(240000001ull, 24000000ull) ==
            10000000041ull,
         "24 MHz, 10 s + 1 tick");

   /* 频率为 0 时设备没有时间戳，返回 0 */
   CHECK(panvk_split_ticks_to_ns(12345, 0) == 0, "zero frequency");

   /* 2.40 ms 里 143360 次调用：16741 ps */
   CHECK(panvk_split_ps_per_inv(2400000ull, 143360) == 16741,
         "ps per invocation %" PRIu64,
         panvk_split_ps_per_inv(2400000ull, 143360));
   CHECK(panvk_split_ps_per_inv(100, 0) == 0, "no invocation");

   printf("clock: 24 MHz and 1 GHz, 10 s = 10000000000 ns\n");
}

static struct panvk_split_plan
make_plan_src(uint32_t x, uint32_t y, uint32_t z, uint32_t local, uint32_t wave,
              uint64_t ps, enum panvk_split_rate_src src, uint64_t carry,
              const struct panvk_split_config *cfg)
{
   struct panvk_split_dispatch dispatch = {
      .num_wg = {x, y, z},
      .local_size = local,
      .indirect = false,
      .wls = false,
   };

   return panvk_split_make_plan(&dispatch, wave, ps, src, carry, cfg);
}

/* 同上，但着色器用工作组共享内存（一次性调用里循环多遍的写法） */
static struct panvk_split_plan
make_plan_wls(uint32_t x, uint32_t y, uint32_t z, uint32_t local, uint32_t wave,
              uint64_t ps, enum panvk_split_rate_src src, uint64_t carry,
              const struct panvk_split_config *cfg)
{
   struct panvk_split_dispatch dispatch = {
      .num_wg = {x, y, z},
      .local_size = local,
      .indirect = false,
      .wls = true,
   };

   return panvk_split_make_plan(&dispatch, wave, ps, src, carry, cfg);
}

/* 已测过速率的派发：估时与切片的规则按这一档核对。没测过速率的那一条另有
 * test_plan_first_run */
static struct panvk_split_plan
make_plan(uint32_t x, uint32_t y, uint32_t z, uint32_t local, uint32_t wave,
          uint64_t ps, uint64_t carry, struct panvk_split_config *cfg)
{
   return make_plan_src(x, y, z, local, wave, ps, PANVK_SPLIT_RATE_EXACT, carry,
                        cfg);
}

static void
test_plan_fits(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   /* 生成阶段的 gate/up 矩阵向量乘（8960×1×1、每组 16 线程），实测每次
    * 2.40 ms：比目标段长短得多，不拆也不切段 */
   uint64_t ps = panvk_split_ps_per_inv(2400000ull, 143360);
   CHECK(ps == 16741, "generation ps %" PRIu64, ps);
   struct panvk_split_plan plan = make_plan(8960, 1, 1, 16, 512, ps, 0, &cfg);

   CHECK(plan.est_ns == 2399989 && plan.pieces == 1 &&
            plan.reason == PANVK_SPLIT_REASON_FITS && !plan.cut_before,
         "est %" PRIu64 " pieces %u reason %s", plan.est_ns, plan.pieces,
         panvk_split_reason_name(plan.reason));
   CHECK(plan.carry_ns == plan.est_ns, "carry %" PRIu64, plan.carry_ns);

   /* 本段已累计 499 ms：加上它超过 500 ms，在它之前切段 */
   plan = make_plan(8960, 1, 1, 16, 512, ps, 499000000ull, &cfg);
   CHECK(plan.pieces == 1 && plan.cut_before &&
            plan.reason == PANVK_SPLIT_REASON_CUT,
         "pieces %u cut %d reason %s", plan.pieces, plan.cut_before,
         panvk_split_reason_name(plan.reason));
   CHECK(plan.carry_ns == plan.est_ns, "carry %" PRIu64, plan.carry_ns);

   /* 本段已累计 497 ms：加上它仍不超过 500 ms，不切 */
   plan = make_plan(8960, 1, 1, 16, 512, ps, 497000000ull, &cfg);
   CHECK(!plan.cut_before && plan.reason == PANVK_SPLIT_REASON_FITS &&
            plan.carry_ns == 499399989ull,
         "cut %d carry %" PRIu64, plan.cut_before, plan.carry_ns);

   printf("plan fits: 2.40 ms generation dispatch, cut at a 499 ms carry\n");
}

static void
test_plan_split(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];
   uint64_t ps;

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   /* 读提示词批次 512 的 gate/up（140×8×1、每组 128 线程，分块尺寸按 128×128
    * 推断）。同一二进制别的推送常量测到 50 µs，乘 8 得每次调用 400 µs，估计 57.3 s */
   struct panvk_split_plan plan =
      make_plan(140, 8, 1, 128, 32, 400000000ull, 0, &cfg);

   CHECK(plan.invocations == 143360, "inv %" PRIu64, plan.invocations);
   CHECK(plan.est_ns == 57344000000ull, "est %" PRIu64, plan.est_ns);
   /* 一轮 32 个工作组就要 1.6 s，片不小于一轮，35 片每片一轮 */
   CHECK(plan.pieces == 35 && plan.piece_wgs == 32 &&
            plan.reason == PANVK_SPLIT_REASON_CAPPED,
         "pieces %u piece_wgs %" PRIu64 " reason %s", plan.pieces,
         plan.piece_wgs, panvk_split_reason_name(plan.reason));
   CHECK(plan.carry_ns == 1638400000ull, "carry %" PRIu64, plan.carry_ns);

   /* 同一派发有实测值（约 2.0 s）：每片 8 轮、不超过 500 ms */
   ps = panvk_split_ps_per_inv(1999999877ull, 143360);
   CHECK(ps == 13950891, "measured ps %" PRIu64, ps);
   plan = make_plan(140, 8, 1, 128, 32, ps, 0, &cfg);
   CHECK(plan.est_ns == 1999999733ull, "est %" PRIu64, plan.est_ns);
   CHECK(plan.pieces == 5 && plan.piece_wgs == 256 &&
            plan.reason == PANVK_SPLIT_REASON_SPLIT,
         "pieces %u piece_wgs %" PRIu64 " reason %s", plan.pieces,
         plan.piece_wgs, panvk_split_reason_name(plan.reason));
   CHECK(plan.carry_ns == 171428548ull, "carry %" PRIu64, plan.carry_ns);

   /* down（24×8×1、每组 128 线程，6 轮）约 2.4 s：每轮 400 ms，每片一轮 */
   ps = panvk_split_ps_per_inv(2400000000ull, 24576);
   CHECK(ps == 97656250, "down ps %" PRIu64, ps);
   plan = make_plan(24, 8, 1, 128, 32, ps, 0, &cfg);
   CHECK(plan.pieces == 6 && plan.piece_wgs == 32 &&
            plan.reason == PANVK_SPLIT_REASON_SPLIT,
         "pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   /* 大档的 down（12×4×1、每组 128 线程，分块尺寸按 128×128 推断）：48 个
    * 工作组只有 2 轮，一轮 1.2 s，拆到一轮仍超过目标 */
   ps = panvk_split_ps_per_inv(2400000000ull, 6144);
   plan = make_plan(12, 4, 1, 128, 32, ps, 0, &cfg);
   CHECK(plan.pieces == 2 && plan.reason == PANVK_SPLIT_REASON_CAPPED,
         "pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   /* 整个派发不够一轮：8 个工作组、每组 1024 线程按缺省速率估计 3.3 s */
   plan = make_plan(8, 1, 1, 1024, 32, 400000000ull, 0, &cfg);
   CHECK(plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_BELOW_WAVE,
         "pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   printf("plan split: gate/up 35 pieces (capped), measured 5 pieces (split), "
          "down 6 pieces\n");
}

static void
test_plan_force(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));
   cfg.force_pieces = 4;

   /* 37×11×3 是 vkcompute 的 -split 一项的网格 */
   struct panvk_split_plan plan =
      make_plan(37, 11, 3, 128, 4368, 400000000ull, 0, &cfg);
   CHECK(plan.pieces == 4 && plan.piece_wgs == 306 &&
            plan.reason == PANVK_SPLIT_REASON_FORCED,
         "pieces %u piece_wgs %" PRIu64 " reason %s", plan.pieces,
         plan.piece_wgs, panvk_split_reason_name(plan.reason));

   uint64_t sum = 0;
   for (uint32_t i = 0; i < plan.pieces; i++)
      sum += panvk_split_piece_wgs(&plan, 1221, i);
   CHECK(sum == 1221, "piece workgroups sum %" PRIu64, sum);

   /* 累计不为 0 时先切段 */
   plan = make_plan(37, 11, 3, 128, 4368, 400000000ull, 1000000, &cfg);
   CHECK(plan.cut_before, "forced plan should cut before");

   /* 工作组数少于设定的片数时不强制 */
   plan = make_plan(2, 1, 1, 16, 512, 400000000ull, 0, &cfg);
   CHECK(plan.reason != PANVK_SPLIT_REASON_FORCED, "reason %s",
         panvk_split_reason_name(plan.reason));

   printf("plan force: 37x11x3 in 4 pieces of 306 workgroups\n");
}

static void
test_plan_indirect(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];
   struct panvk_split_dispatch dispatch = {
      .num_wg = {1, 1, 1},
      .local_size = 64,
      .indirect = true,
   };
   char desc[256];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   struct panvk_split_plan plan =
      panvk_split_make_plan(&dispatch, 32, 400000000ull,
                            PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.pieces == 1 && !plan.cut_before &&
            plan.reason == PANVK_SPLIT_REASON_INDIRECT,
         "pieces %u cut %d reason %s", plan.pieces, plan.cut_before,
         panvk_split_reason_name(plan.reason));
   /* 按一整段计入累计，后面的派发另起一段 */
   CHECK(plan.carry_ns == 500000000ull, "carry %" PRIu64, plan.carry_ns);

   plan = panvk_split_make_plan(&dispatch, 32, 400000000ull,
                                PANVK_SPLIT_RATE_DEFAULT, 100000000ull, &cfg);
   CHECK(plan.cut_before && plan.carry_ns == 500000000ull,
         "cut %d carry %" PRIu64, plan.cut_before, plan.carry_ns);

   panvk_split_format_plan(desc, sizeof(desc), &dispatch, &plan, &cfg);
   CHECK(strstr(desc, "reason=indirect") != NULL, "line: %s", desc);

   printf("plan indirect: one piece, counts as a whole 500 ms segment\n");
}

static void
test_plan_edges(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   /* 空派发：1 片、不切段、累计不变 */
   struct panvk_split_plan plan =
      make_plan(0, 0, 0, 64, 32, 400000000ull, 123, &cfg);
   CHECK(plan.pieces == 1 && !plan.cut_before &&
            plan.reason == PANVK_SPLIT_REASON_FITS && plan.carry_ns == 123,
         "empty dispatch: pieces %u carry %" PRIu64, plan.pieces,
         plan.carry_ns);

   /* 开关关闭：不参与，累计不变 */
   cfg.enabled = false;
   plan = make_plan(100, 1, 1, 64, 32, 400000000ull, 123, &cfg);
   CHECK(plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_DISABLED &&
            plan.carry_ns == 123,
         "disabled: pieces %u carry %" PRIu64, plan.pieces, plan.carry_ns);
   cfg.enabled = true;

   /* 65535×65535×65535、每组 1024 线程：估计饱和，片数不超过上限 */
   plan = make_plan(65535, 65535, 65535, 1024, 8, 400000000ull, 0, &cfg);
   CHECK(plan.est_ns == UINT64_MAX / 1000, "est %" PRIu64, plan.est_ns);
   CHECK(plan.pieces == 64 && plan.piece_wgs == 4397845187584ull,
         "pieces %u piece_wgs %" PRIu64, plan.pieces, plan.piece_wgs);
   CHECK(plan.piece_wgs * plan.pieces >= 281462092005375ull,
         "piece_wgs %" PRIu64 " x %u does not cover the grid", plan.piece_wgs,
         plan.pieces);
   CHECK(plan.reason == PANVK_SPLIT_REASON_CAPPED, "reason %s",
         panvk_split_reason_name(plan.reason));

   /* 上限调小后片数随之减少，仍覆盖整个网格 */
   cfg.max_pieces = 8;
   plan = make_plan(65535, 65535, 65535, 1024, 8, 400000000ull, 0, &cfg);
   CHECK(plan.pieces == 8, "pieces %u with max 8", plan.pieces);
   CHECK(plan.piece_wgs * plan.pieces >= 281462092005375ull,
         "piece_wgs %" PRIu64 " x %u does not cover the grid", plan.piece_wgs,
         plan.pieces);

   printf("plan edges: empty, disabled, 65535^3 within the piece limit\n");
}

static void
test_plan_line(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];
   char desc[512];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   /* 没有实测值、调用数不到第一次运行的下限（32768）：计划行的每一项都按缺省
    * 速率那一档写出来 */
   struct panvk_split_dispatch dispatch = {
      .num_wg = {128, 1, 1},
      .local_size = 128,
      .indirect = false,
   };
   struct panvk_split_plan plan =
      panvk_split_make_plan(&dispatch, 32, 1000000ull,
                            PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);

   panvk_split_format_plan(desc, sizeof(desc), &dispatch, &plan, &cfg);
   CHECK(strcmp(desc, "wg=128x1x1 local=128 inv=16384 ps_per_inv=1000000 "
                      "src=default est_ms=16 target_ms=500 wave_wgs=32 "
                      "pieces=1 piece_wgs=128 cut_before=0 "
                      "reason=unmeasured") == 0,
         "line: %s", desc);

   printf("plan line: %s\n", desc);
}

/* 每个长方体按线性序覆盖的起始下标与长度 */
static void
check_boxes(uint32_t gx, uint32_t gy, uint32_t gz, uint64_t first,
            uint64_t count)
{
   struct panvk_split_box boxes[PANVK_SPLIT_BOXES_MAX];
   unsigned n = panvk_split_range_boxes(gx, gy, gz, first, count, boxes);
   uint64_t next = first;
   uint64_t total = (uint64_t)gx * gy * gz;

   CHECK(n >= 1 && n <= PANVK_SPLIT_BOXES_MAX, "grid %ux%ux%u [%" PRIu64
         ", +%" PRIu64 "): %u boxes", gx, gy, gz, first, count, n);

   for (unsigned i = 0; i < n; i++) {
      struct panvk_split_box *b = &boxes[i];

      CHECK(b->w > 0 && b->h > 0 && b->d > 0, "empty box %u", i);
      CHECK((uint64_t)b->x + b->w <= gx && (uint64_t)b->y + b->h <= gy &&
               (uint64_t)b->z + b->d <= gz,
            "grid %ux%ux%u: box %u out of range", gx, gy, gz, i);

      for (uint32_t z = b->z; z < b->z + b->d; z++) {
         for (uint32_t y = b->y; y < b->y + b->h; y++) {
            uint64_t start = b->x + (uint64_t)gx * (y + (uint64_t)gy * z);

            CHECK(start == next, "grid %ux%ux%u: box %u starts at %" PRIu64
                  ", expected %" PRIu64, gx, gy, gz, i, start, next);
            next += b->w;
         }
      }
   }

   CHECK(next == first + count && next <= total,
         "grid %ux%ux%u [%" PRIu64 ", +%" PRIu64 "): covered up to %" PRIu64,
         gx, gy, gz, first, count, next);
}

static void
test_boxes(void)
{
   /* 固定网格：全网格一个长方体，以及若干片长 */
   const struct {
      uint32_t x, y, z;
   } grids[] = {
      {1, 1, 1}, {37, 11, 3}, {8960, 1, 1}, {140, 8, 1}, {24, 8, 1},
   };

   for (unsigned g = 0; g < sizeof(grids) / sizeof(grids[0]); g++) {
      uint64_t total = (uint64_t)grids[g].x * grids[g].y * grids[g].z;

      check_boxes(grids[g].x, grids[g].y, grids[g].z, 0, total);

      for (uint64_t first = 0; first < total; first += 7) {
         uint64_t count = total - first;

         if (count > 33)
            count = 33;
         check_boxes(grids[g].x, grids[g].y, grids[g].z, first, count);
      }
   }

   /* 随机网格与随机片长，片长按线性序取值 */
   uint32_t seed = 20261106;
   for (unsigned round = 0; round < 2000; round++) {
      uint32_t gx, gy, gz;

      seed = seed * 1103515245u + 12345u;
      gx = (seed >> 16) % 40 + 1;
      seed = seed * 1103515245u + 12345u;
      gy = (seed >> 16) % 12 + 1;
      seed = seed * 1103515245u + 12345u;
      gz = (seed >> 16) % 6 + 1;

      uint64_t total = (uint64_t)gx * gy * gz;

      seed = seed * 1103515245u + 12345u;
      uint64_t first = (seed >> 8) % total;
      seed = seed * 1103515245u + 12345u;
      uint64_t count = (seed >> 8) % (total - first) + 1;

      check_boxes(gx, gy, gz, first, count);
   }

   /* 三个片长连续排开，合起来是整个网格 */
   struct panvk_split_plan plan = {
      .piece_wgs = 400,
   };
   uint64_t next = 0;

   for (uint32_t i = 0; i < 3; i++) {
      uint64_t wgs = panvk_split_piece_wgs(&plan, 1000, i);

      check_boxes(10, 10, 10, next, wgs);
      next += wgs;
   }
   CHECK(next == 1000, "last piece ends at %" PRIu64, next);

   printf("boxes: every piece covers the grid exactly once, at most 5 boxes\n");
}

/*
 * 没有实测值的派发。规则按估时走，不再按调用数硬拆：
 *   - 估时不超过目标段长（500 ms）时不拆，也不标 first，标 unmeasured：单独成段并
 *     实测。缺省速率 1 µs 对普通算子偏高，开发板 benchncnn 的拆分行里 32～155 ms 的
 *     派发拆开只剩每片的固定开销，四个检测类模型因此比不拆慢 25%～41%；
 *   - 估时超过目标段长、调用数到下限、够两轮时，按整轮等分成至多 16 片，标 first；
 *   - 估时超过目标但整个派发不到一轮时拆不开，标 below_wave。
 *
 * 输入是开发板 `/perf/win-t23-ncnn/benchncnn-gpu.err.txt` 的拆分行与
 * 同一行的模型读数。日志只写前 16 行，`mobilenet`（57×57×1）与
 * `squeezenet`（806×3×1）的原文在日志里；`squeezenet_ssd`、
 * `mobilenet_ssd_int8`、`nanodet_m` 自己的拆分行在前 16 行之外。下面 15×15×8、
 * 8×8×16、4×4×32 三条取自日志，在 `squeezenet` 的结果之前，
 * 属于先运行的那一轮（`squeezenet`），只是同一轮里 SSD/检测头一类形状的代表，不是
 * 那三个慢模型自己的参数。
 *
 * 当前规则：只要没有实测值、调用数不少于 32768 且够两轮就拆，不看估时。
 * 下面估时低于目标的前七条因此返回 reason=first（mobilenet 10 片、
 * squeezenet 5 片、9663×1×1 10 片、15×15×8 15 片、8×8×16 8 片、4×4×32 4 片、
 * 31 250×1×1 16 片）。
 */
static void
test_plan_first_run(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];
   struct panvk_split_plan plan;

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   /* mobilenet 的拆分行原文：wg=57x57x1 local=48 inv=155952 ps_per_inv=1000000
    * src=default est_ms=155 target_ms=500 wave_wgs=168 pieces=10 piece_wgs=336
    * cut_before=1 reason=first，模型读数 min=32.12、不拆 25.64 */
   plan = make_plan_src(57, 57, 1, 48, 168, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 155952 && plan.est_ns == 155952000ull,
         "mobilenet inv %" PRIu64 " est %" PRIu64, plan.invocations,
         plan.est_ns);
   CHECK(plan.pieces == 1 && !plan.cut_before &&
            plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "mobilenet (155 ms < 500 ms) must not split: pieces %u reason %s",
         plan.pieces, panvk_split_reason_name(plan.reason));
   /* 本段在它之后按记满算：下一个派发另起一段 */
   CHECK(plan.carry_ns == 500000000ull, "mobilenet carry %" PRIu64,
         plan.carry_ns);

   /* squeezenet 的第一条拆分行原文：wg=806x3x1 local=16 inv=38688 est_ms=38
    * wave_wgs=512 pieces=5 reason=first */
   plan = make_plan_src(806, 3, 1, 16, 512, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 38688 && plan.est_ns == 38688000ull,
         "squeezenet inv %" PRIu64 " est %" PRIu64, plan.invocations,
         plan.est_ns);
   CHECK(plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "squeezenet (38 ms < 500 ms) must not split: pieces %u reason %s",
         plan.pieces, panvk_split_reason_name(plan.reason));

   /* squeezenet_int8 的拆分行原文：wg=9663x1x1 local=16 inv=154608 est_ms=154
    * wave_wgs=512 pieces=10 reason=first */
   plan = make_plan_src(9663, 1, 1, 16, 512, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "squeezenet_int8 (154 ms) must not split: pieces %u reason %s",
         plan.pieces, panvk_split_reason_name(plan.reason));

   /* 同一轮里 SSD/检测头的形状代表（下三行原文的 wg/local/inv/est/wave 全部取自日志
    * 它们不是那三个慢模型自己的参数，三个模型的拆分行在前 16 行之外） */
   plan = make_plan_src(15, 15, 8, 64, 128, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 115200 &&
            plan.reason == PANVK_SPLIT_REASON_UNMEASURED && plan.pieces == 1,
         "squeezenet_ssd-class 115 ms: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   plan = make_plan_src(8, 8, 16, 64, 128, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 65536 && plan.pieces == 1 &&
            plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "mobilenet_ssd_int8-class 65 ms: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   plan = make_plan_src(4, 4, 32, 64, 128, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 32768 && plan.pieces == 1 &&
            plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "nanodet_m-class 32 ms: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   /* 估时正好等于目标段长（500000 次调用 × 1 µs）：不超过，不拆 */
   plan = make_plan_src(31250, 1, 1, 16, 512, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 500000 && plan.est_ns == 500000000ull &&
            plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "exactly at target: pieces %u est %" PRIu64 " reason %s", plan.pieces,
         plan.est_ns, panvk_split_reason_name(plan.reason));

   /* 估时超过目标段长：仍按第一次运行拆，每片整数轮、不超过 16 片 */
   plan = make_plan_src(8192, 1, 1, 64, 128, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 524288 && plan.est_ns == 524288000ull,
         "over target inv %" PRIu64 " est %" PRIu64, plan.invocations,
         plan.est_ns);
   CHECK(plan.pieces == PANVK_SPLIT_FIRST_PIECES && plan.piece_wgs == 512 &&
            plan.reason == PANVK_SPLIT_REASON_FIRST_RUN,
         "over target first run: pieces %u piece_wgs %" PRIu64 " reason %s",
         plan.pieces, plan.piece_wgs, panvk_split_reason_name(plan.reason));
   /* 拆出的片本身要实测；最后一片的真实耗时不知道，本段按记满算，下一个派发另起
    * 一段 */
   CHECK(plan.carry_ns == 500000000ull, "first run fills the segment: %" PRIu64,
         plan.carry_ns);
   plan = make_plan_src(8192, 1, 1, 64, 128, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 100000000ull, &cfg);
   CHECK(plan.pieces == PANVK_SPLIT_FIRST_PIECES && plan.cut_before &&
            plan.carry_ns == 500000000ull,
         "first run after a measured carry: pieces %u cut %d carry %" PRIu64,
         plan.pieces, plan.cut_before, plan.carry_ns);

   /* 目标段长调小后，估时不到 500 ms 的缺省档派发也能越过目标：调用数不到第一次
    * 运行的下限（32768），落到按估时切的那一条。缺省档拆出的最后一片同样按记满算
    * （目标段长 10 ms） */
   env.target_ms = "10";
   panvk_split_config_init(&cfg, &env, line, sizeof(line));
   plan = make_plan_src(128, 1, 1, 128, 32, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 16384 && plan.est_ns == 16384000ull,
         "small target inv %" PRIu64 " est %" PRIu64, plan.invocations,
         plan.est_ns);
   CHECK(plan.pieces == 2 && plan.piece_wgs == 64 &&
            plan.reason == PANVK_SPLIT_REASON_SPLIT &&
            plan.carry_ns == 10000000ull,
         "small target split: pieces %u piece_wgs %" PRIu64 " carry %" PRIu64
         " reason %s",
         plan.pieces, plan.piece_wgs, plan.carry_ns,
         panvk_split_reason_name(plan.reason));
   env.target_ms = NULL;
   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   /* vkcompute -long 1024×1×1、每组 64 线程、65536 次调用、一轮 128 个工作组：
    * 缺省估时只有 65 ms，低于目标。按第一次运行拆 8 片（开发板实测 7.3 s 的第一次
    * 运行靠它留在 2 s 以内）；现在不拆，只单独成段并实测——单个派发本身超过 2 s 时
    * 第一次运行仍是一个超长的包，见模块文档的未决项。 */
   plan = make_plan_src(1024, 1, 1, 64, 128, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 65536 && plan.pieces == 1 &&
            plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "long 65 ms < 500 ms: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   /* 本段已有累计时，没有实测值的派发在它之前切段，不拿缺省估时去加：缺省速率对
    * 普通算子偏高 5.4～500 倍、对循环很重的着色器又偏低到 56 倍，相加的结果两头都
    * 不可信。它之后本段按记满算 */
   plan = make_plan_src(57, 57, 1, 48, 168, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 600000000ull, &cfg);
   CHECK(plan.pieces == 1 && plan.cut_before &&
            plan.reason == PANVK_SPLIT_REASON_UNMEASURED &&
            plan.carry_ns == 500000000ull,
         "default rate runs alone: pieces %u cut %d carry %" PRIu64 " reason %s",
         plan.pieces, plan.cut_before, plan.carry_ns,
         panvk_split_reason_name(plan.reason));

   /* 本段累计很小（1 ns）时同样先切段：缺省估时说不出它与前面的工作合起来多长 */
   plan = make_plan_src(57, 57, 1, 48, 168, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 1, &cfg);
   CHECK(plan.cut_before && plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "default rate after a tiny carry: cut %d reason %s", plan.cut_before,
         panvk_split_reason_name(plan.reason));

   /* 同一段累计换成实测档（生成阶段矩阵向量乘的 16741 ps）：照旧在它之前切段，
    * 切段后新段只含这次派发的估时 */
   plan = make_plan_src(57, 57, 1, 48, 168, 16741ull, PANVK_SPLIT_RATE_EXACT,
                        600000000ull, &cfg);
   CHECK(plan.pieces == 1 && plan.cut_before &&
            plan.reason == PANVK_SPLIT_REASON_CUT &&
            plan.carry_ns == 2610792ull,
         "measured rate cuts at the same carry: pieces %u cut %d carry %" PRIu64,
         plan.pieces, plan.cut_before, plan.carry_ns);

   /* 调用数不到下限（开发板 text-new.err.txt 的 24×1×1、每组 256 线程，6144 次调用） */
   plan = make_plan_src(24, 1, 1, 256, 32, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.pieces == 1 && !plan.cut_before &&
            plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "below the floor: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   /* 开发板真实的 4096 次调用组合：256×1×1、每组 16 线程，整个派发只有半轮 */
   plan = make_plan_src(256, 1, 1, 16, 512, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "4096 invocations (256x1x1, 16 threads): pieces %u reason %s",
         plan.pieces, panvk_split_reason_name(plan.reason));

   /* 估时超过目标、但整个派发不到一轮：拆不开，标 below_wave */
   plan = make_plan_src(2000, 1, 1, 1024, 8192, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 2048000 && plan.pieces == 1 &&
            plan.reason == PANVK_SPLIT_REASON_BELOW_WAVE &&
            plan.carry_ns == 500000000ull,
         "one wave but 2048 ms: pieces %u reason %s carry %" PRIu64,
         plan.pieces, panvk_split_reason_name(plan.reason), plan.carry_ns);

   /* 已测过速率的同一个派发走估时那一条，不再按第一次运行拆 */
   plan = make_plan_src(1024, 1, 1, 64, 128, 1000000ull,
                        PANVK_SPLIT_RATE_EXACT, 0, &cfg);
   CHECK(plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_FITS,
         "measured: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   printf("plan first run: estimates below 500 ms stay whole and run alone "
          "(mobilenet 155, squeezenet 38), over-target dispatch splits into %u "
          "waves\n",
          PANVK_SPLIT_FIRST_PIECES);
}

/*
 * 用到工作组共享内存、又没有实测值的派发不看估时，按第一次运行拆片。开发板上
 * llama-bench 的 GPU 档就是这样超时的：批次 512 的矩阵乘每次调用约 390 µs，缺省速率
 * 1 µs 把整次派发估成 6 ms，于是既没拆片也没在它之前切段，一个包在 GPU 上连续跑了
 * 2 s 以上，系统按 TdrDelay 复位节点、组的 hw context 被作废，应用在下一次等待上拿到
 * 设备丢失并以 0xC0000409 退出。开发板上的修复没生效就是卡在这一步：速率若取自别处
 * 的实测值，快的着色器（拷贝转置类 2 ns/调用）学到的值乘调用数仍不到目标段长；而慢
 * 的那个自己的实测值要等它跑完才有，等到那时系统已经复位。因此这一档由"没有实测值 +
 * 用共享内存"直接决定，不看估时与调用数。
 */
static void
test_plan_wls_first_run(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];
   struct panvk_split_plan plan;

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   /* 开发板上的那个派发：96 个工作组、每组 64 线程（6144 次调用）、一轮 32 个工作组。
    * 缺省速率估 6.1 ms，远不到目标段长 500 ms，它实际跑 2 s 以上。按整轮拆成 3 片
    * （片数受一轮并发所限，再拆不会更快），每片 2048 次调用 */
   plan = make_plan_wls(96, 1, 1, 64, 32, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.invocations == 6144 && plan.est_ns == 6144000ull,
         "wls default: inv %" PRIu64 " est %" PRIu64, plan.invocations,
         plan.est_ns);
   CHECK(plan.pieces == 3 && plan.reason == PANVK_SPLIT_REASON_FIRST_RUN,
         "wls default splits: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));
   CHECK(plan.piece_wgs == 32, "wls piece_wgs %" PRIu64 " whole waves",
         plan.piece_wgs);
   CHECK(!plan.cut_before, "wls first piece needs no cut before it");

   /* 调用数不到 PANVK_SPLIT_FIRST_INV_MIN 也拆：这一档不看调用数，只看够不够一轮。
    * 不用共享内存的同一网格落在下一条，单独成段、1 片 */
   plan = make_plan_src(96, 1, 1, 64, 32, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "no wls stays whole: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   /* 不是实测值：估时不进累计，本段在它之后按记满算，下一个派发另起一段 */
   plan = make_plan_wls(96, 1, 1, 64, 32, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.carry_ns == 500000000ull, "wls carry %" PRIu64, plan.carry_ns);
   CHECK(panvk_split_should_measure(&plan, cfg.target_ms),
         "wls plan measures its pieces");

   /* 本段已有实测的累计时，第一片之前也切段 */
   plan = make_plan_wls(96, 1, 1, 64, 32, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 100000000ull, &cfg);
   CHECK(plan.cut_before && plan.pieces == 3,
         "wls after a measured carry: cut %d pieces %u", plan.cut_before,
         plan.pieces);

   /* 有实测值的同一派发不受这一条影响：估时 102.9 µs，不拆 */
   plan = make_plan_wls(96, 1, 1, 64, 32, 16741ull,
                        PANVK_SPLIT_RATE_EXACT, 0, &cfg);
   CHECK(plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_FITS,
         "measured wls: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   /* 整个派发不到一轮并发时切不开：这一条是这一档的边界（耗时由单个工作组决定） */
   plan = make_plan_wls(16, 1, 1, 64, 32, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.pieces == 1 && plan.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "wls below one wave: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   /* 不用共享内存、估时超过目标的那一条不变：仍按第一次运行拆 */
   plan = make_plan_src(32768, 1, 1, 16, 512, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.pieces >= 2 && plan.reason == PANVK_SPLIT_REASON_FIRST_RUN,
         "over target without wls: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));

   printf("plan wls first run: 6144 calls estimated 6.1 ms split into %u "
          "whole waves\n",
          3u);
}

/*
 * 切段与累计只认基于实测的估时。开发板 benchncnn 的 totals 行与拆分行：dispatches=70294
 * split=3633 pieces=3774 cuts=3774，拆分行全部是 src=default、
 * est 16～115 ms、cut_before=1、reason=cut——累计里全是缺省速率 1 µs 的纸面值，
 * 对普通算子偏高 5.4～500 倍（同轮 dispatch rate learned 行 inv=40960 实测
 * 1.9～2.6 ns/调用），每次切段多一次提交与等待，mnasnet 因此 31.75 对不拆
 * 21.24 ms（1.49 倍）。那一版不实测不拆的短派发，缺省档每一轮都是缺省档，切段因此
 * 每一轮都发生。
 *
 * 现在缺省档不计入累计；没有实测值的派发单独成段并实测，只在第一次出现的命令缓冲里
 * 多出这些切段，读回之后按实测档走：不切段、不写时间戳。切段只在实测档的累计越线时
 * 发生。
 */
static void
test_plan_carry_measured_only(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];
   unsigned cuts = 0, measured = 0;

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   /* 开发板拆分行的两个形状（第 28、29 行：wg=15x15x8 est_ms=115、wg=4x4x16
    * est_ms=16），在第一次出现的命令缓冲里交替出现：缺省估时不相加，每个都单独
    * 成段（第一个之前没有工作，不切），每个都写时间戳 */
   uint64_t carry = 0;
   for (unsigned i = 0; i < 64; i++) {
      const bool big = (i & 1) == 0;
      struct panvk_split_plan plan =
         make_plan_src(big ? 15 : 4, big ? 15 : 4, big ? 8 : 16, 64, 128,
                       1000000ull, PANVK_SPLIT_RATE_DEFAULT, carry, &cfg);

      CHECK(plan.pieces == 1 && plan.cut_before == (i > 0) &&
               plan.reason == PANVK_SPLIT_REASON_UNMEASURED &&
               plan.carry_ns == 500000000ull,
            "default round %u: pieces %u cut %d carry %" PRIu64 " reason %s",
            i, plan.pieces, plan.cut_before, plan.carry_ns,
            panvk_split_reason_name(plan.reason));
      cuts += plan.cut_before;
      measured += panvk_split_should_measure(&plan, cfg.target_ms);
      carry = plan.carry_ns;
   }
   CHECK(cuts == 63 && measured == 64,
         "first command buffer: %u cuts, %u timestamps", cuts, measured);

   /* 读回之后同两个形状是实测档（开发板 learned 行的 2.4 ns/调用）：估时 0.28 ms 与
    * 0.04 ms，64 次合计约 10 ms，仍然不切，累计记的是实测估时，也不写时间戳 */
   carry = 0;
   cuts = measured = 0;
   for (unsigned i = 0; i < 64; i++) {
      const bool big = (i & 1) == 0;
      struct panvk_split_plan plan =
         make_plan_src(big ? 15 : 4, big ? 15 : 4, big ? 8 : 16, 64, 128,
                       2421ull, PANVK_SPLIT_RATE_EXACT, carry, &cfg);

      CHECK(plan.pieces == 1 && !plan.cut_before &&
               plan.reason == PANVK_SPLIT_REASON_FITS,
            "measured round %u: pieces %u cut %d reason %s", i, plan.pieces,
            plan.cut_before, panvk_split_reason_name(plan.reason));
      cuts += plan.cut_before;
      measured += panvk_split_should_measure(&plan, cfg.target_ms);
      carry = plan.carry_ns;
   }
   CHECK(cuts == 0 && measured == 0,
         "after learning: %u cuts, %u timestamps", cuts, measured);
   CHECK(carry == 10194048ull,
         "measured run accumulates %" PRIu64 " ns without a cut", carry);

   /* 实测档的累计越线才切段：499 ms 的累计加一次 1.93 ms 的派发超过目标，
    * 在它之前切段，切段后新段只含这次派发的估时 */
   struct panvk_split_plan plan =
      make_plan(15, 15, 8, 64, 128, 16741ull, 499000000ull, &cfg);
   CHECK(plan.pieces == 1 && plan.cut_before &&
            plan.reason == PANVK_SPLIT_REASON_CUT &&
            plan.carry_ns == 1928563ull,
         "cut at a 499 ms carry: pieces %u cut %d carry %" PRIu64,
         plan.pieces, plan.cut_before, plan.carry_ns);

   printf("plan carry: default estimates run alone once, measured 2.4 ns/inv "
          "sums to 10194048 ns over 64 dispatches without a cut\n");
}

/*
 * 没有实测值的派发之后，下一个派发不论哪一种都另起一段：它的真实耗时不知道，本段
 * 按记满算。输入取 vision_transformer 的 q 投影（wg=480x1x1 local=16，缺省估 7.7 ms，
 * 开发板实测 92.2 ms）与生成阶段矩阵向量乘的实测速率。
 */
static void
test_plan_unmeasured_neighbors(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   struct panvk_split_plan q = make_plan_src(
      480, 1, 1, 16, 256, 1000000ull, PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(q.est_ns == 7680000ull && q.reason == PANVK_SPLIT_REASON_UNMEASURED &&
            !q.cut_before && q.carry_ns == 500000000ull,
         "vit q projection: est %" PRIu64 " cut %d carry %" PRIu64 " reason %s",
         q.est_ns, q.cut_before, q.carry_ns, panvk_split_reason_name(q.reason));

   /* 后面跟一个有实测值的短派发：先切段，新段只含它自己的估时 */
   uint64_t ps = panvk_split_ps_per_inv(2400000ull, 143360);
   struct panvk_split_plan next =
      make_plan(8960, 1, 1, 16, 512, ps, q.carry_ns, &cfg);
   CHECK(next.cut_before && next.reason == PANVK_SPLIT_REASON_CUT &&
            next.carry_ns == next.est_ns,
         "measured after unmeasured: cut %d carry %" PRIu64 " reason %s",
         next.cut_before, next.carry_ns, panvk_split_reason_name(next.reason));

   /* 后面再跟一个没有实测值的：同样先切段 */
   next = make_plan_src(480, 1, 1, 16, 256, 1000000ull, PANVK_SPLIT_RATE_DEFAULT,
                        q.carry_ns, &cfg);
   CHECK(next.cut_before && next.reason == PANVK_SPLIT_REASON_UNMEASURED,
         "unmeasured after unmeasured: cut %d reason %s", next.cut_before,
         panvk_split_reason_name(next.reason));

   /* 后面跟一个间接派发：同样先切段 */
   struct panvk_split_dispatch indirect = {
      .num_wg = {0, 0, 0},
      .local_size = 64,
      .indirect = true,
   };
   next = panvk_split_make_plan(&indirect, 128, 1000000ull,
                                PANVK_SPLIT_RATE_DEFAULT, q.carry_ns, &cfg);
   CHECK(next.cut_before && next.reason == PANVK_SPLIT_REASON_INDIRECT,
         "indirect after unmeasured: cut %d reason %s", next.cut_before,
         panvk_split_reason_name(next.reason));

   /* 后面跟一个第一次运行要拆的大派发（缺省估 524 ms）：先切段再拆 */
   next = make_plan_src(8192, 1, 1, 64, 128, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, q.carry_ns, &cfg);
   CHECK(next.cut_before && next.reason == PANVK_SPLIT_REASON_FIRST_RUN,
         "first run after unmeasured: cut %d reason %s", next.cut_before,
         panvk_split_reason_name(next.reason));

   printf("plan unmeasured neighbours: every following dispatch starts a new "
          "segment\n");
}

/*
 * 实测只在三种派发上做：拆成多片的、估时超过目标段长的、没有实测值的。开发板
 * benchncnn 一轮 70294 次派发里只有 1110 次拆、8127 片，测量条数却是 77311：有实测值
 * 的不拆派发每个都写了一对时间戳。检测类模型（squeezenet_ssd、mobilenet_ssd_int8、
 * nanodet_m）比不拆慢 15～20 ms，这一段的固定开销就摊在它们每次派发的十几个微秒上。
 * 没有实测值的派发只在第一次出现的命令缓冲里测一次，读回之后就是有实测值的一种。
 */
static void
test_plan_measure_gate(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   char line[512];
   struct panvk_split_plan plan;

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   /* 没有实测值的短派发：不拆、估时不到目标，单独成段并测，学到它的速率 */
   plan = make_plan_src(57, 57, 1, 48, 168, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(panvk_split_should_measure(&plan, cfg.target_ms),
         "mobilenet 155 ms without a rate: must measure");

   /* 同一派发学到速率之后（开发板 learned 行的 2.4 ns/调用）：不测 */
   plan = make_plan(57, 57, 1, 48, 168, 2421ull, 0, &cfg);
   CHECK(!panvk_split_should_measure(&plan, cfg.target_ms),
         "mobilenet with a learned rate: should not measure");

   /* 同一二进制别的推送常量的实测值乘倍数（shader 一档）：估时可信，不测 */
   plan = make_plan_src(57, 57, 1, 48, 168, 2421ull * 8,
                        PANVK_SPLIT_RATE_SHADER, 0, &cfg);
   CHECK(!panvk_split_should_measure(&plan, cfg.target_ms),
         "shader-level rate: should not measure");

   /* 空派发、间接派发与开关关闭：都不测 */
   plan = make_plan_src(0, 0, 0, 64, 128, 1000000ull, PANVK_SPLIT_RATE_DEFAULT,
                        0, &cfg);
   CHECK(!panvk_split_should_measure(&plan, cfg.target_ms),
         "empty dispatch: should not measure");

   struct panvk_split_dispatch indirect = {
      .num_wg = {0, 0, 0},
      .local_size = 64,
      .indirect = true,
   };
   plan = panvk_split_make_plan(&indirect, 128, 1000000ull,
                                PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(!panvk_split_should_measure(&plan, cfg.target_ms),
         "indirect dispatch: should not measure");

   cfg.enabled = false;
   plan = make_plan_src(57, 57, 1, 48, 168, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(!panvk_split_should_measure(&plan, cfg.target_ms),
         "split off: should not measure");
   cfg.enabled = true;

   /* 生成阶段的矩阵向量乘：实测 2.40 ms，不测 */
   uint64_t ps = panvk_split_ps_per_inv(2400000ull, 143360);
   plan = make_plan(8960, 1, 1, 16, 512, ps, 0, &cfg);
   CHECK(!panvk_split_should_measure(&plan, cfg.target_ms),
         "2.40 ms generation dispatch: should not measure");

   /* vision_transformer 的 565 ms 派发（开发板 capped 一行：wg=1920x1x1 local=16
    * inv=30720 ps_per_inv=18402875 src=exact pieces=2）：拆了两片，每片都测 */
   plan = make_plan(1920, 1, 1, 16, 256, 18402875ull, 0, &cfg);
   CHECK(plan.pieces == 2 && plan.reason == PANVK_SPLIT_REASON_CAPPED,
         "vision_transformer: pieces %u reason %s", plan.pieces,
         panvk_split_reason_name(plan.reason));
   CHECK(panvk_split_should_measure(&plan, cfg.target_ms),
         "split pieces must be measured");

   /* 估时超过目标但拆不开：仍测，用来学这个键的速率 */
   plan = make_plan_src(2000, 1, 1, 1024, 8192, 1000000ull,
                        PANVK_SPLIT_RATE_DEFAULT, 0, &cfg);
   CHECK(plan.reason == PANVK_SPLIT_REASON_BELOW_WAVE &&
            panvk_split_should_measure(&plan, cfg.target_ms),
         "below_wave over target must be measured");

   printf("plan measure gate: only split, over-target or unmeasured dispatches "
          "carry timestamps\n");
}

/*
 * 按录制顺序把一次 vision_transformer 推理走一遍计划，算出每个提交包（段）的真实
 * GPU 时间，核对没有一个包接近系统的 2 秒超时。
 *
 * ncnn 把一次推理的全部层录进同一个命令缓冲、只提交一次（net.cpp 的 VkCompute 与
 * submit_and_wait）。benchncnn 每次推理用一个新命令缓冲，用完即销毁；驱动在销毁时读回
 * 实测值，下一次推理才用得上。
 *
 * 每层 6 个 gemm_sg 矩阵乘的形状与耗时是开发板实测（dispatch split top 与 not split (capped) 两行）：
 * 每个二进制 168 次（= 12 层 × 14 次推理）：
 * 每个二进制 168 次 = 12 层 × 14 次推理）：
 *   - 前馈升维 bin=f5a9daf96894ec5a：wg=1920x1x1 local=16，30720 次调用，每次 340.4 ms；
 *   - 前馈降维 bin=f5e6f1f52606838d：7680 次调用，每次 354.8 ms；
 *   - 注意力的投影 bin=b83cbf40a623e119（每层 2 次）、099d6d7399823f5e、
 *     b49de118d88eff2b：7680 次调用，每次 92.2、92.8、90.4 ms。
 * 一轮并发 256 个工作组取 capped 一行的 wave_wgs=256。7680 次调用的网格按 ncnn 的
 * gemm_vulkan.cpp:981-985 推为 480x1x1：145 个词元按 16 行、768 列按 16 列分块，
 * ceil(145/16) × ceil(768/16) = 480 块，每块一个 16 线程的子组 [推断]。
 *
 * 每层其余 14 个算子（两次 LayerNorm、softmax、GELU、两次加法与注意力的两次 cross 乘）
 * 合计约 18 ms：模型一次 12981 ms 减去 12 层矩阵乘之和 [推断]。按每个 1.3 ms、
 * wg=96x5x1 local=64（145×768 半精度 pack4 的逐元素网格）建模 [推断]，它们不决定
 * 结果。同一位置的派发在各层形状相同，用同一个速率键。
 */
#define VIT_LAYERS 12
#define VIT_MAX_SEGMENT_NS 1000000000ull

struct vit_dispatch {
   /* 速率表的键：同一位置在各层用同一个键 */
   uint64_t key;
   uint32_t wg_x;
   uint32_t local;
   uint32_t wave;
   /* 开发板这次派发的真实 GPU 时间 */
   uint64_t real_ns;
};

static const struct vit_dispatch vit_layer[] = {
   /* LayerNorm */
   {0x01, 96, 64, 128, 1300000ull},
   {0x02, 96, 64, 128, 1300000ull},
   {0x03, 96, 64, 128, 1300000ull},
   /* 注意力：q、k、v 投影，qk cross，softmax 三步，qkv cross，o 投影 */
   {0xb83cbf40a623e119ull, 480, 16, 256, 92218000ull},
   {0xb83cbf40a623e119ull, 480, 16, 256, 92218000ull},
   {0x099d6d7399823f5eull, 480, 16, 256, 92775000ull},
   {0x04, 96, 64, 128, 1300000ull},
   {0x05, 96, 64, 128, 1300000ull},
   {0x06, 96, 64, 128, 1300000ull},
   {0x07, 96, 64, 128, 1300000ull},
   {0x08, 96, 64, 128, 1300000ull},
   {0xb49de118d88eff2bull, 480, 16, 256, 90424000ull},
   /* 残差加法与 LayerNorm */
   {0x09, 96, 64, 128, 1300000ull},
   {0x0a, 96, 64, 128, 1300000ull},
   {0x0b, 96, 64, 128, 1300000ull},
   {0x0c, 96, 64, 128, 1300000ull},
   /* 前馈：升维、GELU、降维、残差加法 */
   {0xf5a9daf96894ec5aull, 1920, 16, 256, 340359000ull},
   {0x0d, 96, 64, 128, 1300000ull},
   {0xf5e6f1f52606838dull, 480, 16, 256, 354843000ull},
   {0x0e, 96, 64, 128, 1300000ull},
};

#define VIT_LAYER_DISPATCHES (sizeof(vit_layer) / sizeof(vit_layer[0]))

/* 设备上的精确键速率表，按录制与回收的规则更新 */
struct vit_rates {
   uint64_t key[VIT_LAYER_DISPATCHES];
   uint64_t ps[VIT_LAYER_DISPATCHES];
   unsigned count;
};

static uint64_t *
vit_rate_slot(struct vit_rates *rates, uint64_t key, bool add)
{
   for (unsigned i = 0; i < rates->count; i++) {
      if (rates->key[i] == key)
         return &rates->ps[i];
   }

   if (!add || rates->count == VIT_LAYER_DISPATCHES)
      return NULL;

   rates->key[rates->count] = key;
   rates->ps[rates->count] = 0;
   return &rates->ps[rates->count++];
}

struct vit_run {
   /* 最长的一个段的真实 GPU 时间，以及段数 */
   uint64_t max_segment_ns;
   unsigned segments;
   /* 写了时间戳的片与派发数 */
   unsigned measured;
   /* 没有实测值、按缺省速率估时的派发数 */
   unsigned unmeasured;
   uint64_t total_ns;
};

static void
vit_close_segment(struct vit_run *run, uint64_t *segment_ns)
{
   if (*segment_ns == 0)
      return;

   run->segments++;
   if (*segment_ns > run->max_segment_ns)
      run->max_segment_ns = *segment_ns;
   *segment_ns = 0;
}

/* 录一次推理（一个命令缓冲），提交，再按销毁命令缓冲时的回收规则学速率 */
static struct vit_run
vit_run_once(struct vit_rates *rates, const struct panvk_split_config *cfg)
{
   static struct {
      uint64_t key, inv, ns;
   } recs[VIT_LAYERS * VIT_LAYER_DISPATCHES * PANVK_SPLIT_FIRST_PIECES];
   struct vit_run run = {0};
   uint64_t carry = 0, segment_ns = 0;
   unsigned nrec = 0;

   for (unsigned layer = 0; layer < VIT_LAYERS; layer++) {
      for (unsigned d = 0; d < VIT_LAYER_DISPATCHES; d++) {
         const struct vit_dispatch *v = &vit_layer[d];
         const uint64_t *learned = vit_rate_slot(rates, v->key, false);
         const struct panvk_split_rate rate =
            panvk_split_pick_rate(learned ? *learned : 0, 0, cfg);
         const struct panvk_split_plan plan =
            make_plan_src(v->wg_x, 1, 1, v->local, v->wave, rate.ps_per_inv,
                          rate.src, carry, cfg);
         const bool measure = panvk_split_should_measure(&plan, cfg->target_ms);

         if (rate.src == PANVK_SPLIT_RATE_DEFAULT)
            run.unmeasured++;

         if (plan.cut_before)
            vit_close_segment(&run, &segment_ns);

         for (uint32_t i = 0; i < plan.pieces; i++) {
            const uint64_t wgs = panvk_split_piece_wgs(&plan, v->wg_x, i);
            const uint64_t ns = v->real_ns * wgs / v->wg_x;

            if (i > 0)
               vit_close_segment(&run, &segment_ns);

            segment_ns += ns;
            run.total_ns += ns;

            if (measure) {
               recs[nrec].key = v->key;
               recs[nrec].inv = wgs * v->local;
               recs[nrec].ns = ns;
               nrec++;
            }
         }

         carry = plan.carry_ns;
      }
   }

   /* 命令缓冲的最后一段单独一包 */
   vit_close_segment(&run, &segment_ns);

   for (unsigned i = 0; i < nrec; i++) {
      uint64_t *slot = vit_rate_slot(rates, recs[i].key, true);
      const uint64_t ps = panvk_split_ps_per_inv(recs[i].ns, recs[i].inv);

      if (slot != NULL && ps != 0)
         *slot = panvk_split_rate_update(*slot, ps);
   }

   run.measured = nrec;
   return run;
}

/*
 * 开发板现象：前 34 个模型正常，第一次
 * 推理 vision_transformer 时 vkWaitForFences 返回 -4；同期内核日志只有一个包未完成
 * （last aborted fence 580088, completed 580087），之后整引擎复位。拆分日志里这段时间
 * 没有一行拆分行（前 16 行只用了 9 行），totals 行 measured=135、前 10 名里没有这 6 个
 * 矩阵乘的二进制：它们既没有拆、没有切段，也从没实测过。
 *
 * 要求：第一次推理（全部没有实测值）与之后几次推理，每个段都远短于 2 秒；学到速率
 * 之后不再写时间戳（不回到每个派发一对时间戳的固定开销）。
 */
static void
test_plan_vit_inference(void)
{
   struct panvk_split_config cfg;
   struct panvk_split_env env = env_all_unset();
   struct vit_rates rates = {0};
   char line[512];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   for (unsigned n = 1; n <= 3; n++) {
      const struct vit_run run = vit_run_once(&rates, &cfg);

      printf("vit run %u: %u segments, longest %" PRIu64 " ms, total %" PRIu64
             " ms, %u unmeasured, %u timestamps\n",
             n, run.segments, run.max_segment_ns / 1000000ull,
             run.total_ns / 1000000ull, run.unmeasured, run.measured);

      CHECK(run.max_segment_ns <= VIT_MAX_SEGMENT_NS,
            "vit run %u: a %" PRIu64 " ms segment is too close to the 2 s TDR",
            n, run.max_segment_ns / 1000000ull);

      /* 第一次推理全部没有实测值：每个派发一个包，每个都写时间戳 */
      if (n == 1) {
         CHECK(run.segments == VIT_LAYERS * VIT_LAYER_DISPATCHES &&
                  run.measured == VIT_LAYERS * VIT_LAYER_DISPATCHES,
               "vit run 1: %u segments, %u timestamps", run.segments,
               run.measured);
      }

      /* 第一次推理学到全部键之后，不再有缺省档的派发，也不再写时间戳 */
      if (n > 1) {
         CHECK(run.unmeasured == 0, "vit run %u: %u dispatches still unmeasured",
               n, run.unmeasured);
         CHECK(run.measured == 0, "vit run %u: %u timestamps after learning", n,
               run.measured);
      }
   }

   /* RK_VK_SPLIT=0：不切段，整次推理在一个包里，与当前实现相同 */
   struct vit_rates off_rates = {0};

   cfg.enabled = false;
   const struct vit_run off = vit_run_once(&off_rates, &cfg);
   CHECK(off.segments == 1 && off.measured == 0,
         "split off: %u segments, %u timestamps", off.segments, off.measured);
   printf("vit split off: 1 segment of %" PRIu64 " ms\n",
          off.max_segment_ns / 1000000ull);
}

/*
 * 按着色器累计的耗时表：同一个二进制被拆成多片时派发次数只记一次，调用数与时
 * 间求和。输入取开发板 `benchncnn` 的 `dispatch rate learned` 行（bin、inv、gpu_us
 * 见开发板的 benchncnn-gpu.err.txt）。
 */
static void
test_shader_table_note(void)
{
   static struct panvk_split_shader_table table;

   const uint64_t bin = 0x2c34e2dafa3d2bd4ull;
   bool replaced = false;

   /* 一次派发拆成三片：第一片记派发次数，后两片只加调用数与时间 */
   replaced |= panvk_split_shader_note(&table, bin, true, 4096, 300000);
   replaced |= panvk_split_shader_note(&table, bin, false, 4096, 300000);
   replaced |= panvk_split_shader_note(&table, bin, false, 4096, 85000);

   CHECK(!replaced, "first inserts must not replace anything");

   const struct panvk_split_shader_entry *e = &table.entries[0];
   CHECK(e->used && e->bin_hash == bin, "entry not taken by %016" PRIx64,
         bin);
   CHECK(e->dispatches == 1, "dispatches %u, want 1", e->dispatches);
   CHECK(e->invocations == 12288, "invocations %" PRIu64 ", want 12288",
         e->invocations);
   CHECK(e->gpu_ns == 685000, "gpu_ns %" PRIu64 ", want 685000", e->gpu_ns);

   /* 同一个二进制再来一次派发：次数加一，其余继续累加 */
   CHECK(!panvk_split_shader_note(&table, bin, true, 4096, 685000),
         "second dispatch must reuse the entry");
   CHECK(e->dispatches == 2, "dispatches %u, want 2", e->dispatches);
   CHECK(e->invocations == 16384, "invocations %" PRIu64 ", want 16384",
         e->invocations);
   CHECK(e->gpu_ns == 1370000, "gpu_ns %" PRIu64 ", want 1370000", e->gpu_ns);

   /* 字段顺序与取值：rank 从 1 起，gpu_us 是纳秒除以 1000 */
   char line[192] = "";

   panvk_split_format_shader_top(line, sizeof(line), 1, e);
   CHECK(strcmp(line,
                "rank=1 bin=2c34e2dafa3d2bd4 dispatches=2 inv=16384 "
                "gpu_us=1370") == 0,
         "line: %s", line);

   printf("shader table note: %s\n", line);
}

/* 表满时替换 GPU 时间合计最小的一项，并把替换次数报给调用方 */
static void
test_shader_table_full(void)
{
   static struct panvk_split_shader_table table;

   for (unsigned i = 0; i < PANVK_SPLIT_SHADER_TABLE_CAPACITY; i++) {
      const bool replaced =
         panvk_split_shader_note(&table, 0x1000 + i, true, 64, (i + 1) * 1000);

      CHECK(!replaced, "filling slot %u must not replace", i);
   }

   /* 表已满：新的二进制挤掉时间最小的那一项（1000 ns，散列 0x1000） */
   CHECK(panvk_split_shader_note(&table, 0xfeed, true, 128, 500),
         "a full table must report the replacement");
   CHECK(table.entries[0].bin_hash == 0xfeedull,
         "slot 0 holds %016" PRIx64 ", want 000000000000feed",
         table.entries[0].bin_hash);
   CHECK(table.entries[0].dispatches == 1 && table.entries[0].gpu_ns == 500,
         "replacement starts fresh: dispatches %u gpu_ns %" PRIu64,
         table.entries[0].dispatches, table.entries[0].gpu_ns);

   /* 被挤掉的那一项再到就不在表里，时间从头算，且这一插本身又挤掉一项：这一条说明
    * top_replaced 必须为 0 才能把前 10 名当完整读数 */
   CHECK(panvk_split_shader_note(&table, 0x1000, true, 64, 1000),
         "re-inserting an evicted hash replaces the coldest entry");
   CHECK(table.entries[0].bin_hash == 0x1000ull,
         "evicted hash lands on the slot holding %016" PRIx64,
         table.entries[0].bin_hash);
   CHECK(table.entries[0].gpu_ns == 1000, "evicted hash restarts: %" PRIu64,
         table.entries[0].gpu_ns);

   printf("shader table full: capacity %u\n", PANVK_SPLIT_SHADER_TABLE_CAPACITY);
}

/* 前 10 名按 GPU 时间合计从大到小，最多取 max 条 */
static void
test_shader_top(void)
{
   static struct panvk_split_shader_table table;
   const struct panvk_split_shader_entry *top[3];
   static struct panvk_split_shader_table empty;

   panvk_split_shader_note(&table, 0xbbbb, true, 100, 2000);
   panvk_split_shader_note(&table, 0xaaaa, true, 100, 9000);
   panvk_split_shader_note(&table, 0xcccc, true, 100, 5000);

   unsigned n = panvk_split_shader_top(&table, top, 3);

   CHECK(n == 3, "picked %u entries, want 3", n);
   CHECK(top[0]->bin_hash == 0xaaaau && top[1]->bin_hash == 0xcccc &&
            top[2]->bin_hash == 0xbbbb,
         "order %016" PRIx64 " %016" PRIx64 " %016" PRIx64, top[0]->bin_hash,
         top[1]->bin_hash, top[2]->bin_hash);

   /* 只要前两条 */
   n = panvk_split_shader_top(&table, top, 2);
   CHECK(n == 2 && top[1]->bin_hash == 0xcccc, "top 2: n %u", n);

   /* 空表一条都不挑 */
   n = panvk_split_shader_top(&empty, top, 3);
   CHECK(n == 0, "empty table picked %u entries", n);

   printf("shader top: 9000, 5000, 2000 ns -> %016" PRIx64 " first\n",
          top[0]->bin_hash);
}

/* 切段时新根块的大小：上一段用量的两倍，向上取 2 的幂，夹在 1 KiB 与 64 KiB 之间 */
static void
test_root_bytes(void)
{
   CHECK(panvk_split_root_bytes(0) == 1024, "0 -> %u",
         panvk_split_root_bytes(0));
   CHECK(panvk_split_root_bytes(100) == 1024, "100 -> %u",
         panvk_split_root_bytes(100));
   CHECK(panvk_split_root_bytes(600) == 2048, "600 -> %u",
         panvk_split_root_bytes(600));
   CHECK(panvk_split_root_bytes(1024) == 2048, "1024 -> %u",
         panvk_split_root_bytes(1024));
   CHECK(panvk_split_root_bytes(3000) == 8192, "3000 -> %u",
         panvk_split_root_bytes(3000));
   CHECK(panvk_split_root_bytes(40000) == 65536, "40000 -> %u",
         panvk_split_root_bytes(40000));
   CHECK(panvk_split_root_bytes(65536) == 65536, "65536 -> %u",
         panvk_split_root_bytes(65536));
   CHECK(panvk_split_root_bytes(UINT64_MAX) == 65536, "huge -> %u",
         panvk_split_root_bytes(UINT64_MAX));

   /* 这一串是开发板 llama.cpp 一张图里的典型用量：1 KiB 装不下，64 KiB 太多 */
   printf("root bytes: previous 1200 bytes -> %u, previous 0 -> %u\n",
          panvk_split_root_bytes(1200), panvk_split_root_bytes(0));
}

int
main(void)
{
   test_config_defaults();
   test_config_switch();
   test_config_invalid();
   test_config_invalid_many();
   test_config_values();
   test_wave();
   test_rate_pick();
   test_rate_update();
   test_clock();
   test_plan_fits();
   test_plan_split();
   test_plan_force();
   test_plan_indirect();
   test_plan_edges();
   test_plan_line();
   test_plan_first_run();
   test_plan_wls_first_run();
   test_plan_carry_measured_only();
   test_plan_unmeasured_neighbors();
   test_plan_measure_gate();
   test_plan_vit_inference();
   test_root_bytes();
   test_shader_table_note();
   test_shader_table_full();
   test_shader_top();
   test_boxes();

   if (failures) {
      printf("panvk_dispatch_split: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_dispatch_split: all checks passed\n");
   return 0;
}
