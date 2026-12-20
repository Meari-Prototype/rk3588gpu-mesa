/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 能力回答的纯函数（模块文档 rk3588gpu-win/docs/d3d12/loading/caps/）。
 *
 * 两个实验开关的判定、标记开关与内核历史缓冲能力位的合成判定（1071 的答案与
 * 命令列表建不建历史缓冲的判据）、1074 的等级取低者、1002 的 IOCoherent 按实体架构的取值、
 * 1006 的两项视口与层号输出能力（按适配器的 GPU 号与 PanVK 的几何着色器开关）、
 * 渲染通道开关与 1006 的 RenderPassTier（同一判定）、1006 的 ViewInstancingTier、
 * 1006 与 1004 的网格着色器能力位（按适配器的 GPU 号、PanVK 的几何着色器与网格
 * 开关和报出的着色器模型）以及 1006 的 ResourceBindingTier（按表值与驱动等级判定）
 * 不做系统调用、不读模块状态，只用参数与编译期常量算出结果，全收在本头文件
 * （header-only，static inline）。着色器模型的三个诊断开关在 d3d12_sm_rules.h
 * 判定，需要用到 DDI 的着色器模型枚举。d3d12_caps.c 是使用者，单测直接 include
 * 本文件逐个输入边界取值。本头不引 windows.h 与 d3d12umddi.h，电脑上可单独编译：
 * 等级的两个数值与 D3D12DDI_3DPIPELINELEVEL 相同，d3d12_caps.c 用编译期断言核对；
 * 架构号取 d3d12_arch.h 的 d3d12_arch_from_gpu_id（与 d3d12_sm_rules.h 同一份）。
 *
 * 文档：D12-LOAD-CAPS
 */

#ifndef D3D12_CAPS_RULES_H
#define D3D12_CAPS_RULES_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"

/* 本驱动报告的四个功能等级。数值与 D3D12DDI_3DPIPELINELEVEL 的同名取值相同；
 * 数值越小等级越低，1074 的"取较低者"与最终等级取最小都按数值比较。11_0、11_1、
 * 12_0 由逐项判定给出（本驱动目前的最高档是 11_1），缺省等级上限
 * D3D12_CAPS_LEVEL_DEFAULT 是 11_0，开关 RK_D3D12_LEVEL 与两处 fl11_off 文件
 * 只向下压；11_1 另作资源绑定层级 3 的等级门槛（d3d12_caps_bind_tier）。 */
enum d3d12_caps_level {
   D3D12_CAPS_LEVEL_1_0_GENERIC = 1,
   D3D12_CAPS_LEVEL_1_0_CORE = 2,
   D3D12_CAPS_LEVEL_11_0 = 10,
   D3D12_CAPS_LEVEL_11_1 = 11,
   D3D12_CAPS_LEVEL_12_0 = 12,
};

/* 1074 的输入等级是不是头文件里的 D3D12DDI_3DPIPELINELEVEL 取值。取值集合为
 * 1、2、10～14（1_0_GENERIC、1_0_CORE、11_0～12_2），头文件没有 0 与 3～9。 */
static inline int
d3d12_caps_input_level_known(unsigned level)
{
   return level == 1 || level == 2 || (level >= 10 && level <= 14);
}

/* 输出取驱动等级与输入等级中较低者。输入不是头文件中的取值时按驱动等级回答，
 * known 返回 0（调用方据此写一行取值）。 */
static inline unsigned
d3d12_caps_lower_level(unsigned driver, unsigned input, int *known)
{
   *known = d3d12_caps_input_level_known(input);
   return *known && input < driver ? input : driver;
}

/* 等级的日志名，与 d3d12umddi.h 的枚举名相同。 */
static inline const char *
d3d12_caps_level_name(unsigned level)
{
   switch (level) {
   case 1:
      return "1_0_GENERIC";
   case 2:
      return "1_0_CORE";
   case 10:
      return "11_0";
   case 11:
      return "11_1";
   case 12:
      return "12_0";
   case 13:
      return "12_1";
   case 14:
      return "12_2";
   default:
      return "unknown";
   }
}

/* 缺省等级上限：11_0（阶段 2 图形通过的等级）。逐项判定的最高档在本驱动是
 * 11_1，缺省上限把它压到 11_0；11_1 与 12_0 留给后续模块改这个常量。 */
#define D3D12_CAPS_LEVEL_DEFAULT D3D12_CAPS_LEVEL_11_0

/* 等级上限：缺省 11_0，RK_D3D12_LEVEL 与两处 rk_d3d12_fl11_off.txt 只向下压。
 * - env 为 NULL 或 core / generic / 11_0：作上限；其它取值按不设处理，
 *   *env_known 返回 0（调用方写一行原因）。
 * - 两处关闭文件任一存在（fixed_off / dll_off 为真）且当前上限高于 1_0_CORE
 *   时压到 1_0_CORE；固定路径先于 DLL 同目录。
 * - 几处同时在场取最低；*source 是起作用的那一处（"default"、环境变量原文或
 *   文件的固定写法）。单测逐个输入七种环境变量取值与两处文件的组合。
 * source 与 env_known 不得为空。 */
static inline enum d3d12_caps_level
d3d12_caps_level_cap(const char *env, int fixed_off, int dll_off,
                     const char **source, int *env_known)
{
   enum d3d12_caps_level level = D3D12_CAPS_LEVEL_DEFAULT;
   const char *src = "default";

   *env_known = 1;
   if (env != NULL) {
      if (strcmp(env, "core") == 0) {
         if (D3D12_CAPS_LEVEL_1_0_CORE < level) {
            level = D3D12_CAPS_LEVEL_1_0_CORE;
            src = "env RK_D3D12_LEVEL=core";
         }
      } else if (strcmp(env, "generic") == 0) {
         if (D3D12_CAPS_LEVEL_1_0_GENERIC < level) {
            level = D3D12_CAPS_LEVEL_1_0_GENERIC;
            src = "env RK_D3D12_LEVEL=generic";
         }
      } else if (strcmp(env, "11_0") == 0) {
         /* 与缺省相同，不改变来源串（calc_expect.py 第 C 节的语义）。 */
      } else {
         *env_known = 0;
      }
   }
   if ((fixed_off || dll_off) && D3D12_CAPS_LEVEL_1_0_CORE < level) {
      level = D3D12_CAPS_LEVEL_1_0_CORE;
      src = fixed_off ? "file C:\\rock5t\\rk_d3d12_fl11_off.txt"
                      : "file <dll dir>\\rk_d3d12_fl11_off.txt";
   }
   *source = src;
   return level;
}

/* 环境变量原文的解析：未设时 known = 1、set = 0，上限为缺省 11_0；core /
 * generic / 11_0 时 set = 1；其它取值 known = 0、set = 1，上限仍为缺省（按
 * 不设处理）。文件不在这里判（读开关的一侧用 d3d12_caps_level_cap 带上两处
 * 关闭文件）。set 与 known 不得为空。 */
static inline enum d3d12_caps_level
d3d12_caps_level_from_text(const char *text, int *known, int *set)
{
   const char *source;

   *set = text != NULL;
   return d3d12_caps_level_cap(text, 0, 0, &source, known);
}

