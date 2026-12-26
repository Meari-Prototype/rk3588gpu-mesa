/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 能力回答（模块文档 rk3588gpu-win/docs/d3d12/loading/caps/）：分派、回答表与
 * 两个实验开关的读取。
 *
 * D3D12 运行时经 pfnGetCaps 查询适配器能力，入参是 D3D12DDIARG_GETCAPS（类型、
 * DataSize、pData、pInfo）。本模块的做法（design.md）：
 * - 按类型查回答表；表外类型返回 E_NOTIMPL，以类型号为原因键只写一次。
 * - 只收回答表里列出的结构大小；同一类型在头文件里有几版结构就收几个大小，按
 *   大小认版本。pData 为空或大小不符返回 E_INVALIDARG，行内写出类型、实际大小与
 *   可收的大小。
 * - 每类的回答函数先把 pData 按 DataSize 清零（带输入的结构先取出输入），再写
 *   回答里非零的字段。等级不要求、所属模块尚未实现的项报不支持，不写"临时值"。
 * - 带节点号的类型（头文件的 *pInfo = NodeIndex）先核对节点号：本驱动只有一个
 *   节点，0 以外的取值返回 E_INVALIDARG 并写原因。
 * - 每类第一次回答写一行关键行（类型、大小、回答摘要），详细开关打开时每次写
 *   一行详细行。行文以 DDI 名 pfnGetCaps 开头，便于与运行时的调用对上。回答摘要
 *   写进 512 字节的缓冲（D3D12_CAPS_SUMMARY_MAX），写满时另写一行截断原因。
 * - 适配器能力的 45 类分为核心 37 类（本文件）与选项段 8 类（d3d12_caps_options.c）；头文件注明已移到视频能力的 1058、1063～1065
 *   这 4 类不回答，在分派处返回 E_NOTIMPL 并写一行原因。
 * - 最终等级在打开适配器、硬件事实填好之后算一次：把各能力回答的同一份值交给
 *   d3d12_fl_rules.h 逐项判定 11_0、11_1、12_0 三档，再用缺省 11_0 / 开关
 *   RK_D3D12_LEVEL / 两处 rk_d3d12_fl11_off.txt 给出的上限与只计算开关的上限
 *   1_0_CORE 取最小，写回开关快照。1007 报它，1074 取它与运行时输入中较低者，
 *   1006 的复制队列时间戳与 1082 的自检也按它回答。
 * - 着色器模型的最高一档由 d3d12_sm_rules.h 的逐级判定算出，输入取按 GPU 架构号
 *   的表值（PanVK 物理设备的报告）。1012 的列表、1004 的原生 16 位与三项 64 位
 *   原子、1079 与 1091 的各项都取这一份结果；判定停在某一档时写一行原因。最高一档
 *   为 6.9 时，适配器再按本驱动报告的 DDI 构建号截断（不到 0118 截到 6.8 并写一行
 *   原因），1004 的自检另核 6.9 的必需能力。
 * - 1006 的资源绑定层级由 d3d12_caps_rules.h 的纯函数判定，输入取按 GPU 架构号的
 *   表值（PanVK 物理设备的报告）与驱动等级；停在层级 3 的某一条件时写一行原因。
 * - 1077 的可转换格式按格式表的核对与建图像参数的格式列表回答真；1079 的高级
 *   纹理操作以它为一条前提，另要最高档不低于 6.7 与 maintenance8，满足时回答真。
 *   1079 的可写多重采样纹理按表值里的多重采样存储图像与两个采样数掩码回答，并以
 *   高级纹理操作为前提（写多重采样纹理的着色器同时要求这两位）；1091 的两项只在
 *   最高档为 6.8 时由运行时查询，回答仍按规则填。
 * 两个实验开关在 OpenAdapter12 放行之后读一次，判定是不含系统调用的纯函数
 * （d3d12_caps_rules.h），取值写进适配器打开的关键行。
 *
 * 文档：D12-LOAD-CAPS
 */

#include "d3d12_caps.h"
#include "d3d12_caps_priv.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"
#include "d3d12_ddi_version.h"
#include "d3d12_fsc_rules.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_sm_rules.h"

/* pfnGetCaps 回答摘要的缓冲长度。最长的是 1006 的 0089 版：11_0 级约 414
 * 字节（" RaytracingTier=0 (NOT_SUPPORTED)" 一项占 35 字节，其余各项与末尾的
 * RenderPassTier、ViewInstancingTier、BackgroundProcessingSupported、
 * OutputMergerLogicOp、BarycentricsSupported 见回答函数）；其次是 1004 的 0084
 * 版 204 字节。512 字节加上
 * "pfnGetCaps: Type=<n> DataSize=<n> answer=" 后仍在日志正文上限
 * D3D12_LOG_BODY_MAX（992）之内。回答函数把缓冲写满时，分派处另写一行截断原因
 * （d3d12_caps_get）。 */
#define D3D12_CAPS_SUMMARY_MAX 512

/* 本文件报告的等级数值与 D3D12DDI_3DPIPELINELEVEL 相同（d3d12_caps_rules.h 不引
 * WDK 头，单独编译），不一致时编译失败。 */
_Static_assert((int)D3D12_CAPS_LEVEL_1_0_GENERIC ==
                  (int)D3D12DDI_3DPIPELINELEVEL_1_0_GENERIC,
               "D3D12_CAPS_LEVEL_1_0_GENERIC must match D3D12DDI_3DPIPELINELEVEL");
_Static_assert((int)D3D12_CAPS_LEVEL_1_0_CORE ==
                  (int)D3D12DDI_3DPIPELINELEVEL_1_0_CORE,
               "D3D12_CAPS_LEVEL_1_0_CORE must match D3D12DDI_3DPIPELINELEVEL");
_Static_assert((int)D3D12_CAPS_LEVEL_11_0 ==
                  (int)D3D12DDI_3DPIPELINELEVEL_11_0,
               "D3D12_CAPS_LEVEL_11_0 must match D3D12DDI_3DPIPELINELEVEL");
_Static_assert((int)D3D12_CAPS_LEVEL_11_1 ==
                  (int)D3D12DDI_3DPIPELINELEVEL_11_1,
               "D3D12_CAPS_LEVEL_11_1 must match D3D12DDI_3DPIPELINELEVEL");
_Static_assert((int)D3D12_CAPS_LEVEL_12_0 ==
                  (int)D3D12DDI_3DPIPELINELEVEL_12_0,
               "D3D12_CAPS_LEVEL_12_0 must match D3D12DDI_3DPIPELINELEVEL");
_Static_assert((int)D3D12_FL_LEVEL_12_0 ==
                  (int)D3D12DDI_3DPIPELINELEVEL_12_0,
               "D3D12_FL_LEVEL_12_0 must match D3D12DDI_3DPIPELINELEVEL");
/* ViewInstancingTier 的着色器模型下限与 DDI 的 6.1 一档相同（同一理由）。 */
_Static_assert(D3D12_CAPS_SHADER_MODEL_6_1 ==
                  (unsigned)D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
               "D3D12_CAPS_SHADER_MODEL_6_1 must match the DDI shader model");
/* 网格能力位的两个着色器模型门槛与层级 1 的数值与 DDI 相同。 */
_Static_assert(D3D12_CAPS_SHADER_MODEL_6_5 ==
                  (unsigned)D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
               "D3D12_CAPS_SHADER_MODEL_6_5 must match the DDI shader model");
_Static_assert(D3D12_CAPS_SHADER_MODEL_6_6 ==
                  (unsigned)D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
               "D3D12_CAPS_SHADER_MODEL_6_6 must match the DDI shader model");
_Static_assert(D3D12_CAPS_MESH_SHADER_TIER_1 ==
                  (unsigned)D3D12DDI_MESH_SHADER_TIER_1,
               "D3D12_CAPS_MESH_SHADER_TIER_1 must match the DDI tier");
/* 1006 的 RaytracingTier 回答值（d3d12_caps_rules.h 的 d3d12_caps_rt_tier）与
 * DDI 枚举同数：两边单独编译，不一致时编译失败。 */
_Static_assert((int)D3D12_CAPS_RT_TIER_NOT_SUPPORTED ==
                  (int)D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED,
               "D3D12_CAPS_RT_TIER_NOT_SUPPORTED must match the DDI tier");
_Static_assert((int)D3D12_CAPS_RT_TIER_1_0 ==
                  (int)D3D12DDI_RAYTRACING_TIER_1_0,
               "D3D12_CAPS_RT_TIER_1_0 must match the DDI tier");
_Static_assert((int)D3D12_CAPS_RT_TIER_1_1 ==
                  (int)D3D12DDI_RAYTRACING_TIER_1_1,
               "D3D12_CAPS_RT_TIER_1_1 must match the DDI tier");
_Static_assert((int)D3D12_CAPS_RT_TIER_1_2 ==
                  (int)D3D12DDI_RAYTRACING_TIER_1_2,
               "D3D12_CAPS_RT_TIER_1_2 must match the DDI tier");

/* 回答表里的结构大小取自头文件的结构，按大小认版本。同一类型的各版结构都以后
 * 一版追加字段的方式扩展，前几版的字段位移不变；下面几组断言核对回答函数写到
 * 的字段在所有版本里都在同一位置，避免头文件改了顺序而我们按旧版结构写入。 */
#define D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(s)                                    \
   _Static_assert(offsetof(s, ResourceBindingTier) ==                          \
                     offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003,                \
                              ResourceBindingTier),                            \
                  #s " ResourceBindingTier offset");                           \
   _Static_assert(offsetof(s, TiledResourcesTier) ==                           \
                     offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003,                \
                              TiledResourcesTier),                             \
                  #s " TiledResourcesTier offset");                            \
   _Static_assert(offsetof(s, ResourceHeapTier) ==                             \
                     offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003,                \
                              ResourceHeapTier),                               \
                  #s " ResourceHeapTier offset")

D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0003);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0025);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0027);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0031);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0032);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0033);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0041);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0052);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0053);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0054);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0062);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0073);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0080);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0081);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0083);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0086);
D3D12_CAPS_ASSERT_OPTIONS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0089);

/* OutputMergerLogicOp 是最小的 0003 版的第 6 个字段（偏移 20），各版都在同一位移
 * （字段只追加不前插）；回答函数在每一版都写它，单测按这一位移核对，这里编译期
 * 核对开发板实测的 28 字节版与 124 字节版。 */
_Static_assert(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003, OutputMergerLogicOp) ==
                  20,
               "OutputMergerLogicOp offset in D3D12_OPTIONS_DATA_0003");
_Static_assert(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089, OutputMergerLogicOp) ==
                  20,
               "OutputMergerLogicOp offset in D3D12_OPTIONS_DATA_0089");

/* CopyQueueTimestampQueriesSupported 由 0031 版引入、各版都在同一位移（字段只
 * 追加不前插）：时间戳查询已实现（commands/timestamp-queries/），回答函数按
 * _0032 写入，含该字段的各版由此核对。 */
#define D3D12_CAPS_ASSERT_CQT_LAYOUT(s)                                        \
   _Static_assert(offsetof(s, CopyQueueTimestampQueriesSupported) ==            \
                     offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032,                 \
                              CopyQueueTimestampQueriesSupported),              \
                  #s " CopyQueueTimestampQueriesSupported offset")

D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0031);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0032);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0033);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0041);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0052);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0053);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0054);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0062);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0073);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0080);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0081);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0083);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0086);
D3D12_CAPS_ASSERT_CQT_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0089);

/* WriteBufferImmediateQueueFlags 由 0032 版引入、各版都在同一位移（字段只追加
 * 不前插）：回答函数按 _0032 写入，含该字段的各版由此核对。 */
#define D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(s)                                  \
   _Static_assert(offsetof(s, WriteBufferImmediateQueueFlags) ==                \
                     offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032,                 \
                              WriteBufferImmediateQueueFlags),                  \
                  #s " WriteBufferImmediateQueueFlags offset")

D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0032);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0033);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0041);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0052);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0053);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0054);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0062);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0073);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0080);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0081);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0083);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0086);
D3D12_CAPS_ASSERT_WBI_FLAGS_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0089);

/* SRVOnlyTiledResourceTier3 由 0052 版引入、各版都在同一位移（字段只追加不前插）：
 * 回答函数按 _0052 写入，含该字段的各版由此核对。 */
#define D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(s)                             \
   _Static_assert(offsetof(s, SRVOnlyTiledResourceTier3) ==                     \
                     offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0052,                  \
                              SRVOnlyTiledResourceTier3),                        \
                  #s " SRVOnlyTiledResourceTier3 offset")

D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0052);
D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0053);
D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0054);
D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0062);
D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0073);
D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0080);
D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0081);
D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0083);
D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0086);
D3D12_CAPS_ASSERT_SRV_ONLY_TIER3_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0089);

/* BackgroundProcessingSupported 由 0062 版引入，到 0089 版共七版都在同一位移。 */
#define D3D12_CAPS_ASSERT_BGP_LAYOUT(s)                                        \
   _Static_assert(                                                             \
      offsetof(s, BackgroundProcessingSupported) ==                            \
         offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0062,                            \
                  BackgroundProcessingSupported),                              \
      #s " BackgroundProcessingSupported offset")

D3D12_CAPS_ASSERT_BGP_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0062);
D3D12_CAPS_ASSERT_BGP_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0073);
D3D12_CAPS_ASSERT_BGP_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0080);
D3D12_CAPS_ASSERT_BGP_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0081);
D3D12_CAPS_ASSERT_BGP_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0083);
D3D12_CAPS_ASSERT_BGP_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0086);
D3D12_CAPS_ASSERT_BGP_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0089);
_Static_assert(                                                                \
   offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0062, BackgroundProcessingSupported) + \
      sizeof(BOOL) <= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0062),                \
   "D3D12DDI_D3D12_OPTIONS_DATA_0062 BackgroundProcessingSupported bounds");

/* RaytracingTier 由 0054 版引入，到 0089 版共八版都在同一位移（字段只追加不前
 * 插）：回答函数按 _0054 写入，含该字段的每一版由此核对。_0054 以这一项结尾，位移
 * 是前面十七个 4 字节字段之和（RenderPassTier 在 64，这一项在 68）；_0054 之后
 * 的版本在这一项之后还有别的字段，只核位移。 */
#define D3D12_CAPS_ASSERT_RT_TIER_LAYOUT(s)                                    \
   _Static_assert(offsetof(s, RaytracingTier) ==                               \
                     offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0054, RaytracingTier),\
                  #s " RaytracingTier offset")

D3D12_CAPS_ASSERT_RT_TIER_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0054);
D3D12_CAPS_ASSERT_RT_TIER_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0062);
D3D12_CAPS_ASSERT_RT_TIER_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0073);
D3D12_CAPS_ASSERT_RT_TIER_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0080);
D3D12_CAPS_ASSERT_RT_TIER_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0081);
D3D12_CAPS_ASSERT_RT_TIER_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0083);
D3D12_CAPS_ASSERT_RT_TIER_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0086);
D3D12_CAPS_ASSERT_RT_TIER_LAYOUT(D3D12DDI_D3D12_OPTIONS_DATA_0089);
_Static_assert(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0054, RaytracingTier) == 68,
               "RaytracingTier offset in D3D12_OPTIONS_DATA_0054");
_Static_assert(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0054) ==
                  offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0054, RaytracingTier) +
                     sizeof(D3D12DDI_RAYTRACING_TIER),
               "D3D12DDI_D3D12_OPTIONS_DATA_0054 size ends at RaytracingTier");

/* _0089 只在 _0086 的末尾追加 EnhancedBarriersSupported 一个 BOOL，回答函数按
 * _0089 写入。位移等于前一版结构的大小，结构也正好长一个 BOOL。 */
_Static_assert(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089,
                        EnhancedBarriersSupported) ==
                  sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086),
               "D3D12DDI_D3D12_OPTIONS_DATA_0089 EnhancedBarriersSupported "
               "offset");
_Static_assert(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089) ==
                  sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086) + sizeof(BOOL),
               "D3D12DDI_D3D12_OPTIONS_DATA_0089 size");

/* 1002 的两版结构只有 UMA 之后的字段不同，UMA 都在开头。 */
_Static_assert(offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041, UMA) ==
                  offsetof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS, UMA),
               "D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 UMA offset");

/* 1000 的两版与 1060 的结构按追加字段的方式扩展：前三个字段同位移，0001 起的
 * 两版另有 SupportsRowMajorTexture。回答函数按 DataSize 认版本，摘要据此写
 * 有没有行主序一项。 */
_Static_assert(offsetof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001,
                        Supports64KStandardSwizzle) ==
                  offsetof(D3D12DDI_TEXTURE_LAYOUT_CAPS,
                           Supports64KStandardSwizzle),
               "D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 Supports64KStandardSwizzle "
               "offset");
_Static_assert(offsetof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0026,
                        SupportsRowMajorTexture) ==
                  offsetof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001,
                           SupportsRowMajorTexture),
               "D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 SupportsRowMajorTexture "
               "offset");
_Static_assert(offsetof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0026,
                        IndexableSwizzlePatterns) ==
                  sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001),
               "D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 IndexableSwizzlePatterns "
               "follows the row-major field");

