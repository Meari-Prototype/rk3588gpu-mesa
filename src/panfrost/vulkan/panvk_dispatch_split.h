/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-COMP

/*
 * rk3588gpu-win：Vulkan 长计算派发的拆分决策。
 *
 * 一次计算派发在命令流里是一条 RUN_COMPUTE，系统按提交包推进节点进展：一个包里
 * 拆成多个派发不算进展，只有包完成才算。单个派发超过系统的 2 秒超时（TdrDelay）
 * 就会被复位，因此长的直接派发要拆成多片、每片一个提交包。本文件只做纯计算：
 * 读开关、按速率估时、算出片数与长方体；录制命令流由调用方负责。
 *
 * 估时不用固定的调用数阈值：同一个矩阵乘着色器在生成阶段每次 2.40 ms、读提示词
 * 批次 512 时约 2 s，调用数相同，相差约 830 倍；反过来，阈值低到能拆开矩阵乘，
 * 生成阶段每个 token 的约 140 次矩阵向量乘也会被拆开。因此按"每次调用多少时间"
 * 估计：速率依次取同一着色器二进制与同一推送常量的实测值、同一二进制别的推送
 * 常量的实测值乘一个倍数、缺省值。
 *
 * 三条要求互相牵制，本文件的取值按它们定：
 *   - 有实测值的派发估时不超过目标段长时不拆；本段的累计到目标时在它之前切段
 *     （`reason=cut`）。调用数到 32768 以上也按这一条，不再按调用数拆：32768 次调用
 *     在 4 ns/调用下只有 0.13 ms。累计只算基于实测的估时（exact 与 shader 两档）：
 *     缺省档的估时对普通算子偏高 5.4～500 倍（开发板 239 条实测里 210 条低于 1 µs）、
 *     对循环很重的着色器又偏低到 56 倍，拿它累计出的切段两头都不落好——对快算子，
 *     500 ms 的纸面段长实际只有 1～90 ms，切段白付一次提交与等待（benchncnn 一轮
 *     3623 次，七个慢模型比不拆慢 18%～49%）；对慢算子，切段到来时本段实际早已
 *     超过 2 s。
 *   - 没有实测值、估时又不超过目标段长、也不用共享内存的派发不拆，但单独成段并实测
 *     （`reason=unmeasured`）：它前面的工作在它之前切段，它之后本段按记满算，下一个派发另起
 *     一段。缺省速率说不出它要运行多久：开发板上 vision_transformer 的 gemm_sg 矩阵乘
 *     7680 次调用、按缺省速率估 7.7 ms，实测 90～355 ms；ncnn 把一次推理的全部层
 *     录进一个命令缓冲，既不切段也不实测时整次推理约 13 s 成了一个包，系统 2 秒超时
 *     复位。实测在读回之后生效，每个键只在第一次出现的那个命令缓冲里单独成段，之后
 *     按 exact 一档估时与累计，不再写时间戳；benchncnn 的热身推理承担这一次。
 *   - 估时超过目标段长时按"轮"切，每片不超过目标。没有实测值的派发同样按轮切，标
 *     first：这是第一次运行、只能按缺省速率判断的情形。
 *   - 缺省速率对"每次调用远慢于 1 µs"的着色器会估低：这类着色器用工作组共享内存
 *     分块、一次调用里循环很多遍（llama.cpp 批次 512 的矩阵乘每次调用约 390 µs，
 *     缺省速率估出的整次派发只有 6 ms，实际 2 s 以上），第一次运行既不拆片也不
 *     切段，2 秒超时必定复位（`kmd/scheduling/preemption` 的"系统侧的复位条件"）。
 *     没有实测值、又用到共享内存的派发因此不看估时：只要够得上两轮并发，按整轮
 *     等分成至多 PANVK_SPLIT_FIRST_PIECES 片（`reason=first`），片与片之间切段。
 *     共享内存分块正是每次调用循环多遍的写法，这类派发的每次调用耗时在着色器之间
 *     差三个数量级，任何一处速率估值都定不了要不要拆；逐元素一类廉价的大派发不用
 *     共享内存，仍按估时走、不被过度拆开。
 *
 *     不能用"拿别处学到的速率来估"代替这一条：速率是每次调用的耗时，同一设备上
 *     用到共享内存的着色器之间差到三个数量级（矩阵乘大档 390 µs/调用，拷贝转置
 *     类 2 ns/调用），从快的那个学到的值乘上调用数仍然不到目标段长，慢的那个照旧
 *     单独成段。而它自己的实测值只能在它跑完之后才有——开发板上 llama-bench 的
 *     批次 512 矩阵乘就卡在这一步：第一次运行要到 2 s 之后才拿得到实测，那时系统
 *     已经复位。因此这一档必须由"没有实测值 + 用共享内存"直接决定。
 *   - 学到的速率只用于之后的派发：速率在命令缓冲重置或销毁时读回，同一张图里
 *     用的是上一张图学到的值。实测写在拆出的片、估时超过目标的派发与没有实测值的
 *     派发上；有实测值、不拆且估时不到目标的派发不写时间戳，不带这一段固定开销。
 *
 * 本文件只依赖标准头，主机单测直接包含它。
 */

#ifndef PANVK_DISPATCH_SPLIT_H
#define PANVK_DISPATCH_SPLIT_H

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 目标段长的缺省值（毫秒）。TdrDelay 是 2 s，取它的四分之一：留一倍给估计偏差，
 * 再留一倍给 GPU 升温降档 */
#define PANVK_SPLIT_TARGET_MS_DEFAULT 500u

/* 没有实测值时每次调用的微秒数。开发板的 `dispatch rate learned` 行共 239 条实测，
 * 每次调用 2.0 ns～56.4 µs：llama 与 benchncnn 的普通算子在 2.0～185.6 ns，
 * `vkcompute -long` 的长循环着色器到 56.4 µs。缺省值取开关的最小值 1 µs，是普通算子
 * 上界的 5.4 倍，239 条里 210 条低于它，短派发因此不会因为缺省值被拆开。取 400 µs 时
 * 一张图里几乎每个派发都被算成 26 s，`benchncnn` 合计比不拆慢 31%。 */
#define PANVK_SPLIT_DEFAULT_US_DEFAULT 1u