/* 1006 的 CopyQueueTimestampQueriesSupported 按驱动等级回答：11_0 及以上为真，
 * 核心级与普通级为假。运行时（D3D12Core.dll）的 CreateQueryHeap 在调用驱动之前
 * 核对两条：设备的最高功能等级是 1_0_CORE 或 1_0_GENERIC 时只收 TIMESTAMP 与
 * VIDEO_DECODE_STATISTICS 两类堆，其余类型返回 E_INVALIDARG（调试层消息
 * COMPUTE_ONLY_DEVICE_OPERATION_UNSUPPORTED）；类型是 COPY_QUEUE_TIMESTAMP 时
 * 本字段须为真。前一条驱动无法改变，这两个等级上报真只会让应用去建一个必定
 * 无法创建的堆（开发板实测：核心级设备上报真，建 COPY_QUEUE_TIMESTAMP 堆回
 * 0x80070057，驱动的建堆入口没有被调用）。 */
static inline int
d3d12_caps_copy_queue_timestamp_for_level(enum d3d12_caps_level level)
{
   return level >= D3D12_CAPS_LEVEL_11_0;
}

/* 运行时对 1082 回答的判定（D3D12Core.dll 10.0.26100.9549，收下回答之后立即
 * 核对；任一条不满足时建设备返回 DXGI_ERROR_DRIVER_INTERNAL_ERROR，即
 * 0x887A0020）。level 是驱动在 1074 报的等级，四个值按
 * D3D12DDI_OPTIONS_DATA_0102 的字段次序给。满足时返回
 * NULL，否则返回第一条不满足的判定（运行时自带的校验串）。
 * - 各等级：MaxViewDescriptorHeapSize 不小于 1000000。
 * - 11_0 及以上：MaxSamplerDescriptorHeapSize 不小于 4000；
 *   MaxSamplerDescriptorHeapSizeWithStaticSamplers 不小于 2048 且不大于
 *   MaxSamplerDescriptorHeapSize。
 * - 11_1 及以上：SupportedSampleCountsWithNoOutputs 含 1、4、8、16 四个采样数
 *   （位 0、2、3、4，掩码 0x1d）。
 * 核心级与普通级只核第一条（开发板实测：核心级设备回答采样器 2048 时建出
 * 设备，11_0 回答同一组值时在 1082 之后被销毁）。 */
#define D3D12_CAPS_RUNTIME_MIN_VIEW_HEAP 1000000u
#define D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP 4000u
#define D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP_WITH_STATIC 2048u
#define D3D12_CAPS_RUNTIME_NO_OUTPUT_SAMPLE_COUNTS 0x1du

static inline const char *
d3d12_caps_options_0102_runtime_reject(unsigned level,
                                       unsigned sample_counts_no_outputs,
                                       unsigned max_samplers,
                                       unsigned max_samplers_with_static,
                                       unsigned max_views)
{
   if (max_views < D3D12_CAPS_RUNTIME_MIN_VIEW_HEAP)
      return "Driver's MaxViewDescriptorHeapSize is too small";
   if (level < (unsigned)D3D12_CAPS_LEVEL_11_0) /* 1_0_GENERIC 与 1_0_CORE */
      return NULL;
   if (max_samplers < D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP)
      return "Driver's MaxSamplerDescriptorHeapSize is too small";
   if (max_samplers_with_static <
          D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP_WITH_STATIC ||
       max_samplers_with_static > max_samplers)
      return "Driver's MaxSamplerDescriptorHeapSizeWithStaticSamplers is too "
             "small or larger than MaxSamplerDescriptorHeapSize";
   if (level < 11) /* 低于 11_1（D3D12DDI_3DPIPELINELEVEL_11_1 是 11） */
      return NULL;
   if ((sample_counts_no_outputs &
        D3D12_CAPS_RUNTIME_NO_OUTPUT_SAMPLE_COUNTS) !=
       D3D12_CAPS_RUNTIME_NO_OUTPUT_SAMPLE_COUNTS)
      return "Driver reported insufficient sample counts for no-output "
             "rendering";
   return NULL;
}

/* 1082 的回答不通过时，第一个不满足的项落在哪个字段：原因行与逐项判定的
 * field= 项用同一份结论，判定次序与 d3d12_caps_options_0102_runtime_reject 相同。
 * 四个实参与那一函数相同。返回值是 struct d3d12_fl_inputs 的字段名，调用方只在
 * 那一函数返回非 NULL 时调用。 */
static inline const char *
d3d12_caps_options_0102_reject_field(unsigned level,
                                     unsigned sample_counts_no_outputs,
                                     unsigned max_samplers,
                                     unsigned max_samplers_with_static,
                                     unsigned max_views)
{
   if (max_views < D3D12_CAPS_RUNTIME_MIN_VIEW_HEAP)
      return "max_views";
   if (level < (unsigned)D3D12_CAPS_LEVEL_11_0)
      return "none";
   if (max_samplers < D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP)
      return "max_samplers";
   if (max_samplers_with_static <
          D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP_WITH_STATIC ||
       max_samplers_with_static > max_samplers)
      return "max_samplers_with_static";
   if (level < (unsigned)D3D12_CAPS_LEVEL_11_1)
      return "none";
   if ((sample_counts_no_outputs &
        D3D12_CAPS_RUNTIME_NO_OUTPUT_SAMPLE_COUNTS) !=
       D3D12_CAPS_RUNTIME_NO_OUTPUT_SAMPLE_COUNTS)
      return "no_output_samples";
   return "none";
}

/* 实验开关 RK_D3D12_COMPUTE_ONLY 的判定：未设与 "0" 为假，"1" 为真，其它取值
 * 为假并把 known 置 0（reference.md"开关"表）。 */
static inline int
d3d12_caps_compute_only_from_text(const char *text, int *known)
{
   if (text == NULL || strcmp(text, "0") == 0) {
      *known = 1;
      return 0;
   }
   if (strcmp(text, "1") == 0) {
      *known = 1;
      return 1;
   }
   *known = 0;
   return 0;
}

/* 标记开关 RK_D3D12_MARKERS 的判定：未设与 "1" 为开，"0" 为关，其它取值为开并
 * 把 known 置 0（读开关的一侧写一行原因）。缺省打开：标记是驱动应有的标准能力，
 * 开销只在有 ETW 会话打开 DxgKrnl 的 0x4000 关键字时产生；关闭开关供回退。
 * reference.md"开关"表。 */
static inline int
d3d12_caps_markers_from_text(const char *text, int *known)
{
   if (text != NULL && strcmp(text, "0") == 0) {
      *known = 1;
      return 0;
   }
   if (text == NULL || strcmp(text, "1") == 0) {
      *known = 1;
      return 1;
   }
   *known = 0;
   return 1;
}