/* 1004 的六版结构按后一版追加字段的方式扩展，前几版的字段位移不变。共同字段在
 * 六版里同位移，波宽字段在 0012 起的五版里同位移；下面的断言核对回答函数写到
 * 的字段，避免头文件改了顺序而我们按旧版结构写入。 */
#define D3D12_CAPS_ASSERT_SHADER_COMMON(s)                                    \
   _Static_assert(offsetof(s, MinPrecision) ==                                 \
                     offsetof(D3D12DDI_SHADER_CAPS_0003, MinPrecision),        \
                  #s " MinPrecision offset");                                  \
   _Static_assert(offsetof(s, ShaderSpecifiedStencilRef) ==                   \
                     offsetof(D3D12DDI_SHADER_CAPS_0003,                       \
                              ShaderSpecifiedStencilRef),                      \
                  #s " ShaderSpecifiedStencilRef offset");                     \
   _Static_assert(offsetof(s, TypedUAVLoadAdditionalFormats) ==               \
                     offsetof(D3D12DDI_SHADER_CAPS_0003,                       \
                              TypedUAVLoadAdditionalFormats),                  \
                  #s " TypedUAVLoadAdditionalFormats offset")

#define D3D12_CAPS_ASSERT_SHADER_WAVE(s)                                      \
   _Static_assert(offsetof(s, WaveOps) ==                                     \
                     offsetof(D3D12DDI_SHADER_CAPS_0012, WaveOps),             \
                  #s " WaveOps offset");                                       \
   _Static_assert(offsetof(s, WaveLaneCountMin) ==                            \
                     offsetof(D3D12DDI_SHADER_CAPS_0012, WaveLaneCountMin),    \
                  #s " WaveLaneCountMin offset");                              \
   _Static_assert(offsetof(s, WaveLaneCountMax) ==                            \
                     offsetof(D3D12DDI_SHADER_CAPS_0012, WaveLaneCountMax),    \
                  #s " WaveLaneCountMax offset");                              \
   _Static_assert(offsetof(s, TotalLaneCount) ==                               \
                     offsetof(D3D12DDI_SHADER_CAPS_0012, TotalLaneCount),      \
                  #s " TotalLaneCount offset")

/* 64 位整数一项从 0015 版起才有，之后的四版同位移。 */
#define D3D12_CAPS_ASSERT_SHADER_INT64(s)                                      \
   _Static_assert(offsetof(s, Int64Ops) ==                                     \
                     offsetof(D3D12DDI_SHADER_CAPS_0015, Int64Ops),            \
                  #s " Int64Ops offset")

/* 原生 16 位一项从 0042 版起才有，0082 与 0084 两版同位移。 */
#define D3D12_CAPS_ASSERT_SHADER_NATIVE_16BIT(s)                               \
   _Static_assert(offsetof(s, Native16BitOps) ==                               \
                     offsetof(D3D12DDI_SHADER_CAPS_0042, Native16BitOps),      \
                  #s " Native16BitOps offset")

/* 两项 64 位原子、网格与放大着色器的导数、波矩阵乘层级从 0082 版起才有，0084
 * 版追加在它们之后，四个字段同位移。 */
#define D3D12_CAPS_ASSERT_SHADER_0082(s)                                       \
   _Static_assert(offsetof(s, AtomicInt64OnTypedResource) ==                   \
                     offsetof(D3D12DDI_SHADER_CAPS_0082,                       \
                              AtomicInt64OnTypedResource),                     \
                  #s " AtomicInt64OnTypedResource offset");                    \
   _Static_assert(offsetof(s, AtomicInt64OnGroupShared) ==                     \
                     offsetof(D3D12DDI_SHADER_CAPS_0082,                       \
                              AtomicInt64OnGroupShared),                       \
                  #s " AtomicInt64OnGroupShared offset");                      \
   _Static_assert(offsetof(s, DerivativesInMeshAndAmplificationShaders) ==     \
                     offsetof(D3D12DDI_SHADER_CAPS_0082,                       \
                              DerivativesInMeshAndAmplificationShaders),       \
                  #s " DerivativesInMeshAndAmplificationShaders offset");      \
   _Static_assert(offsetof(s, WaveMMATier) ==                                  \
                     offsetof(D3D12DDI_SHADER_CAPS_0082, WaveMMATier),         \
                  #s " WaveMMATier offset")

D3D12_CAPS_ASSERT_SHADER_COMMON(D3D12DDI_SHADER_CAPS_0003);
D3D12_CAPS_ASSERT_SHADER_COMMON(D3D12DDI_SHADER_CAPS_0012);
D3D12_CAPS_ASSERT_SHADER_COMMON(D3D12DDI_SHADER_CAPS_0015);
D3D12_CAPS_ASSERT_SHADER_COMMON(D3D12DDI_SHADER_CAPS_0042);
D3D12_CAPS_ASSERT_SHADER_COMMON(D3D12DDI_SHADER_CAPS_0082);
D3D12_CAPS_ASSERT_SHADER_COMMON(D3D12DDI_SHADER_CAPS_0084);

D3D12_CAPS_ASSERT_SHADER_WAVE(D3D12DDI_SHADER_CAPS_0012);
D3D12_CAPS_ASSERT_SHADER_WAVE(D3D12DDI_SHADER_CAPS_0015);
D3D12_CAPS_ASSERT_SHADER_WAVE(D3D12DDI_SHADER_CAPS_0042);
D3D12_CAPS_ASSERT_SHADER_WAVE(D3D12DDI_SHADER_CAPS_0082);
D3D12_CAPS_ASSERT_SHADER_WAVE(D3D12DDI_SHADER_CAPS_0084);

D3D12_CAPS_ASSERT_SHADER_INT64(D3D12DDI_SHADER_CAPS_0015);
D3D12_CAPS_ASSERT_SHADER_INT64(D3D12DDI_SHADER_CAPS_0042);
D3D12_CAPS_ASSERT_SHADER_INT64(D3D12DDI_SHADER_CAPS_0082);
D3D12_CAPS_ASSERT_SHADER_INT64(D3D12DDI_SHADER_CAPS_0084);

D3D12_CAPS_ASSERT_SHADER_NATIVE_16BIT(D3D12DDI_SHADER_CAPS_0042);
D3D12_CAPS_ASSERT_SHADER_NATIVE_16BIT(D3D12DDI_SHADER_CAPS_0082);
D3D12_CAPS_ASSERT_SHADER_NATIVE_16BIT(D3D12DDI_SHADER_CAPS_0084);

D3D12_CAPS_ASSERT_SHADER_0082(D3D12DDI_SHADER_CAPS_0082);
D3D12_CAPS_ASSERT_SHADER_0082(D3D12DDI_SHADER_CAPS_0084);

/* ---- 各类型的回答 ---------------------------------------------------------- */

/* 带节点号的类型（头文件的 *pInfo = NodeIndex）：pInfo 为空按节点 0，本驱动
 * 只有一个节点，其余节点号返回 E_INVALIDARG。同一类型与节点号只写一次原因。 */
HRESULT
d3d12_caps_check_node(const D3D12DDIARG_GETCAPS *pCaps)
{
   unsigned node = pCaps->pInfo != NULL ? *(const UINT *)pCaps->pInfo : 0;
   char key[D3D12_TYPE_KEY_LEN];

   if (node == 0)
      return S_OK;
   d3d12_type_key_format(key, sizeof(key),
                         (unsigned long)pCaps->Type, ":node");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps: invalid argument: Type=%lu node=%u, this "
                  "adapter has one node (0), return E_INVALIDARG (0x80070057)",
                  (unsigned long)pCaps->Type, node);
   return E_INVALIDARG;
}

/* 1007：只报最高一级，取打开适配器时定下的最终等级（逐项判定的最高档经开关与
 * 只计算开关截断，见 d3d12_caps_level_decide）。 */
static HRESULT
caps_3dpipelinesupport(const struct d3d12_caps_switch_state *sw,
                       const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                       size_t summary_size)
{
   const D3D12DDI_3DPIPELINELEVEL level =
      (D3D12DDI_3DPIPELINELEVEL)sw->level;

   memset(pCaps->pData, 0, pCaps->DataSize);
   *(D3D12DDI_3DPIPELINELEVEL *)pCaps->pData = level;
   snprintf(summary, summary_size, "%s", d3d12_caps_level_name(level));
   return S_OK;
}

/* 1074：输入是运行时的最高等级，输出取它与驱动等级中较低者。输入不是头文件
 * 中的取值时按驱动等级回答，写一行取值（同一原因只写第一次，之后计数）。 */
static HRESULT
caps_3dpipelinesupport1(const struct d3d12_caps_switch_state *sw,
                        const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                        size_t summary_size)
{
   D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 *data =
      (D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 *)pCaps->pData;
   unsigned input = (unsigned)data->HighestRuntimeSupportedFeatureLevel;
   unsigned level;
   int known;

   /* 先取出输入再清零：两个字段在同一个结构里。 */
   level = d3d12_caps_lower_level((unsigned)sw->level, input, &known);
   memset(pCaps->pData, 0, pCaps->DataSize);
   data->MaximumDriverSupportedFeatureLevel = (D3D12DDI_3DPIPELINELEVEL)level;
   if (!known) {
      D3D12_LOG_ONCE("1074 input level",
                     "pfnGetCaps: Type=1074 HighestRuntimeSupportedFeatureLevel="
                     "%u is not a D3D12DDI_3DPIPELINELEVEL value (0, 3 to 9 and "
                     "15 or more are invalid), answer with the driver level %s",
                     input, d3d12_caps_level_name(level));
   }
   snprintf(summary, summary_size, "%s (input %u)",
            d3d12_caps_level_name(level), input);
   return S_OK;
}

/* 1002：本适配器是统一内存（UMA）。IO 一致按本实体编译的 CPU 架构分两支
 * （d3d12_caps_rules.h 的 d3d12_caps_iocoherent_for_entity_arch）：
 * - arm64 实体报假，照硬件：开发板 GPU_COHERENCY_PROTOCOL 为 31（NONE），GPU 页表
 *   遍历不与 CPU 侦听（rk3588gpu-win/docs/external/mali-g610/paging.md 的"缓存一致性"），
 *   ARM64 的运行时收假并自己冲缓存。
 * - x86 与 amd64 实体报真：运行时（D3D12Core.dll 的 x86/amd64 版）收下 1002 后
 *   立即核对这一位，UMA 加 IOCoherent=FALSE 判 0x887A0020 并销毁设备，设备建不
 *   出来（校验串写明 "on an x86 or amd64 system ... UMA systems must set TRUE,
 *   to avoid the runtime flushing the CPU cache manually"，电脑上反汇编；
 *   d3d10warp.dll 的 1002 回答三项全真）。开发板实测：x64 实体答假后 1002 是
 *   最后一个被查的类型，arm64 实体同一个回答走到 1003。
 * 缓存一致为假：内核驱动 GPUMMUCAPS 报 CacheCoherentMemorySupported=0
 * （rk3588gpu-win/docs/kmd/lifecycle/adapter-caps/reference.md）。两个序列化层级为 0（枚举的
 * 最低层级）。头文件里这类有两版结构，0041 版多的两个层级字段清零即为 0。 */
static HRESULT
caps_memory_architecture(const struct d3d12_caps_switch_state *sw,
                         const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                         size_t summary_size)
{
   D3D12DDI_MEMORY_ARCHITECTURE_CAPS *data;
   int iocoherent = d3d12_caps_iocoherent_for_entity_arch();
   HRESULT hr = d3d12_caps_check_node(pCaps);

   (void)sw;
   if (FAILED(hr))
      return hr;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_MEMORY_ARCHITECTURE_CAPS *)pCaps->pData;
   data->UMA = TRUE;
   data->IOCoherent = iocoherent ? TRUE : FALSE;
   if (iocoherent) {
      /* 与硬件相悖的回答按"拒绝要写原因"的口径写一行：对象（类型与字段）、
       * 取值、原因与硬件实测，同一实体只写第一次。 */
      D3D12_LOG_ONCE("1002 iocoherent",
                     "pfnGetCaps: Type=1002 IOCoherent=TRUE on the x86/amd64 "
                     "entity: the D3D12 runtime (x86/amd64 build) fails "
                     "D3D12CreateDevice with 0x887A0020 when UMA is TRUE and "
                     "IOCoherent is FALSE (it requires UMA systems to set "
                     "TRUE and does not flush CPU caches itself), answered "
                     "TRUE despite the hardware being not IO-coherent "
                     "(GPU_COHERENCY_PROTOCOL=31 NONE); the arm64 entity "
                     "answers FALSE and the runtime flushes caches there");
   }
   snprintf(summary, summary_size,
            "UMA=TRUE IOCoherent=%s CacheCoherent=FALSE tiers=0",
            d3d12_caps_iocoherent_text());
   return S_OK;
}

/* ---- 按内部设备的两项能力回答 ------------------------------------------------- */

/* 单测用：内部设备是否启用 nullDescriptor、1004 是否报模板参考值，以及 PanVK
 * 的几何着色器开关（1006 的两项视口与层号输出能力）。负数表示按驱动自己的取值
 * 回答；0 与 1 是单测给的两态。驱动代码不改这三项。 */
static int caps_test_null_descriptor = -1;
static int caps_test_stencil_ref = -1;
static int caps_test_gs_switch = -1;

/* 单测用：1077 的可转换格式与 1079 判据里的两个采样数掩码。负数表示按驱动自己的
 * 取值回答；两个掩码都为 0 表示按架构号的表值。驱动代码不改这三项。 */
static int caps_test_relaxed_format_casting = -1;

static unsigned caps_test_storage_image_sample_counts;
static unsigned caps_test_color_sample_counts;

/* 单测用：回答摘要的缓冲长度。0 表示用 D3D12_CAPS_SUMMARY_MAX；单测把它临时设小，
 * 检查缓冲写满时的截断原因行。驱动代码不改这一项。 */
static size_t caps_test_summary_size;

/* 单测用：换掉着色器模型判定的输入（空指针按架构号取表值），与驱动报告的 DDI
 * 构建号（0 取 D3D12_DDI_BUILD_HIGHEST）。单测用它把适配器一侧判到 6.9 并检查按
 * 构建号的截断；驱动代码不改这两项。 */
static const struct d3d12_sm_inputs *caps_test_sm_inputs;
static unsigned caps_test_ddi_build;

int
d3d12_caps_gs_switch_on(void)
{
   char text[32];

   if (caps_test_gs_switch >= 0)
      return caps_test_gs_switch != 0;
   /* 与 PanVK 的 panvk_gs_enabled_init 读同一个进程环境变量：只有 "0" 关闭，
    * 未设与其它取值都打开。 */
   return d3d12_caps_gs_switch_from_text(
      d3d12_caps_read_env("RK_VK_GS", text, sizeof(text)));
}

/* 单测用：PanVK 的网格开关。负数表示读环境变量，0 与 1 是单测给的两态。驱动代码
 * 不改这一项。 */
static int caps_test_mesh_switch = -1;

int
d3d12_caps_mesh_switch_on(void)
{
   char text[32];

   if (caps_test_mesh_switch >= 0)
      return caps_test_mesh_switch != 0;
   /* 与 PanVK 的 panvk_mesh_enabled_init 读同一个进程环境变量。 */
   return d3d12_caps_mesh_switch_from_text(
      d3d12_caps_read_env("RK_VK_MESH", text, sizeof(text)));
}

void
d3d12_caps_set_test_mesh_switch(int on)
{
   caps_test_mesh_switch = on;
}

/* 适配器的网格能力（1006 的四项与 1004 的导数一项共用）。shader_model 是本次
 * 回答报出的最高一档。 */
void
d3d12_caps_mesh_answer(const struct d3d12_caps_switch_state *sw,
                 D3D12DDI_SHADER_MODEL shader_model,
                 struct d3d12_caps_mesh_result *out)
{
   d3d12_caps_mesh_for_adapter(&sw->hw, d3d12_caps_gs_switch_on(),
                               d3d12_caps_mesh_switch_on(),
                               (unsigned)shader_model, out);
}

/* 网格能力位报假（或层级报 0）的原因行。type 是本次查询的类型号（1004 或 1006），
 * field 是报假的字段名；按依据各写一句，同一类型、字段与依据只写第一次。层级
 * 已不为 0 而字段仍为假的情况（导数一项的 6.6 门槛）单写一句。 */
void
d3d12_caps_mesh_reason(unsigned type, const char *field,
                 const struct d3d12_caps_switch_state *sw,
                 const struct d3d12_caps_mesh_result *mesh,
                 D3D12DDI_SHADER_MODEL shader_model)
{
   char key[96];
   const char *why;
   char detail[96];

   switch (mesh->basis) {
   case D3D12_CAPS_MESH_NO_HW:
      why = "the adapter private info carries no GPU id (hw.valid=0), the GPU "
            "architecture is unknown; PanVK reports meshShader and taskShader "
            "on arch 10 only";
      break;
   case D3D12_CAPS_MESH_ARCH:
      why = "PanVK reports meshShader and taskShader on arch 10 only";
      break;
   case D3D12_CAPS_MESH_GS_OFF:
      why = "RK_VK_GS=0 turns off geometry shaders, and PanVK reports "
            "meshShader and taskShader only with geometry shaders on";
      break;
   case D3D12_CAPS_MESH_SWITCH_OFF:
      why = "RK_VK_MESH=0 turns off meshShader and taskShader in PanVK";
      break;
   case D3D12_CAPS_MESH_SM_LOW:
      why = "the reported shader model is below 6.5; the D3D12 runtime fails "
            "device creation with 0x887a0020 when a driver reports mesh "
            "shader tier 1 below shader model 6.5";
      break;
   case D3D12_CAPS_MESH_SUPPORTED:
   default:
      why = "the reported shader model is below 6.6; the D3D12 runtime fails "
            "device creation with 0x887a0020 when a driver reports this field "
            "below shader model 6.6";
      break;
   }
   snprintf(detail, sizeof(detail), "GPU id 0x%08x arch %u, shader model %s",
            sw->hw.valid ? (unsigned)sw->hw.gpu_id : 0u, mesh->arch,
            d3d12_sm_rules_model_name_dotted(shader_model));
   snprintf(key, sizeof(key), "%u mesh %s b%d", type, field, (int)mesh->basis);
   D3D12_LOG_ONCE(key, "pfnGetCaps: Type=%u %s=%s: %s (%s)", type, field,
                  strcmp(field, "MeshShaderTier") == 0 ? "0" : "FALSE", why,
                  detail);
}

/* 内部逻辑设备是否启用 nullDescriptor。特性表在建设备时按物理设备报告取交集
 * （d3d12_panvk_device_create 与 panvk_d3d12_internal_enabled_features）：PanVK
 * 在 PAN_ARCH 10 起报告这一项，本前端编出函数表的三个架构（10、12、13）都在
 * 这一侧，GPU 号换算出的架构号因此决定这一位。能力是适配器上的查询，回答时
 * 不一定建过设备，GPU 号取打开适配器时从适配器私有信息读到的硬件事实
 * （sw->hw）。没有硬件事实时架构不明，按未启用回答并写一行原因。
 * 1006 的资源绑定层级由 caps_bind_tier 判定；架构没有表值时只按本项回答 1 或 2。 */
static int
caps_null_descriptor_enabled(const struct d3d12_caps_switch_state *sw)
{
   if (caps_test_null_descriptor >= 0)
      return caps_test_null_descriptor != 0;
   if (!sw->hw.valid) {
      D3D12_LOG_ONCE("1006 no adapter hw",
                     "pfnGetCaps: Type=1006 the adapter private info carries "
                     "no GPU id (old kernel driver, or the device has not "
                     "started), the GPU architecture is unknown, answered as "
                     "if nullDescriptor were not enabled");
      return 0;
   }
   return d3d12_arch_from_gpu_id(sw->hw.gpu_id) >= D3D12_ARCH_V10;
}

/* 层级 1 的原因行：内部设备没有启用 nullDescriptor，层级 2 给运行时的空项保证
 * 因此不成立。层级 1 的两条来路（按表值判定、架构没有表值时按本项回答）共用
 * 这一行，原文不变。 */
static void
caps_bind_tier_one_reason(void)
{
   D3D12_LOG_ONCE("1006 binding tier",
                  "pfnGetCaps: Type=1006 ResourceBindingTier=1: the "
                  "internal PanVK device does not enable nullDescriptor, and "
                  "resource binding tier 2 lets the runtime leave the SRV "
                  "and sampler heap entries covered by a root signature "
                  "unpopulated; without nullDescriptor a shader read of such "
                  "an entry would not return 0, answered 1");
}

/* 1006 的 ResourceBindingTier。适配器按 GPU 架构号取 PanVK 报告的表值，再用
 * d3d12_caps_rules.h 的纯函数按设计次序判定：nullDescriptor 一项不满足返回 1；
 * 层级 3 的其余条件（功能等级 11_1、mutableDescriptorType、四类
 * UPDATE_AFTER_BIND、descriptorBindingPartiallyBound 与三项每阶段上限）任一条
 * 不满足返回 2。没有硬件事实或架构没有表值时层级 3 的判定做不了，只按
 * nullDescriptor 一项返回 1 或 2。层级 1 与停在层级 3 的某一条件时各写一行原因，
 * 同一原因只写第一次。
 *
 * 逐项判定（d3d12_caps_fl_inputs）也要这个层级，但它发生在 1006 的回答之前、
 * 适配器打开的时候：那里传 write_log=0，原因行留给 1006 的回答路径写，行内的
 * 等级与回答值才一致（行首是 pfnGetCaps，写在打开适配器时也对不上调用）。 */
unsigned
d3d12_caps_adapter_bind_tier(const struct d3d12_caps_switch_state *sw, int write_log)
{
   struct d3d12_caps_bind_tier_inputs in;
   const char *unmet = NULL;
   const unsigned arch =
      sw->hw.valid ? d3d12_arch_from_gpu_id(sw->hw.gpu_id) : 0;
   unsigned tier;

   if (!sw->hw.valid ||
       !d3d12_caps_bind_tier_inputs_for_arch(arch, (unsigned)sw->level, &in)) {
      tier = caps_null_descriptor_enabled(sw) ? 2u : 1u;
      if (tier == 1) {
         if (write_log)
            caps_bind_tier_one_reason();
      } else if (write_log) {
         D3D12_LOG_ONCE("1006 binding tier unknown arch",
                        "pfnGetCaps: Type=1006 ResourceBindingTier=2: the GPU "
                        "architecture is unknown (hw.valid=%d), resource "
                        "binding tier 3 is not judged and the tier follows the "
                        "nullDescriptor rule",
                        sw->hw.valid);
      }
      return tier;
   }

   if (caps_test_null_descriptor >= 0)
      in.null_descriptor = caps_test_null_descriptor != 0;
   tier = d3d12_caps_bind_tier(&in, &unmet);
   if (!write_log)
      return tier;
   if (tier == 1) {
      caps_bind_tier_one_reason();
   } else if (tier == 2) {
      char value[32];

      /* 取值按条件类别写：等级写 level=<等级名>，三项上限写数值，特性写 0。 */
      if (strcmp(unmet, "featureLevel 11_1") == 0)
         snprintf(value, sizeof(value), "level=%s",
                  d3d12_caps_level_name(in.level));
      else if (strcmp(unmet,
                      "maxPerStageDescriptorUpdateAfterBindUniformBuffers") == 0)
         snprintf(value, sizeof(value), "%u", in.max_uab_uniform_buffers);
      else if (strcmp(unmet,
                      "maxPerStageDescriptorUpdateAfterBindStorageBuffers") == 0)
         snprintf(value, sizeof(value), "%u", in.max_uab_storage_buffers);
      else if (strcmp(unmet,
                      "maxPerStageDescriptorUpdateAfterBindStorageImages") == 0)
         snprintf(value, sizeof(value), "%u", in.max_uab_storage_images);
      else
         snprintf(value, sizeof(value), "0");
      D3D12_LOG_ONCE("1006 binding tier 3",
                     "pfnGetCaps: Type=1006 ResourceBindingTier=2: resource "
                     "binding tier 3 needs %s (%s), answered 2",
                     unmet, value);
   }
   return tier;
}

int
d3d12_caps_shader_stencil_ref_supported(void)
{
   if (caps_test_stencil_ref >= 0)
      return caps_test_stencil_ref != 0;
   return 1;
}

void
d3d12_caps_set_test_internal_flags(int null_descriptor, int stencil_ref)
{
   caps_test_null_descriptor = null_descriptor;
   caps_test_stencil_ref = stencil_ref;
}

void
d3d12_caps_set_test_gs_switch(int on)
{
   caps_test_gs_switch = on;
}

void
d3d12_caps_set_test_relaxed_format_casting(int on)
{
   caps_test_relaxed_format_casting = on;
}

void
d3d12_caps_set_test_msaa_sample_counts(unsigned storage, unsigned color)
{
   caps_test_storage_image_sample_counts = storage;
   caps_test_color_sample_counts = color;
}

void
d3d12_caps_set_test_summary_size(size_t size)
{
   /* 大于缓冲的字节数按缓冲长度截住，单测不会越界；0 恢复缺省长度。 */
   if (size > D3D12_CAPS_SUMMARY_MAX)
      size = D3D12_CAPS_SUMMARY_MAX;
   caps_test_summary_size = size;
}

void
d3d12_caps_set_test_sm_inputs(const struct d3d12_sm_inputs *in,
                              unsigned ddi_build)
{
   caps_test_sm_inputs = in;
   caps_test_ddi_build = ddi_build;
}

/* ---- 着色器模型 ------------------------------------------------------------ */

/* 着色器模型的最高一档与停在那一档的条件名：判定是 d3d12_sm_rules.h 的纯函数，
 * 输入取按 GPU 架构号的表值（d3d12_sm_inputs_for_arch，PanVK 物理设备的报告）。
 * 能力回答发生在适配器上，此时不一定建过设备，硬件事实取打开适配器时从适配器
 * 私有信息读到的 GPU 号（caps_null_descriptor_enabled 用同一份）。
 *
 * 规则在 d3d12_sm_rules_for_adapter（建设备时的核对用同一个函数）：没有 GPU 号
 * （旧内核驱动，或设备尚未启动）与架构号不在本前端编出函数表的 10、12、13 里
 * 两种情况下，硬件事实不明，按 6.0 回答（列表是 5.1 与 6.0 两项），这两条不是
 * 判定里的条件，*unmet 置空。本函数按结果写原因行：按 6.0 回答时写一行，判定
 * 停在某一档时写一行，型号用点号（D3D12 的写法），条件名用 Vulkan 的字段名。
 * 单测换了输入（caps_test_sm_inputs）时按换上的输入判一次，依据仍记成按表值。
 *
 * write_log 为 0 时不写这三行原因：逐项判定在打开适配器时取值，行首是
 * pfnGetCaps，留给 1004、1006、1012 的回答路径写。
 *
 * in 与 unmet 不得为空。 */
static D3D12DDI_SHADER_MODEL
caps_shader_model(const struct d3d12_caps_switch_state *sw,
                  struct d3d12_sm_inputs *in, const char **unmet,
                  int write_log)
{
   struct d3d12_sm_adapter_result res;

   if (caps_test_sm_inputs != NULL) {
      memset(&res, 0, sizeof(res));
      res.basis = D3D12_SM_ADAPTER_FROM_TABLE;
      *in = *caps_test_sm_inputs;
      res.highest = d3d12_sm_rules_highest(in, &res.first_unmet);
      *unmet = res.first_unmet;
   } else {
      d3d12_sm_rules_for_adapter(&sw->hw, &res);
      *in = res.in;
      *unmet = res.first_unmet;
   }
   if (!write_log)
      return res.highest;
   switch (res.basis) {
   case D3D12_SM_ADAPTER_NO_HW:
      D3D12_LOG_ONCE("shader model no adapter hw",
                     "pfnGetCaps: shader model capped at 6.0: the adapter "
                     "private info carries no GPU id (old kernel driver, or "
                     "the device has not started), the GPU architecture is "
                     "unknown, answered shader model 5.1 and 6.0 only");
      break;
   case D3D12_SM_ADAPTER_UNKNOWN_ARCH:
      D3D12_LOG_ONCE("shader model unknown arch",
                     "pfnGetCaps: shader model capped at 6.0: GPU id 0x%08x is "
                     "architecture %u, which has no function table in this "
                     "frontend (only 10, 12 and 13 are built), answered "
                     "shader model 5.1 and 6.0 only",
                     (unsigned)sw->hw.gpu_id, res.arch);
      break;
   case D3D12_SM_ADAPTER_FROM_TABLE:
      if (res.first_unmet != NULL) {
         D3D12_LOG_ONCE("shader model cap",
                        "pfnGetCaps: shader model capped at %s: %s is false",
                        d3d12_sm_rules_model_name_dotted(res.highest),
                        res.first_unmet);
      }
      break;
   }
   return res.highest;
}

/* 报给运行时的一档：先按 GPU 表值判定，再按本驱动报告的 DDI 构建号截断（6.9 正式
 * 版要求 0118，见 d3d12_sm_rules_cap_for_ddi），最后让 RK_D3D12_SM_MAX 只向下截断。
 * 1004 与 1012 都取这里的结果，避免能力位与列表使用不同的档位。开关不改变建设备时
 * 的判定与翻译选项。by_switch 与 by_ddi 不得为空，各自的截断生效时置 1；两处都生效
 * 时按后发生的一处（RK_D3D12_SM_MAX）归因。write_log 为 0 时不写原因行（逐项判定
 * 在打开适配器时取值，原因行留给 1004、1012 的回答路径写）。 */
D3D12DDI_SHADER_MODEL
d3d12_caps_reported_shader_model(const struct d3d12_caps_switch_state *sw,
                           struct d3d12_sm_inputs *in, const char **unmet,
                           int *by_switch, int *by_ddi, int write_log)
{
   D3D12DDI_SHADER_MODEL highest = caps_shader_model(sw, in, unmet, write_log);
   const unsigned ddi_build =
      caps_test_ddi_build != 0 ? caps_test_ddi_build : D3D12_DDI_BUILD_HIGHEST;
   int capped;

   highest = d3d12_sm_rules_cap_for_ddi(highest, ddi_build, &capped);
   if (capped && write_log) {
      D3D12_LOG_ONCE("shader model capped by DDI build",
                     "pfnGetCaps: shader model capped at 6.8: "
                     "D3D12DDI_SHADER_MODEL_6_9_RELEASE_0118 needs DDI build "
                     "0118, this driver reports DDI build %u",
                     ddi_build);
   }
   *by_ddi = capped;

   *by_switch = 0;
   if (sw->sm_max != 0 && sw->sm_max < (unsigned)highest) {
      if (write_log) {
         D3D12_LOG_ONCE("shader model capped by switch",
                        "pfnGetCaps: shader model capped at %s by "
                        "RK_D3D12_SM_MAX (the GPU table allows %s)",
                        d3d12_sm_rules_model_name_dotted(
                           (D3D12DDI_SHADER_MODEL)sw->sm_max),
                        d3d12_sm_rules_model_name_dotted(highest));
      }
      highest = (D3D12DDI_SHADER_MODEL)sw->sm_max;
      *by_switch = 1;
   }
   return highest;
}

/* 1077 的 RelaxedFormatCastingSupported：同一资源按不同格式读写（可转换格式）
 * 已实现——可转换格式表的核对与建图像参数的 Vulkan 格式列表（模块文档
 * textures/relaxed-cast/），缺省回答真，单测设置函数可置假。1079 的
 * AdvancedTextureOpsSupported 以这一位为前提，两处调本函数，不各写一份判断。 */
static int
caps_relaxed_format_casting(const struct d3d12_caps_switch_state *sw)
{
   (void)sw;
   if (caps_test_relaxed_format_casting >= 0)
      return caps_test_relaxed_format_casting != 0;
   return 1;
}

/* 1079 的两项取值。caps_shader 的自检与 caps_options_0093 共用一份：两处各算一次
 * 时，自检可能放过运行时实际拒收的回答。
 * - AdvancedTextureOpsSupported：最高档不低于 6.7、表值里的 maintenance8 为真、
 *   且 1077 的可转换格式回答为真。可变偏移的纹理访问由 maintenance8 放行
 *   （vkd3d-proton 的同一条判定）；规范把可转换格式当作这一位的前提
 *   （HLSL_SM_6_7_Advanced_Texture_Ops.md 的 "Capability Queries" 一节）。
 * - WriteableMSAATexturesSupported：最高档不低于 6.7、表值里的
 *   shaderStorageImageMultisample 为真、存储图像的采样数掩码覆盖彩色图像的
 *   采样数掩码，且上一项 AdvancedTextureOpsSupported 为真。D3D12 只有一位，应用能
 *   建出的每一种多重采样纹理都可能要 UAV；vkd3d-proton 只看 Vulkan 特性，本驱动
 *   多核一条掩码，PanVK 只开一部分采样数时不报这一位。
 *   最后一条的原因：dxc（1.8.2502 与 1.9.0.5512 实测）给写 RWTexture2DMS 的
 *   TextureStoreSample 同时置着色器特性位 0x40000000（WRITEABLE_MSAA_TEXTURES）
 *   与 0x20000000（ADVANCED_TEXTURE_OPS），运行时建管线状态前按设备能力核对这些
 *   位，后一项为假时以 E_INVALIDARG 拒绝，调用不到驱动。只读与原子访问只置前一位，
 *   但规范对这一位的定义以写入为主（sample.Operator[][]），答真而写入一律被拒，
 *   应用看到的支持与实际不符。
 *
 * 两个掩码取表值；单测把它们换成别的值，模拟后端只报出一部分采样数。不写日志。 */
struct d3d12_caps_options_6_7 {
   bool advanced_texture_ops;
   bool writeable_msaa_textures;
   /* 判定用的两个采样数掩码（单测可换），为假时写进原因行。 */
   unsigned storage_image_sample_counts;
   unsigned sampled_image_color_sample_counts;
};

static void
caps_options_6_7_values(const struct d3d12_caps_switch_state *sw,
                        D3D12DDI_SHADER_MODEL highest,
                        const struct d3d12_sm_inputs *in,
                        struct d3d12_caps_options_6_7 *out)
{
   unsigned storage = in->storage_image_sample_counts;
   unsigned color = in->sampled_image_color_sample_counts;

   if (caps_test_storage_image_sample_counts != 0) {
      storage = caps_test_storage_image_sample_counts;
      color = caps_test_color_sample_counts;
   }
   out->storage_image_sample_counts = storage;
   out->sampled_image_color_sample_counts = color;
   out->advanced_texture_ops =
      highest >= D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093 && in->maintenance8 &&
      caps_relaxed_format_casting(sw);
   out->writeable_msaa_textures =
      highest >= D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093 &&
      in->storage_image_multisample && (storage & color) == color &&
      out->advanced_texture_ops;
}

/* 1004 的波宽。波宽取 PanVK 报的子组大小：pan_subgroup_size 对架构 9 及以上
 * 报 16，本前端只编架构 10、12、13 的函数表，三者都是 16。总通道数是核数乘
 * 波宽，核数取打开适配器时读到的核掩码（d3d12_caps_total_lanes；本板是 4 核，
 * shader_present 0x50005，4 乘 16 得 64）。 */
#define D3D12_CAPS_SHADER_WAVE_LANES 16

/* 1004：着色器能力。各版结构按后一版追加字段的方式扩展，同名字段的位移不变
 * （上面的断言核对），因此共同字段按最小的 0003 版写，波宽字段按 0012 版写，
 * 64 位整数一项按 0015 版写，原生 16 位一项按 0042 版写，四项按 0082 版写；各版
 * 之前的结构没有这些字段，都不写，结构之后的字节不动。
 * - 最低精度报 16 位：Mali 支持 16 位浮点最低精度，本项目的 D3D11 驱动对同一颗
 *   GPU 报的也是 16 位。
 * - 类型化 UAV 的附加格式报支持：核心级是功能等级 12.0，这一项是 12.0 的必需
 *   项，报不支持与所报等级矛盾。
 * - 波操作报支持：GPU 的子组宽是 16，子组操作在计算与像素两个阶段可用，编译
 *   时把翻译库的子组大小固定在 16。
 * - 64 位整数报支持：PanVK 报告 shaderInt64，翻译库把 64 位整数的加、乘与移位
 *   译成 SPIR-V 的 64 位整数指令。
 * - 模板参考值报支持：像素着色器的 `SV_StencilRef` 经 `FragStencilRefEXT` 进
 *   Mali 二进制（模块文档 gfx-shaders/ps-sysvals/design.md 的"模板输出"），图形
 *   管线状态按这一位决定写模板参考值的管线能否建成。
 * - 原生 16 位类型：判定（caps_shader_model）不低于 6.2，且 PanVK 报的
 *   shaderFloat16、shaderInt16 与 storageBuffer16BitAccess 三项都为真时报支持。
 *   三项同时为真是翻译库开 MIN_PRECISION_NATIVE_16BIT 的条件（同名的翻译选项），
 *   报了支持而翻译走软件模拟时着色器的 16 位运算不合 D3D12 的语义。
 * - 组共享的 64 位原子：GPU 支持 shaderSharedInt64Atomics，且报出的最高一档不低于
 *   6.6 时才报真。D3D12Core.dll 在最高档低于 6.6 而此项为真时以 0x887a0020 终止
 *   建设备，校验串是 "Drivers that expose AtomicInt64OnTypedResource,
 *   AtomicInt64OnGroupShared, AtomicInt64OnDescriptorHeapResource,
 *   DerivativesInMeshAndAmplificationShaders or WaveMMATier must expose shader model
 *   6.6."。vkd3d-proton 只看 shaderSharedInt64Atomics，不看最高档，是因为它自己
 *   代替运行时，不经过 D3D12Core.dll 的这条核对。
 * - 类型化资源的 64 位原子：GPU 支持 shaderImageInt64Atomics，且报出的最高一档
 *   不低于 6.6 时报真，与组共享一位同受 6.6 的校验串约束。SM 6.6 的规范要求这类
 *   资源用 R32G32_UINT（HLSL_SM_6_6_Int64_and_Float_Atomics.md），翻译库对它一律
 *   声明 R64UI 的存储图像或存储纹素缓冲（"Always use R64UI here"），PanVK 按着色器
 *   里的格式把读写与原子降成 64 位访问。前端仍然按 R32G32_UINT 写描述符，不另建
 *   R64 视图：Mali 上 R32G32_UINT 与 R64_UINT 是同一个硬件格式 RG32UI，纹素缓冲的
 *   步长按格式块大小取 8 字节（pan_buffer_texture_emit），纹素地址由
 *   LEA_TEX、LEA_BUF 按描述符求出；带 UAV 标志的纹理带存储用途，PanVK 的修饰符
 *   规则对存储用途不选 AFBC，原子直接作用在未压缩的纹素上。vkd3d-proton 按
 *   shaderImageInt64Atomics（另要求 minStorageBufferOffsetAlignment 不大于 16，
 *   作用在缓冲上，本驱动恒满足，见下面描述符堆一条）填
 *   AtomicInt64OnTypedResourceSupported。为假时按 GPU 不支持与最高档低于 6.6 两种
 *   情况各写一行原因；诊断开关强制置假或置真时各写一行。
 * - 网格与放大着色器的导数（0082 版起）：网格层级不为 0、报出的最高一档不低于
 *   6.6，且 PanVK 报 meshAndTaskShaderDerivatives 时报真（d3d12_caps_rules.h 的
 *   d3d12_caps_mesh_for_adapter，照 vkd3d-proton）。PanVK 把网格与任务两个主段
 *   降成计算着色器，求导与计算着色器同一写法，这一项与 meshShader 随同一个开关。
 *   为假时按依据写一行原因。
 * - 波矩阵乘的层级为 NOT_SUPPORTED：Mali 没有对应的指令，翻译库不生成
 *   WaveMatrix 的 SPIR-V。
 * - 描述符堆资源的 64 位原子（0084 版起）：GPU 支持 shaderBufferInt64Atomics，
 *   且报出的最高一档不低于 6.6 时报真，与上面两位同受 6.6 的校验串约束。vkd3d-proton
 *   另要 minStorageBufferOffsetAlignment 不大于 16（作用在缓冲上，与
 *   shaderImageInt64Atomics 无关）；本驱动的翻译库按 4 字节对齐发存储缓冲
 *   （add_common_options 的 SSBO_ALIGNMENT），PanVK 报 4，这一条恒满足，不进判定。
 *   为假时按两种情况各写一行原因：最高档低于 6.6，或 GPU 不支持
 *   shaderBufferInt64Atomics。
 * - 双精度没有实现，报不支持（清零后为 0）。 */
static HRESULT
caps_shader(const struct d3d12_caps_switch_state *sw,
            const D3D12DDIARG_GETCAPS *pCaps, char *summary,
            size_t summary_size)
{
   D3D12DDI_SHADER_CAPS_0003 *base = (D3D12DDI_SHADER_CAPS_0003 *)pCaps->pData;
   struct d3d12_sm_inputs in;
   const char *unmet;
   int by_switch;
   int by_ddi;
   const D3D12DDI_SHADER_MODEL highest =
      d3d12_caps_reported_shader_model(sw, &in, &unmet, &by_switch, &by_ddi, 1);
   const int stencil_ref = d3d12_caps_shader_stencil_ref_supported();
   const unsigned total_lanes =
      d3d12_caps_total_lanes(&sw->hw, D3D12_CAPS_SHADER_WAVE_LANES);
   const int native16_gpu =
      in.shader_float16 && in.shader_int16 && in.storage_buffer_16bit;
   /* 原生 16 位要 6.2，组共享、类型化资源与描述符堆资源的 64 位原子要 6.6；两个
    * 诊断掩码只改前三项。 */
   const int native_16bit =
      d3d12_sm_answer_native16(highest, &in, sw->sm_false, sw->sm_true);
   const int group_shared_int64 = d3d12_sm_answer_group_shared_int64(
      highest, &in, sw->sm_false, sw->sm_true);
   const int typed_int64 =
      d3d12_sm_answer_typed_int64(highest, &in, sw->sm_false, sw->sm_true);
   const int desc_heap_int64 =
      highest >= D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082 && in.buffer_int64_atomics;
   struct d3d12_caps_options_6_7 opts67;

   caps_options_6_7_values(sw, highest, &in, &opts67);

   (void)by_switch;
   (void)by_ddi;

   memset(pCaps->pData, 0, pCaps->DataSize);
   base->MinPrecision = D3D12DDI_SHADER_MIN_PRECISION_16_BIT;
   base->ShaderSpecifiedStencilRef = stencil_ref ? TRUE : FALSE;
   base->TypedUAVLoadAdditionalFormats = TRUE;
   if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0012)) {
      D3D12DDI_SHADER_CAPS_0012 *wave =
         (D3D12DDI_SHADER_CAPS_0012 *)pCaps->pData;
      const int has_int64 =
         pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0015);

      wave->WaveOps = TRUE;
      wave->WaveLaneCountMin = D3D12_CAPS_SHADER_WAVE_LANES;
      wave->WaveLaneCountMax = D3D12_CAPS_SHADER_WAVE_LANES;
      wave->TotalLaneCount = total_lanes;
      if (!sw->hw.valid) {
         D3D12_LOG_ONCE("1004 no adapter hw",
                        "pfnGetCaps: Type=1004 TotalLaneCount=%u: the adapter "
                        "private info carries no shader core mask (old kernel "
                        "driver, or the device has not started), answered one "
                        "core times the wave width",
                        total_lanes);
      }
      if (has_int64) {
         D3D12DDI_SHADER_CAPS_0015 *int64 =
            (D3D12DDI_SHADER_CAPS_0015 *)pCaps->pData;

         int64->Int64Ops = TRUE;
      }
      if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0042)) {
         D3D12DDI_SHADER_CAPS_0042 *native =
            (D3D12DDI_SHADER_CAPS_0042 *)pCaps->pData;

         native->Native16BitOps = native_16bit ? TRUE : FALSE;
         if ((sw->sm_false & D3D12_SM_FIELD_NATIVE16) != 0 && native16_gpu) {
            D3D12_LOG_ONCE("1004 native16 forced false",
                           "pfnGetCaps: Type=1004 Native16BitOps=FALSE: "
                           "forced by RK_D3D12_SM_FALSE");
         } else if ((sw->sm_true & D3D12_SM_FIELD_NATIVE16) != 0 &&
                    native16_gpu &&
                    highest < D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042) {
            D3D12_LOG_ONCE("1004 native16 forced true",
                           "pfnGetCaps: Type=1004 Native16BitOps=TRUE: forced "
                           "by RK_D3D12_SM_TRUE, the shader model is %s (the "
                           "D3D12 runtime requires 6.2 for this field)",
                           d3d12_sm_rules_model_name_dotted(highest));
         }
      }
      if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0082)) {
         D3D12DDI_SHADER_CAPS_0082 *atomics =
            (D3D12DDI_SHADER_CAPS_0082 *)pCaps->pData;

         atomics->AtomicInt64OnGroupShared =
            group_shared_int64 ? TRUE : FALSE;
         if (in.shared_int64_atomics &&
             highest < D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082 &&
             (sw->sm_false & D3D12_SM_FIELD_GROUP_SHARED_INT64) == 0 &&
             (sw->sm_true & D3D12_SM_FIELD_GROUP_SHARED_INT64) == 0) {
            D3D12_LOG_ONCE(
               "1004 int64 on group shared below sm66",
               "pfnGetCaps: Type=1004 AtomicInt64OnGroupShared=FALSE: the GPU "
               "supports 64-bit atomics on group shared memory "
               "(shaderSharedInt64Atomics), but the D3D12 runtime requires "
               "shader model 6.6 for this field and fails device creation "
               "with 0x887a0020 otherwise; the shader model is %s",
               d3d12_sm_rules_model_name_dotted(highest));
         } else if ((sw->sm_false & D3D12_SM_FIELD_GROUP_SHARED_INT64) != 0 &&
                    in.shared_int64_atomics) {
            D3D12_LOG_ONCE("1004 group shared int64 forced false",
                           "pfnGetCaps: Type=1004 "
                           "AtomicInt64OnGroupShared=FALSE: forced by "
                           "RK_D3D12_SM_FALSE");
         } else if ((sw->sm_true & D3D12_SM_FIELD_GROUP_SHARED_INT64) != 0 &&
                    in.shared_int64_atomics &&
                    highest < D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082) {
            D3D12_LOG_ONCE("1004 group shared int64 forced true",
                           "pfnGetCaps: Type=1004 "
                           "AtomicInt64OnGroupShared=TRUE: forced by "
                           "RK_D3D12_SM_TRUE, the shader model is %s (the "
                           "D3D12 runtime requires 6.6 for this field)",
                           d3d12_sm_rules_model_name_dotted(highest));
         }
         atomics->AtomicInt64OnTypedResource = typed_int64 ? TRUE : FALSE;
         if (!in.image_int64_atomics) {
            D3D12_LOG_ONCE(
               "1004 int64 on typed resource no gpu",
               "pfnGetCaps: Type=1004 AtomicInt64OnTypedResource=FALSE: the "
               "GPU does not support 64-bit atomics on storage images and "
               "texel buffers, the table value of shaderImageInt64Atomics is "
               "false");
         } else if (highest < D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082 &&
                    (sw->sm_false & D3D12_SM_FIELD_TYPED_INT64) == 0 &&
                    (sw->sm_true & D3D12_SM_FIELD_TYPED_INT64) == 0) {
            D3D12_LOG_ONCE(
               "1004 int64 on typed resource below sm66",
               "pfnGetCaps: Type=1004 AtomicInt64OnTypedResource=FALSE: the "
               "GPU supports 64-bit atomics on typed resources "
               "(shaderImageInt64Atomics), but the D3D12 runtime requires "
               "shader model 6.6 for this field and fails device creation "
               "with 0x887a0020 otherwise; the shader model is %s",
               d3d12_sm_rules_model_name_dotted(highest));
         } else if ((sw->sm_false & D3D12_SM_FIELD_TYPED_INT64) != 0) {
            D3D12_LOG_ONCE("1004 typed resource int64 forced false",
                           "pfnGetCaps: Type=1004 "
                           "AtomicInt64OnTypedResource=FALSE: forced by "
                           "RK_D3D12_SM_FALSE");
         } else if ((sw->sm_true & D3D12_SM_FIELD_TYPED_INT64) != 0 &&
                    highest < D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082) {
            D3D12_LOG_ONCE("1004 typed resource int64 forced true",
                           "pfnGetCaps: Type=1004 "
                           "AtomicInt64OnTypedResource=TRUE: forced by "
                           "RK_D3D12_SM_TRUE, the shader model is %s (the "
                           "D3D12 runtime requires 6.6 for this field)",
                           d3d12_sm_rules_model_name_dotted(highest));
         }
         {
            struct d3d12_caps_mesh_result mesh;

            d3d12_caps_mesh_answer(sw, highest, &mesh);
            atomics->DerivativesInMeshAndAmplificationShaders =
               mesh.derivatives ? TRUE : FALSE;
            if (!mesh.derivatives)
               d3d12_caps_mesh_reason(1004u,
                                "DerivativesInMeshAndAmplificationShaders", sw,
                                &mesh, highest);
         }
         /* 波矩阵乘报不出，写一行原因（同一进程只写一次）：要 Mali 没有的矩阵乘
          * 指令。 */
         D3D12_LOG_ONCE("1004 wave mma",
                        "pfnGetCaps: Type=1004 WaveMMATier=NOT_SUPPORTED (0): "
                        "the translator does not generate WaveMatrix "
                        "instructions");
      }
      if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0084)) {
         D3D12DDI_SHADER_CAPS_0084 *desc_heap =
            (D3D12DDI_SHADER_CAPS_0084 *)pCaps->pData;

         desc_heap->AtomicInt64OnDescriptorHeapResource =
            desc_heap_int64 ? TRUE : FALSE;
         if (!desc_heap_int64) {
            if (!in.buffer_int64_atomics) {
               D3D12_LOG_ONCE(
                  "1004 int64 on descriptor heap resource no gpu",
                  "pfnGetCaps: Type=1004 "
                  "AtomicInt64OnDescriptorHeapResource=FALSE: the GPU does not "
                  "support 64-bit atomics on buffers, the table value of "
                  "shaderBufferInt64Atomics is false");
            } else {
               D3D12_LOG_ONCE(
                  "1004 int64 on descriptor heap resource below sm66",
                  "pfnGetCaps: Type=1004 "
                  "AtomicInt64OnDescriptorHeapResource=FALSE: 64-bit atomics "
                  "on descriptor heap resources are an optional shader model "
                  "6.6 feature, the shader model is %s",
                  d3d12_sm_rules_model_name_dotted(highest));
            }
         }
      }
      /* 四项接在末尾，只写结构里有的字段：原生 16 位从 0042 版起，类型化资源与
       * 组共享的 64 位原子从 0082 版起，描述符堆资源的 64 位原子从 0084 版起。 */
      snprintf(summary, summary_size,
               "MinPrecision=16_BIT StencilRef=%s TypedUAVLoad=TRUE "
               "WaveOps=TRUE%s wave_min=%u wave_max=%u lanes=%u%s%s%s%s",
               stencil_ref ? "TRUE" : "FALSE",
               has_int64 ? " Int64Ops=TRUE" : "",
               D3D12_CAPS_SHADER_WAVE_LANES, D3D12_CAPS_SHADER_WAVE_LANES,
               total_lanes,
               pCaps->DataSize < sizeof(D3D12DDI_SHADER_CAPS_0042)
                  ? ""
                  : native_16bit ? " Native16BitOps=TRUE"
                                 : " Native16BitOps=FALSE",
               pCaps->DataSize < sizeof(D3D12DDI_SHADER_CAPS_0082)
                  ? ""
                  : typed_int64 ? " AtomicInt64OnTypedResource=TRUE"
                                : " AtomicInt64OnTypedResource=FALSE",
               pCaps->DataSize < sizeof(D3D12DDI_SHADER_CAPS_0082)
                  ? ""
                  : group_shared_int64 ? " AtomicInt64OnGroupShared=TRUE"
                                       : " AtomicInt64OnGroupShared=FALSE",
               pCaps->DataSize < sizeof(D3D12DDI_SHADER_CAPS_0084)
                  ? ""
                  : desc_heap_int64
                       ? " AtomicInt64OnDescriptorHeapResource=TRUE"
                       : " AtomicInt64OnDescriptorHeapResource=FALSE");
   } else {
      snprintf(summary, summary_size,
               "MinPrecision=16_BIT StencilRef=%s TypedUAVLoad=TRUE",
               stencil_ref ? "TRUE" : "FALSE");
   }

   /* 用实际写入 pData 的字段自检。本版结构没有的字段按 0；1006 的字段由
    * caps_d3d12_options 回答，1079 的两项与 caps_options_0093 用同一个取值函数，
    * 改它们时单测同改。自检只写原因，不改回答，诊断开关置真后仍由运行时自己拒绝
    * 不一致的回答。 */
   {
      struct d3d12_sm_runtime_fields fields;
      const char *reject;

      memset(&fields, 0, sizeof(fields));
      fields.advanced_texture_ops = opts67.advanced_texture_ops;
      fields.writeable_msaa_textures = opts67.writeable_msaa_textures;
      if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0042)) {
         const D3D12DDI_SHADER_CAPS_0042 *data =
            (const D3D12DDI_SHADER_CAPS_0042 *)pCaps->pData;

         fields.native_16bit_ops = data->Native16BitOps != FALSE;
      }
      if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0082)) {
         const D3D12DDI_SHADER_CAPS_0082 *data =
            (const D3D12DDI_SHADER_CAPS_0082 *)pCaps->pData;

         fields.atomic_int64_typed_resource =
            data->AtomicInt64OnTypedResource != FALSE;
         fields.atomic_int64_group_shared =
            data->AtomicInt64OnGroupShared != FALSE;
         fields.derivatives_in_mesh_amp =
            data->DerivativesInMeshAndAmplificationShaders != FALSE;
         fields.wave_mma_tier = (unsigned)data->WaveMMATier;
      }
      reject = d3d12_sm_runtime_reject(highest, &fields);
      if (reject != NULL) {
         D3D12_LOG_ONCE("1004 runtime reject",
                        "pfnGetCaps: Type=1004 answer with shader model %s "
                        "does not pass the D3D12 runtime check: %s; the "
                        "runtime fails device creation with "
                        "DXGI_ERROR_DRIVER_INTERNAL_ERROR (0x887a0020)",
                        d3d12_sm_rules_model_name_dotted(highest), reject);
      }

      /* 6.9 的必需能力（提案 0044）：最高一档为 6.9 时 Native16BitOps、WaveOps 与
       * Int64Ops 必须为真。只核本版结构写出的字段，缺一项写一行原因，不改回答：
       * 这是驱动自身的一致性核对，不是运行时的校验串。 */
      if (highest >= (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118) {
         const char *lacks = NULL;

         if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0042) &&
             ((const D3D12DDI_SHADER_CAPS_0042 *)pCaps->pData)
                   ->Native16BitOps == FALSE)
            lacks = "Native16BitOps";
         else if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0012) &&
                  ((const D3D12DDI_SHADER_CAPS_0012 *)pCaps->pData)->WaveOps ==
                     FALSE)
            lacks = "WaveOps";
         else if (pCaps->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0015) &&
                  ((const D3D12DDI_SHADER_CAPS_0015 *)pCaps->pData)->Int64Ops ==
                     FALSE)
            lacks = "Int64Ops";
         if (lacks != NULL) {
            D3D12_LOG_ONCE(
               "1004 missing 6.9 requirement",
               "pfnGetCaps: Type=1004 answer with shader model 6.9 lacks %s, "
               "which shader model 6.9 requires (Native16BitShaderOpsSupported, "
               "WaveOps and Int64ShaderOps are required from 6.9)",
               lacks);
         }
      }
   }
   return S_OK;
}