/* 没有实测值、估时又超过目标段长时一次派发最多几片。片数取 ceil(轮数/16)：轮数不多
 * 于 16 时每片一轮，轮数更多时每片多轮。上限的作用是限制第一次遇到时的包数与命令流
 * 内存，不是"每片一定落在 2 秒以内"：估时本身在第一次运行时只是缺省速率下的猜测，
 * 循环很重的着色器仍可能比它慢得多。
 *
 * 取 16 而不是 4：估时超过目标时，按轮切片的片数越少每片越长；16 片使多数第一次运行
 * 的每片接近目标段长，留一倍给估计偏差。 */
#define PANVK_SPLIT_FIRST_PIECES 16u

/* 走上面那一条的最小调用数。缺省速率 1 µs、目标 500 ms 时，估时超过目标就至少有
 * 500000 次调用，这个下限不起作用；它只在 RK_VK_SPLIT_DEFAULT_US 设得更大、或目标
 * 段长设得更小时才拦下很小的派发。 */
#define PANVK_SPLIT_FIRST_INV_MIN 32768u

/* 切段时新根块的字节数范围。一段计算通常只有几十条指令，但一片最多 5 个长方体、
 * 每个长方体要重发一遍计算状态，实测超过 1 KiB；根块不够时构建器按 alloc_cs_buffer
 * 接一块 64 KiB，每段因此占掉 64 KiB 的 GPU 地址。开发板 llama-completion 那一次比不带
 * 长派发的驱动多出 1058 段（klog 里 64 KiB 的映射 1242 对 184），合计 66 MiB。 */
#define PANVK_SPLIT_ROOT_MIN 1024u
#define PANVK_SPLIT_ROOT_MAX (64u * 1024u)

/* 每次派发最多几片。没有实测值时，逐元素算子一类廉价的大派发按缺省速率会被切得
 * 很碎，这个上限限制第一次遇到时的包数与命令流内存 */
#define PANVK_SPLIT_MAX_PIECES_DEFAULT 64u

/* 只有同一二进制别的推送常量的实测值时乘的倍数。同一着色器换推送常量可差近一个
 * 数量级（矩阵乘的 k 1536 对 8960 是 5.8 倍），取倍数偏大只会多拆 */
#define PANVK_SPLIT_SHADER_FACTOR_DEFAULT 8u

/* 一个线性范围最多分成几个长方体 */
#define PANVK_SPLIT_BOXES_MAX 5

/* 四个数值开关的取值范围，越界按缺省值 */
#define PANVK_SPLIT_TARGET_MS_MIN 10u
#define PANVK_SPLIT_TARGET_MS_MAX 1900u
#define PANVK_SPLIT_DEFAULT_US_MIN 1u
#define PANVK_SPLIT_DEFAULT_US_MAX 100000u
#define PANVK_SPLIT_MAX_PIECES_MIN 2u
#define PANVK_SPLIT_MAX_PIECES_MAX 1024u
#define PANVK_SPLIT_SHADER_FACTOR_MIN 1u
#define PANVK_SPLIT_SHADER_FACTOR_MAX 1024u
#define PANVK_SPLIT_FORCE_PIECES_MAX 1024u

/* 饱和的乘法与加法：估计值在极端的网格上远超 64 位，回绕会得出"很快"的结论，
 * 从而不拆 */
static inline uint64_t
panvk_split_sat_mul_u64(uint64_t a, uint64_t b)
{
   if (a == 0 || b == 0)
      return 0;

   if (a > UINT64_MAX / b)
      return UINT64_MAX;

   return a * b;
}