/* 光线追踪层级的四个取值：与 D3D12DDI_RAYTRACING_TIER 的取值同数（0 NOT_SUPPORTED、
 * 10 1_0、11 1_1、12 1_2）。本头不引 WDK 头，d3d12_caps.c 用编译期断言核对四者相同。
 * 1006 的 RaytracingTier 只回答 0 与 12 两种：后端报告光追管线时层级 1.2 的内容
 * （1.1 的光追管线、状态对象、着色器表、DispatchRays、AddToStateObject、间接的
 * DispatchRays、GeometryIndex、跳过图元的两个光线标志、管线配置 1，加 1.2 的不透明度
 * 微图与着色器执行重排）全部实现，因此答 1.2；后端不报告时答 0。1.0 与 1.1 不再作为
 * 回答出现，1.0 只作两项设备级查询的判据阈值（d3d12_query_area.c：加速结构的预建信息
 * 与驱动匹配标识属层级 1.0 的内容，判据是层级不低于 1.0）。 */
enum d3d12_caps_rt_tier {
   D3D12_CAPS_RT_TIER_NOT_SUPPORTED = 0,
   D3D12_CAPS_RT_TIER_1_0 = 10,
   D3D12_CAPS_RT_TIER_1_1 = 11,
   D3D12_CAPS_RT_TIER_1_2 = 12,
};

/* PanVK 的光追开关（RK_VK_RT）原文的判定：只有 "0" 关闭，未设（NULL）与其它取值
 * 都打开。与 panvk_vX_physical_device.c 的 panvk_rt_enabled_init 同一判据（它读的
 * 纯函数 panvk_rt_switch_from_text 只有 "0" 关）。 */
static inline int
d3d12_caps_rt_pipeline_switch_from_text(const char *text)
{
   return text == NULL || strcmp(text, "0") != 0;
}

/* 1002 的 IOCoherent 按本实体编译的 CPU 架构回答。x86 与 amd64 的运行时
 * （D3D12Core.dll 的 x86/amd64 版）收下 1002 之后立即核对这一位：UMA 加
 * IOCoherent=FALSE 判 0x887A0020 并销毁设备，报真才放行（运行时的校验串写明
 * "on an x86 or amd64 system ... UMA systems must set TRUE"）；ARM64 的运行时
 * 没有这条核对（开发板实测：同一个 FALSE 回答，arm64 实体走到 1003，x64 实体
 * 在 1002 之后即被销毁）。硬件本身不 IO 一致（GPU_COHERENCY_PROTOCOL 为 31，
 * NONE），arm64 实体照硬件报假，运行时自己冲缓存。 */
static inline int
d3d12_caps_iocoherent_for_entity_arch(void)
{
#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || \
   defined(__i386__)
   return 1;
#else
   return 0;
#endif
}

/* IOCoherent 在回答摘要里的文本，与上一条同一判定，回答行与单测共用。 */
static inline const char *
d3d12_caps_iocoherent_text(void)
{
   return d3d12_caps_iocoherent_for_entity_arch() ? "TRUE" : "FALSE";
}

/* 内核 VERSION 载荷 struct rkgpu_version 的 caps 里的历史缓冲能力位（契约头
 * rk3588gpu_uapi.h 的 RKGPU_CAP_HISTORY_BUFFER，1ull << 5）。内核置这一位时报告
 * 历史缓冲的三件事都已实做，用户态据此决定建不建带标记的历史缓冲。本头不引契约头
 * （header-only，不依赖 windows.h），d3d12_adapter.c 用编译期断言核对两者相等。 */
#define D3D12_CAPS_KERNEL_CAP_HISTORY_BUFFER (1ull << 5)

/* 开关的原文（调用方已读出）与结果。原文没有时给 NULL；known 为 0 表示取值不被
 * 认出、结果按缺省。末尾各项是着色器模型诊断开关、渲染通道开关、PanVK 的光追开关
 * 与标记开关，只由 d3d12_caps_read_switches 逐项解析，避免只构造前几项的调用方把
 * 未初始化的指针交给本头的旧判定函数（render_pass 与 rt_pipeline 只由 read_switches
 * 读，markers 经 switches_decide 判，其它路径不碰它们）。 */
struct d3d12_caps_switches {
   const char *level;
   const char *compute_only;
   const char *sm_max;
   const char *sm_false;
   const char *sm_true;
   const char *render_pass;
   /* PanVK 的光追开关 RK_VK_RT 的原文：后端报不报光追管线由它决定。 */
   const char *rt_pipeline;
   /* 标记开关 RK_D3D12_MARKERS 的原文：命令列表建不建历史缓冲由它决定。 */
   const char *markers;
};

/* 适配器的硬件事实：OpenAdapter12 从适配器私有信息读出（GPU 内核驱动在
 * VERSION 载荷的 struct rkgpu_adapter_hw 里报，模块文档
 * rk3588gpu-win/docs/kmd/uapi/adapter-private-info/）。valid 为 0 表示没读到：内核或应答是只带
 * 152 字节载荷的旧的一种，或设备尚未启动、内核还没读到硬件；这时另两项为 0。 */
struct d3d12_caps_adapter_hw {
   int valid;
   uint32_t gpu_id;          /* GPU_ID 寄存器原值，架构号在 [31:28] */
   uint64_t shader_present;  /* 着色核掩码 SHADER_PRESENT */
};

/* 适配器对光线追踪层级的回答按哪一种依据得出。 */
enum d3d12_caps_rt_basis {
   /* 后端报告光追管线，层级回答 1.1。 */
   D3D12_CAPS_RT_SUPPORTED = 0,
   /* hw 为空或 hw->valid 为假：适配器私有信息里没有 GPU 号。 */
   D3D12_CAPS_RT_NO_HW,
   /* GPU 号换算出的架构号小于 10，PanVK 不在这个架构上报告光追管线。 */
   D3D12_CAPS_RT_ARCH,
   /* PanVK 的光追开关关闭（RK_VK_RT=0），后端不报告光追管线。 */
   D3D12_CAPS_RT_PIPELINE_SWITCH_OFF,
};

/* 适配器回答的光线追踪层级。arch 在 hw.valid 为真时是 GPU 号换算出的架构号，没有
 * 硬件事实时为 0。 */
struct d3d12_caps_rt_result {
   /* 后端是否报告 VK_KHR_ray_tracing_pipeline。 */
   int panvk_pipeline;
   /* 1006 的 RaytracingTier（0 或 11）。 */
   unsigned tier;
   enum d3d12_caps_rt_basis basis;
   unsigned arch;
};

/* 适配器回答的光线追踪层级：后端报告光追管线时答 1.2，否则答 0。后端是否报告
 * VK_KHR_ray_tracing_pipeline 按 PanVK 的同一判据判：只在架构号不小于 10 且
 * RK_VK_RT 不为 "0" 时启用这个扩展（panvk_vX_physical_device.c 的
 * panvk_rt_enabled_init 与 get_physical_device_extensions）。D3D12 一侧没有单独问
 * 这件事的入口：后端表的光追管线一节要逻辑设备，而能力回答发生在适配器上，那时设备
 * 还没建；内部逻辑设备启用特性表里的 ray_tracing_pipeline 一项
 * （panvk_d3d12_enabled_feature_values）同样在建设备时才有。因此与网格、几何着色器、
 * 视口号输出相同的做法：按 PanVK 判据的两个输入在适配器上判一次，即硬件事实里的
 * 架构号与进程环境变量里的开关。
 * 次序：
 * 1. 没有硬件事实、架构号小于 10、RK_VK_RT 为 "0" 三种情况后端不报告光追管线，
 *    层级为 0，basis 写出是这三条里的哪一条。
 * 2. 后端报告光追管线时层级答 1.2：层级 1.0、1.1 与 1.2 的内容都已实现（不透明度
 *    微图与着色器执行重排都由 PanVK 缺省报出），回答不超过后端的能力，没有别的上限。
 * 本函数不写日志，调用方按 basis 写原因行。out 不得为空。 */