/* 1012：着色器模型的列表。最高一档由 d3d12_sm_rules.h 的逐级判定算出（按 GPU
 * 架构号的表值），列表由 d3d12_sm_rules_list 从 5.1 逐档列到最高一档。按表值判定
 * 到 6.9，列表是 5.1 与 6.0～6.9 十一项；适配器另按本驱动报告的 DDI 构建号截断
 * （不到 0118 时截到 6.8，列表是十项）。判定停在 6.8 或更低时（某一项特性为假）
 * 列表到那一档为止，摘要写出条件名。
 * 运行时对这份列表有三条核对，任一条不成立都按 0x887A0020 终止建设备
 * （D3D12Core.dll 10.0.26100 的校验串）：
 * - 列表里必须有 5.1："For now, driver must include shader model 5.1 support
 *   in the list of shader models returned via
 *   D3D12DDICAPS_TYPE_0011_SHADER_MODELS caps query."；
 * - 至少有一个正式版（RELEASE）模型，个数不得为 0；
 * - 正式版模型从报出的最高一档往下连续，不得跳档（例如报 6.2 与 6.0 而不报
 *   6.1）。
 * 所以列表不能去掉 5.1；最高着色器模型由列表里最高的正式版决定。列表按本表
 * 写出时三条都满足（d3d12_sm_rules_list 的说明）。
 * 摘要串写下划线形式的型号（models=5_1,6_0,...），判定停在某一条时再写
 * capped_by=<条件名>；RK_D3D12_SM_MAX 截断生效时写 capped_by=RK_D3D12_SM_MAX，
 * DDI 构建号不到 0118 截到 6.8 时写 capped_by=DDI build 0118（两处都生效时写前者，
 * 因为它发生在后）。
 * 结构里是两个指针：先取出，清零后再放回，再按个数写数组与计数。数组容量按
 * 调用方给出的 *pNumShaderModelsSupported 截断，避免写出运行时给的缓冲。 */
