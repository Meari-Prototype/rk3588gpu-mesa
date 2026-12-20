/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

/*
 * rk3588gpu-win：光线追踪性能的四个调优旋钮（D12-ADV-RT）。
 *
 * 四个旋钮都是进程的环境变量，各在进程里读一次，非法值取缺省值并写一行说明：
 *   - RK_VK_RT_BUILD：`<顶层>,<底层>`，两侧各取 auto、lbvh、ploc、hploc。缺省
 *     `auto,auto`，即保留公共运行时按构建标志与叶数作出的选择。只改构建着色器的
 *     派发，不编进着色器代码，因而不进编译环境。
 *   - RK_VK_RT_STACK：`<光追管线>,<光线查询>`。光追管线一侧取 private 或 4～64
 *     的共享栈项数；光线查询一侧取 auto 或 4～64。缺省 `16,auto`：光追管线的遍历
 *     用每条光线 16 项的共享栈，光线查询照起点（共享内存放得下时每光线 16 项、一个
 *     着色器里有多个光线查询时 8 项）。`private` 是起点的光追管线行为（私有栈 76
 *     项），仍可取，供复测。
 *   - RK_VK_RT_SWIZZLE：0 或 1。1 时光线生成按下标 4×4 小块排布，缺省 0 按行排布。
 *   - RK_VK_RT_BOX16：0 或 1。1 时编码产生 box16 结点并按它遍历，缺省 0（产生见
 *     bvh/encode.comp，遍历见 panvk_nir_rt.c 的 panvk_nir_rt_intersect_box16）。
 *
 * 另有一项不属于以上四个旋钮：层级 1.2 的两项（不透明度微图与着色器执行重排，
 * 设计第 2 条）没有开关，随光追总开关 RK_VK_RT 与架构号常开：PanVK 报出
 * VK_EXT_opacity_micromap 与 VK_EXT_ray_tracing_invocation_reorder，D3D12 的 1006
 * 回答层级 1.2。两项都不改这里四个旋钮的解析与编码。
 *
 * 缺省值的依据（开发板实测，GPU 夹在 594 MHz，vkray -perf 的四个遍历用例，同一片里
 * 相对旋钮未设的基准步各运行两遍，门槛 5%，"改进"要求两遍都是中位数低于基准 5% 以上
 * 且最大值低于基准最小值）：
 *   - RK_VK_RT_STACK 取 `16,auto`：光追管线的两例 trace_primary 快 5.5% 与 6.3%、
 *     trace_scatter 快 7.0% 与 7.3%，两遍都判改进；光线查询两例持平；命中号校验和
 *     与基准相同。8 项与 32 项各有一例只是持平（8 项 trace_scatter 快 3.7%、32 项
 *     trace_primary 一遍快 4.5%），不取。光线查询一侧取 8、16、32 项都持平（差在
 *     ±0.5% 以内），保留 auto。
 *   - RK_VK_RT_SWIZZLE 保持 0：遍历四例持平（光追管线快 1.0%～2.7%，没过门槛）。
 *   - RK_VK_RT_BOX16 保持 0：遍历四例慢 11.7%～21.6%，构建慢 3%～7%，判退步。
 *   - RK_VK_RT_BUILD 保持 `auto,auto`：`lbvh,lbvh` 的构建快 23%～64%，但光追管线的
 *     trace_primary 慢约 21.5%、光线查询两例快 8%～10%，两组结论矛盾，不采用；
 *     `ploc,ploc` 让带 PREFER_FAST_BUILD 或 ALLOW_UPDATE 的底层构建慢约 128%、更新
 *     慢约 35%，判退步；hploc 不可用（见下）。
 *
 * 后三项改变编出的着色器代码，进 struct panvk_shader_compile_env（见
 * panvk_shader_compile_env.h）：编译环境不同的设备或进程不共用着色器缓存与二进制。
 * 编码如下（各占一个字节，次序写进 panvk_shader_compile_env_to_bytes）：
 *   - 光追管线的遍历栈：0 为 private，4～64 为共享栈项数。
 *   - 光线查询的共享栈项数：0 为 auto，4～64 为项数。
 *   - 光线生成的排布与 box16 合一个字节的两位：位 0 为排布，位 1 为 box16。
 *
 * 解析是纯函数，本文件只依赖标准头，主机单测
 * 直接包含它。取值函数 panvk_rt_tuning_get 定义在 panvk_physical_device.c：它用
 * util_call_once 读一次
 * 环境变量并写一行日志，各处只读结果，不各自读环境变量。日志行：
 *   panvk: ray tracing tuning build=<顶层>,<底层> stack=<光追管线>,<光线查询>
 *          swizzle=<0|1> box16=<0|1>
 * 非法取值在后面依次接上原文与改用的值，写法照 panvk_dispatch_split.h。
 *
 * 构建取法（设计第 7 条）：panvk_as_pick_build_type 按"更新模式 → 保留；叶数不超过
 * 4 → 保留；旋钮该一侧为 auto → 保留；否则取旋钮的拓扑"决定是否改写公共运行时
 * 选的拓扑，panvk_as_get_build_config 按它改写 internal_type。
 *
 * hploc 的前提：hploc_internal.comp 的工作组等于子组宽，三份共享数组按子组宽定长，
 * 聚簇门限是子组宽的一半，搜索半径固定 16。在子组宽 16 下核过（T72）：
 *   - 共享数组的 16 项够用：前缀和取自 16 个调用者的 ballot，最大 15；
 *   - 聚簇门限 8 时两半各 8 个调用者装载两段子范围，合起来正好 16 个，成立；
 *   - 搜索半径 16 等于子组宽，循环里的下标是"本调用者号减 1～16"。能进入搜索的
 *     调用者号小于本轮结点数（不超过门限 8），正向下标最大 6，小于数组的 16 项，
 *     不越界；负向下标最小 -16 处的那次读取是上游对所有子组宽都有的"先读后判"
 *     （lane 0 在 32 与 64 宽度下同样读到负下标），不是 16 宽度新引入的。
 * 开发板实测不成立（12-07，驱动包 30.0.1207.1534，rtperf-ab 的 ab-build-hploc
 * 一步）：着色器经 load-store 缓存读到 va 0x1f71fffc0 触发页错误（exception
 * 0xc2），恰在 0x1f7200000 之前 0x40 字节，即上面那次负下标 -16 的读取（16 项 ×
 * 4 字节）。推断：Mali 的工作组共享内存由内存承载、经 load-store 缓存访问，越界
 * 读会落到映射之外；别的 GPU 的片上共享内存越界读不出错，上游因此没有暴露。修
 * hploc_internal.comp 要改公共运行时（src/vulkan/），不在本驱动范围，所以
 * PANVK_RT_TUNING_HPLOC_SUBGROUP16_OK 取 0：hploc 按非法值处理，整个
 * RK_VK_RT_BUILD 取缺省并写一行原因，各调用方不变。
 */