static inline void
d3d12_caps_rt_for_adapter(const struct d3d12_caps_adapter_hw *hw,
                          int pipeline_switch_on,
                          struct d3d12_caps_rt_result *out)
{
   memset(out, 0, sizeof(*out));
   if (hw == NULL || !hw->valid) {
      out->basis = D3D12_CAPS_RT_NO_HW;
      return;
   }
   out->arch = d3d12_arch_from_gpu_id(hw->gpu_id);
   if (out->arch < D3D12_ARCH_V10) {
      out->basis = D3D12_CAPS_RT_ARCH;
      return;
   }
   if (!pipeline_switch_on) {
      out->basis = D3D12_CAPS_RT_PIPELINE_SWITCH_OFF;
      return;
   }
   out->panvk_pipeline = 1;
   out->tier = D3D12_CAPS_RT_TIER_1_2;
   out->basis = D3D12_CAPS_RT_SUPPORTED;
}

/* 打开适配器时读下的快照：实验开关的判定，与适配器的硬件事实（hw，由
 * OpenAdapter12 在读开关之后填；d3d12_caps_switches_decide 不动它）。level 先存
 * 等级上限（缺省 11_0，RK_D3D12_LEVEL 与两处 fl11_off 文件只向下压），硬件事实
 * 填好之后由 d3d12_caps_level_decide 换成最终等级（逐项判定的最高档、这个上限与
 * 只计算开关的上限三者取最小）；level_set 为 0 表示环境变量与两处关闭文件都没
 * 设，level_text 存环境变量原文供最终等级那一行写，level_source 是 key 行与
 * 日志用的来源串（"default"、环境变量原文或文件的固定写法）。末尾六项是着色器模型诊断
 * 开关；全 0 即缺省，不截断最高档、不强制 1004 的两项，手工构造的状态清零后也就是
 * 缺省。render_pass_off 为 1 表示 RK_D3D12_RPASS 为 "0"（不报渲染通道），0 表示
 * 支持；按"关闭"取反存放，清零的状态也就是缺省的支持。rt_pipeline_off 为 1 表示
 * PanVK 的光追开关 RK_VK_RT 为 "0"（后端不报光追管线），0 表示打开；同样按"关闭"
 * 取反存放。两项只在 d3d12_caps_read_switches 里判定，其它路径不碰。最终回答还要看
 * 硬件事实，由 d3d12_caps_rt_for_adapter 合成；光线追踪层级没有开关，回答只有 1.2
 * 与 0 两种（d3d12_caps_rt_tier）。markers 与 markers_known 由
 * d3d12_caps_switches_decide 判定，按"打开"存放（开关原文为 NULL 时是缺省的打开）；
 * 是否真打开还要看 kernel_caps 里的历史缓冲能力位，两者一起交给
 * d3d12_caps_batched_markers。 */
struct d3d12_caps_switch_state {
   enum d3d12_caps_level level;
   /* 环境变量的取值是否被认出；未设也算 1。取值不被认出时忽略它，上限按缺省
    * 与两处关闭文件算。 */
   int level_known;
   /* 环境变量或两处关闭文件是否有一处在场（都不在场时不设上限，只有缺省
    * 11_0）。 */
   int level_set;
   /* 环境变量原文（最多 31 个字符），未设时为空串。 */
   char level_text[32];
   /* 生效上限的来源串（最多 63 个字符），如 "default"、
    * "env RK_D3D12_LEVEL=core"、"file C:\rock5t\rk_d3d12_fl11_off.txt"。 */
   char level_source[64];
   int compute_only;
   int compute_only_known;
   struct d3d12_caps_adapter_hw hw;
   unsigned sm_max;
   int sm_max_known;
   unsigned sm_false;
   int sm_false_known;
   unsigned sm_true;
   int sm_true_known;
   int render_pass_off;
   /* PanVK 的光追开关 RK_VK_RT 为 "0" 时为 1。 */
   int rt_pipeline_off;
   /* 标记开关 RK_D3D12_MARKERS：1 为开（缺省），0 为关（开关为 "0"）。 */
   int markers;
   int markers_known;
   /* 内核 VERSION 载荷的 struct rkgpu_version.caps：打开适配器时从私有信息读出，
    * VERSION 查询失败（回调失败或魔数不对）时为 0。历史缓冲的能力位是
    * D3D12_CAPS_KERNEL_CAP_HISTORY_BUFFER。 */
   uint64_t kernel_caps;
};

/* 本适配器是否打开标记：标记开关为开，且内核 VERSION 载荷的 caps 置历史缓冲
 * 能力位。kernel_caps 是 struct rkgpu_version 的 caps（VERSION 查询失败时为 0）。
 * 能力 1071 的回答与命令列表建不建历史缓冲都按这一结论，两处不会得出不同的答案。
 * state 不得为空。 */
static inline int
d3d12_caps_batched_markers(const struct d3d12_caps_switch_state *state,
                           uint64_t kernel_caps)
{
   return state->markers != 0 &&
          (kernel_caps & D3D12_CAPS_KERNEL_CAP_HISTORY_BUFFER) != 0;
}

/* 着色核个数：核掩码里为 1 的位数。 */
static inline unsigned
d3d12_caps_core_count(uint64_t shader_present)
{
   unsigned n = 0;

   while (shader_present != 0) {
      shader_present &= shader_present - 1;
      n++;
   }
   return n;
}

/* 1004 的 TotalLaneCount：核数乘波宽。没有硬件事实（或核掩码为 0）时只能确定
 * 至少有一个核，回答一个波宽；0 是不合法的回答（模块文档 caps/design.md 的
 * 1004 逐字段表）。 */
static inline unsigned
d3d12_caps_total_lanes(const struct d3d12_caps_adapter_hw *hw, unsigned wave_lanes)
{
   const unsigned cores =
      (hw != NULL && hw->valid) ? d3d12_caps_core_count(hw->shader_present) : 0;

   return cores != 0 ? cores * wave_lanes : wave_lanes;
}

/* 前两个开关与标记开关一起判定，结果写进 out。不做系统调用、不读模块状态。三个
 * 着色器模型诊断开关由 d3d12_sm_switches_decide 另行判定，本函数保持只读 level、
 * compute_only 与 markers。 */
static inline void
d3d12_caps_switches_decide(const struct d3d12_caps_switches *in,
                           struct d3d12_caps_switch_state *out)
{
   const char *source;