static HRESULT
caps_shader_models(const struct d3d12_caps_switch_state *sw,
                   const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                   size_t summary_size)
{
   D3D12DDI_SHADER_MODEL all[16];
   struct d3d12_sm_inputs in;
   const char *unmet;
   const char *capped_by;
   D3D12DDI_SHADER_MODEL highest;
   int by_switch;
   int by_ddi;
   unsigned supported_count;
   D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *data =
      (D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *)pCaps->pData;
   UINT *count = data->pNumShaderModelsSupported;
   D3D12DDI_SHADER_MODEL *models = data->pShaderModelsSupported;
   char key[D3D12_TYPE_KEY_LEN];
   size_t used = 0;
   UINT capacity;
   unsigned i;

   if (count == NULL) {
      d3d12_type_key_format(key, sizeof(key),
                            (unsigned long)pCaps->Type, ":arg");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: invalid argument: Type=%lu "
                     "pNumShaderModelsSupported is NULL, return E_INVALIDARG "
                     "(0x80070057)",
                     (unsigned long)pCaps->Type);
      return E_INVALIDARG;
   }
   highest =
      d3d12_caps_reported_shader_model(sw, &in, &unmet, &by_switch, &by_ddi, 1);
   capped_by = by_switch  ? "RK_D3D12_SM_MAX"
               : by_ddi  ? "DDI build 0118"
                         : unmet;
   supported_count =
      d3d12_sm_rules_list(highest, all, (unsigned)D3D12_CAPS_N_ELEMENTS(all));
   capacity = *count;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data->pNumShaderModelsSupported = count;
   data->pShaderModelsSupported = models;
   if (models != NULL) {
      UINT n = capacity < supported_count ? capacity : supported_count;

      memcpy(models, all, n * sizeof(all[0]));
   }
   *count = supported_count;

   summary[0] = '\0';
   for (i = 0; i < supported_count && used < summary_size; i++) {
      int n = snprintf(summary + used, summary_size - used,
                       i == 0 ? "models=%s" : ",%s",
                       d3d12_sm_rules_model_name(all[i]));

      if (n < 0 || (size_t)n >= summary_size - used)
         break;
      used += (size_t)n;
   }
   if (used < summary_size) {
      snprintf(summary + used, summary_size - used, " count=%u%s%s",
               supported_count, capped_by != NULL ? " capped_by=" : "",
               capped_by != NULL ? capped_by : "");
   }
   return S_OK;
}