#ifndef PANVK_RT_TUNING_H
#define PANVK_RT_TUNING_H

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* hploc 在子组宽 16 下不可用（开发板实测，见文件头）：解析按非法值处理 */
#define PANVK_RT_TUNING_HPLOC_SUBGROUP16_OK 0

#if PANVK_RT_TUNING_HPLOC_SUBGROUP16_OK
#define PANVK_RT_TUNING_BUILD_TOKENS "auto,lbvh,ploc,hploc"
#else
#define PANVK_RT_TUNING_BUILD_TOKENS "auto,lbvh,ploc (hploc faults on this GPU)"
#endif

/* 共享栈项数的范围 */
#define PANVK_RT_STACK_MIN 4u
#define PANVK_RT_STACK_MAX 64u

/* RK_VK_RT_STACK 光追管线一侧的缺省值：每条光线 16 项的共享栈（依据见文件头）。
 * 0 表示 private。缺省值随之进编译环境的字节，旧的磁盘缓存不再命中。 */
#define PANVK_RT_STACK_PIPELINE_DEFAULT 16u
#define PANVK_RT_STACK_DEFAULT_TEXT     "16,auto"

/* 解析说明行的建议长度：四个旋钮可同时非法，每一条约 100 字节 */
#define PANVK_RT_TUNING_NOTE_SIZE 640u

/* 构建拓扑。AUTO 表示"保留公共运行时的选择"，也是旋钮的一侧取 auto 时的值 */
enum panvk_rt_build_type {
   PANVK_RT_BUILD_AUTO,
   PANVK_RT_BUILD_LBVH,
   PANVK_RT_BUILD_PLOC,
   PANVK_RT_BUILD_HPLOC,
};

/* 四个旋钮的取值，由取值函数在进程里填一次 */
struct panvk_rt_tuning {
   enum panvk_rt_build_type build_tl;
   enum panvk_rt_build_type build_bl;
   /* 0 为 private，4～64 为共享栈项数 */
   uint8_t stack_pipeline;
   /* 0 为 auto，4～64 为共享栈项数 */
   uint8_t stack_ray_query;
   /* 0 按行排布，1 按 4×4 小块排布 */
   uint8_t swizzle;
   /* 0 不产生 box16，1 产生 */
   uint8_t box16;
};

/* 四个旋钮的环境变量原文，未设置的为 NULL */
struct panvk_rt_tuning_env {
   const char *build;
   const char *stack;
   const char *swizzle;
   const char *box16;
};