   /* 只有环境变量时判一次（不含两处关闭文件）；读开关的一侧随后带上文件再
    * 判一次（d3d12_caps_read_switches）。 */
   out->level = d3d12_caps_level_cap(in->level, 0, 0, &source,
                                     &out->level_known);
   out->level_set = in->level != NULL;
   /* 原文另存一份：读开关的缓冲在调用方栈上，开关状态随适配器活得更久，最终
    * 等级那一行要写出原文或 unset。 */
   snprintf(out->level_text, sizeof(out->level_text), "%s",
            in->level != NULL ? in->level : "");
   snprintf(out->level_source, sizeof(out->level_source), "%s", source);
   out->compute_only =
      d3d12_caps_compute_only_from_text(in->compute_only,
                                        &out->compute_only_known);
   /* 标记开关按"开"存放：只有 "0" 关，未设与其它取值都开。 */
   out->markers = d3d12_caps_markers_from_text(in->markers,
                                               &out->markers_known);
}

/* PanVK 的几何着色器开关（RK_VK_GS）原文的判定：只有 "0" 关闭，未设（NULL）与
 * 其它取值都打开。与 panvk_gs_enabled_init 同一判据（PanVK 一侧只有 "0" 关，
 * panvk_sample_locations.c 另读一次同一开关）。 */
static inline int
d3d12_caps_gs_switch_from_text(const char *text)
{
   return text == NULL || strcmp(text, "0") != 0;
}

/* PanVK 的网格开关（RK_VK_MESH）原文的判定：只有 "0" 关闭，未设（NULL）与其它取值
 * 都打开。与 panvk_mesh_caps.h 的 panvk_mesh_shader_enabled 同一判据。 */
static inline int
d3d12_caps_mesh_switch_from_text(const char *text)
{
   return text == NULL || strcmp(text, "0") != 0;
}

/* 渲染通道开关（RK_D3D12_RPASS）原文的判定：只有 "0" 关闭，未设（NULL）与其它
 * 取值都支持。关闭时驱动不报扩展特性 10、1006 的 RenderPassTier 报 0，渲染通道
 * 由运行时转换成 OMSetRenderTargets 与普通清除。与几何着色器开关同一写法：拼错
 * 的取值也按支持处理。1006 与扩展特性 10 都经 d3d12_caps_render_pass_supported
 * 调本判定，两处不会得出不同的结论。 */
static inline int
d3d12_caps_render_pass_from_text(const char *text)
{
   return text == NULL || strcmp(text, "0") != 0;
}

/* 适配器对 1006 的
 * VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation 按
 * 哪一种依据得出。 */
enum d3d12_caps_vp_rt_basis {
   /* 架构号 10 且几何着色器开关打开。 */
   D3D12_CAPS_VP_RT_SUPPORTED = 0,
   /* hw 为空或 hw->valid 为假：适配器私有信息里没有 GPU 号。 */
   D3D12_CAPS_VP_RT_NO_HW,
   /* GPU 号换算出的架构号不是 10。 */
   D3D12_CAPS_VP_RT_ARCH,
   /* 几何着色器开关关闭（RK_VK_GS=0）。 */
   D3D12_CAPS_VP_RT_GS_OFF,
};

/* 适配器回答的结果。arch 在 hw.valid 为真时是 GPU 号换算出的架构号（架构号不是
 * 10 时也写出，便于原因行），没有硬件事实时为 0。 */
struct d3d12_caps_vp_rt_result {
   int supported;
   enum d3d12_caps_vp_rt_basis basis;
   unsigned arch;
};

/* 适配器回答的
 * VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation。
 * 判定次序照 d3d12_sm_rules_for_adapter：没有硬件事实先回假，再按 GPU 号换算
 * 架构号（不是 10 回假），最后看几何着色器开关（关闭回假）。判据与 PanVK 报告
 * shaderOutputViewportIndex 与 shaderOutputLayer 相同（panvk_lvout_caps 在
 * PAN_ARCH 10 且 gs_enabled 时置真）。本函数不写日志，两处调用方按各自的场合
 * 按 basis 写原因行。out 不得为空。 */
static inline void
d3d12_caps_vp_rt_index_for_adapter(const struct d3d12_caps_adapter_hw *hw,
                                   int gs_switch_on,
                                   struct d3d12_caps_vp_rt_result *out)
{
   memset(out, 0, sizeof(*out));
   if (hw == NULL || !hw->valid) {
      out->basis = D3D12_CAPS_VP_RT_NO_HW;
      return;
   }
   out->arch = d3d12_arch_from_gpu_id(hw->gpu_id);
   if (out->arch != D3D12_ARCH_V10) {
      out->basis = D3D12_CAPS_VP_RT_ARCH;
      return;
   }
   if (!gs_switch_on) {
      out->basis = D3D12_CAPS_VP_RT_GS_OFF;
      return;
   }
   out->supported = 1;
   out->basis = D3D12_CAPS_VP_RT_SUPPORTED;
}

/* 适配器对 1006 的 OutputMergerLogicOp 按哪一种依据得出。 */
enum d3d12_caps_logic_op_basis {
   /* 架构号 10。 */
   D3D12_CAPS_LOGIC_OP_SUPPORTED = 0,
   /* hw 为空或 hw->valid 为假：适配器私有信息里没有 GPU 号。 */
   D3D12_CAPS_LOGIC_OP_NO_HW,
   /* GPU 号换算出的架构号不是 10。 */
   D3D12_CAPS_LOGIC_OP_ARCH,
};

/* 适配器回答的结果。arch 在 hw.valid 为真时是 GPU 号换算出的架构号（不是 10 时
 * 也写出，便于原因行），没有硬件事实时为 0。 */
struct d3d12_caps_logic_op_result {
   int supported;
   enum d3d12_caps_logic_op_basis basis;
   unsigned arch;
};

/* 适配器回答的 OutputMergerLogicOp。架构号 10 报真：PanVK 的 v10 物理设备报
 * logicOp（panvk_physical_device.c 的特性表），内部逻辑设备按它启用同名特性，
 * 混合状态的翻译已映射全部 16 种逻辑运算（d3d12_blend_vk.h）。更早与更晚的架构
 * 没有这一项的判据，报假。本函数不写日志，调用方按 basis 写原因行。out 不得
 * 为空。 */
static inline void
d3d12_caps_logic_op_for_adapter(const struct d3d12_caps_adapter_hw *hw,
                                struct d3d12_caps_logic_op_result *out)
{
   memset(out, 0, sizeof(*out));
   if (hw == NULL || !hw->valid) {
      out->basis = D3D12_CAPS_LOGIC_OP_NO_HW;
      return;
   }
   out->arch = d3d12_arch_from_gpu_id(hw->gpu_id);
   if (out->arch != D3D12_ARCH_V10) {
      out->basis = D3D12_CAPS_LOGIC_OP_ARCH;
      return;
   }
   out->supported = 1;
   out->basis = D3D12_CAPS_LOGIC_OP_SUPPORTED;
}

/* 6.1 一档的数值：D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033 是 0x00060015。本头
 * 不引 DDI 头（等级枚举同一做法），d3d12_caps.c 有编译期断言核对；各档的
 * *_RELEASE_* 取值按模型版本升序，直按数值比较即可。 */