/* ---- 1077、1079、1091：着色器模型的选项 ------------------------------------ */

/* 1077（D3D12DDI_OPTIONS_DATA_0090，一个 BOOL）：RelaxedFormatCastingSupported。
 * 可转换格式已实现，回答真，其余字段随清零为 0；单测设置函数可置假。判定与 1079
 * 的前提共用 caps_relaxed_format_casting。 */
static HRESULT
caps_options_0090(const struct d3d12_caps_switch_state *sw,
                  const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                  size_t summary_size)
{
   D3D12DDI_OPTIONS_DATA_0090 *data;
   const int relaxed = caps_relaxed_format_casting(sw);

   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_OPTIONS_DATA_0090 *)pCaps->pData;
   data->RelaxedFormatCastingSupported = relaxed ? TRUE : FALSE;
   snprintf(summary, summary_size, "RelaxedFormatCastingSupported=%s",
            relaxed ? "TRUE" : "FALSE");
   return S_OK;
}

/* 1079（D3D12DDI_OPTIONS_DATA_0093，两个 BOOL）：高级纹理操作与可写多重采样纹理。
 * 两项取值与 1004 的自检共用 caps_options_6_7_values，两处不各算一份。
 *
 * 运行时在最高档低于 6.7 而任一项为真时以 0x887a0020 终止建设备，校验串是
 * "Drivers that support AdvancedTextureOpsSupported must expose shader model 6.7."
 * 与 "Drivers that support WriteableMSAATexturesSupported must expose shader model
 * 6.7."。为假的一项写一行原因：对象、字段、哪一条不满足与取值。 */
static HRESULT
caps_options_0093(const struct d3d12_caps_switch_state *sw,
                  const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                  size_t summary_size)
{
   struct d3d12_sm_inputs in;
   const char *unmet;
   int by_switch;
   int by_ddi;
   const D3D12DDI_SHADER_MODEL highest =
      d3d12_caps_reported_shader_model(sw, &in, &unmet, &by_switch, &by_ddi,
                                 1);
   struct d3d12_caps_options_6_7 values;
   D3D12DDI_OPTIONS_DATA_0093 *data;

   (void)unmet;
   (void)by_switch;
   (void)by_ddi;
   caps_options_6_7_values(sw, highest, &in, &values);
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_OPTIONS_DATA_0093 *)pCaps->pData;
   data->AdvancedTextureOpsSupported =
      values.advanced_texture_ops ? TRUE : FALSE;
   data->WriteableMSAATexturesSupported =
      values.writeable_msaa_textures ? TRUE : FALSE;
   snprintf(summary, summary_size,
            "AdvancedTextureOpsSupported=%s WriteableMSAATexturesSupported=%s",
            values.advanced_texture_ops ? "TRUE" : "FALSE",
            values.writeable_msaa_textures ? "TRUE" : "FALSE");

   if (!values.advanced_texture_ops) {
      if (highest < D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093) {
         D3D12_LOG_ONCE(
            "1079 advanced texture ops below sm67",
            "pfnGetCaps: Type=1079 AdvancedTextureOpsSupported=FALSE: the D3D12 "
            "runtime requires shader model 6.7 for this field, the shader model "
            "is %s",
            d3d12_sm_rules_model_name_dotted(highest));
      } else if (!in.maintenance8) {
         D3D12_LOG_ONCE(
            "1079 advanced texture ops no maintenance8",
            "pfnGetCaps: Type=1079 AdvancedTextureOpsSupported=FALSE: the "
            "Vulkan driver does not enable maintenance8, which allows the "
            "variable-offset texture access this field covers");
      } else {
         D3D12_LOG_ONCE(
            "1079 advanced texture ops no relaxed cast",
            "pfnGetCaps: Type=1079 AdvancedTextureOpsSupported=FALSE: "
            "RelaxedFormatCastingSupported (type 1077) is answered FALSE, and "
            "the D3D12 specification treats relaxed format casting as a "
            "prerequisite for advanced texture operations");
      }
   }
   if (!values.writeable_msaa_textures) {
      if (highest < D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093) {
         D3D12_LOG_ONCE(
            "1079 writeable msaa below sm67",
            "pfnGetCaps: Type=1079 WriteableMSAATexturesSupported=FALSE: the "
            "D3D12 runtime requires shader model 6.7 for this field, the shader "
            "model is %s",
            d3d12_sm_rules_model_name_dotted(highest));
      } else if (!in.storage_image_multisample) {
         D3D12_LOG_ONCE(
            "1079 writeable msaa no storage image msaa",
            "pfnGetCaps: Type=1079 WriteableMSAATexturesSupported=FALSE: the "
            "Vulkan driver does not enable shaderStorageImageMultisample");
      } else if ((values.storage_image_sample_counts &
                  values.sampled_image_color_sample_counts) !=
                 values.sampled_image_color_sample_counts) {
         D3D12_LOG_ONCE(
            "1079 writeable msaa sample counts",
            "pfnGetCaps: Type=1079 WriteableMSAATexturesSupported=FALSE: the "
            "storage image sample counts 0x%x do not cover the color sample "
            "counts 0x%x, a multisampled texture the application can create "
            "may need an unordered access view",
            values.storage_image_sample_counts,
            values.sampled_image_color_sample_counts);
      } else {
         D3D12_LOG_ONCE(
            "1079 writeable msaa no advanced texture ops",
            "pfnGetCaps: Type=1079 WriteableMSAATexturesSupported=FALSE: "
            "AdvancedTextureOpsSupported is answered FALSE, and the D3D12 "
            "runtime rejects every pipeline state whose shader stores to an "
            "RWTexture2DMS: the compiler marks TextureStoreSample with the "
            "shader feature flags 0x40000000 (writeable MSAA textures) and "
            "0x20000000 (advanced texture ops)");
      }
   }
   return S_OK;
}

/* 1091（D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110，两个 BOOL）：起点顶点号与起点
 * 实例号之外的两项 6.8 能力。运行时只在最高档为 6.8 时查询这一类。
 * - ExtendedCommandInfoSupported：最高档不低于 6.8 时为真。
 * - SampleCmpGradientAndBiasSupported：最高档不低于 6.8，且 1079 的
 *   AdvancedTextureOpsSupported 为真时为真。
 * 最高档低于 6.8 时运行时不查，回答仍按规则填（两项为假）并写一行原因。 */
static HRESULT
caps_shader_model_6_8_options(const struct d3d12_caps_switch_state *sw,
                              const D3D12DDIARG_GETCAPS *pCaps,
                              char *summary, size_t summary_size)
{
   struct d3d12_sm_inputs in;
   const char *unmet;
   int by_switch;
   int by_ddi;
   const D3D12DDI_SHADER_MODEL highest =
      d3d12_caps_reported_shader_model(sw, &in, &unmet, &by_switch, &by_ddi,
                                 1);
   struct d3d12_caps_options_6_7 values;
   const int extended =
      highest >= D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
   int sample_cmp;
   D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110 *data;

   (void)unmet;
   (void)by_switch;
   (void)by_ddi;
   caps_options_6_7_values(sw, highest, &in, &values);
   sample_cmp = extended && values.advanced_texture_ops;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110 *)pCaps->pData;
   data->ExtendedCommandInfoSupported = extended ? TRUE : FALSE;
   data->SampleCmpGradientAndBiasSupported = sample_cmp ? TRUE : FALSE;
   snprintf(summary, summary_size,
            "ExtendedCommandInfoSupported=%s "
            "SampleCmpGradientAndBiasSupported=%s",
            extended ? "TRUE" : "FALSE", sample_cmp ? "TRUE" : "FALSE");

   if (!extended) {
      D3D12_LOG_ONCE(
         "1091 below sm68",
         "pfnGetCaps: Type=1091 ExtendedCommandInfoSupported=FALSE "
         "SampleCmpGradientAndBiasSupported=FALSE: the D3D12 runtime queries "
         "this type only at shader model 6.8 and above, the reported shader "
         "model is %s",
         d3d12_sm_rules_model_name_dotted(highest));
   } else if (!sample_cmp) {
      D3D12_LOG_ONCE(
         "1091 sample cmp without advanced texture ops",
         "pfnGetCaps: Type=1091 SampleCmpGradientAndBiasSupported=FALSE: the "
         "D3D12 runtime requires AdvancedTextureOpsSupported (type 1079) for "
         "this field, it is answered FALSE");
   }
   return S_OK;
}