static inline uint64_t
panvk_split_sat_add_u64(uint64_t a, uint64_t b)
{
   return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

/* 解析一个开关。只接受纯十进制数字，不接受符号、空格与后缀；超出 [min, max] 或
 * 不是数字时返回 false，*out 不变 */
static inline bool
panvk_split_parse_u32(const char *str, uint32_t min, uint32_t max, uint32_t *out)
{
   uint64_t value = 0;

   if (str == NULL || str[0] == '\0')
      return false;

   for (const char *c = str; *c; c++) {
      if (*c < '0' || *c > '9')
         return false;

      value = value * 10 + (uint64_t)(*c - '0');
      if (value > max)
         return false;
   }

   if (value < min)
      return false;

   *out = (uint32_t)value;
   return true;
}

/* 六个开关的取值，由设备建立时读出（未设置的为 NULL） */
struct panvk_split_env {
   const char *split;
   const char *target_ms;
   const char *default_us;
   const char *max_pieces;
   const char *shader_factor;
   const char *force_pieces;
};

struct panvk_split_config {
   /* 总开关。RK_VK_SPLIT 恰好是 "0" 时关闭，其余（含不设）打开 */
   bool enabled;

   /* 目标段长（毫秒） */
   uint32_t target_ms;

   /* 没有实测值时每次调用的微秒数 */
   uint32_t default_us;

   /* 每次派发最多几片 */
   uint32_t max_pieces;

   /* 只有同一二进制别的推送常量的实测值时乘的倍数 */
   uint32_t shader_factor;

   /* 测试用：每个直接派发不看估计，按线性序等分成这么多片；0 为不强制 */
   uint32_t force_pieces;
};

/* 往说明行里追加一条"取值非法、改用缺省值" */
static inline void
panvk_split_note_invalid(char *note, size_t note_size, size_t *used,
                         const char *var, const char *value,
                         const char *range, uint32_t fallback)
{
   if (*used + 1 >= note_size)
      return;

   int n = snprintf(note + *used, note_size - *used,
                    "; %s=\"%s\" invalid (want %s), using %u",
                    var, value, range, fallback);
   if (n <= 0)
      return;

   *used += (size_t)n;
   if (*used >= note_size)
      *used = note_size - 1;
}

/*
 * 读六个开关，得到配置与一行说明。说明行写各开关的生效值，后面依次接上每个非法
 * 取值的原文与改用的缺省值，供日志原样输出。
 *
 * 五个数值开关可能同时非法，说明行因此可能长约 410 字节；调用方的 line 不小于
 * 512 字节。
 *
 * 非法值的处理是"用缺省值并说明"，不是关闭整个功能：上板时一个写错的开关不应让
 * 长派发重新超时。
 */
static inline void
panvk_split_config_init(struct panvk_split_config *cfg,
                        const struct panvk_split_env *env,
                        char *line, size_t line_size)
{
   /* 五个数值开关各约 65 字节，留 512 字节使同时非法时每一条都完整 */
   char note[512];
   size_t note_used = 0;
   uint32_t value = 0;

   note[0] = '\0';
   memset(cfg, 0, sizeof(*cfg));

   cfg->enabled = !(env->split != NULL && strcmp(env->split, "0") == 0);

   cfg->target_ms = PANVK_SPLIT_TARGET_MS_DEFAULT;
   if (env->target_ms != NULL &&
       !panvk_split_parse_u32(env->target_ms, PANVK_SPLIT_TARGET_MS_MIN,
                              PANVK_SPLIT_TARGET_MS_MAX, &cfg->target_ms)) {
      cfg->target_ms = PANVK_SPLIT_TARGET_MS_DEFAULT;
      panvk_split_note_invalid(note, sizeof(note), &note_used,
                               "RK_VK_SPLIT_TARGET_MS", env->target_ms, "10..1900",
                               PANVK_SPLIT_TARGET_MS_DEFAULT);
   }

   cfg->default_us = PANVK_SPLIT_DEFAULT_US_DEFAULT;
   if (env->default_us != NULL &&
       !panvk_split_parse_u32(env->default_us, PANVK_SPLIT_DEFAULT_US_MIN,
                              PANVK_SPLIT_DEFAULT_US_MAX, &cfg->default_us)) {
      cfg->default_us = PANVK_SPLIT_DEFAULT_US_DEFAULT;
      panvk_split_note_invalid(note, sizeof(note), &note_used,
                               "RK_VK_SPLIT_DEFAULT_US", env->default_us,
                               "1..100000", PANVK_SPLIT_DEFAULT_US_DEFAULT);
   }

   cfg->max_pieces = PANVK_SPLIT_MAX_PIECES_DEFAULT;
   if (env->max_pieces != NULL &&
       !panvk_split_parse_u32(env->max_pieces, PANVK_SPLIT_MAX_PIECES_MIN,
                              PANVK_SPLIT_MAX_PIECES_MAX, &cfg->max_pieces)) {
      cfg->max_pieces = PANVK_SPLIT_MAX_PIECES_DEFAULT;
      panvk_split_note_invalid(note, sizeof(note), &note_used,
                               "RK_VK_SPLIT_MAX_PIECES", env->max_pieces,
                               "2..1024", PANVK_SPLIT_MAX_PIECES_DEFAULT);
   }

   cfg->shader_factor = PANVK_SPLIT_SHADER_FACTOR_DEFAULT;
   if (env->shader_factor != NULL &&
       !panvk_split_parse_u32(env->shader_factor, PANVK_SPLIT_SHADER_FACTOR_MIN,
                              PANVK_SPLIT_SHADER_FACTOR_MAX, &cfg->shader_factor)) {
      cfg->shader_factor = PANVK_SPLIT_SHADER_FACTOR_DEFAULT;
      panvk_split_note_invalid(note, sizeof(note), &note_used,
                               "RK_VK_SPLIT_SHADER_FACTOR", env->shader_factor,
                               "1..1024", PANVK_SPLIT_SHADER_FACTOR_DEFAULT);
   }

   /* 0 表示不强制；1 无法拆，按非法值处理 */
   cfg->force_pieces = 0;
   if (env->force_pieces != NULL) {
      if (panvk_split_parse_u32(env->force_pieces, 0, PANVK_SPLIT_FORCE_PIECES_MAX,
                                &value) &&
          (value == 0 || value >= 2)) {
         cfg->force_pieces = value;
      } else {
         panvk_split_note_invalid(note, sizeof(note), &note_used,
                                  "RK_VK_SPLIT_FORCE_PIECES",
                                  env->force_pieces, "0 or 2..1024", 0);
      }
   }

   int len = snprintf(line, line_size,
                      "split=%s target_ms=%u default_us=%u max_pieces=%u "
                      "shader_factor=%u force_pieces=%u",
                      cfg->enabled ? "on" : "off", cfg->target_ms,
                      cfg->default_us, cfg->max_pieces, cfg->shader_factor,
                      cfg->force_pieces);

   if (note[0] != '\0' && len > 0 && (size_t)len < line_size)
      snprintf(line + len, line_size - (size_t)len, "%s", note);
}

/*
 * 一轮并发的工作组数：所有着色核同时能驻留的工作组数。
 *
 * 每核可驻留的线程数取 min(每核最大线程数, 每核寄存器数 / 每个线程的寄存器数)，
 * 与 pan_compute_max_thread_count 的算式相同，但不取每组线程数上限——这里问的是
 * 整个核能装多少线程，不是单个工作组能开多大。寄存器数按 32 或 64 一档：着色器
 * 用超过 32 个寄存器时每线程按 64 计，驻留线程数减半。
 *
 * 每核至少 1 个工作组：片小于一轮时耗时由单个工作组的时长决定，再拆不会更快。
 */
static inline uint32_t
panvk_split_wave_wgs(uint32_t cores, uint32_t max_threads_per_core,
                     uint32_t num_registers_per_core, uint32_t work_reg_count,
                     uint32_t threads_per_wg)
{
   uint32_t regs_per_thread = work_reg_count <= 32 ? 32 : 64;
   uint32_t threads_per_core = max_threads_per_core;

   if (num_registers_per_core / regs_per_thread < threads_per_core)
      threads_per_core = num_registers_per_core / regs_per_thread;

   if (threads_per_wg == 0)
      threads_per_wg = 1;

   uint64_t wgs_per_core = threads_per_core / threads_per_wg;

   if (wgs_per_core == 0)
      wgs_per_core = 1;

   uint64_t wave = wgs_per_core * (cores ? cores : 1);

   return wave > UINT32_MAX ? UINT32_MAX : (uint32_t)wave;
}

/* 速率的来源，日志里写 exact、shader、default */
enum panvk_split_rate_src {
   /* 同一着色器二进制与同一推送常量的实测值 */
   PANVK_SPLIT_RATE_EXACT,
   /* 同一二进制有别的推送常量的实测值，取其中最大值乘 shader_factor */
   PANVK_SPLIT_RATE_SHADER,
   /* 都没有，按 default_us */
   PANVK_SPLIT_RATE_DEFAULT,
};

static inline const char *
panvk_split_rate_src_name(enum panvk_split_rate_src src)
{
   switch (src) {
   case PANVK_SPLIT_RATE_EXACT:
      return "exact";
   case PANVK_SPLIT_RATE_SHADER:
      return "shader";
   default:
      return "default";
   }
}

struct panvk_split_rate {
   /* 每次调用的皮秒数 */
   uint64_t ps_per_inv;

   enum panvk_split_rate_src src;
};

/*
 * 选速率。exact_ps 是精确键的实测值，shader_max_ps 是同一二进制别的推送常量的
 * 实测最大值（0 表示没有）。
 *
 * 倍数偏大只会多拆，偏小会让读提示词重新超时，因此取偏大的一侧。
 */
static inline struct panvk_split_rate
panvk_split_pick_rate(uint64_t exact_ps, uint64_t shader_max_ps,
                      const struct panvk_split_config *cfg)
{
   if (exact_ps != 0)
      return (struct panvk_split_rate){.ps_per_inv = exact_ps,
                                       .src = PANVK_SPLIT_RATE_EXACT};

   if (shader_max_ps != 0)
      return (struct panvk_split_rate){
         .ps_per_inv = panvk_split_sat_mul_u64(shader_max_ps,
                                               cfg->shader_factor),
         .src = PANVK_SPLIT_RATE_SHADER,
      };

   return (struct panvk_split_rate){
      .ps_per_inv = (uint64_t)cfg->default_us * 1000000ull,
      .src = PANVK_SPLIT_RATE_DEFAULT,
   };
}

/* 不拆的原因，日志里原样输出 */
enum panvk_split_reason {
   /* 估计不超过目标段长，不拆也不切段 */
   PANVK_SPLIT_REASON_FITS,
   /* 估计不超过目标段长，但本段基于实测的累计再加它超过目标，在它之前切段。
    * 缺省档（没有实测值）的估时不参与累计，也不会触发这一条 */
   PANVK_SPLIT_REASON_CUT,
   /* 拆成多片，每片不超过目标段长 */
   PANVK_SPLIT_REASON_SPLIT,
   /* 拆了，但每片仍超过目标：受一轮并发的下限或片数上限限制 */
   PANVK_SPLIT_REASON_CAPPED,
   /* 估计超过目标，但整个派发不够一轮，拆不开 */
   PANVK_SPLIT_REASON_BELOW_WAVE,
   /* RK_VK_SPLIT_FORCE_PIECES 指定的片数 */
   PANVK_SPLIT_REASON_FORCED,
   /* 这个着色器二进制没有实测值：不知道要运行多久，按整轮等分成至多 16 片 */
   PANVK_SPLIT_REASON_FIRST_RUN,
   /* 没有实测值、估时不超过目标：不拆，单独成段并实测，之后本段按记满算 */
   PANVK_SPLIT_REASON_UNMEASURED,
   /* 间接派发：录制时不知道组数，按一整段计入累计 */
   PANVK_SPLIT_REASON_INDIRECT,
   /* 开关关闭，不参与 */
   PANVK_SPLIT_REASON_DISABLED,
};

static inline const char *
panvk_split_reason_name(enum panvk_split_reason reason)
{
   switch (reason) {
   case PANVK_SPLIT_REASON_FITS:
      return "fits";
   case PANVK_SPLIT_REASON_CUT:
      return "cut";
   case PANVK_SPLIT_REASON_SPLIT:
      return "split";
   case PANVK_SPLIT_REASON_CAPPED:
      return "capped";
   case PANVK_SPLIT_REASON_BELOW_WAVE:
      return "below_wave";
   case PANVK_SPLIT_REASON_FORCED:
      return "forced";
   case PANVK_SPLIT_REASON_FIRST_RUN:
      return "first";
   case PANVK_SPLIT_REASON_UNMEASURED:
      return "unmeasured";
   case PANVK_SPLIT_REASON_INDIRECT:
      return "indirect";
   default:
      return "disabled";
   }
}

/*
 * 没有实测值时一次派发的片数：按整轮并发等分成至多 PANVK_SPLIT_FIRST_PIECES 片。
 *
 * 为什么这样拆：一个着色器二进制第一次出现时，什么都不做的一轮要多久没有数据，
 * 估算无从下手——开发板上同是 65536 次调用，矩阵乘约 5 ms、长循环着色器 1.6～3.6 s。
 * 拆成固定几片的代价是确定的：每个二进制只多出几段，之后按实测速率估时就不再走
 * 这一条。不拆的风险是系统 2 秒超时后设备丢失，代价高得多。
 *
 * 整轮取整：片小于一轮时耗时由单个工作组的时长决定，再拆不会更快。
 */
static inline uint32_t
panvk_split_first_run_pieces(uint64_t wg, uint64_t wave)
{
   if (wave == 0)
      wave = 1;

   uint64_t waves = (wg + wave - 1) / wave;

   if (waves < 2)
      return 1;

   return waves < PANVK_SPLIT_FIRST_PIECES ? (uint32_t)waves
                                           : PANVK_SPLIT_FIRST_PIECES;
}

/*
 * 切段时新根块的字节数。prev_used 是上一段在根块里实际写下的字节数，0 表示还没
 * 有切过段。
 *
 * 取上一段用量的两倍再向上取到 2 的幂：相邻两段通常都是同一种派发的片，用量相近，
 * 一倍余量足够；确实更大的段由构建器按 alloc_cs_buffer 接 64 KiB 的块，命令流语义
 * 不变。上限就是那一块的大小，再大的根块没必要：一段真要用满 64 KiB 时，接块与直接
 * 分一块的地址用量相同。
 */
static inline uint32_t
panvk_split_root_bytes(uint64_t prev_used)
{
   uint64_t want = prev_used ? panvk_split_sat_mul_u64(prev_used, 2) : 0;
   uint32_t size = PANVK_SPLIT_ROOT_MIN;

   while (size < want && size < PANVK_SPLIT_ROOT_MAX)
      size <<= 1;

   return size;
}

/* 一次派发的网格。间接派发时工作组的坐标与组数在 GPU 内存里，num_wg 不可用 */
struct panvk_split_dispatch {
   uint32_t num_wg[3];
   uint32_t local_size;
   bool indirect;
   /* 着色器用工作组共享内存：一次调用里通常循环很多遍，每次调用的耗时可以是别的
    * 着色器的三个数量级。没有实测值时它不看估时，直接按第一次运行拆片 */
   bool wls;
};

struct panvk_split_plan {
   /* 估计的 GPU 时间（纳秒） */
   uint64_t est_ns;

   /* 片数，至少 1 */
   uint32_t pieces;

   /* 每片的工作组数（线性序），最后一片可能更少 */
   uint64_t piece_wgs;

   /* 在本次派发之前切段 */
   bool cut_before;

   enum panvk_split_reason reason;

   /* 本次派发之后本段已累计的估计 */
   uint64_t carry_ns;

   /* 参与计算的量，供日志原样输出 */
   uint64_t invocations;
   uint64_t ps_per_inv;
   uint32_t wave_wgs;
   enum panvk_split_rate_src rate_src;
};

/*
 * 算一次派发的计划。
 *
 * wave_wgs 是一轮并发，carry_ns 是本段已累计的估计。累计只算基于实测的估时：速率
 * 来源是 exact 或 shader 的派发，估时计入累计；default 一档（没有实测值）的估时
 * 不可信，不计入累计，也不因累计触发切段，而是按"不知道要运行多久"处理：它之前本段
 * 已有累计时先切段，它之后本段按记满（累计取目标段长）算，下一个派发另起一段。
 * 规则：
 *   - 有实测值、估计不超过目标：1 片，不拆；本段的累计大于 0 且加上它超过目标时
 *     先切段。
 *   - 没有实测值、估计不超过目标：1 片，不拆，单独成段，标 unmeasured。调用方给它
 *     写时间戳（panvk_split_should_measure），读回之后这个键按 exact 一档走上一条。
 *   - 没有实测值、用工作组共享内存、够得上两轮：按整轮等分成至多
 *     PANVK_SPLIT_FIRST_PIECES（16）片，标 first。这一档不看估时与调用数：这类着色器
 *     一次调用里循环很多遍，每次调用的耗时在着色器之间差三个数量级，缺省速率说不出
 *     它能运行多久（正文的 WLS 那一条）。
 *   - 没有实测值（`default` 一档）、估时超过目标、调用数不少于
 *     PANVK_SPLIT_FIRST_INV_MIN 且够得上两轮：同样按整轮等分成至多
 *     PANVK_SPLIT_FIRST_PIECES（16）片，标 first。调用数不到下限的派发不走这一条，
 *     落到下一条按估时切。
 *   - 没有实测值、估时不超过目标、不用共享内存：1 片，不拆，单独成段，标 unmeasured
 *     （见上面第二条）。
 *   - 估计超过目标：按"轮"切，每片取整数轮，片数使每片不超过目标；片数超过上限
 *     时放大每片轮数。一片都切不出（整个派发不够一轮）时标 below_wave，受限仍
 *     超过目标时标 capped。
 *   - 间接派发不拆，按一整段计入累计，使后面的派发另起一段。
 *   - 强制拆分按设定的片数等分，不受一轮并发的下限约束。
 *
 * 片按线性工作组序（x + X·(y + Y·z)）切：工作组之间没有执行顺序与前进保证，各片
 * 依次执行是原派发的一种合法执行顺序；按线性序切还能让"后面的工作组等前面的
 * 工作组"这类不可移植的写法也不死锁。
 */
static inline struct panvk_split_plan
panvk_split_make_plan(const struct panvk_split_dispatch *dispatch,
                      uint32_t wave_wgs, uint64_t ps_per_inv,
                      enum panvk_split_rate_src rate_src, uint64_t carry_ns,
                      const struct panvk_split_config *cfg)
{
   uint64_t target_ns = (uint64_t)cfg->target_ms * 1000000ull;
   uint64_t wg = panvk_split_sat_mul_u64(
      dispatch->num_wg[0],
      panvk_split_sat_mul_u64(dispatch->num_wg[1], dispatch->num_wg[2]));
   uint64_t inv = panvk_split_sat_mul_u64(wg, dispatch->local_size);
   struct panvk_split_plan plan = {
      .est_ns = panvk_split_sat_mul_u64(inv, ps_per_inv) / 1000,
      .pieces = 1,
      .piece_wgs = wg,
      .cut_before = false,
      .reason = PANVK_SPLIT_REASON_FITS,
      .carry_ns = carry_ns,
      .invocations = inv,
      .ps_per_inv = ps_per_inv,
      .wave_wgs = wave_wgs,
      .rate_src = rate_src,
   };
   uint64_t wave = wave_wgs ? wave_wgs : 1;

   /* 基于实测的估时才计入累计、才按累计切段。缺省速率 1 µs 对普通算子偏高
    * 5.4～500 倍（开发板 239 条实测里 210 条低于 1 µs）、对循环很重的着色器又偏低
    * 到 56 倍，用它累计出的切段既拦不住要防的超时，又让 benchncnn 一轮多出 3623
    * 次切段（每次多一次提交与等待，mnasnet 因此比不拆慢 49%）。exact 与 shader
    * 两档的速率来自同一二进制的实测，估时可信，切段由它们承担；没有实测值的派发
    * 改为单独成段或按第一次运行拆片，见下面各支与最后的累计。 */
   const bool measured_rate = rate_src == PANVK_SPLIT_RATE_EXACT ||
                              rate_src == PANVK_SPLIT_RATE_SHADER;

   if (!cfg->enabled) {
      plan.reason = PANVK_SPLIT_REASON_DISABLED;
      return plan;
   }

   if (dispatch->indirect) {
      plan.cut_before = carry_ns > 0;
      plan.reason = PANVK_SPLIT_REASON_INDIRECT;
      plan.carry_ns = panvk_split_sat_add_u64(plan.cut_before ? 0 : carry_ns,
                                              target_ns);
      return plan;
   }

   /* 空派发：不拆、不切段，累计不变 */
   if (wg == 0)
      return plan;

   /* 没有实测值时的第一次运行拆片。用到共享内存的派发不看估时与调用数：每次调用的
    * 耗时在着色器之间差三个数量级，估时定不了要不要拆，而它自己的实测值要在跑完
    * 之后才有，等到那时系统已经按 TdrDelay 复位（开发板 llama-bench 的批次 512
    * 矩阵乘）。不用共享内存的派发仍只看估时：它们多是逐元素一类廉价的大派发，
    * 按缺省速率拆开只剩固定开销。 */
   const bool first_run_pieces_ok =
      panvk_split_first_run_pieces(wg, wave) >= 2;
   const bool first_run =
      !measured_rate && first_run_pieces_ok &&
      (dispatch->wls ||
       (inv >= PANVK_SPLIT_FIRST_INV_MIN && plan.est_ns > target_ns));

   if (cfg->force_pieces >= 2 && wg >= cfg->force_pieces) {
      plan.pieces = cfg->force_pieces;
      plan.piece_wgs = (wg + cfg->force_pieces - 1) / cfg->force_pieces;
      plan.pieces = (uint32_t)((wg + plan.piece_wgs - 1) / plan.piece_wgs);
      plan.cut_before = carry_ns > 0;
      plan.reason = PANVK_SPLIT_REASON_FORCED;
   } else if (first_run) {
      /* 没有实测值（或只有估不准的一档），按整轮等分成固定几片，使第一次运行也落在
       * 目标段长附近。估时不超过目标的廉价派发在下面的分支里不拆、只单独成段——
       * 缺省速率对普通算子偏高，benchncnn 里估时 32～155 ms 的派发拆开只剩固定开销。
       * 片数不超过 RK_VK_SPLIT_MAX_PIECES，与别的路径一致 */
      uint64_t waves = (wg + wave - 1) / wave;
      uint64_t most = cfg->max_pieces < PANVK_SPLIT_FIRST_PIECES
                         ? cfg->max_pieces
                         : PANVK_SPLIT_FIRST_PIECES;
      uint64_t waves_per_piece = (waves + most - 1) / most;

      plan.piece_wgs = panvk_split_sat_mul_u64(waves_per_piece, wave);
      plan.pieces = (uint32_t)((wg + plan.piece_wgs - 1) / plan.piece_wgs);
      plan.cut_before = carry_ns > 0;
      plan.reason = PANVK_SPLIT_REASON_FIRST_RUN;
   } else if (plan.est_ns <= target_ns && measured_rate) {
      plan.cut_before =
         carry_ns > 0 &&
         panvk_split_sat_add_u64(carry_ns, plan.est_ns) > target_ns;
      plan.reason = plan.cut_before ? PANVK_SPLIT_REASON_CUT
                                    : PANVK_SPLIT_REASON_FITS;
   } else if (plan.est_ns <= target_ns) {
      /* 没有实测值：缺省估时说不出它要运行多久（开发板 gemm_sg 矩阵乘缺省估 7.7 ms、
       * 实测 90～355 ms），不能拿它与本段的累计相加判断。它不拆，但不与前后的派发
       * 同包：本段已有累计时先切段，之后的累计在下面记满。这样一个命令缓冲里没有
       * 实测值的派发各占一个包，包长就是单个派发的长度，系统按包推进的进展不会因为
       * 一串慢派发连在一起而超时 */
      plan.cut_before = carry_ns > 0;
      plan.reason = PANVK_SPLIT_REASON_UNMEASURED;
   } else {
      uint64_t waves = (wg + wave - 1) / wave;
      uint64_t wave_est = plan.est_ns / waves;
      uint64_t waves_per_piece = wave_est ? target_ns / wave_est : 1;

      if (waves_per_piece == 0)
         waves_per_piece = 1;

      uint64_t pieces = (waves + waves_per_piece - 1) / waves_per_piece;

      if (pieces > cfg->max_pieces)
         waves_per_piece = (waves + cfg->max_pieces - 1) / cfg->max_pieces;

      plan.piece_wgs = panvk_split_sat_mul_u64(waves_per_piece, wave);
      plan.pieces = (uint32_t)((wg + plan.piece_wgs - 1) / plan.piece_wgs);

      /* 片数按整轮取整会多出不到一轮的尾巴，可能比上限多一片；每片再加一轮，
       * 直到不超过上限 */
      while (plan.pieces > cfg->max_pieces) {
         waves_per_piece++;
         plan.piece_wgs = panvk_split_sat_mul_u64(waves_per_piece, wave);
         plan.pieces = (uint32_t)((wg + plan.piece_wgs - 1) / plan.piece_wgs);
      }
      plan.cut_before = carry_ns > 0;

      uint64_t piece_wgs = plan.piece_wgs < wg ? plan.piece_wgs : wg;
      uint64_t piece_est =
         panvk_split_sat_mul_u64(
            panvk_split_sat_mul_u64(piece_wgs, dispatch->local_size),
            ps_per_inv) / 1000;

      if (plan.pieces == 1)
         plan.reason = PANVK_SPLIT_REASON_BELOW_WAVE;
      else if (piece_est > target_ns)
         plan.reason = PANVK_SPLIT_REASON_CAPPED;
      else
         plan.reason = PANVK_SPLIT_REASON_SPLIT;
   }

   if (!measured_rate) {
      /* 没有实测值的派发（不拆的，或第一次运行拆出的最后一片）真实耗时不知道：本段
       * 按记满算，下一个派发（有实测值的、没有实测值的、间接的）都另起一段。它之前
       * 的累计已在上面各支里随 cut_before 切掉，这里不再相加 */
      plan.carry_ns = target_ns;
   } else if (plan.pieces > 1) {
      /* 切段之后只会执行最后一片，累计取它的估计 */
      uint64_t before = (uint64_t)(plan.pieces - 1) * plan.piece_wgs;
      uint64_t last_wgs = wg - before;
      plan.carry_ns =
         panvk_split_sat_mul_u64(
            panvk_split_sat_mul_u64(last_wgs, dispatch->local_size),
            ps_per_inv) / 1000;
   } else {
      plan.carry_ns =
         panvk_split_sat_add_u64(plan.cut_before ? 0 : carry_ns, plan.est_ns);
   }

   return plan;
}

/*
 * 这一次派发要不要写实测时间戳。
 *
 * 要测三类：拆成多片的派发（每片各一次，用来学这个键的速率）、估时已经超过目标
 * 段长的派发（它们本来就可能要切段，一次时间戳的开销相对可忽略）、以及没有实测值
 * 的派发（它单独成段，读回之后这个键有了实测值，下一次按 exact 估时与累计，不再
 * 单独成段，也不再测）。有实测值、不拆、估时也不到目标段长的派发占绝大多数，不写：
 * 开发板 benchncnn 一轮 70294 次派发里只有 1110 次拆，每次派发一对开始/结束时间戳，
 * 结束时间戳还要等全部迭代计分板完成，检测类模型的十几个毫秒就花在这上面。
 *
 * 间接派发录制时不知道组数，算不出调用数；空派发没有调用；开关关闭时不参与。
 * 这三种都不测。
 */
static inline bool
panvk_split_should_measure(const struct panvk_split_plan *plan,
                           uint32_t target_ms)
{
   if (plan->invocations == 0 || plan->reason == PANVK_SPLIT_REASON_DISABLED ||
       plan->reason == PANVK_SPLIT_REASON_INDIRECT)
      return false;

   return plan->pieces > 1 ||
          plan->rate_src == PANVK_SPLIT_RATE_DEFAULT ||
          plan->est_ns > (uint64_t)target_ms * 1000000ull;
}

/* 第 i 片的工作组数 */
static inline uint64_t
panvk_split_piece_wgs(const struct panvk_split_plan *plan, uint64_t wg,
                      uint32_t piece)
{
   uint64_t first = (uint64_t)piece * plan->piece_wgs;

   if (first >= wg)
      return 0;

   return wg - first < plan->piece_wgs ? wg - first : plan->piece_wgs;
}

/* 长方体：起始工作组坐标（x, y, z）与各轴的工作组数（w, h, d） */
struct panvk_split_box {
   uint32_t x, y, z;
   uint32_t w, h, d;
};

/*
 * 把一个线性范围 [first, first + count) 分成不超过 5 个长方体，返回个数。
 *
 * 线性序是 x 变化最快（x + X·(y + Y·z)），因此一个范围依次经过：起始不满的一行、
 * 起始平面里余下的整行、中间的整平面、最后平面的整行、最后不满的一行。五个部分
 * 各自是一个长方体，合起来恰好覆盖这个范围一次。
 *
 * 上限 5 而不是更多：硬件的 JOB_SIZE 是长方体尺寸，每多一个长方体就多一条
 * RUN_COMPUTE 与一次收尾等待。
 */
static inline unsigned
panvk_split_range_boxes(uint32_t gx, uint32_t gy, uint32_t gz, uint64_t first,
                        uint64_t count, struct panvk_split_box *out)
{
   uint64_t left = count;
   uint64_t idx = first;
   uint64_t plane = (uint64_t)gx * gy;
   unsigned n = 0;

   if (gx == 0 || gy == 0 || gz == 0 || count == 0)
      return 0;

   while (left > 0 && n < PANVK_SPLIT_BOXES_MAX) {
      uint64_t x = idx % gx;
      uint64_t y = (idx / gx) % gy;
      uint64_t z = idx / plane;

      if (x != 0) {
         /* 起始不满的一行，或整个范围都在这行里 */
         uint64_t len = gx - x < left ? gx - x : left;

         out[n++] = (struct panvk_split_box){
            .x = (uint32_t)x, .y = (uint32_t)y, .z = (uint32_t)z,
            .w = (uint32_t)len, .h = 1, .d = 1,
         };
         idx += len;
         left -= len;
         continue;
      }

      /* 到了行的起点：先尽量按整平面（z 轴）合并，其次按整行（y 轴）合并，
       * 剩下的不足一行。合并顺序决定长方体的个数：先平面再行，一个范围最多
       * 用到五个长方体 */
      if (y == 0 && left >= plane) {
         uint64_t planes = left / plane;

         if (planes > (uint64_t)gz - z)
            planes = (uint64_t)gz - z;

         out[n++] = (struct panvk_split_box){
            .x = 0, .y = 0, .z = (uint32_t)z,
            .w = gx, .h = gy, .d = (uint32_t)planes,
         };
         idx += planes * plane;
         left -= planes * plane;
         continue;
      }

      if (left >= gx) {
         /* 本平面里从 y 起、一直排到平面末尾的整行，行数受剩余量限制 */
         uint64_t rows = left / gx;

         if (rows > (uint64_t)gy - y)
            rows = (uint64_t)gy - y;

         if (rows > 0) {
            out[n++] = (struct panvk_split_box){
               .x = 0, .y = (uint32_t)y, .z = (uint32_t)z,
               .w = gx, .h = (uint32_t)rows, .d = 1,
            };
            idx += rows * gx;
            left -= rows * gx;
            continue;
         }
      }

      /* 剩下的不足一行 */
      out[n++] = (struct panvk_split_box){
         .x = (uint32_t)x, .y = (uint32_t)y, .z = (uint32_t)z,
         .w = (uint32_t)left, .h = 1, .d = 1,
      };
      left = 0;
   }

   return n;
}

/*
 * GPU 时钟数换成纳秒。先除后乘：24 MHz 下一个 16 位的差值乘 1e9 就溢出了。余数
 * 单独乘，误差不超过 1 ns。
 */
static inline uint64_t
panvk_split_ticks_to_ns(uint64_t ticks, uint64_t freq)
{
   if (freq == 0)
      return 0;

   return panvk_split_sat_add_u64(
      panvk_split_sat_mul_u64(ticks / freq, 1000000000ull),
      panvk_split_sat_mul_u64(ticks % freq, 1000000000ull) / freq);
}

/* 实测的每次调用皮秒数 = 纳秒 × 1000 / 调用数 */
static inline uint64_t
panvk_split_ps_per_inv(uint64_t ns, uint64_t invocations)
{
   if (invocations == 0)
      return 0;

   return panvk_split_sat_mul_u64(ns, 1000) / invocations;
}

/*
 * 更新速率：max(本次实测, 旧值 × 3/4)。
 *
 * 被抢占、与前一派发重叠时实测偏大，取较慢的一侧只会多拆；旧值逐步回落，几次
 * 实测之后收敛到稳定值。旧值为 0（还没有实测过）时直接取实测。
 */
static inline uint64_t
panvk_split_rate_update(uint64_t old_ps, uint64_t measured_ps)
{
   if (old_ps == 0)
      return measured_ps;

   uint64_t decayed = old_ps - old_ps / 4;

   return measured_ps > decayed ? measured_ps : decayed;
}

/*
 * 按着色器二进制散列累计的耗时表。给"耗时前 10 名"用：不拆的派发与拆出的片都各
 * 量一次开始与结束时间戳，实测值在命令缓冲重置或销毁时读回，这里按散列把调用数与
 * GPU 时间加起来；销毁设备时按 GPU 时间合计从大到小写前 10 名。
 *
 * 项数取 256：`benchncnn` 一个进程运行 35 个模型，合计 70294 次派发（开发板实测，
 * `dispatch split totals` 行），出现的直接派发着色器二进制远多于一张推理图的几十个。
 * 表满时替换 GPU 时间合计最小的一条，被替换的那一条此后的时间不再累计，因此替换
 * 次数单独计数（`top_replaced`），为 0 时前 10 名完整。每次实测扫一遍表，256 项、
 * 只在读回实测值时做，一次运行的实测条数是十万条量级。
 *
 * 表在 split.lock 里更新：命令缓冲可以由多个线程同时录制、同时回收。
 */
#define PANVK_SPLIT_SHADER_TABLE_CAPACITY 256

/* 写日志的条数上限 */
#define PANVK_SPLIT_SHADER_TOP_COUNT 10

struct panvk_split_shader_entry {
   /* 着色器二进制的散列，与速率表、`dispatch rate learned` 行的 bin 同一个值 */
   uint64_t bin_hash;

   /* 调用数合计 = 每次的组数 × 每组线程数之和 */
   uint64_t invocations;

   /* 实测的 GPU 时间合计（纳秒） */
   uint64_t gpu_ns;

   /* 派发次数：一次拆成多片的派发只记一次 */
   uint32_t dispatches;

   /* 这一项已被占用。清零的项是空位 */
   bool used;
};

struct panvk_split_shader_table {
   struct panvk_split_shader_entry entries[PANVK_SPLIT_SHADER_TABLE_CAPACITY];
};

/*
 * 这个散列该写进哪一项：已有的项原样返回；没有时取空位；表满时替换 GPU 时间合计
 * 最小的一项。
 */
static inline struct panvk_split_shader_entry *
panvk_split_shader_slot(struct panvk_split_shader_table *table, uint64_t bin_hash)
{
   struct panvk_split_shader_entry *free_slot = NULL;
   struct panvk_split_shader_entry *coldest = NULL;

   for (unsigned i = 0; i < PANVK_SPLIT_SHADER_TABLE_CAPACITY; i++) {
      struct panvk_split_shader_entry *e = &table->entries[i];

      if (!e->used) {
         if (free_slot == NULL)
            free_slot = e;
         continue;
      }

      if (e->bin_hash == bin_hash)
         return e;

      if (coldest == NULL || e->gpu_ns < coldest->gpu_ns)
         coldest = e;
   }

   return free_slot != NULL ? free_slot : coldest;
}

/*
 * 累计一次实测。new_dispatch 表示这条记录是一次派发的第一片（或整个派发），据此把
 * 拆成多片的派发只记一次派发次数。
 *
 * 返回 true 表示这次占用了原本属于别的散列的项，被挤掉的那一条此后的时间不再累计；
 * 调用方据此计数，为 0 时前 10 名完整。
 */
static inline bool
panvk_split_shader_note(struct panvk_split_shader_table *table, uint64_t bin_hash,
                        bool new_dispatch, uint64_t invocations, uint64_t gpu_ns)
{
   struct panvk_split_shader_entry *e =
      panvk_split_shader_slot(table, bin_hash);
   bool replaced = false;

   if (e == NULL)
      return false;

   if (!e->used || e->bin_hash != bin_hash) {
      replaced = e->used;
      *e = (struct panvk_split_shader_entry){
         .bin_hash = bin_hash,
         .used = true,
      };
   }

   if (new_dispatch)
      e->dispatches++;
   e->invocations = panvk_split_sat_add_u64(e->invocations, invocations);
   e->gpu_ns = panvk_split_sat_add_u64(e->gpu_ns, gpu_ns);

   return replaced;
}

/*
 * 按 GPU 时间合计从大到小挑出前 max 条，返回条数。表里没有项时返回 0。
 *
 * 选择排序：表最多 256 项、要挑的只有 10 条，一次进程退出只算一遍，不值得排序。
 */
static inline unsigned
panvk_split_shader_top(const struct panvk_split_shader_table *table,
                       const struct panvk_split_shader_entry *out[], unsigned max)
{
   bool taken[PANVK_SPLIT_SHADER_TABLE_CAPACITY] = {false};
   unsigned n = 0;

   while (n < max) {
      unsigned best = PANVK_SPLIT_SHADER_TABLE_CAPACITY;

      for (unsigned i = 0; i < PANVK_SPLIT_SHADER_TABLE_CAPACITY; i++) {
         if (taken[i] || !table->entries[i].used)
            continue;

         if (best == PANVK_SPLIT_SHADER_TABLE_CAPACITY ||
             table->entries[i].gpu_ns > table->entries[best].gpu_ns)
            best = i;
      }

      if (best == PANVK_SPLIT_SHADER_TABLE_CAPACITY)
         break;

      taken[best] = true;
      out[n++] = &table->entries[best];
   }

   return n;
}

/* 拼一行前 10 名的说明，rank 从 1 起 */
static inline int
panvk_split_format_shader_top(char *buf, size_t buf_size, unsigned rank,
                              const struct panvk_split_shader_entry *e)
{
   return snprintf(buf, buf_size,
                   "rank=%u bin=%016" PRIx64 " dispatches=%u inv=%" PRIu64
                   " gpu_us=%" PRIu64,
                   rank, e->bin_hash, e->dispatches, e->invocations,
                   e->gpu_ns / 1000);
}

/* 拼一行计划说明，供日志原样输出。
 * 对应 PRIu64 的参数都要是 uint64_t：Linux（LP64）上 uint64_t 是 unsigned long，
 * 与 ull 常量运算得到 unsigned long long，类型与 %lu 不符；Windows（LLP64）上两者相同，
 * 所以除数写 UINT64_C(...)。 */
static inline int
panvk_split_format_plan(char *buf, size_t buf_size,
                        const struct panvk_split_dispatch *dispatch,
                        const struct panvk_split_plan *plan,
                        const struct panvk_split_config *cfg)
{
   return snprintf(
      buf, buf_size,
      "wg=%ux%ux%u local=%u inv=%" PRIu64 " ps_per_inv=%" PRIu64
      " src=%s est_ms=%" PRIu64 " target_ms=%u wave_wgs=%u pieces=%u"
      " piece_wgs=%" PRIu64 " cut_before=%u reason=%s",
      dispatch->num_wg[0], dispatch->num_wg[1], dispatch->num_wg[2],
      dispatch->local_size, plan->invocations, plan->ps_per_inv,
      panvk_split_rate_src_name(plan->rate_src), plan->est_ns / UINT64_C(1000000),
      cfg->target_ms, plan->wave_wgs, plan->pieces, plan->piece_wgs,
      plan->cut_before ? 1 : 0, panvk_split_reason_name(plan->reason));
}

#endif