#define D3D12_CAPS_SHADER_MODEL_6_1 0x00060015u

/* 适配器对 1006 的 ViewInstancingTier 按哪一种依据得出。 */
enum d3d12_caps_vi_basis {
   /* 架构号 10、几何着色器开关打开且着色器模型不低于 6.1。 */
   D3D12_CAPS_VI_SUPPORTED = 0,
   /* hw 为空或 hw->valid 为假：适配器私有信息里没有 GPU 号。 */
   D3D12_CAPS_VI_NO_HW,
   /* GPU 号换算出的架构号不是 10。 */
   D3D12_CAPS_VI_ARCH,
   /* 几何着色器开关关闭（RK_VK_GS=0）。 */
   D3D12_CAPS_VI_GS_OFF,
   /* 报出的最高着色器模型低于 6.1。 */
   D3D12_CAPS_VI_SM_LOW,
};

/* 适配器回答的结果。arch 在 hw.valid 为真时是 GPU 号换算出的架构号（不是 10 时
 * 也写出，便于原因行），没有硬件事实时为 0。 */
struct d3d12_caps_vi_result {
   int tier;
   enum d3d12_caps_vi_basis basis;
   unsigned arch;
};

/* 适配器回答的 ViewInstancingTier。视图实例化的多视图通道要给 PanVK 的
 * shaderOutputViewportIndex（视口表）与视图号编译，视口号输出又要平台支持：
 * 架构号 10 时报 shaderOutputViewportIndex 与 shaderOutputLayer
 * （panvk_lvout_caps），6.1 起 D3D12 才允许着色器输出视口号。三项都成立时为 1；
 * 层级 1 的绘制只按视图循环，不要求着色器写层号。shader_model 是报给运行时的
 * 最高一档（含 RK_D3D12_SM_MAX 的诊断截断）。本函数不写日志，调用方按 basis
 * 写原因行。out 不得为空。 */
static inline void
d3d12_caps_view_instancing_for_adapter(const struct d3d12_caps_adapter_hw *hw,
                                       int gs_switch_on, unsigned shader_model,
                                       struct d3d12_caps_vi_result *out)
{
   memset(out, 0, sizeof(*out));
   if (hw == NULL || !hw->valid) {
      out->basis = D3D12_CAPS_VI_NO_HW;
      return;
   }
   out->arch = d3d12_arch_from_gpu_id(hw->gpu_id);
   if (out->arch != D3D12_ARCH_V10) {
      out->basis = D3D12_CAPS_VI_ARCH;
      return;
   }
   if (!gs_switch_on) {
      out->basis = D3D12_CAPS_VI_GS_OFF;
      return;
   }
   if (shader_model < D3D12_CAPS_SHADER_MODEL_6_1) {
      out->basis = D3D12_CAPS_VI_SM_LOW;
      return;
   }
   out->tier = 1;
   out->basis = D3D12_CAPS_VI_SUPPORTED;
}

/* 只要层级值时的写法。 */
static inline int
d3d12_caps_view_instancing_tier(const struct d3d12_caps_adapter_hw *hw,
                                int gs_switch_on, unsigned shader_model)
{
   struct d3d12_caps_vi_result res;

   d3d12_caps_view_instancing_for_adapter(hw, gs_switch_on, shader_model, &res);
   return res.tier;
}

/* 适配器对 1006 的 BarycentricsSupported 按哪一种依据得出。 */
enum d3d12_caps_barycentrics_basis {
   /* 架构号 10、12、13、几何着色器开关打开且着色器模型不低于 6.1。 */
   D3D12_CAPS_BARYCENTRICS_SUPPORTED = 0,
   /* hw 为空或 hw->valid 为假：适配器私有信息里没有 GPU 号。 */
   D3D12_CAPS_BARYCENTRICS_NO_HW,
   /* GPU 号换算出的架构号不是 10、12、13。 */
   D3D12_CAPS_BARYCENTRICS_ARCH,
   /* 几何着色器开关关闭（RK_VK_GS=0）。 */
   D3D12_CAPS_BARYCENTRICS_GS_OFF,
   /* 报出的最高着色器模型低于 6.1。 */
   D3D12_CAPS_BARYCENTRICS_SM_LOW,
};

/* 适配器回答的结果。arch 在 hw.valid 为真时是 GPU 号换算出的架构号（不在三档里
 * 时也写出，便于原因行），没有硬件事实时为 0。 */
struct d3d12_caps_barycentrics_result {
   int supported;
   enum d3d12_caps_barycentrics_basis basis;
   unsigned arch;
};

/* 适配器回答的 BarycentricsSupported。重心坐标在这块硬件上没有专门的指令，由
 * PanVK 的几何链模拟：rast 段按图元展开、每个角写单位向量，片元段按要求的插值
 * 方式读它（rk3588gpu-win/docs/vulkan/gs-tess-so/）。PanVK 在架构号 10、12、13 且几何着色器
 * 开关（RK_VK_GS）打开时报告 VK_KHR_fragment_shader_barycentric 与
 * fragmentShaderBarycentric（panvk_vX_physical_device.c），内部逻辑设备随它们
 * 启用同名特性。D3D 的 SV_Barycentrics 与 GetAttributeAtVertex 属于着色器模型
 * 6.1，报出的最高模型低于 6.1 时报假：运行时的自检要求 BarycentricsSupported
 * 与 6.1 一致（d3d12_sm_rules.h 的同一条）。能力回答发生在适配器上，回答时不一定
 * 建过设备，取不到设备上的 gfx_caps；建设备之后由 d3d12_device.c 按设备一侧的
 * 这一项核对一次。本函数不写日志，调用方按 basis 写原因行。out 不得为空。 */
static inline void
d3d12_caps_barycentrics_for_adapter(
   const struct d3d12_caps_adapter_hw *hw, int gs_switch_on,
   unsigned shader_model, struct d3d12_caps_barycentrics_result *out)
{
   memset(out, 0, sizeof(*out));
   if (hw == NULL || !hw->valid) {
      out->basis = D3D12_CAPS_BARYCENTRICS_NO_HW;
      return;
   }
   out->arch = d3d12_arch_from_gpu_id(hw->gpu_id);
   if (out->arch != D3D12_ARCH_V10 && out->arch != D3D12_ARCH_V12 &&
       out->arch != D3D12_ARCH_V13) {
      out->basis = D3D12_CAPS_BARYCENTRICS_ARCH;
      return;
   }
   if (!gs_switch_on) {
      out->basis = D3D12_CAPS_BARYCENTRICS_GS_OFF;
      return;
   }
   if (shader_model < D3D12_CAPS_SHADER_MODEL_6_1) {
      out->basis = D3D12_CAPS_BARYCENTRICS_SM_LOW;
      return;
   }
   out->supported = 1;
   out->basis = D3D12_CAPS_BARYCENTRICS_SUPPORTED;
}

/* ---- 网格着色器的能力位 -------------------------------------------------------- */