/* ---- 其余类：清零回答或按输入回答 ------------------------------------------ */

/* 一节里各类的回答都是"不支持"：把 pData 按 DataSize 清零，摘要写一句固定说明。
 * 等级不要求、所属模块尚未实现的项都走这里；所属模块实现后改回答表里的一行。 */
static HRESULT
caps_answer_zeros(const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                  size_t summary_size, const char *note)
{
   memset(pCaps->pData, 0, pCaps->DataSize);
   snprintf(summary, summary_size, "%s", note);
   return S_OK;
}

/* 清零回答的缺省摘要：回答里没有需要逐字段说明的取值。 */
static HRESULT
caps_zero(const struct d3d12_caps_switch_state *sw,
          const D3D12DDIARG_GETCAPS *pCaps, char *summary,
          size_t summary_size)
{
   (void)sw;
   return caps_answer_zeros(pCaps, summary, summary_size,
                            "unsupported (zeros)");
}

/* 带节点号字段（结构里的 NodeIndex，不是 pInfo）的类型：与 pInfo 的节点号同一
 * 口径，本驱动只有一个节点，0 以外的取值写原因并返回 E_INVALIDARG。 */
static HRESULT
caps_check_node_field(const D3D12DDIARG_GETCAPS *pCaps, UINT node)
{
   char key[D3D12_TYPE_KEY_LEN];

   if (node == 0)
      return S_OK;
   d3d12_type_key_format(key, sizeof(key),
                         (unsigned long)pCaps->Type, ":node");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps: invalid argument: Type=%lu NodeIndex=%u, this "
                  "adapter has one node (0), return E_INVALIDARG (0x80070057)",
                  (unsigned long)pCaps->Type, node);
   return E_INVALIDARG;
}

/* 设备相关布局与交错的下标（pInfo）。本驱动报的个数为 0，运行时不会按个数查询；
 * 收到带下标的查询时写下标（同一类型只写第一次）后仍按 0 回答，返回值不变，与
 * 1074 的非法输入同一种做法。 */
static void
caps_note_index(const D3D12DDIARG_GETCAPS *pCaps, const char *what)
{
   char key[D3D12_TYPE_KEY_LEN];

   if (pCaps->pInfo == NULL)
      return;
   d3d12_type_key_format(key, sizeof(key),
                         (unsigned long)pCaps->Type, ":arg");
   D3D12_LOG_ONCE(key,
                  "pfnGetCaps: Type=%lu %s index=%u but the driver reports 0 "
                  "of them, answer zeros",
                  (unsigned long)pCaps->Type, what, *(const UINT *)pCaps->pInfo);
}

/* 1000 的 0001 版与 1060 的结构形式是同一回答，摘要共用一份。 */
#define CAPS_TEXTURE_LAYOUT_SUMMARY                                             "layouts=0 swizzles=0 row_major=FALSE 64KB_swizzle=FALSE"

/* 1000：回答全为 0——设备相关布局与交错的个数为 0，64KB 标准交错与行主序纹理
 * 都为假。第一版（12 字节）没有 SupportsRowMajorTexture 字段，0001 版（16 字节）
 * 起才有；两版都按 DataSize 清零，只有摘要不同。
 *
 * 行主序纹理报假的原因：这一位为真时，运行时在建设备时要求内核驱动在
 * DXGK_VIDMMCAPS 里报 CrossAdapterResourceTexture（运行时的校验串："Driver set
 * D3D12DDICAPS_TEXTURE_LAYOUT::SupportsRowMajorTexture but not
 * DXGK_VIDMMCAPS::CrossAdapterResourceTexture."），本项目的内核驱动只报
 * CrossAdapterResource。报真时 11_0 等级的建设备在查完 1060 之后以
 * DXGI_ERROR_DRIVER_INTERNAL_ERROR（0x887A0020）失败（开发板实测）。内核驱动报
 * 跨适配器纹理之后再改回真；行主序描述的核对与线性布局不受这一位影响。 */
static HRESULT
caps_texture_layout(const struct d3d12_caps_switch_state *sw,
                    const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                    size_t summary_size)
{
   (void)sw;
   return caps_answer_zeros(
      pCaps, summary, summary_size,
      pCaps->DataSize >= sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001)
         ? CAPS_TEXTURE_LAYOUT_SUMMARY
         : "layouts=0 swizzles=0 64KB_swizzle=FALSE (no row-major field in "
           "this version)");
}

/* 1001：设备相关交错的图案描述不支持（个数报 0，运行时不会按个数查询）。 */
static HRESULT
caps_swizzle_pattern(const struct d3d12_caps_switch_state *sw,
                     const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                     size_t summary_size)
{
   (void)sw;
   return caps_answer_zeros(pCaps, summary, summary_size,
                            "swizzle desc=0 (no device-dependent pattern)");
}

/* 1003：pInfo 是 {D3D12DDI_TL_ROW_MAJOR, D3D12DDI_FUNCTIONAL_UNIT} 两个 UINT
 * （d3d12umddi.h 的注释）。本驱动只回答行主序：两组子能力按 PanVK 线性图像的
 * 对齐回答（元素上限、基址对齐、行距对齐与片距对齐，取值见
 * d3d12_layout_rules.h 的 D3D12_LAYOUT_ROW_MAJOR_*），标志为 NONE。
 * 两个 SubCaps 填同一组取值：线性布局在三个功能单元上相同，运行时按 pInfo 的
 * 功能单元取哪一组都得到同一份回答 [推断]。pInfo 为空、布局不是行主序或功能
 * 单元超出枚举时写一行取值，回答不变。 */
static HRESULT
caps_texture_layout_sets(const struct d3d12_caps_switch_state *sw,
                         const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                         size_t summary_size)
{
   const UINT *info = (const UINT *)pCaps->pInfo;
   unsigned layout = info != NULL ? info[0] : 0;
   unsigned unit = info != NULL ? info[1] : 0;
   D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *caps =
      (D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *)pCaps->pData;
   char key[D3D12_TYPE_KEY_LEN];
   unsigned i;

   (void)sw;
   if (info == NULL || layout != D3D12DDI_TL_ROW_MAJOR ||
       unit > D3D12DDI_FUNCUNIT_COPY_DST) {
      d3d12_type_key_format(key, sizeof(key),
                            (unsigned long)pCaps->Type, ":arg");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: Type=%lu pInfo=%s layout=%u functional unit=%u "
                     "(only layout %u (row major) and units 0 to %u are "
                     "answered), answer the row-major subcaps",
                     (unsigned long)pCaps->Type, info ? "set" : "NULL", layout,
                     unit, (unsigned)D3D12DDI_TL_ROW_MAJOR,
                     (unsigned)D3D12DDI_FUNCUNIT_COPY_DST);
   }
   memset(pCaps->pData, 0, pCaps->DataSize);
   for (i = 0; i < D3D12_CAPS_N_ELEMENTS(caps->SubCaps); i++) {
      caps->SubCaps[i].MaxElementSize =
         (UINT16)D3D12_LAYOUT_ROW_MAJOR_MAX_ELEMENT_SIZE;
      caps->SubCaps[i].BaseOffsetAlignment =
         (UINT16)D3D12_LAYOUT_ROW_MAJOR_BASE_OFFSET_ALIGNMENT;
      caps->SubCaps[i].PitchAlignment =
         (UINT16)D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT;
      caps->SubCaps[i].DepthPitchAlignment =
         (UINT16)D3D12_LAYOUT_ROW_MAJOR_DEPTH_PITCH_ALIGNMENT;
   }
   caps->Flags = D3D12DDI_ROW_MAJOR_LAYOUT_FLAG_NONE;
   snprintf(summary, summary_size,
            "MaxElementSize=%u BaseOffsetAlignment=%u PitchAlignment=%u "
            "DepthPitchAlignment=%u flags=%u",
            (unsigned)D3D12_LAYOUT_ROW_MAJOR_MAX_ELEMENT_SIZE,
            (unsigned)D3D12_LAYOUT_ROW_MAJOR_BASE_OFFSET_ALIGNMENT,
            (unsigned)D3D12_LAYOUT_ROW_MAJOR_PITCH_ALIGNMENT,
            (unsigned)D3D12_LAYOUT_ROW_MAJOR_DEPTH_PITCH_ALIGNMENT,
            (unsigned)D3D12DDI_ROW_MAJOR_LAYOUT_FLAG_NONE);
   return S_OK;
}

/* 1010：pData 是 6 个交错图案（D3D12DDI_SWIZZLE_PATTERN），pInfo 是布局下标；
 * 本驱动报的布局个数为 0。 */
static HRESULT
caps_texture_layout1(const struct d3d12_caps_switch_state *sw,
                     const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                     size_t summary_size)
{
   (void)sw;
   caps_note_index(pCaps, "device-dependent layout");
   return caps_answer_zeros(pCaps, summary, summary_size,
                            "swizzle patterns=0");
}

/* 1057：受保护资源会话的支持标志报 0（NONE），入参是节点号。 */
static HRESULT
caps_protected_session_support(const struct d3d12_caps_switch_state *sw,
                               const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                               size_t summary_size)
{
   const D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030 *data =
      (const D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030 *)
         pCaps->pData;
   UINT node = data->NodeIndex;
   HRESULT hr = caps_check_node_field(pCaps, node);

   (void)sw;
   if (FAILED(hr))
      return hr;
   return caps_answer_zeros(pCaps, summary, summary_size, "Support=0 (NONE)");
}

/* 1060：头文件里这一类的两版载荷都收——20 字节的结构（布局与交错个数）与 72
 * 字节的 18 个交错图案（pInfo 是布局下标）。两版的回答都全为 0。结构形式与
 * 1000 的 0001 版同一回答：个数 0，64KB 标准交错、行主序纹理与可索引的交错
 * 图案都为假；行主序纹理报假的原因见 caps_texture_layout。运行时在 11_0 及以上
 * 等级建设备时查这一类的结构形式（开发板实测）。 */
static HRESULT
caps_texture_layout_0022(const struct d3d12_caps_switch_state *sw,
                         const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                         size_t summary_size)
{
   (void)sw;
   if (pCaps->DataSize == sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0026))
      return caps_answer_zeros(pCaps, summary, summary_size,
                               CAPS_TEXTURE_LAYOUT_SUMMARY);
   caps_note_index(pCaps, "device-dependent layout");
   return caps_answer_zeros(pCaps, summary, summary_size,
                            "swizzle patterns=0");
}

/* 1061：设备相关交错的图案描述，pInfo 是交错下标；本驱动报的交错个数为 0。 */
static HRESULT
caps_swizzle_pattern_0022(const struct d3d12_caps_switch_state *sw,
                          const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                          size_t summary_size)
{
   (void)sw;
   caps_note_index(pCaps, "device-dependent swizzle");
   return caps_answer_zeros(pCaps, summary, summary_size,
                            "swizzle desc=0");
}

/* 1068：元命令的查询。入参是命令的 GUID 与输入、输出数据的指针与大小；本驱动
 * 不支持元命令，输出数据的指针与大小报 0。GUID 写进摘要，开发板上据此看出运行
 * 时在问哪一个元命令。 */
static HRESULT
caps_query_meta_command(const struct d3d12_caps_switch_state *sw,
                        const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                        size_t summary_size)
{
   const D3D12DDICAPS_QUERY_META_COMMAND_CAPS_0061 *data =
      (const D3D12DDICAPS_QUERY_META_COMMAND_CAPS_0061 *)pCaps->pData;
   const GUID *id = &data->CommandId;

   (void)sw;
   snprintf(summary, summary_size,
            "output=0 CommandId=%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x"
            "%02x",
            (unsigned long)id->Data1, (unsigned)id->Data2, (unsigned)id->Data3,
            (unsigned)id->Data4[0], (unsigned)id->Data4[1],
            (unsigned)id->Data4[2], (unsigned)id->Data4[3],
            (unsigned)id->Data4[4], (unsigned)id->Data4[5],
            (unsigned)id->Data4[6], (unsigned)id->Data4[7]);
   memset(pCaps->pData, 0, pCaps->DataSize);
   return S_OK;
}

/* 1070：采样器反馈的层级。头文件对这一类只给枚举 D3D12DDI_SAMPLER_FEEDBACK_TIER，
 * 没有 pData 的结构，按该枚举（4 字节）回答；判定见 caps_sampler_feedback_tier，
 * 与 1006 的同一字段共用。报 0 时按缺的那一项写一行原因。 */
static HRESULT
caps_sampler_feedback(const struct d3d12_caps_switch_state *sw,
                      const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                      size_t summary_size)
{
   struct d3d12_caps_sfb_result res = d3d12_caps_sampler_feedback_tier(sw);
   D3D12DDI_SAMPLER_FEEDBACK_TIER *data =
      (D3D12DDI_SAMPLER_FEEDBACK_TIER *)pCaps->pData;

   memset(pCaps->pData, 0, pCaps->DataSize);
   *data = (D3D12DDI_SAMPLER_FEEDBACK_TIER)res.tier;
   snprintf(summary, summary_size, "SamplerFeedbackTier=%u (%s)", res.tier,
            res.tier != 0 ? "0_9" : "NOT_SUPPORTED");
   if (res.tier == 0)
      d3d12_caps_sampler_feedback_reason((unsigned)pCaps->Type, &res);
   return S_OK;
}

/* 1071：批量标记（batched markers）的回答取适配器能力判定的同一结论
 * （d3d12_caps_batched_markers：开关 RK_D3D12_MARKERS 打开，且内核 VERSION 载荷
 * 置历史缓冲能力位）。输出是 4 字节的 BOOL（DataSize 不是 4 时按大小规则拒绝，
 * 与改动前相同）。命令列表的建资源、pfnSetMarker 与提交一侧的带标记路径都按这
 * 一结论走，四处不会得出不同的答案。 */
static HRESULT
caps_batched_markers(const struct d3d12_caps_switch_state *sw,
                     const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                     size_t summary_size)
{
   const int supported = d3d12_caps_batched_markers(sw, sw->kernel_caps);

   memset(pCaps->pData, 0, pCaps->DataSize);
   *(BOOL *)pCaps->pData = supported ? TRUE : FALSE;
   snprintf(summary, summary_size, "SupportedBatchedMarkers=%s",
            supported ? "TRUE" : "FALSE");
   return S_OK;
}

/* 1072：受保护资源会话的类型的个数为 0，入参是节点号。 */
static HRESULT
caps_protected_type_count(const struct d3d12_caps_switch_state *sw,
                          const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                          size_t summary_size)
{
   const D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPE_COUNT_DATA_0074 *data =
      (const D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPE_COUNT_DATA_0074 *)
         pCaps->pData;
   UINT node = data->NodeIndex;
   HRESULT hr = caps_check_node_field(pCaps, node);

   (void)sw;
   if (FAILED(hr))
      return hr;
   return caps_answer_zeros(pCaps, summary, summary_size, "Count=0");
}

/* 1073：受保护资源会话的类型数组。入参是节点号、数组容量 Count 与数组指针
 * pTypes；本驱动没有类型可报，容量内一个也不写，Count 与指针随清零归 0。 */
static HRESULT
caps_protected_types(const struct d3d12_caps_switch_state *sw,
                     const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                     size_t summary_size)
{
   const D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPES_DATA_0074 *data =
      (const D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPES_DATA_0074 *)pCaps->pData;
   UINT node = data->NodeIndex;
   HRESULT hr = caps_check_node_field(pCaps, node);

   (void)sw;
   if (FAILED(hr))
      return hr;
   return caps_answer_zeros(pCaps, summary, summary_size, "types=0");
}

/* 1075：波级矩阵乘加不支持。入参是输入数据类型与 M、N 两个维度，写进摘要（同一
 * 类型只写第一次）；回答 Supported=FALSE，K、累加类型与波宽上下限都为 0。 */
static HRESULT
caps_wave_mma(const struct d3d12_caps_switch_state *sw,
              const D3D12DDIARG_GETCAPS *pCaps, char *summary,
              size_t summary_size)
{
   const D3D12DDI_WAVE_MMA_DATA_0103 *data =
      (const D3D12DDI_WAVE_MMA_DATA_0103 *)pCaps->pData;
   unsigned input = (unsigned)data->InputDataType;
   unsigned m = (unsigned)data->M;
   unsigned n = (unsigned)data->N;

   (void)sw;
   snprintf(summary, summary_size,
            "Supported=FALSE InputDataType=%u M=%u N=%u", input, m, n);
   memset(pCaps->pData, 0, pCaps->DataSize);
   return S_OK;
}

/* 1084：谓词（predication）不支持，按 BOOL 回答假。 */
static HRESULT
caps_predication(const struct d3d12_caps_switch_state *sw,
                 const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                 size_t summary_size)
{
   (void)sw;
   return caps_answer_zeros(pCaps, summary, summary_size, "Supported=FALSE");
}