static inline const char *
panvk_rt_build_type_name(enum panvk_rt_build_type type)
{
   switch (type) {
   case PANVK_RT_BUILD_LBVH:
      return "lbvh";
   case PANVK_RT_BUILD_PLOC:
      return "ploc";
   case PANVK_RT_BUILD_HPLOC:
      return "hploc";
   default:
      return "auto";
   }
}

/* 日志与说明行用的两个栈项数写法：0 分别写 private 与 auto，其余写数字 */
static inline const char *
panvk_rt_tuning_stack_pipeline_text(char buf[8], uint8_t value)
{
   if (value == 0)
      return "private";

   snprintf(buf, 8, "%u", (unsigned)value);
   return buf;
}

static inline const char *
panvk_rt_tuning_stack_ray_query_text(char buf[8], uint8_t value)
{
   if (value == 0)
      return "auto";

   snprintf(buf, 8, "%u", (unsigned)value);
   return buf;
}

/* 排布与 box16 合成的那一个字节：位 0 为排布，位 1 为 box16。两项都改变编出的
 * 着色器，因此进编译环境：取值不同的进程不共用着色器缓存与二进制。 */
static inline uint8_t
panvk_rt_tuning_swizzle_box16_byte(const struct panvk_rt_tuning *tuning)
{
   return (uint8_t)((tuning->swizzle ? 1u : 0u) | (tuning->box16 ? 2u : 0u));
}

/* 解析一个十进制数，范围 [min, max]。空串、符号、空格与后缀都不接受 */
static inline bool
panvk_rt_tuning_parse_u32(const char *str, uint32_t min, uint32_t max,
                          uint32_t *out)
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

/* 往说明行里追加一条"取值非法、改用缺省值"，写法照 panvk_dispatch_split.h */
static inline void
panvk_rt_tuning_note_invalid(char *note, size_t note_size, size_t *used,
                             const char *var, const char *value,
                             const char *want, const char *fallback)
{
   if (note == NULL || *used + 1 >= note_size)
      return;

   int n = snprintf(note + *used, note_size - *used,
                    "; %s=\"%s\" invalid (want %s), using %s", var, value,
                    want, fallback);
   if (n <= 0)
      return;

   *used += (size_t)n;
   if (*used >= note_size)
      *used = note_size - 1;
}

/* 把 "<a>,<b>" 拆成两段，只接受恰好一个逗号、两段都非空且各不超过 15 字节 */
static inline bool
panvk_rt_tuning_pair(const char *str, char a[16], char b[16])
{
   const char *comma;

   if (str == NULL)
      return false;

   comma = strchr(str, ',');
   if (comma == NULL || strchr(comma + 1, ',') != NULL)
      return false;

   const size_t a_len = (size_t)(comma - str);
   const size_t b_len = strlen(comma + 1);

   if (a_len == 0 || b_len == 0 || a_len >= 16 || b_len >= 16)
      return false;

   memcpy(a, str, a_len);
   a[a_len] = '\0';
   memcpy(b, comma + 1, b_len);
   b[b_len] = '\0';
   return true;
}

/* 一种构建拓扑的写法 */
static inline bool
panvk_rt_tuning_build_from_token(const char *token,
                                 enum panvk_rt_build_type *out)
{
   if (strcmp(token, "auto") == 0)
      *out = PANVK_RT_BUILD_AUTO;
   else if (strcmp(token, "lbvh") == 0)
      *out = PANVK_RT_BUILD_LBVH;
   else if (strcmp(token, "ploc") == 0)
      *out = PANVK_RT_BUILD_PLOC;
   else if (strcmp(token, "hploc") == 0 && PANVK_RT_TUNING_HPLOC_SUBGROUP16_OK)
      *out = PANVK_RT_BUILD_HPLOC;
   else
      return false;

   return true;
}

/*
 * 读四个旋钮，得到取值与一行说明。未设置与空串取缺省值且不写说明；一个旋钮的某
 * 一侧非法时整个旋钮取缺省值，说明行写下这个旋钮的原文与改用的值。
 */