/* 6.5 与 6.6 两档的数值（D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071、
 * D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082）。本头不引 DDI 头，d3d12_caps.c 有编译期
 * 断言核对。 */
#define D3D12_CAPS_SHADER_MODEL_6_5 0x00060055u
#define D3D12_CAPS_SHADER_MODEL_6_6 0x00060065u

/* D3D12DDI_MESH_SHADER_TIER_1 的数值（d3d12umddi.h 的 D3D12DDI_MESH_SHADER_TIER
 * 只有 0 与 10 两个取值），d3d12_caps.c 有编译期断言核对。 */
#define D3D12_CAPS_MESH_SHADER_TIER_1 10u

/* PanVK 的 maxFramebufferLayers（panvk_vX_physical_device.c 的属性表）。PanVK 的
 * maxMeshOutputLayers 取同一个值（panvk_mesh_caps.h 的
 * panvk_mesh_fill_properties：每图元的层号由光栅段写成 varying，能画到的层数与
 * 普通绘制相同）。能力回答在适配器上，取不到物理设备的属性表，按这两个表值判。 */
#define D3D12_CAPS_PANVK_MAX_FRAMEBUFFER_LAYERS 256u
#define D3D12_CAPS_PANVK_MAX_MESH_OUTPUT_LAYERS 256u

/* 1006 的 MeshShaderTier：内部设备的 meshShader 与 taskShader 都为真时为
 * TIER_1（10），否则为 0。照 vkd3d-proton 的 d3d12_device_determine_mesh_shader_tier
 * （libs/vkd3d/device.c）：D3D12 的网格层级 1 包含放大着色器，缺任务段就不能报。 */
static inline unsigned
d3d12_caps_mesh_tier(int mesh_shader, int task_shader)
{
   return mesh_shader && task_shader ? D3D12_CAPS_MESH_SHADER_TIER_1 : 0u;
}

/* 1006 的 MeshShaderSupportsFullRangeRenderTargetArrayIndex：层级达到 TIER_1，且
 * 网格段能写出的层号个数不少于帧缓冲的层数时为真。DDI 的层级枚举只有 0 与 10，
 * 1～9 不是层级，按不支持处理。照 vkd3d-proton 的
 * d3d12_device_caps_init_feature_options9（maxMeshOutputLayers 不小于
 * maxFramebufferLayers）。 */
static inline int
d3d12_caps_mesh_full_range_rtai(unsigned tier, uint32_t max_mesh_output_layers,
                                uint32_t max_framebuffer_layers)
{
   return tier >= D3D12_CAPS_MESH_SHADER_TIER_1 &&
          max_mesh_output_layers >= max_framebuffer_layers;
}

/* 1004 的 DerivativesInMeshAndAmplificationShaders：层级达到 TIER_1、报出的最高着色器
 * 模型不低于 6.6，且内部设备报 meshAndTaskShaderDerivatives 时为真。照
 * vkd3d-proton 的同一函数；6.6 一条另是 D3D12 运行时建设备时的核对
 * （d3d12_sm_rules.h 的 d3d12_sm_runtime_reject："... DerivativesInMeshAndAmplification
 * Shaders or WaveMMATier must expose shader model 6.6."）。 */
static inline int
d3d12_caps_mesh_derivatives(unsigned tier, unsigned shader_model,
                            int mesh_and_task_derivatives)
{
   return tier >= D3D12_CAPS_MESH_SHADER_TIER_1 &&
          shader_model >= D3D12_CAPS_SHADER_MODEL_6_6 &&
          mesh_and_task_derivatives;
}

/* 适配器对网格能力按哪一种依据得出。 */
enum d3d12_caps_mesh_basis {
   /* 架构号 10、几何着色器与网格两个开关打开，且着色器模型不低于 6.5。 */
   D3D12_CAPS_MESH_SUPPORTED = 0,
   /* hw 为空或 hw->valid 为假：适配器私有信息里没有 GPU 号。 */
   D3D12_CAPS_MESH_NO_HW,
   /* GPU 号换算出的架构号不是 10。 */
   D3D12_CAPS_MESH_ARCH,
   /* 几何着色器开关关闭（RK_VK_GS=0）。 */
   D3D12_CAPS_MESH_GS_OFF,
   /* 网格开关关闭（RK_VK_MESH=0）。 */
   D3D12_CAPS_MESH_SWITCH_OFF,
   /* 报出的最高着色器模型低于 6.5。 */
   D3D12_CAPS_MESH_SM_LOW,
};

/* 适配器回答的网格能力。arch 在 hw.valid 为真时是 GPU 号换算出的架构号，没有
 * 硬件事实时为 0。 */
struct d3d12_caps_mesh_result {
   /* PanVK 在这一状态下是否报 meshShader、taskShader 与
    * meshAndTaskShaderDerivatives（三项同一个开关）。 */
   int panvk_mesh;
   /* 1006 的 MeshShaderTier（0 或 10）。 */
   unsigned tier;
   /* 1006 的 MeshShaderSupportsFullRangeRenderTargetArrayIndex。 */
   int full_range_rtai;
   /* 1006 的 MSPrimitivesPipelineStatisticIncludesCulledPrimitives。 */
   int culled_primitives;
   /* 1004 的 DerivativesInMeshAndAmplificationShaders。 */
   int derivatives;
   enum d3d12_caps_mesh_basis basis;
   unsigned arch;
};

/* 适配器回答的网格能力。能力回答在适配器上，回答时不一定建过设备，取不到内部
 * 设备的启用特性；按 PanVK 报网格特性的同一判据（panvk_mesh_caps.h 的
 * panvk_mesh_shader_enabled：架构号 10、几何着色器开关打开、RK_VK_MESH 不为 "0"）
 * 得出 meshShader、taskShader 与 meshAndTaskShaderDerivatives，内部设备按交集
 * 启用前两项（panvk_d3d12_internal_enabled_features）。判定次序：
 * 1. 硬件事实、架构、两个开关：任一不满足时 PanVK 不报网格特性，层级为 0。
 * 2. 层级按 d3d12_caps_mesh_tier。
 * 3. 报出的最高着色器模型低于 6.5 时层级为 0：D3D12 运行时建设备时核对
 *    "Drivers that support mesh shader 1.0 must expose shader model 6.5."，
 *    低于 6.5 而报层级 1 会让建设备失败（d3d12_sm_rules.h 的
 *    d3d12_sm_runtime_reject）。
 * 4. 其余三项按层级：全范围层号按 d3d12_caps_mesh_full_range_rtai 与 PanVK 的两个
 *    表值；网格图元统计含被剔除的图元（PanVK 的网格图元生成查询由网格主段把整组
 *    的图元数加到报告，剔除在其后，照 RADV），层级不为 0 时为真；导数按
 *    d3d12_caps_mesh_derivatives。
 * shader_model 是报给运行时的最高一档（含 RK_D3D12_SM_MAX 的诊断截断）。本函数不
 * 写日志，调用方按 basis 写原因行。out 不得为空。 */