/* 1085：放置资源的支持信息。入参是格式、资源类型、内存池、CPU 页属性与两个节点
 * 掩码，写进摘要（同一类型只写第一次）；本驱动不支持放置资源，回答
 * Supported=FALSE。 */
static HRESULT
caps_placed_resource(const struct d3d12_caps_switch_state *sw,
                     const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                     size_t summary_size)
{
   const D3D12DDI_FEATURE_DATA_PLACED_RESOURCE_SUPPORT_INFO_106 *data =
      (const D3D12DDI_FEATURE_DATA_PLACED_RESOURCE_SUPPORT_INFO_106 *)
         pCaps->pData;

   (void)sw;
   snprintf(summary, summary_size,
            "Supported=FALSE Format=%u Type=%u Pool=%u Page=%u nodes=%x/%x",
            (unsigned)data->Format, (unsigned)data->ResourceType,
            (unsigned)data->MemoryPool, (unsigned)data->CPUPageProperty,
            data->CreationNodeMask, data->VisibleNodeMask);
   memset(pCaps->pData, 0, pCaps->DataSize);
   return S_OK;
}

/* 1086：硬件复制不支持，按 BOOL 回答假。 */
static HRESULT
caps_hardware_copy(const struct d3d12_caps_switch_state *sw,
                   const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                   size_t summary_size)
{
   (void)sw;
   return caps_answer_zeros(pCaps, summary, summary_size, "Supported=FALSE");
}

/* 1087：重建到指定虚拟地址的层级报 1（TIER_1：可以按资源描述的
 * CreateAtVirtualAddress 建堆与缓冲）。这一层级在 DDI 0111 起才开放，本驱动报
 * 0110～0118：Agility 运行时选 0118，运行时会照着层级要求按地址重建；系统运行时
 * 选 0110，运行时自己按门槛返回 0。堆与缓冲的建立路径在 d3d12_memory_area.c 与
 * d3d12_heap.c；纹理不能按给定地址建，仍按规范拒绝。 */
static HRESULT
caps_options_0109(const struct d3d12_caps_switch_state *sw,
                  const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                  size_t summary_size)
{
   D3D12DDI_OPTIONS_DATA_0109 *data;

   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_OPTIONS_DATA_0109 *)pCaps->pData;
   data->RecreateAtTier = D3D12DDI_RECREATE_AT_TIER_1;
   snprintf(summary, summary_size, "RecreateAtTier=1 (TIER_1)");
   return S_OK;
}

/* 1088：间接执行的层级报 1_1。驱动收下三类动作签名（绘制、带索引绘制、派发），
 * 带状态参数的签名也在支持之列：根常量、三种根视图与递增常量按签名算出补丁表，
 * 交 PanVK 在 CPU 上逐条展开（模块文档 commands/dispatch-indirect/ 与
 * cmd-12x/indirect-state/）。层级 1.1 在 1.0 之上只多出递增常量一项，本驱动已经
 * 支持，因此报 1_1。头文件的取值只有 1_0（10）与 1_1（11），没有"不支持"的取值。 */
static HRESULT
caps_options_0110(const struct d3d12_caps_switch_state *sw,
                  const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                  size_t summary_size)
{
   D3D12DDI_OPTIONS_DATA_0110 *data;

   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_OPTIONS_DATA_0110 *)pCaps->pData;
   data->ExecuteIndirectTier = D3D12DDI_EXECUTE_INDIRECT_TIER_1_1;
   snprintf(summary, summary_size, "ExecuteIndirectTier=11 (1_1)");
   return S_OK;
}

/* 1089：紧密对齐的层级为 1（TIER_1，按 256 字节对齐缓冲）。 */
static HRESULT
caps_tight_alignment_tier(const struct d3d12_caps_switch_state *sw,
                          const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                          size_t summary_size)
{
   D3D12DDI_TIGHT_ALIGNMENT_TIER_DATA_0111 *data;

   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_TIGHT_ALIGNMENT_TIER_DATA_0111 *)pCaps->pData;
   data->SupportTier = D3D12DDI_TIGHT_ALIGNMENT_TIER_1;
   snprintf(summary, summary_size, "SupportTier=1 (TIER_1)");
   return S_OK;
}

/* 1090：GUID 纹理布局的层级为 0（NOT_SUPPORTED）。 */
static HRESULT
caps_guid_layout_tier(const struct d3d12_caps_switch_state *sw,
                      const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                      size_t summary_size)
{
   (void)sw;
   return caps_answer_zeros(pCaps, summary, summary_size,
                            "GuidTextureLayoutTier=0 (NOT_SUPPORTED)");
}

/* 1092：GUID 纹理布局的支持查询回假。入参的 pCreateResource 与 AllowedAccess
 * 只读，不随回答改写（回答只写输出的 GuidSupported，因此不按 DataSize 清零）。 */
static HRESULT
caps_guid_layout_support(const struct d3d12_caps_switch_state *sw,
                         const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                         size_t summary_size)
{
   D3D12DDI_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_DATA_0111 *data =
      (D3D12DDI_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_DATA_0111 *)pCaps->pData;

   (void)sw;
   data->GuidSupported = FALSE;
   snprintf(summary, summary_size, "GuidSupported=FALSE AllowedAccess=%u",
            (unsigned)data->AllowedAccess);
   return S_OK;
}

/* 1093：原生 GPU 栅栏的支持查询回假。结构只有一个输出的 BOOL，按 DataSize
 * 清零后写假。原生栅栏要 GPU 内核驱动支持硬件调度与原生栅栏，本驱动没有实现；
 * 0112 档的两个建栅栏入口因此只收监视栅栏，其余类型写原因拒绝（模块文档
 * rk3588gpu-win/docs/d3d12/loading/versions/design.md 的"0112 档的建栅栏入口"）。 */
static HRESULT
caps_native_fence_support(const struct d3d12_caps_switch_state *sw,
                          const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                          size_t summary_size)
{
   D3D12DDICAPS_NATIVE_FENCE_SUPPORT_DATA_0112 *data;

   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDICAPS_NATIVE_FENCE_SUPPORT_DATA_0112 *)pCaps->pData;
   data->NativeGpuFenceSupported = FALSE;
   snprintf(summary, summary_size, "NativeGpuFenceSupported=FALSE");
   return S_OK;
}

/* 1095（`D3D12DDICAPS_TYPE_OPTIONS_0118`）：着色器执行重排是否真的重排。
 * 结构 `D3D12DDI_OPTIONS_DATA_0118` 只有一个输出的 BOOL [SDK: um/d3d12umddi.h]；按 DataSize 清零后写假。本驱动的 GPU 没有
 * 着色器执行重排的排序队列，也不支持着色器模型 6.9 一级的这一项，因此报假：
 * 运行时不按重排规划管线（模块文档 rk3588gpu-win/docs/d3d12/advanced/）。 */
static HRESULT
caps_options_0118(const struct d3d12_caps_switch_state *sw,
                  const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                  size_t summary_size)
{
   D3D12DDI_OPTIONS_DATA_0118 *data;

   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_OPTIONS_DATA_0118 *)pCaps->pData;
   data->ShaderExecutionReorderingActuallyReorders = FALSE;
   snprintf(summary, summary_size,
            "ShaderExecutionReorderingActuallyReorders=FALSE");
   return S_OK;
}

/* 1094：应用特定的驱动状态的支持查询回真。结构只有一个输出的 BOOL，按 DataSize
 * 清零后写真。0113 档的三个表项交出 d3d12_app_state.h 的固定数据块与建设备时定下
 * 的状态（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）。本驱动不做"应用检测"，
 * 数据块不带工作区，回放时交回同一块即"采用"。 */
static HRESULT
caps_application_specific_driver_state(const struct d3d12_caps_switch_state *sw,
                                       const D3D12DDIARG_GETCAPS *pCaps,
                                       char *summary, size_t summary_size)
{
   D3D12DDI_FEATURE_DATA_APPLICATION_SPECIFIC_DRIVER_STATE_113 *data;

   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_FEATURE_DATA_APPLICATION_SPECIFIC_DRIVER_STATE_113 *)
      pCaps->pData;
   data->Supported = TRUE;
   snprintf(summary, summary_size, "Supported=TRUE");
   return S_OK;
}

/* 1080（D3D12DDI_OPTIONS_DATA_0098，一个 BOOL）：L1MemoryFullyCpuAccessible 报真，
 * 各驱动等级相同。这一位是运行时判断当前设备能不能建 GPU 上传堆
 * （D3D12_HEAP_TYPE_GPU_UPLOAD）的依据 [参考:
 * ext-src/DirectX-Specs/d3d/D3D12GPUUploadHeaps.md:98-101]。集成显卡上这一位恒为真，
 * 说明原文 "On integrated GPUs, L1MemoryFullyCpuAccessible is always true."
 * [参考: ext-src/DirectX-Specs/d3d/D3D12GPUUploadHeaps.md:105]。本适配器报 UMA 为真、
 * 缓存一致为假，运行时把 GPU 上传堆换算成 L0、写合并的堆 [参考:
 * ext-src/DirectX-Specs/d3d/D3D12GPUUploadHeaps.md:70-79]，与上传堆同形，本驱动的
 * 堆都能 CPU 映射、都有 GPU 地址，因此报真。开发者模式由运行时核对，驱动不读
 * [参考: ext-src/DirectX-Specs/d3d/D3D12GPUUploadHeaps.md:96]。 */
static HRESULT
caps_options_0098(const struct d3d12_caps_switch_state *sw,
                  const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                  size_t summary_size)
{
   D3D12DDI_OPTIONS_DATA_0098 *data;

   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_OPTIONS_DATA_0098 *)pCaps->pData;
   data->L1MemoryFullyCpuAccessible = TRUE;
   snprintf(summary, summary_size, "L1MemoryFullyCpuAccessible=TRUE");
   return S_OK;
}

/* 1081（D3D12DDI_OPTIONS_DATA_0101，一个 BOOL）：ComputeOnlyCustomHeapSupported
 * 报真。运行时只在最高等级是核心级或普通级的设备上查询这一类，并按回答决定
 * 默认堆以外的堆（上传堆、回读堆、自定义堆）上的缓冲能不能被 GPU 按地址访问：
 * 报假时它不调 pfnCheckResourceVirtualAddress，把这类缓冲的 GPU 地址记成 0
 * （应用经 GetGPUVirtualAddress 读到 0，根 CBV 无法指向上传堆缓冲），并拒绝在
 * 它们上面建 SRV 与 UAV。本驱动的堆不分种类，都是同一种导入的显存，CPU 能映射
 * 的堆同样带 GPU 地址，缓冲的地址一律是堆地址加偏移（模块文档
 * memory/buffers/design.md 的"地址怎样交给运行时"），因此报真。 */
static HRESULT
caps_options_0101(const struct d3d12_caps_switch_state *sw,
                  const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                  size_t summary_size)
{
   D3D12DDI_OPTIONS_DATA_0101 *data;

   (void)sw;
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_OPTIONS_DATA_0101 *)pCaps->pData;
   data->ComputeOnlyCustomHeapSupported = TRUE;
   snprintf(summary, summary_size, "ComputeOnlyCustomHeapSupported=TRUE");
   return S_OK;
}

/* 适配器硬件事实里的 GPU 架构号。没有硬件事实时为 0（没有任何架构的表值）。 */
static unsigned
caps_hw_arch(const struct d3d12_caps_switch_state *sw)
{
   return sw->hw.valid ? d3d12_arch_from_gpu_id(sw->hw.gpu_id) : 0;
}

void
d3d12_caps_0102_values(const struct d3d12_caps_switch_state *sw,
                 struct d3d12_caps_0102_values *out)
{
   out->arch = caps_hw_arch(sw);
   out->sample_counts_no_outputs =
      d3d12_fsc_no_attachment_sample_counts(out->arch);
   out->max_samplers = D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS;
   out->max_samplers_with_static =
      D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS_WITH_STATIC;
   out->max_views = D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS;
}

/* 1082（D3D12DDI_OPTIONS_DATA_0102，四个 UINT）。三个堆上限与内部绑定布局的
 * 个数、描述符堆的建堆上限是同一组常量（d3d12_bind_layout.h），各等级回答相同：
 * - 采样器堆：D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS（4080）。
 * - 根签名带静态采样器时的采样器堆：
 *   D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS_WITH_STATIC（2048）。
 * - 视图描述符堆：D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS（1000000），绑定层级 1
 *   的上限。
 * 无输出渲染支持的采样数按架构号取（caps_0102_values）：架构 10 报 0x1d，
 * 其余架构报 0 并写一行原因。
 *
 * 运行时（D3D12Core.dll）收下回答后立即核对，不满足时建设备回
 * DXGI_ERROR_DRIVER_INTERNAL_ERROR（0x887A0020，[SDK: shared/winerror.h]）
 * 并销毁设备，不调驱动的任何入口，驱动日志里没有错误行。判定写在 d3d12_caps_options_0102_runtime_reject
 * （d3d12_caps_rules.h）；回答不满足本驱动等级的判定时，这里写一行原因。 */
static HRESULT
caps_options_0102(const struct d3d12_caps_switch_state *sw,
                  const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                  size_t summary_size)
{
   D3D12DDI_OPTIONS_DATA_0102 *data;
   struct d3d12_caps_0102_values values;
   const char *reject;

   d3d12_caps_0102_values(sw, &values);
   memset(pCaps->pData, 0, pCaps->DataSize);
   data = (D3D12DDI_OPTIONS_DATA_0102 *)pCaps->pData;
   data->SupportedSampleCountsWithNoOutputs =
      values.sample_counts_no_outputs;
   data->MaxSamplerDescriptorHeapSize = values.max_samplers;
   data->MaxSamplerDescriptorHeapSizeWithStaticSamplers =
      values.max_samplers_with_static;
   data->MaxViewDescriptorHeapSize = values.max_views;
   snprintf(summary, summary_size,
            "samplers=%u static_samplers=%u views=%u samples_no_out=%u",
            data->MaxSamplerDescriptorHeapSize,
            data->MaxSamplerDescriptorHeapSizeWithStaticSamplers,
            data->MaxViewDescriptorHeapSize,
            data->SupportedSampleCountsWithNoOutputs);

   /* 架构号不是 10 时这一位按 0 回答：没有实测的采样数，不把猜的值报给运行时。
    * 从 11_1 起运行时要求含 1、4、8、16 四个采样数，答 0 时那一档无法创建设备。 */
   if (data->SupportedSampleCountsWithNoOutputs == 0) {
      D3D12_LOG_ONCE("1082 no-output samples",
                     "pfnGetCaps: Type=1082 SupportedSampleCountsWithNoOutputs=0: "
                     "hw.valid=%d arch=%u, this driver has no measured sample "
                     "counts for rendering without attachments (architecture 10 "
                     "reports 0x1d); the runtime requires 1, 4, 8 and 16 from "
                     "feature level 11_1",
                     sw->hw.valid ? 1 : 0, values.arch);
   }

   reject = d3d12_caps_options_0102_runtime_reject(
      (unsigned)sw->level, data->SupportedSampleCountsWithNoOutputs,
      data->MaxSamplerDescriptorHeapSize,
      data->MaxSamplerDescriptorHeapSizeWithStaticSamplers,
      data->MaxViewDescriptorHeapSize);
   if (reject != NULL) {
      D3D12_LOG_ONCE("1082 runtime reject",
                     "pfnGetCaps: Type=1082 answer %s does not pass the D3D12 "
                     "runtime check for driver level %s: %s; the runtime "
                     "fails device creation with "
                     "DXGI_ERROR_DRIVER_INTERNAL_ERROR (0x887a0020)",
                     summary, d3d12_caps_level_name((unsigned)sw->level),
                     reject);
   }
   return S_OK;
}

/* 1066：本适配器是不是只计算变体。缺省为假（显示适配器，D3D11 图形可用）；
 * RK_D3D12_COMPUTE_ONLY=1 时为真。头文件没有写这一类的数据结构，按 BOOL 回答。 */
static HRESULT
caps_adapter_compute_only(const struct d3d12_caps_switch_state *sw,
                          const D3D12DDIARG_GETCAPS *pCaps, char *summary,
                          size_t summary_size)
{
   BOOL compute_only = sw->compute_only ? TRUE : FALSE;

   memset(pCaps->pData, 0, pCaps->DataSize);
   *(BOOL *)pCaps->pData = compute_only;
   snprintf(summary, summary_size, "compute_only=%s",
            compute_only ? "TRUE" : "FALSE");
   return S_OK;
}

/* ---- 回答表 ---------------------------------------------------------------- */

/* 各类型在头文件里的每一版结构大小（按类型升序排列，一行一类）。同一大小出现
 * 两次时按先出现的版本写，回答写的字段各版位置相同（上面的断言）。 */
static const UINT caps_sizes_memory_architecture[] = {
   sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS),
   sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041),
};

static const UINT caps_sizes_shader[] = {
   sizeof(D3D12DDI_SHADER_CAPS_0003),
   sizeof(D3D12DDI_SHADER_CAPS_0012),
   sizeof(D3D12DDI_SHADER_CAPS_0015),
   sizeof(D3D12DDI_SHADER_CAPS_0042),
   sizeof(D3D12DDI_SHADER_CAPS_0082),
   sizeof(D3D12DDI_SHADER_CAPS_0084),
};