static inline void
panvk_rt_tuning_parse(const struct panvk_rt_tuning_env *env,
                      struct panvk_rt_tuning *out, char *note,
                      size_t note_size)
{
   char pair_a[16], pair_b[16];
   size_t note_used = 0;
   uint32_t value = 0;

   memset(out, 0, sizeof(*out));
   out->build_tl = PANVK_RT_BUILD_AUTO;
   out->build_bl = PANVK_RT_BUILD_AUTO;
   out->stack_pipeline = (uint8_t)PANVK_RT_STACK_PIPELINE_DEFAULT;

   if (note != NULL && note_size > 0)
      note[0] = '\0';

   if (env->build != NULL && env->build[0] != '\0') {
      enum panvk_rt_build_type tl, bl;

      if (panvk_rt_tuning_pair(env->build, pair_a, pair_b) &&
          panvk_rt_tuning_build_from_token(pair_a, &tl) &&
          panvk_rt_tuning_build_from_token(pair_b, &bl)) {
         out->build_tl = tl;
         out->build_bl = bl;
      } else {
         panvk_rt_tuning_note_invalid(note, note_size, &note_used,
                                      "RK_VK_RT_BUILD", env->build,
                                      "<top> <bottom> each of "
                                      PANVK_RT_TUNING_BUILD_TOKENS,
                                      "auto,auto");
      }
   }

   if (env->stack != NULL && env->stack[0] != '\0') {
      uint8_t pipeline = 0, ray_query = 0;
      bool pipeline_ok = false, ray_query_ok = false;

      if (panvk_rt_tuning_pair(env->stack, pair_a, pair_b)) {
         if (strcmp(pair_a, "private") == 0) {
            pipeline_ok = true;
         } else if (panvk_rt_tuning_parse_u32(pair_a, PANVK_RT_STACK_MIN,
                                              PANVK_RT_STACK_MAX, &value)) {
            pipeline = (uint8_t)value;
            pipeline_ok = true;
         }

         if (strcmp(pair_b, "auto") == 0) {
            ray_query_ok = true;
         } else if (panvk_rt_tuning_parse_u32(pair_b, PANVK_RT_STACK_MIN,
                                              PANVK_RT_STACK_MAX, &value)) {
            ray_query = (uint8_t)value;
            ray_query_ok = true;
         }
      }

      if (pipeline_ok && ray_query_ok) {
         out->stack_pipeline = pipeline;
         out->stack_ray_query = ray_query;
      } else {
         panvk_rt_tuning_note_invalid(
            note, note_size, &note_used, "RK_VK_RT_STACK", env->stack,
            "<pipeline> private or 4..64, <ray_query> auto or 4..64",
            PANVK_RT_STACK_DEFAULT_TEXT);
      }
   }

   if (env->swizzle != NULL && env->swizzle[0] != '\0') {
      if (strcmp(env->swizzle, "0") == 0 || strcmp(env->swizzle, "1") == 0)
         out->swizzle = (uint8_t)(env->swizzle[0] - '0');
      else
         panvk_rt_tuning_note_invalid(note, note_size, &note_used,
                                      "RK_VK_RT_SWIZZLE", env->swizzle,
                                      "0 or 1", "0");
   }

   if (env->box16 != NULL && env->box16[0] != '\0') {
      if (strcmp(env->box16, "0") == 0 || strcmp(env->box16, "1") == 0)
         out->box16 = (uint8_t)(env->box16[0] - '0');
      else
         panvk_rt_tuning_note_invalid(note, note_size, &note_used,
                                      "RK_VK_RT_BOX16", env->box16, "0 or 1",
                                      "0");
   }
}

/*
 * 构建取法（设计第 7 条）：是否改写公共运行时选的拓扑，改写时取哪种。返回值
 * PANVK_RT_BUILD_AUTO 表示保留公共运行时的选择。判定次序：
 *   1. 更新模式：保留（更新一遍的前提是原结构的拓扑与布局）；
 *   2. 叶数不超过 4：保留（公共运行时选 LBVH，几条光线时拓扑没有意义）；
 *   3. 旋钮在顶层或底层这一侧为 auto：保留；
 *   4. 否则取旋钮的拓扑。
 * 构建标志不进判定：公共运行时的选择已经按 PREFER_FAST_BUILD 与 ALLOW_UPDATE 定，
 * 这里只在旋钮明确指定时改写。注入的旋钮取自 panvk_rt_tuning_get()。
 */
static inline enum panvk_rt_build_type
panvk_as_pick_build_type(bool is_top_level, uint32_t build_flags,
                         uint32_t leaf_count, bool is_update_mode,
                         const struct panvk_rt_tuning *tuning)
{
   /* 构建标志只决定公共运行时的选择，本函数不另读它 */
   (void)build_flags;

   if (is_update_mode)
      return PANVK_RT_BUILD_AUTO;

   if (leaf_count <= 4)
      return PANVK_RT_BUILD_AUTO;

   const enum panvk_rt_build_type knob =
      is_top_level ? tuning->build_tl : tuning->build_bl;

   if (knob == PANVK_RT_BUILD_AUTO)
      return PANVK_RT_BUILD_AUTO;

   return knob;
}

/* 四个旋钮在进程里的取值，首次调用时读一遍环境变量并写一行日志 */
const struct panvk_rt_tuning *panvk_rt_tuning_get(void);

#endif /* PANVK_RT_TUNING_H */