static inline void
d3d12_caps_mesh_for_adapter(const struct d3d12_caps_adapter_hw *hw,
                            int gs_switch_on, int mesh_switch_on,
                            unsigned shader_model,
                            struct d3d12_caps_mesh_result *out)
{
   memset(out, 0, sizeof(*out));
   if (hw == NULL || !hw->valid) {
      out->basis = D3D12_CAPS_MESH_NO_HW;
      return;
   }
   out->arch = d3d12_arch_from_gpu_id(hw->gpu_id);
   if (out->arch != D3D12_ARCH_V10) {
      out->basis = D3D12_CAPS_MESH_ARCH;
      return;
   }
   if (!gs_switch_on) {
      out->basis = D3D12_CAPS_MESH_GS_OFF;
      return;
   }
   if (!mesh_switch_on) {
      out->basis = D3D12_CAPS_MESH_SWITCH_OFF;
      return;
   }
   out->panvk_mesh = 1;
   if (shader_model < D3D12_CAPS_SHADER_MODEL_6_5) {
      out->basis = D3D12_CAPS_MESH_SM_LOW;
      return;
   }
   out->tier = d3d12_caps_mesh_tier(out->panvk_mesh, out->panvk_mesh);
   out->full_range_rtai = d3d12_caps_mesh_full_range_rtai(
      out->tier, D3D12_CAPS_PANVK_MAX_MESH_OUTPUT_LAYERS,
      D3D12_CAPS_PANVK_MAX_FRAMEBUFFER_LAYERS);
   out->culled_primitives = out->tier != 0;
   out->derivatives =
      d3d12_caps_mesh_derivatives(out->tier, shader_model, out->panvk_mesh);
   out->basis = D3D12_CAPS_MESH_SUPPORTED;
}

/* ---- 1006 的资源绑定层级 ------------------------------------------------------ */

/* 资源绑定层级 3 的判定输入：内部设备的 nullDescriptor 与描述符索引特性、每阶段
 * UPDATE_AFTER_BIND 的上限，以及驱动等级（D3D12DDI_3DPIPELINELEVEL 的数值）。
 * 能力回答取不到设备对象，适配器按 GPU 架构号填 PanVK 物理设备报告的同一组值
 * （d3d12_caps_bind_tier_inputs_for_arch），驱动等级取开关快照。 */
struct d3d12_caps_bind_tier_inputs {
   int null_descriptor;
   int mutable_descriptor_type;
   int uab_uniform_buffer;
   int uab_storage_buffer;
   int uab_storage_image;
   int uab_storage_texel_buffer;
   int partially_bound;
   unsigned max_uab_uniform_buffers;
   unsigned max_uab_storage_buffers;
   unsigned max_uab_storage_images;
   unsigned level;
};

/* 按设计次序判定资源绑定层级，返回 1、2 或 3。返回 3 时 *first_unmet 为 NULL；
 * 返回 1 时是 nullDescriptor；返回 2 时是层级 3 里第一条不满足的条件名。
 * - 层级 2 需要 nullDescriptor：SRV 与采样器堆里由根签名覆盖的项可以不被填写，
 *   着色器读到这些位置要得 0。
 * - 层级 3 另外需要：功能等级不低于 11_1（规范要求，见模块文档 caps/design.md），
 *   mutableDescriptorType 与四类 UPDATE_AFTER_BIND 让 CBV 与 UAV 的堆项可以留空
 *   且在绑定后改写，descriptorBindingPartiallyBound 让未填写的项可以使用，
 *   三项每阶段上限不小于整个堆（D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS）。
 *   规范把"层级 3 不再要求描述符表覆盖的项全部填写"列在层级 3 的差别上，
 *   vkd3d-proton 在建设备时就要求上面这些特性，因此无条件报 3。 */
static inline unsigned
d3d12_caps_bind_tier(const struct d3d12_caps_bind_tier_inputs *in,
                     const char **first_unmet)
{
   *first_unmet = NULL;
   if (!in->null_descriptor) {
      *first_unmet = "nullDescriptor";
      return 1;
   }
   if (in->level < (unsigned)D3D12_CAPS_LEVEL_11_1) {
      *first_unmet = "featureLevel 11_1";
      return 2;
   }
   if (!in->mutable_descriptor_type) {
      *first_unmet = "mutableDescriptorType";
      return 2;
   }
   if (!in->uab_uniform_buffer) {
      *first_unmet = "descriptorBindingUniformBufferUpdateAfterBind";
      return 2;
   }
   if (!in->uab_storage_buffer) {
      *first_unmet = "descriptorBindingStorageBufferUpdateAfterBind";
      return 2;
   }
   if (!in->uab_storage_image) {
      *first_unmet = "descriptorBindingStorageImageUpdateAfterBind";
      return 2;
   }
   if (!in->uab_storage_texel_buffer) {
      *first_unmet = "descriptorBindingStorageTexelBufferUpdateAfterBind";
      return 2;
   }
   if (!in->partially_bound) {
      *first_unmet = "descriptorBindingPartiallyBound";
      return 2;
   }
   if (in->max_uab_uniform_buffers < D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS) {
      *first_unmet = "maxPerStageDescriptorUpdateAfterBindUniformBuffers";
      return 2;
   }
   if (in->max_uab_storage_buffers < D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS) {
      *first_unmet = "maxPerStageDescriptorUpdateAfterBindStorageBuffers";
      return 2;
   }
   if (in->max_uab_storage_images < D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS) {
      *first_unmet = "maxPerStageDescriptorUpdateAfterBindStorageImages";
      return 2;
   }
   return 3;
}

/* 按 GPU 架构号填一份表值：架构 10、12、13 各是 PanVK 物理设备的报告，只取资源
 * 绑定层级判定要用的特性与三项每阶段上限。特性在 PAN_ARCH 9 及以上都是真
 * （nullDescriptor 自 10 起，其余自 9 起，panvk_vX_physical_device.c），三项上限
 * 每阶段取 MAX_PER_SET 的同名值，在 PAN_ARCH 9 及以上是 MAX_DESCRIPTORS（1 << 20，
 * panvk_descriptor_set_layout.h），因此三个架构共用一份表；将来某一代分叉时按
 * 架构拆开。level 是调用方读到的驱动等级。其它架构号没有表值，返回假，由调用方
 * 写原因。 */
static inline bool
d3d12_caps_bind_tier_inputs_for_arch(unsigned arch, unsigned level,
                                     struct d3d12_caps_bind_tier_inputs *out)
{
   switch (arch) {
   case D3D12_ARCH_V10:
   case D3D12_ARCH_V12:
   case D3D12_ARCH_V13:
      break;
   default:
      return false;
   }

   *out = (struct d3d12_caps_bind_tier_inputs){
      .null_descriptor = 1,
      .mutable_descriptor_type = 1,
      .uab_uniform_buffer = 1,
      .uab_storage_buffer = 1,
      .uab_storage_image = 1,
      .uab_storage_texel_buffer = 1,
      .partially_bound = 1,
      .max_uab_uniform_buffers = 1u << 20,
      .max_uab_storage_buffers = 1u << 20,
      .max_uab_storage_images = 1u << 20,
      .level = level,
   };
   return true;
}

#endif /* D3D12_CAPS_RULES_H */