static const UINT caps_sizes_pipeline_support[] = {
   sizeof(D3D12DDI_3DPIPELINELEVEL),
};

static const UINT caps_sizes_shader_models[] = {
   sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011),
};

static const UINT caps_sizes_compute_only[] = {
   sizeof(BOOL),
};

static const UINT caps_sizes_pipeline_support1[] = {
   sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081),
};

static const UINT caps_sizes_texture_layout[] = {
   sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS),
   sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001),
};

static const UINT caps_sizes_swizzle_pattern[] = {
   sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0003),
   sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0004),
};

static const UINT caps_sizes_texture_layout_sets[] = {
   sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS),
};

static const UINT caps_sizes_texture_layout1[] = {
   sizeof(D3D12DDI_SWIZZLE_PATTERN) * 6,
};

static const UINT caps_sizes_protected_session_support[] = {
   sizeof(D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030),
};

/* 1060 的两版载荷：布局与交错的个数（结构），以及 18 个交错图案（数组）。 */
static const UINT caps_sizes_texture_layout_0022[] = {
   sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0026),
   sizeof(D3D12DDI_SWIZZLE_PATTERN) * 6 * 3,
};

static const UINT caps_sizes_swizzle_pattern_0022[] = {
   sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0022),
};

static const UINT caps_sizes_query_meta_command[] = {
   sizeof(D3D12DDICAPS_QUERY_META_COMMAND_CAPS_0061),
};

static const UINT caps_sizes_sampler_feedback[] = {
   sizeof(D3D12DDI_SAMPLER_FEEDBACK_TIER),
};

static const UINT caps_sizes_batched_markers[] = {
   sizeof(BOOL),
};

static const UINT caps_sizes_protected_type_count[] = {
   sizeof(D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPE_COUNT_DATA_0074),
};

static const UINT caps_sizes_protected_types[] = {
   sizeof(D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPES_DATA_0074),
};

static const UINT caps_sizes_wave_mma[] = {
   sizeof(D3D12DDI_WAVE_MMA_DATA_0103),
};

static const UINT caps_sizes_options_0090[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0090),
};

static const UINT caps_sizes_options_0091[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0091),
};

static const UINT caps_sizes_options_0093[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0093),
};

static const UINT caps_sizes_options_0098[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0098),
};

static const UINT caps_sizes_options_0101[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0101),
};

static const UINT caps_sizes_options_0102[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0102),
};

static const UINT caps_sizes_predication[] = {
   sizeof(D3D12DDI_FEATURE_DATA_PREDICATION_106),
};

static const UINT caps_sizes_placed_resource[] = {
   sizeof(D3D12DDI_FEATURE_DATA_PLACED_RESOURCE_SUPPORT_INFO_106),
};

static const UINT caps_sizes_hardware_copy[] = {
   sizeof(D3D12DDI_FEATURE_DATA_HARDWARE_COPY_106),
};

static const UINT caps_sizes_options_0109[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0109),
};

static const UINT caps_sizes_options_0110[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0110),
};

static const UINT caps_sizes_shader_model_6_8[] = {
   sizeof(D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110),
};

static const UINT caps_sizes_tight_alignment_tier[] = {
   sizeof(D3D12DDI_TIGHT_ALIGNMENT_TIER_DATA_0111),
};

static const UINT caps_sizes_guid_layout_tier[] = {
   sizeof(D3D12DDI_GUID_TEXTURE_LAYOUT_TIER_DATA_0111),
};

static const UINT caps_sizes_guid_layout_support[] = {
   sizeof(D3D12DDI_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_DATA_0111),
};

static const UINT caps_sizes_native_fence_support[] = {
   sizeof(D3D12DDICAPS_NATIVE_FENCE_SUPPORT_DATA_0112),
};

static const UINT caps_sizes_application_specific_driver_state[] = {
   sizeof(D3D12DDI_FEATURE_DATA_APPLICATION_SPECIFIC_DRIVER_STATE_113),
};

static const UINT caps_sizes_options_0118[] = {
   sizeof(D3D12DDI_OPTIONS_DATA_0118),
};

static const struct d3d12_caps_entry d3d12_caps_answers[] = {
   { D3D12DDICAPS_TYPE_TEXTURE_LAYOUT, caps_sizes_texture_layout,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_texture_layout), caps_texture_layout },
   { D3D12DDICAPS_TYPE_SWIZZLE_PATTERN, caps_sizes_swizzle_pattern,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_swizzle_pattern), caps_swizzle_pattern },
   { D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, caps_sizes_memory_architecture,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_memory_architecture),
     caps_memory_architecture },
   { D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS, caps_sizes_texture_layout_sets,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_texture_layout_sets),
     caps_texture_layout_sets },
   { D3D12DDICAPS_TYPE_SHADER, caps_sizes_shader,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_shader), caps_shader },
   { D3D12DDICAPS_TYPE_3DPIPELINESUPPORT,
     caps_sizes_pipeline_support, D3D12_CAPS_N_ELEMENTS(caps_sizes_pipeline_support),
     caps_3dpipelinesupport },
   { D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1, caps_sizes_texture_layout1,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_texture_layout1), caps_texture_layout1 },
   { D3D12DDICAPS_TYPE_0011_SHADER_MODELS, caps_sizes_shader_models,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_shader_models), caps_shader_models },
   { D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT,
     caps_sizes_protected_session_support,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_protected_session_support),
     caps_protected_session_support },
   { D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, caps_sizes_texture_layout_0022,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_texture_layout_0022),
     caps_texture_layout_0022 },
   { D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN, caps_sizes_swizzle_pattern_0022,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_swizzle_pattern_0022),
     caps_swizzle_pattern_0022 },
   { D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY, caps_sizes_compute_only,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_compute_only),
     caps_adapter_compute_only },
   { D3D12DDICAPS_TYPE_QUERY_META_COMMAND_CAPS_0061,
     caps_sizes_query_meta_command,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_query_meta_command),
     caps_query_meta_command },
   { D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073, caps_sizes_sampler_feedback,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_sampler_feedback), caps_sampler_feedback },
   { D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS,
     caps_sizes_batched_markers,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_batched_markers), caps_batched_markers },
   { D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT,
     caps_sizes_protected_type_count,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_protected_type_count),
     caps_protected_type_count },
   { D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPES,
     caps_sizes_protected_types,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_protected_types), caps_protected_types },
   { D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1,
     caps_sizes_pipeline_support1,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_pipeline_support1),
     caps_3dpipelinesupport1 },
   { D3D12DDICAPS_TYPE_0103_WAVE_MMA, caps_sizes_wave_mma,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_wave_mma), caps_wave_mma },
   { D3D12DDICAPS_TYPE_OPTIONS_0090, caps_sizes_options_0090,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options_0090), caps_options_0090 },
   { D3D12DDICAPS_TYPE_OPTIONS_0091, caps_sizes_options_0091,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options_0091), caps_zero },
   { D3D12DDICAPS_TYPE_OPTIONS_0093, caps_sizes_options_0093,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options_0093), caps_options_0093 },
   { D3D12DDICAPS_TYPE_OPTIONS_0098, caps_sizes_options_0098,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options_0098), caps_options_0098 },
   { D3D12DDICAPS_TYPE_OPTIONS_0101, caps_sizes_options_0101,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options_0101), caps_options_0101 },
   { D3D12DDICAPS_TYPE_OPTIONS_0102, caps_sizes_options_0102,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options_0102), caps_options_0102 },
   { D3D12DDI_FEATURE_D3D12_PREDICATION_106, caps_sizes_predication,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_predication), caps_predication },
   { D3D12DDI_FEATURE_PLACED_RESOURCE_SUPPORT_INFO_106,
     caps_sizes_placed_resource,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_placed_resource), caps_placed_resource },
   { D3D12DDI_FEATURE_HARDWARE_COPY_106, caps_sizes_hardware_copy,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_hardware_copy), caps_hardware_copy },
   { D3D12DDICAPS_TYPE_OPTIONS_0109, caps_sizes_options_0109,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options_0109), caps_options_0109 },
   { D3D12DDICAPS_TYPE_OPTIONS_0110, caps_sizes_options_0110,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options_0110), caps_options_0110 },
   { D3D12DDICAPS_TYPE_TIGHT_ALIGNMENT_TIER_0111,
     caps_sizes_tight_alignment_tier,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_tight_alignment_tier),
     caps_tight_alignment_tier },
   { D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_TIER_0111,
     caps_sizes_guid_layout_tier,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_guid_layout_tier), caps_guid_layout_tier },
   { D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_0111,
     caps_sizes_guid_layout_support,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_guid_layout_support),
     caps_guid_layout_support },
   { D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110, caps_sizes_shader_model_6_8,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_shader_model_6_8),
     caps_shader_model_6_8_options },
   { D3D12DDICAPS_TYPE_0112_NATIVE_FENCE_SUPPORT,
     caps_sizes_native_fence_support,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_native_fence_support),
     caps_native_fence_support },
   { D3D12DDI_APPLICATION_SPECIFIC_DRIVER_STATE_113,
     caps_sizes_application_specific_driver_state,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_application_specific_driver_state),
     caps_application_specific_driver_state },
   { D3D12DDICAPS_TYPE_OPTIONS_0118, caps_sizes_options_0118,
     D3D12_CAPS_N_ELEMENTS(caps_sizes_options_0118), caps_options_0118 },
};

/* 头文件在枚举里注明已移到视频能力（D3D12DDI_CAPS_TYPE_VIDEO）的四类：适配器能力
 * 表里不再回答，返回 E_NOTIMPL 并写一行原因（同一类型只写第一次）。 */
static int
caps_moved_to_video(D3D12DDICAPS_TYPE type)
{
   switch (type) {
   case D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_SUPPORT:
   case D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_COUNT:
   case D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_SUPPORT:
   case D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_TRANSFORM_SUPPORT:
      return 1;
   default:
      return 0;
   }
}

static const struct d3d12_caps_entry *
d3d12_caps_find(D3D12DDICAPS_TYPE type)
{
   size_t i;

#ifndef NDEBUG
   {
      static int checked;

      if (!checked) {
         size_t a;
         size_t b;

         checked = 1;
         for (a = 0; a < D3D12_CAPS_N_ELEMENTS(d3d12_caps_answers); a++) {
            for (b = a + 1; b < D3D12_CAPS_N_ELEMENTS(d3d12_caps_answers); b++)
               assert(d3d12_caps_answers[a].type != d3d12_caps_answers[b].type);
            for (b = 0; b < d3d12_caps_options_answers_count; b++)
               assert(d3d12_caps_answers[a].type !=
                      d3d12_caps_options_answers[b].type);
         }
         for (a = 0; a < d3d12_caps_options_answers_count; a++) {
            for (b = a + 1; b < d3d12_caps_options_answers_count; b++)
               assert(d3d12_caps_options_answers[a].type !=
                      d3d12_caps_options_answers[b].type);
         }
      }
   }
#endif

   for (i = 0; i < D3D12_CAPS_N_ELEMENTS(d3d12_caps_answers); i++) {
      if (d3d12_caps_answers[i].type == type)
         return &d3d12_caps_answers[i];
   }
   for (i = 0; i < d3d12_caps_options_answers_count; i++) {
      if (d3d12_caps_options_answers[i].type == type)
         return &d3d12_caps_options_answers[i];
   }
   return NULL;
}

/* DataSize 是不是该类型在回答表里列出的某一版结构大小。 */
static int
caps_size_accepted(const struct d3d12_caps_entry *entry, UINT data_size)
{
   unsigned i;

   for (i = 0; i < entry->data_size_count; i++) {
      if (entry->data_sizes[i] == data_size)
         return 1;
   }
   return 0;
}

/* 可收的大小写成逗号分隔的列表，供错误行使用。 */
static void
caps_sizes_text(const struct d3d12_caps_entry *entry, char *out,
                size_t out_size)
{
   size_t used = 0;
   unsigned i;

   out[0] = '\0';
   for (i = 0; i < entry->data_size_count && used < out_size; i++) {
      int n = snprintf(out + used, out_size - used, i == 0 ? "%u" : ",%u",
                       (unsigned)entry->data_sizes[i]);

      if (n < 0 || (size_t)n >= out_size - used)
         break;
      used += (size_t)n;
   }
}

/* ---- pfnGetCaps 的实现 ----------------------------------------------------- */

HRESULT
d3d12_caps_get(const struct d3d12_caps_switch_state *sw,
               const D3D12DDIARG_GETCAPS *pCaps)
{
   const struct d3d12_caps_entry *entry;
   struct d3d12_caps_switch_state defaults;
   char summary[D3D12_CAPS_SUMMARY_MAX];
   const size_t summary_size = caps_test_summary_size != 0
                                  ? caps_test_summary_size
                                  : D3D12_CAPS_SUMMARY_MAX;
   char accepted[96];
   char key[D3D12_TYPE_KEY_LEN];
   unsigned long type;
   const char *pdata_text;
   HRESULT hr;

   if (sw == NULL) {
      d3d12_caps_default_state(&defaults);
      sw = &defaults;
   }
   if (pCaps == NULL) {
      D3D12_LOG_ONCE("null pCaps",
                     "pfnGetCaps: invalid argument: pCaps is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   type = (unsigned long)pCaps->Type;
   pdata_text = pCaps->pData ? "non-NULL" : "NULL";
   if (caps_moved_to_video(pCaps->Type)) {
      d3d12_type_key_format(key, sizeof(key), type, ":video");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: Type=%lu DataSize=%u pData=%s is deprecated "
                     "in the WDK header and moved to the video caps "
                     "(D3D12DDI_CAPS_TYPE_VIDEO), not answered here, return "
                     "E_NOTIMPL (0x80004001)",
                     type, (unsigned)pCaps->DataSize, pdata_text);
      d3d12_log_verbose("pfnGetCaps: Type=%lu DataSize=%u pData=%s, "
                        "ret=0x%08x (moved to video caps)",
                        type, (unsigned)pCaps->DataSize, pdata_text,
                        (unsigned)E_NOTIMPL);
      return E_NOTIMPL;
   }
   entry = d3d12_caps_find(pCaps->Type);
   if (entry == NULL) {
      d3d12_type_key_format(key, sizeof(key), type, ":unsupported");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: unsupported Type=%lu DataSize=%u "
                     "pData=%s (not in the answer table), return E_NOTIMPL "
                     "(0x80004001)",
                     type, (unsigned)pCaps->DataSize, pdata_text);
      d3d12_log_verbose("pfnGetCaps: Type=%lu DataSize=%u pData=%s, "
                        "ret=0x%08x (unsupported)",
                        type, (unsigned)pCaps->DataSize, pdata_text,
                        (unsigned)E_NOTIMPL);
      return E_NOTIMPL;
   }

   if (pCaps->pData == NULL ||
       !caps_size_accepted(entry, pCaps->DataSize)) {
      caps_sizes_text(entry, accepted, sizeof(accepted));
      d3d12_type_key_format(key, sizeof(key), type, ":invalid");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: invalid argument: Type=%lu DataSize=%u "
                     "pData=%s (accepted DataSize=%s), return E_INVALIDARG "
                     "(0x80070057)",
                     type, (unsigned)pCaps->DataSize, pdata_text, accepted);
      d3d12_log_verbose("pfnGetCaps: Type=%lu DataSize=%u pData=%s, "
                        "ret=0x%08x (size or pointer)",
                        type, (unsigned)pCaps->DataSize, pdata_text,
                        (unsigned)E_INVALIDARG);
      return E_INVALIDARG;
   }

   summary[0] = '\0';
   hr = entry->answer(sw, pCaps, summary, summary_size);
   if (FAILED(hr)) {
      d3d12_type_key_format(key, sizeof(key), type, ":failed");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: answer failed, Type=%lu DataSize=%u "
                     "hr=0x%08x",
                     type, (unsigned)pCaps->DataSize, (unsigned)hr);
   } else {
      d3d12_type_key_format(key, sizeof(key), type, ":answer");
      D3D12_LOG_ONCE(key,
                     "pfnGetCaps: Type=%lu DataSize=%u answer=%s", type,
                     (unsigned)pCaps->DataSize, summary);
      /* 摘要写满了缓冲：回答函数写到第 summary_size - 1 个字符为止，其后可能还
       * 有字段没写进来。只写一行原因，pData 的回答不受影响。 */
      if (strlen(summary) == summary_size - 1) {
         d3d12_type_key_format(key, sizeof(key), type, ":truncated");
         D3D12_LOG_ONCE(key,
                        "pfnGetCaps: Type=%lu DataSize=%u: the answer summary "
                        "filled the %u-byte summary buffer, the answer summary "
                        "may be truncated; the fields written to pData are not "
                        "affected",
                        type, (unsigned)pCaps->DataSize,
                        (unsigned)summary_size);
      }
   }
   d3d12_log_verbose("pfnGetCaps: Type=%lu DataSize=%u pData=%s, ret=0x%08x "
                     "answer=\"%s\"",
                     type, (unsigned)pCaps->DataSize, pdata_text,
                     (unsigned)hr, summary);
   return hr;
}
