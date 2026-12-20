/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 能力回答的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_caps.c（静态库 d3d12umd_fe，DLL 与本测试都链接它）、
 * d3d12_caps_rules.h 与 d3d12_fl_rules.h 的纯函数。用例与模块文档
 * rk3588gpu-win/docs/d3d12/loading/caps/ 的回答表、开关表、日志行与
 * rk3588gpu-win/docs/d3d12/loading/feature-level-11-1/ 的检查表逐条对应：
 *   1. 两个实验开关的纯判定：RK_D3D12_LEVEL 取未设、core、generic、11_0、11_1、
 *      12_0、CORE、11_2、空串、0；RK_D3D12_COMPUTE_ONLY 取未设、0、1、2、空串、
 *      true。只有文档列出的取值被认出，其它按缺省且写一行原因；未设时记"没有
 *      上限"。
 *   1b. 最终等级与判定行：开关与只计算开关的各种组合下，最终等级是逐项判定的
 *      最高档、开关上限与 1_0_CORE 三者取最小；硬件事实取开发板实测的 G610 与
 *      hw.valid=0；每档一行与最终一行按原文核对，同一适配器开两次写两组。逐项
 *      最高档是 11_1（12_0 停在平铺资源层级 2）。打开适配器时只写这四行：各能力
 *      的原因行（含 1006 的层级 3 原因行）由回答路径按最终等级写——最终等级 11_1
 *      时绑定层级报 3、没有原因行，11_0 时第一次查 1006 写一次停在 featureLevel
 *      11_1 的原因、再查不多写。
 *   1c. 判定输入与回答同源：开关未设、11_1、12_0 三种快照下，判定输入的各项与
 *      1006、1082、1060、1004、1012、1066 的回答逐项相等（绑定层级取回答值 3，
 *      强制采样数路径按架构号 10 与后端表的入口为真）。
 *   2. 读开关的两条来源：单测钩子（不读这台电脑的环境变量）与真实环境变量
 *      （SetEnvironmentVariableA 设好再读，读完恢复原值）。
 *   3. 1007：逐项判定后的 11_1（未设开关）、核心级、普通级、开关 11_0 与开关取
 *      未知值（按核心级回答）五种回答；DataSize 取 0、3、8 与 pData 为空各返回
 *      E_INVALIDARG，行内写出可收的大小；开发板实测的 DataSize=4、pInfo=NULL 按
 *      原样输入。
 *   4. 1074：输入等级取头文件里的全部取值（1、2、10～14）与 0、3、99，驱动等级
 *      取逐项判定的 11_1、普通级与开关取未知值（按核心级回答）；输出不高于输入，
 *      非法输入按驱动等级回答并写一行取值；开发板实测
 *      的 DataSize=8、pInfo=NULL 按原样输入。
 *   5. 1066：DataSize 取 4、1、8，pData 为空一次；缺省为假、"1" 为真。
 *   6. 1002：两版结构（12、20 字节）各一次，UMA 为真；IOCoherent 按实体架构
 *      （arm64 为假，与开发板实测一致；x86/amd64 为真，amd64 运行时的要求）；
 *      CacheCoherent 与两个序列化层级为 0 或假；节点号 0 与 1；不对的大小；
 *      x86/amd64 实体的偏离回答写一行原因。
 *   7. 1004：六版结构（20、36、40、44、60、64 字节）各一次，逐字段核对最低精
 *      度、类型化 UAV 的附加格式、波操作、波宽、64 位整数、原生 16 位与 0082 起
 *      的两项 64 位原子；同一名字段在六版里取同一值；开发板实测的 Type=1004、
 *      DataSize=64 按原样输入；类型化资源的 64 位原子在 6.9 报真、摘要写
 *      AtomicInt64OnTypedResource=TRUE、不写原因行，描述符堆资源的一位在
 *      6.9 报真（调两次），截到 6.5 时报假并写一行原因；不对的大小；总通道数按
 *      适配器私有信息的核掩码（1 核、开发板实测的 0x50005、16 核、0）与没有硬件
 *      事实两种情况回答。
 *   8. 1005：分块延迟渲染为真；不对的大小。
 *   9. 1006：十七版结构各一次，资源绑定层级由纯函数判定（缺省核心级回答 2，
 *      见第 25c 组）、资源堆层级为 2、
 *      CrossNodeSharingTier 为 0（只有一个节点，第一次回答写一行原因），
 *      OutputMergerLogicOp 按适配器的架构号回答（架构 10 为 TRUE，见第 24c 组），
 *      CopyQueueTimestampQueriesSupported 在 0031 及以后按驱动等级回答（核心级
 *      与普通级为假并写一行原因，11_0 与 11_1 为真），
 *      WriteBufferImmediateQueueFlags 在 0032 及以后为 0x77（3D、COMPUTE、COPY
 *      与三类视频），ViewInstancingTier 在 0033 及以后为 1（架构 10、开关打开、
 *      6.9），RenderPassTier 在 0053 及以后为 1（缺省支持），其余字节为 0；
 *      不对的大小；绑定层级按适配器私有信息的 GPU 号（开发板实测 0xa8670005 与
 *      v12、v13、架构 9、架构 7 的型号号）与没有硬件事实两种情况回答；
 *      ProgrammableSamplePositionsTier 在 0027 及以后为 0 并写一行原因（硬件
 *      光栅化不按采样位置表取点），不含该字段的 28、32 字节两版不写出界；
 *      DepthBoundsTestSupported 在 0025 及以后（28 字节处）为真、摘要串末尾加
 *      DepthBoundsTest=TRUE，28 字节的最小版（_0003）没有这一项；
 *      EnhancedBarriersSupported 在 0089 版（开发板实测的 124 字节）为真并写一行
 *      说明，前版 0086（120 字节）不含这个字段，其后的字节不动、摘要串不提它。
 *      WriteBufferImmediateQueueFlags 的视频三位按三类"已实现"取值回答（覆盖
 *      三个常量）：三类都未实现为开发板实测的 0x7 并每类一行原因，只开
 *      一类只多那一位，三类都已实现为 0x77。
 *  9f. 1006 的 RaytracingTier：回答由 d3d12_caps_rt_for_adapter 合成，后端报告
 *      光追管线时回答 1.1，后端不报告时一律 0（RK_VK_RT=0、架构号小于 10、没有
 *      硬件事实三种依据各一例）；PanVK 的光追开关判定（"0" 关、未设与其他取值开）
 *      一表；环境里设已删去的测试开关（名字见用例里的 ignored_rt_switch）为 "0"、
 *      "1_1"、"on" 时回答仍是 1.1、也不写关于它的行（不再读取）；1006 在 _0054（72 字节）与 _0089（124 字节）上按回答
 *      合成，同一大小的两种回答只有这一项不同；回答 0 时第一次回答按依据写一行
 *      原因。
 *  10. 1009：每资源 32 位（PanVK 缓冲上限与地址堆放不下更大的单个资源）；节点号
 *      0 与 1；不对的大小。
 *  11. 1012：最高一档按 d3d12_sm_rules.h 的判定算出（架构 10 的表值得 6.9，没有
 *      条件名），本驱动报告 DDI 构建号 118，列表是 5.1 与 6.0～6.9 十一项，摘要不写
 *      capped_by、不写"停在某一档"的原因行；个数与数组两路回答（数组为空时只回个数、
 *      容量不足时只写容量内的项而计数仍是 11），指针在清零后放回；
 *      pNumShaderModelsSupported 为空一次；不对的大小；没有硬件事实与架构号不在
 *      10、12、13 里时按 6.0 回答（两项）并写一行原因；回答按运行时的两次调用
 *      取出后过运行时的三条核对（有 5.1、有正式版模型、不跳档），核对本身先用
 *      已知结果的列表验一遍（只报 6.0 的旧回答在开发板上被拒，这里同样判拒）。
 *  11c. 6.9 与 DDI 构建号：缺省输入（表值到 6.9），用单测钩子只换构建号：110 时
 *      1012 截到 6.8（十项、capped_by=DDI build 0118、原因行调两次只写一次），118
 *      时十一项（到 6.9）；6.9 且 Native16BitOps 被 RK_D3D12_SM_FALSE 置假时 1004
 *      的自检写一行原因、回答照旧；判定输入去掉长向量且 shaderImageInt64Atomics
 *      置假时 1004 的 AtomicInt64OnTypedResource 在 6.8 也为假，写一行"GPU 不支持"
 *      的原因（连查两次仍一行），强制置真也为假。
 *  12. 1013、1059、1062、1067、1069：清零回答（1059 另核节点号）。
 *  13. 1000、1001、1003、1010、1060、1061：纹理布局与交错的两代类型，各版结构
 *      大小都收，回答全为 0；1003 的 pInfo 是 {行主序, 功能单元}，1010、1060
 *      （数组形式）、1061 的 pInfo 是下标，个数为 0 时写下标后仍按 0 回答。
 *  14. 1057、1072、1073：入参在结构里的 NodeIndex，节点 0 收入、1 拒绝。
 *  15. 1068、1075、1085：带输入的类，回答不支持；入参（GUID、矩阵维度、格式与
 *      内存池）写进关键行。
 *  16. 1071、1078、1084、1086、1087：清零回答（1070 的采样器反馈层级归用例
 *      16i；1088 报 1_1，见用例 16c；1081 报真，见用例 16d；1080 报真，见用例
 *      16h）。1077 的可转换格式
 *      报假、置真各一次；1079 的两项按最高档、maintenance8、可转换格式与两个
 *      采样数掩码回答（现状、可转换格式置真、截到 6.6、存储图像只报 1 倍四种；
 *      可写多重采样纹理另以高级纹理操作为前提），为假的一项写一行原因；1091
 *      的两项按最高档与高级纹理操作回答（6.9 现状、可转换格式置真、截到 6.7
 *      三种）。
 *  16i. 1070 与 1006 的采样器反馈层级：本适配器的可编程采样位置层级是 0，1070
 *      的 DataSize=4 返回 0 并写可编程采样位置的原因行、3 与 8 拒绝；1006 的 _0073
 *      （100 字节，写入这一项）与 _0089（开发板实测的 124 字节）在 96 字节处写 0
 *      并写同一原因一次，_0025（32 字节）不写；后端不报 shaderInt64 与着色器
 *      模型截到 6.4 两种情况返回 0 并各写各自的原因（这两条排在可编程采样位置之前）。
 *  17. 1058、1063、1064、1065：头文件注明已移到视频能力，返回 E_NOTIMPL 并写一行
 *      原因，同一类型只写一次。
 *  18. 49 类全表：逐类按其结构与大小查询一次，返回值与关键行的摘要与
 *      design.md 的回答表逐项相同。
 *  19. 表外取值逐项一次；表外类型连续输入 1,000 次只写 1 行、汇总计 1000。
 *  20. 分派：表外类型返回 E_NOTIMPL 且按类型只写一次；pCaps 为空；开关快照为空。
 *  21. 日志：每类第一次回答写一行关键行；详细开关打开时每次写一行详细行。
 *  22. 原因键：49 类能力各取 4 种后缀、带节点号的 6 类与带输入的 5 类各取一次、
 *      移到视频的 4 类各取一次、29 种表类型各取一次，写进同一块栈上缓冲交给
 *      日志：每个键写一行，再交一遍不多写，汇总各计 x2。
 *  23. 开发板实测的查询序列（x64 实体到 1002 为止，arm64 实体续 1003、1059、1082）的 Type 与 DataSize
 *      按原样逐类输入，全部收下并返回 S_OK；1002 的四个字段按开发板上的回答核对
 *      （x86/amd64 实体的 IOCoherent 为真，见第 6 组）。
 *  24. 1006 的视口号与层号输出能力（
 *      VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation）：
 *      架构 10 且几何着色器开关打开时字段为 TRUE、摘要含 =TRUE、另写一行
 *      =TRUE: 的说明（GPU 号、架构号与 PanVK 报出的三项）；开关关闭、架构 12 与
 *      没有硬件事实时字段为 FALSE，各写一行原因（片段 RK_VK_GS=0、arch 12、
 *      hw.valid=0），同一原因连查两次只写一行；纯函数核开关原文（NULL、"0"、
 *      "1"、off）与五种适配器输入的 supported 与 basis。
 *  24c. 1006 的 OutputMergerLogicOp：架构 10 为 TRUE 并写一行说明，28 与 124 两版
 *      都写这一字段（偏移 20）；架构 12 与没有硬件事实为 FALSE，各写一行原因，
 *      同一原因连查两次只写一行；纯函数核三种依据。
 *  25. 回答摘要的缓冲：1006 在开发板实测的 DataSize=124 下摘要完整，11_0 级与
 *      核心级的末尾逻辑运算都是 TRUE（几何着色器开关不影响这一项），最长的一种
 *      382 字节；报真时的说明行只写一次；把缓冲长度临时设成 192 字节时写一行
 *      截断原因、连查两次只写一行，pData 的回答不受影响；全部用例（覆盖回答表里
 *      每个类型的每一版 DataSize）没有一条截断原因行。
 *  25b. 1006 的两个层级：RenderPassTier 缺省 1；RK_D3D12_RPASS="0" 时 0 并写一行
 *      原因（开关名与取值）。ViewInstancingTier 按架构 10、RK_VK_GS 与报出的最高
 *      着色器模型回答：缺省 1 并写一行说明；RK_VK_GS=0、架构 9 或 12、
 *      RK_D3D12_SM_MAX 截到 6.0 时各 0 并写一行原因。同一开关快照下扩展特性 10
 *      的报不报与 RenderPassTier != 0 相同（开关两种取值各一遍）。
 *  25c. 1006 的资源绑定层级：纯函数按设计次序判 1、2、3（nullDescriptor、11_1 与
 *      其余条件各一条）；按架构号的表值取 PanVK 报告（三项每阶段上限 1,048,576），
 *      架构 10、12、13 三份相同，9 与 7 没有表值；1006 在开发板实测的 124 与 28
 *      两版上回答 2 并写一行停在 featureLevel 11_1 的原因（连查两次只写一行）；
 *      内部设备没有启用 nullDescriptor 时回答 1，原有原因行不变，不写层级 3 的
 *      原因行。
 *  27. 1006 的 TiledResourcesTier：开发板的 G610 上按层级判定答 1（核心级、11_0
 *      与 11_1 三种等级，层级 2 停在带状态的缓冲读，不满足的条件逐项列出，mip 尾
 *      写出 B 表项），开关只向下截断："0" 返回 0 且摘要不含这一项，"1"、"2"、"3"
 *      返回 1，"-1"、"foo"、"01" 返回 0 并写一行原因；没有硬件事实、架构 7 与
 *      RK_VK_SPARSE=0 返回 0，原因各不相同；同一原因只写一次；逐项判定的 12_0 一项
 *      取同一回答。含 SRVOnlyTiledResourceTier3 的版本（_0052 及以后）这一位为
 *      假，_0003 版不写出界。其余用例在开关 "0" 下运行（回答与没有平铺资源时
 *      相同）。
 *  28. 1006 的 TiledResourcesTier 不超过 2：判定层级经单测钩子换成 0、1、2 时原样
 *      回答，换成 3 时回答 2；判定达到 2 时写一行三维平铺不报的原因（连查两次只
 *      写一次），判定为 0、1 时不写；SRVOnlyTiledResourceTier3 一律为假。
 *
 * 输入说明：开发板实测值按原样输入——开发板上 d3d12probe -device 的
 * 完整 Type 序列（1074 的 DataSize=8 与输入等级 14、1006 的 124、1077～1081、
 * 1013、1087、1088、1004 的 64、1012 的 16 两次、1005、1062、1067 的 4、1002 的
 * 20，arm64 实体续 1003 的 20、1059 的 4、1082 的 16；1002 与 1059 的节点号为
 * 0，1003 的 pInfo 是 {行主序, 功能单元 0}）；1074 的 DataSize=8、pInfo=NULL，
 * 1007 的 DataSize=4、pInfo=NULL，1004 的 DataSize=64、pInfo=NULL。等级枚举按
 * d3d12umddi.h 的全部取值逐个输入，另加头文件没有的 0、3、99。1003 的
 * DataSize=20 与 1002 一样是开发板上的实测大小；表外取值按单测要求逐项
 * 输入。日志全程走输出钩子（d3d12_log_set_sink），不写真实日志文件；两个开关用
 * "只供单测"的输入钩子，真实环境变量只在第 2 组、1004 那组与 1012 那组里设置
 * 并恢复。
 */
// 文档：D12-LOAD-CAPS

#include "d3d12_bind_layout.h"
#include "d3d12_caps.h"
#include "d3d12_fsc_rules.h"
#include "d3d12_log.h"
#include "d3d12_sm_rules.h"
#include "d3d12_tile_rules.h"
#include "d3d12_video_caps.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

#define SM_ERR_66                                                            \
   "Drivers that expose AtomicInt64OnTypedResource, "                       \
   "AtomicInt64OnGroupShared, AtomicInt64OnDescriptorHeapResource, "        \
   "DerivativesInMeshAndAmplificationShaders or WaveMMATier must expose "   \
   "shader model 6.6."
#define SM_ERR_62_NATIVE                                                     \
   "Drivers that support Native16BitOps must expose shader model 6.2."
#define SM_ERR_RT_11                                                         \
   "Drivers that support raytracing tier 1.1 must expose shader model 6.5."

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_log_test.c）。
 * 另累计截断原因行的条数，不随 sink_reset 清零：全部用例覆盖了回答表里每个类型
 * 的每一版 DataSize（见"用例 18"与各类型的分组），这个计数在主函数的末尾核对。 */
static char sink_buf[256 * 1024];
static size_t sink_len;
static int truncation_lines;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (strstr(line, "the answer summary may be truncated") != NULL)
      truncation_lines++;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   /* 清掉上一组的首字节：没有新行时，strstr 不会读到旧内容。 */
   sink_buf[0] = '\0';
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* 1012 回答行：DataSize 是 D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 的 sizeof，
 * 结构里两个指针，32 位下比 64 位小。期望按 sizeof 生成，值随架构取：开发板
 * 的 64 位运行时给 16，32 位的 8 是按同一份头文件推算的 [推断]。 */
static void
sm_models_line(char *line, size_t size)
{
   snprintf(line, size,
            "Type=1012 DataSize=%u "
            "answer=models=5_1,6_0,6_1,6_2,6_3,6_4,6_5,6_6,6_7,6_8,6_9 "
            "count=11",
            (unsigned)sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011));
}

/* 开关判定结果的一份，按文本构造；纯函数不读系统。硬件事实取开发板实测的
 * GPU 号 0xa8670005 与核掩码 0x50005（打开适配器时内核报的值）。开关原文先清零，
 * 只填本用例关心的两项，其余各项按"未设"（判定只读 level、compute_only 与
 * markers，但清零让未用的字段有确定值）。 */
static struct d3d12_caps_switch_state
decide(const char *level, const char *compute_only)
{
   struct d3d12_caps_switches in;
   struct d3d12_caps_switch_state out;

   memset(&out, 0, sizeof(out));
   memset(&in, 0, sizeof(in));
   in.level = level;
   in.compute_only = compute_only;
   d3d12_caps_switches_decide(&in, &out);
   out.hw.valid = 1;
   out.hw.gpu_id = 0xa8670005u;
   out.hw.shader_present = 0x50005u;
   return out;
}

/* 适配器打开之后的一份快照：开关、开发板实测的硬件事实与逐项判定的最终等级。
 * 次序与 OpenAdapter12 相同（读开关、填 hw、算最终等级），判定会写四行日志，
 * 调用方要核对日志时先 sink_reset。 */
static struct d3d12_caps_switch_state
adapter_state(const char *level, const char *compute_only)
{
   struct d3d12_caps_switch_state out = decide(level, compute_only);

   d3d12_caps_level_decide(&out);
   return out;
}

/* 同上，但没有硬件事实（hw.valid=0，旧的内核驱动或设备尚未启动）：逐项判定停在
 * graphics_stages。 */
static struct d3d12_caps_switch_state
adapter_state_no_hw(const char *level, const char *compute_only)
{
   struct d3d12_caps_switch_state out = decide(level, compute_only);

   out.hw.valid = 0;
   out.hw.gpu_id = 0;
   out.hw.shader_present = 0;
   d3d12_caps_level_decide(&out);
   return out;
}

/* 关掉 PanVK 光追开关的一份快照：适配器回答的光线追踪层级是 0。着色模型的用例把最高
 * 档截到 6.5 以下，而层级 1.1 要求着色器模型 6.5（d3d12_sm_rules.h 的运行时核对），
 * 这些用例按层级 0 核字段；层级 1.1 的联动在 case_sm_capability_switches 末尾单核。 */
static struct d3d12_caps_switch_state
sm_state(void)
{
   struct d3d12_caps_switch_state out = decide("core", NULL);

   out.rt_pipeline_off = 1;
   return out;
}

/* 入参的一份：类型、输出缓冲与大小，pInfo 留给调用方。 */
static D3D12DDIARG_GETCAPS
make_caps(D3D12DDICAPS_TYPE type, void *pData, UINT data_size)
{
   D3D12DDIARG_GETCAPS caps;

   memset(&caps, 0, sizeof(caps));
   caps.Type = type;
   caps.pData = pData;
   caps.DataSize = data_size;
   return caps;
}

/* [from, to) 的字节是否全为 0：核对"只写非零字段"。 */
static int
bytes_are_zero(const unsigned char *p, size_t from, size_t to)
{
   size_t i;

   for (i = from; i < to; i++) {
      if (p[i] != 0)
         return 0;
   }
   return 1;
}

/* 1006 回答里 RenderPassTier 之后的两个字段：该字段本身为 1（缺省支持渲染通道），
 * 紧跟其后的 RaytracingTier 是适配器回答的光线追踪层级——本用例的硬件事实是开发板
 * 实测的架构 10、PanVK 的光追开关打开，回答 12；再往后到 upper 的字节为 0。upper
 * 不超过 RaytracingTier 的起点时这一版没有该字段，按全 0 核对。 */
static void
check_render_pass_and_rt(const unsigned char *p, size_t rp_off, size_t upper)
{
   const size_t rt_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0054, RaytracingTier);
   const size_t rt_end = rt_off + sizeof(D3D12DDI_RAYTRACING_TIER);

   CHECK(p[rp_off] == 1);
   if (upper <= rt_off) {
      CHECK(bytes_are_zero(p, rp_off + sizeof(D3D12DDI_RENDER_PASS_TIER),
                           upper));
      return;
   }
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0054 *)p)->RaytracingTier ==
         D3D12DDI_RAYTRACING_TIER_1_2);
   if (upper > rt_end)
      CHECK(bytes_are_zero(p, rt_end, upper));
}

/* 1006 的 MeshShaderTier 在 _0073 版起的 92 字节处。单测按网格开关打开、架构 10、
 * 最高档 6.9 回答，取值是 TIER_1（10）。 */
#define OPTIONS_MESH_OFF 92u

/* 1006 的 _0073 版起采样器反馈层级之后（100 字节起）的 4 字节字段逐个核对：
 * 全范围层号（104，_0081 版起）与网格图元统计含剔除图元（116，_0086 版起）在
 * 网格层级 1 时为 1，其余字段为 0。from、to 按 4 字节对齐；to 不超过本次查询的
 * DataSize，结构里没有的字段因此不在核对范围内。 */
static int
options_mesh_tail_ok(const unsigned char *p, size_t from, size_t to)
{
   const size_t full_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0081,
               MeshShaderSupportsFullRangeRenderTargetArrayIndex);
   const size_t culled_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0086,
               MSPrimitivesPipelineStatisticIncludesCulledPrimitives);
   size_t o;

   for (o = from; o < to; o += 4) {
      unsigned char expected = 0;

      if (o == full_off || o == culled_off)
         expected = 1;
      if (p[o] != expected || !bytes_are_zero(p, o + 1, o + 4))
         return 0;
   }
   return 1;
}

/* [from, to) 的字节是否全为 value：核对"结构之外的字节保持预填值"。 */
static int
bytes_are_value(const unsigned char *p, size_t from, size_t to,
                unsigned char value)
{
   size_t i;

   for (i = from; i < to; i++) {
      if (p[i] != value)
         return 0;
   }
   return 1;
}

#define N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))

/* 用例 1：两个开关的纯判定（reference.md"开关"表的取值与缺省）。 */
static void
case_switch_pure(void)
{
   static const struct {
      const char *text;
      enum d3d12_caps_level level;
      int known;
      int set;
   } levels[] = {
      { NULL, D3D12_CAPS_LEVEL_11_0, 1, 0 },
      { "core", D3D12_CAPS_LEVEL_1_0_CORE, 1, 1 },
      { "generic", D3D12_CAPS_LEVEL_1_0_GENERIC, 1, 1 },
      { "11_0", D3D12_CAPS_LEVEL_11_0, 1, 1 },
      { "11_1", D3D12_CAPS_LEVEL_11_0, 0, 1 },
      { "12_0", D3D12_CAPS_LEVEL_11_0, 0, 1 },
      { "CORE", D3D12_CAPS_LEVEL_11_0, 0, 1 },
      { "11_2", D3D12_CAPS_LEVEL_11_0, 0, 1 },
      { "", D3D12_CAPS_LEVEL_11_0, 0, 1 },
      { "0", D3D12_CAPS_LEVEL_11_0, 0, 1 },
   };
   static const struct {
      const char *text;
      int compute_only;
      int known;
   } computes[] = {
      { NULL, 0, 1 },
      { "0", 0, 1 },
      { "1", 1, 1 },
      { "2", 0, 0 },
      { "", 0, 0 },
      { "true", 0, 0 },
   };
   size_t i;

   for (i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
      struct d3d12_caps_switch_state s = decide(levels[i].text, NULL);

      CHECK(s.level == levels[i].level);
      CHECK(s.level_known == levels[i].known);
      CHECK(s.level_set == levels[i].set);
      /* 开关原文另存一份，最终等级那一行写它；未设时为空串。 */
      CHECK(strcmp(s.level_text, levels[i].text != NULL ? levels[i].text : "") ==
            0);
   }
   for (i = 0; i < sizeof(computes) / sizeof(computes[0]); i++) {
      struct d3d12_caps_switch_state s = decide("core", computes[i].text);

      CHECK(s.compute_only == computes[i].compute_only);
      CHECK(s.compute_only_known == computes[i].known);
   }
   /* 开关同时给出：各自的取值互不影响。 */
   {
      struct d3d12_caps_switch_state s = decide("generic", "1");

      CHECK(s.level == D3D12_CAPS_LEVEL_1_0_GENERIC);
      CHECK(s.level_set == 1);
      CHECK(s.compute_only == 1);
   }

   /* 第 C 节的 28 组：RK_D3D12_LEVEL 七种取值 × 两处关闭文件 × 2，逐组核等级、
    * 来源串与"不认识"标志（期望值按来源串的规则算出）。 */
   {
      static const char *const envs[] = {
         NULL, "core", "generic", "11_0", "11_1", "CORE", ""
      };
      static const char *const env_sources[] = {
         NULL, "env RK_D3D12_LEVEL=core", "env RK_D3D12_LEVEL=generic",
         NULL, NULL, NULL, NULL
      };
      size_t e, ff, dd;

      for (e = 0; e < sizeof(envs) / sizeof(envs[0]); e++) {
         for (ff = 0; ff < 2; ff++) {
            for (dd = 0; dd < 2; dd++) {
               enum d3d12_caps_level want = D3D12_CAPS_LEVEL_11_0;
               const char *want_source = "default";
               int want_known =
                  !(envs[e] != NULL && (strcmp(envs[e], "11_1") == 0 ||
                                        strcmp(envs[e], "CORE") == 0 ||
                                        strcmp(envs[e], "") == 0));
               const char *source;
               int known;
               enum d3d12_caps_level got =
                  d3d12_caps_level_cap(envs[e], (int)ff, (int)dd, &source,
                                       &known);

               if (env_sources[e] != NULL) {
                  want = strcmp(env_sources[e], "env RK_D3D12_LEVEL=core")
                            ? D3D12_CAPS_LEVEL_1_0_GENERIC
                            : D3D12_CAPS_LEVEL_1_0_CORE;
                  want_source = env_sources[e];
               }
               if ((ff || dd) && want > D3D12_CAPS_LEVEL_1_0_CORE) {
                  want = D3D12_CAPS_LEVEL_1_0_CORE;
                  want_source = ff
                                   ? "file C:\\rock5t\\rk_d3d12_fl11_off.txt"
                                   : "file <dll dir>\\rk_d3d12_fl11_off.txt";
               }
               CHECK(got == want);
               CHECK(known == want_known);
               CHECK(strcmp(source, want_source) == 0);
            }
         }
      }
   }
}

/* 用例 2：读开关。钩子路径不碰这台电脑的环境变量；真实环境变量路径设好再
 * 读、读完恢复原值。 */
static void
case_switch_read(void)
{
   static const struct d3d12_caps_switches bad = {
      "CORE", "true", NULL, NULL, NULL
   };
   static const struct d3d12_caps_switches good = {
      "generic", "1", NULL, NULL, NULL
   };
   static const struct d3d12_caps_switches sm_good = {
      NULL, NULL, "6_2", "Native16BitOps", NULL
   };
   static const struct d3d12_caps_switches sm_bad = {
      NULL, NULL, "7_0", "foo", "all"
   };
   struct d3d12_caps_switch_state s;
   char old_level[1024];
   char old_compute[1024];
   DWORD n_level, n_compute;
   int had_level, had_compute;

   /* 钩子路径：取值与纯判定一致，非法值各写一行原因。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_caps_set_test_switches(&good);
   d3d12_caps_read_switches(&s);
   CHECK(s.level == D3D12_CAPS_LEVEL_1_0_GENERIC);
   CHECK(s.level_known == 1);
   CHECK(s.level_set == 1);
   CHECK(s.compute_only == 1);
   CHECK(s.compute_only_known == 1);
   CHECK(strcmp(s.level_source, "env RK_D3D12_LEVEL=generic") == 0);

   d3d12_caps_set_test_switches(&bad);
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_caps_read_switches(&s);
   /* 钩子路径不读两处关闭文件：未认出的取值按不设处理，上限停在缺省 11_0。 */
   CHECK(s.level == D3D12_CAPS_LEVEL_11_0);
   CHECK(s.level_known == 0);
   CHECK(s.level_set == 1);
   CHECK(s.compute_only == 0);
   CHECK(s.compute_only_known == 0);
   CHECK(strcmp(s.level_source, "default") == 0);
   CHECK(sink_count("caps switch: RK_D3D12_LEVEL=\"CORE\"") == 1);
   CHECK(sink_contains("ignored (accepted: core, generic, 11_0; the level "
                       "stays 11_0)"));
   CHECK(sink_count("caps switch: RK_D3D12_COMPUTE_ONLY=\"true\"") == 1);
   /* 再读一次：同一原因不再写行。 */
   d3d12_caps_read_switches(&s);
   CHECK(sink_count("caps switch: RK_D3D12_LEVEL=") == 1);
   CHECK(sink_count("caps switch: RK_D3D12_COMPUTE_ONLY=") == 1);

   /* 三个着色器模型诊断开关：每次打开适配器写生效行，未知值只写第一次。 */
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_caps_set_test_switches(&sm_good);
   d3d12_caps_read_switches(&s);
   CHECK(s.sm_max == D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042);
   CHECK(s.sm_max_known == 1);
   CHECK(s.sm_false == D3D12_SM_FIELD_NATIVE16);
   CHECK(s.sm_false_known == 1);
   CHECK(s.sm_true == 0);
   CHECK(s.sm_true_known == 1);
   CHECK(sink_count("caps switch: RK_D3D12_SM_MAX=6_2 is a diagnostic switch") ==
         1);
   CHECK(sink_count("caps switch: RK_D3D12_SM_FALSE=Native16BitOps is a "
                    "diagnostic switch") == 1);
   d3d12_caps_read_switches(&s);
   CHECK(sink_count("caps switch: RK_D3D12_SM_MAX=6_2 is a diagnostic switch") ==
         2);
   CHECK(sink_count("caps switch: RK_D3D12_SM_FALSE=Native16BitOps is a "
                    "diagnostic switch") == 2);

   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_caps_set_test_switches(&sm_bad);
   d3d12_caps_read_switches(&s);
   CHECK(s.sm_max == 0);
   CHECK(s.sm_max_known == 0);
   CHECK(s.sm_false == 0);
   CHECK(s.sm_false_known == 0);
   CHECK(s.sm_true == D3D12_SM_FIELD_ALL);
   CHECK(s.sm_true_known == 1);
   d3d12_caps_read_switches(&s);
   CHECK(sink_count("caps switch: RK_D3D12_SM_MAX=\"7_0\": unknown value, no "
                    "cap (accepted: 6_0, 6_1, 6_2, 6_3, 6_4, 6_5, 6_6, 6_7, "
                    "6_8, 6_9)") == 1);
   CHECK(sink_count("caps switch: RK_D3D12_SM_FALSE=\"foo\": unknown field "
                    "name") == 1);
   CHECK(sink_count("unknown") == 2);
   d3d12_caps_set_test_switches(NULL);

   /* 真实环境变量路径：设成 generic、1，读完恢复。 */
   n_level = GetEnvironmentVariableA("RK_D3D12_LEVEL", old_level,
                                     sizeof(old_level));
   had_level = n_level > 0 && n_level < sizeof(old_level);
   n_compute = GetEnvironmentVariableA("RK_D3D12_COMPUTE_ONLY", old_compute,
                                       sizeof(old_compute));
   had_compute = n_compute > 0 && n_compute < sizeof(old_compute);
   CHECK(SetEnvironmentVariableA("RK_D3D12_LEVEL", "generic") != 0);
   CHECK(SetEnvironmentVariableA("RK_D3D12_COMPUTE_ONLY", "1") != 0);

   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_caps_read_switches(&s);
   CHECK(s.level == D3D12_CAPS_LEVEL_1_0_GENERIC);
   CHECK(s.level_set == 1);
   CHECK(s.compute_only == 1);
   CHECK(strcmp(s.level_source, "env RK_D3D12_LEVEL=generic") == 0);

   CHECK(SetEnvironmentVariableA("RK_D3D12_LEVEL", "11_0") != 0);
   d3d12_caps_read_switches(&s);
   /* 开关值等于缺省：等级仍是 11_0，来源串按脚本的语义仍写 default。 */
   CHECK(s.level == D3D12_CAPS_LEVEL_11_0);
   CHECK(s.level_known == 1);
   CHECK(strcmp(s.level_source, "default") == 0);

   /* 未认出的取值：按不设处理，上限停在缺省 11_0（未认出的取值不放宽）；
    * 原因行只写第一次。 */
   CHECK(SetEnvironmentVariableA("RK_D3D12_LEVEL", "11_2") != 0);
   d3d12_log_reset_for_test();
   sink_reset();
   d3d12_caps_read_switches(&s);
   CHECK(s.level == D3D12_CAPS_LEVEL_11_0);
   CHECK(s.level_known == 0);
   CHECK(strcmp(s.level_source, "default") == 0);
   CHECK(sink_count("caps switch: RK_D3D12_LEVEL=\"11_2\"") == 1);
   CHECK(sink_contains("(accepted: core, generic, 11_0; the level stays 11_0)"));
   d3d12_caps_read_switches(&s);
   CHECK(sink_count("caps switch: RK_D3D12_LEVEL=\"11_2\"") == 1);

   CHECK(SetEnvironmentVariableA("RK_D3D12_LEVEL",
                                 had_level ? old_level : NULL) != 0);
   CHECK(SetEnvironmentVariableA("RK_D3D12_COMPUTE_ONLY",
                                 had_compute ? old_compute : NULL) != 0);
}

/* 用例 2b：标记开关与内核历史缓冲能力位。纯函数逐个输入原文（未设、"1"、"0" 与
 * 四个认不出的取值）。合成判定按开发板实测的能力位：11-26 的 kmtprobe histbuf 读到
 * 0x20（历史缓冲位，rk3588gpu-win/docs/kmd/diagnostics/perf-data/testing.md），0xE0 另含
 * RKGPU_CAP_KMD_CPU_EVENT 与 RKGPU_CAP_SHARE_BACKING_STORE 两位
 * （driver/rk3588gpu_uapi.h），0xC0 没有历史缓冲位，0 是 VERSION 查询失败或旧内核。 */
static void
case_markers_switch(void)
{
   static const struct {
      const char *text;
      int markers;
      int known;
   } texts[] = {
      { NULL, 1, 1 },
      { "1", 1, 1 },
      { "0", 0, 1 },
      { "", 1, 0 },
      { "yes", 1, 0 },
      { "00", 1, 0 },
      { " 0", 1, 0 },
   };
   static const struct {
      int markers;
      uint64_t kernel_caps;
      int want;
   } combos[] = {
      { 1, 0x20ull, 1 },
      { 1, 0xE0ull, 1 },
      { 1, 0xC0ull, 0 },
      { 1, 0x0ull, 0 },
      { 0, 0x20ull, 0 },
   };
   struct d3d12_caps_switch_state s;
   struct d3d12_caps_switches in;
   size_t i;

   for (i = 0; i < N_ELEMENTS(texts); i++) {
      int known;

      CHECK(d3d12_caps_markers_from_text(texts[i].text, &known) ==
            texts[i].markers);
      CHECK(known == texts[i].known);
   }
   for (i = 0; i < N_ELEMENTS(combos); i++) {
      struct d3d12_caps_switch_state st;

      memset(&st, 0, sizeof(st));
      st.markers = combos[i].markers;
      CHECK(d3d12_caps_batched_markers(&st, combos[i].kernel_caps) ==
            combos[i].want);
   }

   /* 读开关：钩子路径按原文判定，认不出的取值按打开处理并写一行原因。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(&in, 0, sizeof(in));
   in.markers = "0";
   d3d12_caps_set_test_switches(&in);
   d3d12_caps_read_switches(&s);
   CHECK(s.markers == 0);
   CHECK(s.markers_known == 1);

   memset(&in, 0, sizeof(in));
   in.markers = "yes";
   d3d12_caps_set_test_switches(&in);
   d3d12_caps_read_switches(&s);
   CHECK(s.markers == 1);
   CHECK(s.markers_known == 0);
   /* 未设：缺省打开，且是已认出的取值。 */
   memset(&in, 0, sizeof(in));
   d3d12_caps_set_test_switches(&in);
   d3d12_caps_read_switches(&s);
   CHECK(s.markers == 1);
   CHECK(s.markers_known == 1);
   CHECK(sink_count("caps switch: RK_D3D12_MARKERS=\"yes\": unknown value, "
                    "use 1 (accepted: 0, 1)") == 1);
   /* 再以同一个认不出的取值读一次：同一原因不再写行。 */
   memset(&in, 0, sizeof(in));
   in.markers = "yes";
   d3d12_caps_set_test_switches(&in);
   d3d12_caps_read_switches(&s);
   CHECK(sink_count("caps switch: RK_D3D12_MARKERS=") == 1);
   d3d12_caps_set_test_switches(NULL);
}

/* 用例 1b：最终等级与判定行。开关取文档列出的取值与未认出的取值，只计算开关取
 * "0"、"1"；硬件事实取开发板实测的 G610（架构 10、GPU 号 0xa8670005、核掩码
 * 0x50005）与 hw.valid=0。逐项判定的最高档在本驱动是 11_1（11_1 的四项都满足，
 * 12_0 停在平铺资源层级 2），因此开关只向下截断、不抬高；hw.valid=0 时
 * graphics_stages 不满足，停在 1_0_CORE。只计算开关把 11_1 截到 1_0_CORE，
 * 普通级数值更小、不受影响。 */
static void
case_fl_level(void)
{
   static const struct {
      const char *text;
      enum d3d12_caps_level valid_hw;
      enum d3d12_caps_level no_hw;
   } levels[] = {
      { NULL, D3D12_CAPS_LEVEL_11_0, D3D12_CAPS_LEVEL_1_0_CORE },
      { "core", D3D12_CAPS_LEVEL_1_0_CORE, D3D12_CAPS_LEVEL_1_0_CORE },
      { "generic", D3D12_CAPS_LEVEL_1_0_GENERIC,
        D3D12_CAPS_LEVEL_1_0_GENERIC },
      { "11_0", D3D12_CAPS_LEVEL_11_0, D3D12_CAPS_LEVEL_1_0_CORE },
      { "11_1", D3D12_CAPS_LEVEL_11_0, D3D12_CAPS_LEVEL_1_0_CORE },
      { "12_0", D3D12_CAPS_LEVEL_11_0, D3D12_CAPS_LEVEL_1_0_CORE },
      { "CORE", D3D12_CAPS_LEVEL_11_0, D3D12_CAPS_LEVEL_1_0_CORE },
      { "11_2", D3D12_CAPS_LEVEL_11_0, D3D12_CAPS_LEVEL_1_0_CORE },
      { "", D3D12_CAPS_LEVEL_11_0, D3D12_CAPS_LEVEL_1_0_CORE },
      { "0", D3D12_CAPS_LEVEL_11_0, D3D12_CAPS_LEVEL_1_0_CORE },
   };
   unsigned char buf[144];
   size_t i;

   d3d12_caps_set_test_gs_switch(1);

   for (i = 0; i < N_ELEMENTS(levels); i++) {
      unsigned c;

      for (c = 0; c < 2; c++) {
         const char *compute_only = c == 0 ? "0" : "1";
         const enum d3d12_caps_level valid =
            c != 0 && levels[i].valid_hw != D3D12_CAPS_LEVEL_1_0_GENERIC
               ? D3D12_CAPS_LEVEL_1_0_CORE
               : levels[i].valid_hw;
         const enum d3d12_caps_level no_hw =
            c != 0 && levels[i].no_hw != D3D12_CAPS_LEVEL_1_0_GENERIC
               ? D3D12_CAPS_LEVEL_1_0_CORE
               : levels[i].no_hw;
         struct d3d12_caps_switch_state sw =
            adapter_state(levels[i].text, compute_only);
         struct d3d12_caps_switch_state missing =
            adapter_state_no_hw(levels[i].text, compute_only);

         /* 任何开关取值都不使最终等级高于逐项最高档。 */
         CHECK(sw.level <= D3D12_CAPS_LEVEL_11_1);
         CHECK(sw.level == valid);
         CHECK(missing.level == no_hw);
      }
   }

   /* 判定行：开关未设、G610、非只计算的一组四行，按原文核对；同一适配器打开
    * 两次写两组。12_0 的第一条不满足是平铺资源层级 2（本组在开关 "0" 下运行，
    * 层级为 0；开关未设时的取值见用例 27）。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      struct d3d12_caps_switch_state sw = adapter_state(NULL, NULL);

      CHECK(sw.level == D3D12_CAPS_LEVEL_11_0);
      CHECK(sink_count("fl check: 11_0 pass") == 1);
      CHECK(sink_count("fl check: 11_1 pass") == 1);
      CHECK(sink_count("fl check: 12_0 unmet item=tiled_tier2 field=tiled_tier "
                       "need=2 have=0") == 1);
      CHECK(sink_count("fl level: items=11_1 switch=unset compute_only=0 "
                       "answer=11_0") == 1);

      sw = adapter_state(NULL, NULL);
      CHECK(sink_count("fl check: 11_0 pass") == 2);
      CHECK(sink_count("fl level:") == 2);
   }

   /* 没有硬件事实：graphics_stages 是第一条不满足的项，两档写跳过，最终等级
    * 1_0_CORE。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      struct d3d12_caps_switch_state sw = adapter_state_no_hw(NULL, NULL);

      CHECK(sw.level == D3D12_CAPS_LEVEL_1_0_CORE);
      CHECK(sink_count("fl check: 11_0 unmet item=graphics_stages "
                       "field=graphics_stages need=1 have=0") == 1);
      CHECK(sink_count("fl check: 11_1 skipped (below 11_0)") == 1);
      CHECK(sink_count("fl check: 12_0 skipped (below 11_0)") == 1);
      CHECK(sink_count("fl level: items=1_0_CORE switch=unset compute_only=0 "
                       "answer=1_0_CORE") == 1);
   }

   /* 只计算开关是 11_0 的第一条不满足的项（逐项最高档降到核心级），开关原文与
    * 只计算取值都写进最终一行；开关 11_0 与缺省上限相同，最终仍是 11_0。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      struct d3d12_caps_switch_state sw = adapter_state(NULL, "1");

      CHECK(sw.level == D3D12_CAPS_LEVEL_1_0_CORE);
      CHECK(sink_contains("fl check: 11_0 unmet item=compute_only "
                          "field=compute_only need=0 have=1"));
      CHECK(sink_contains("fl level: items=1_0_CORE switch=unset compute_only=1 "
                          "answer=1_0_CORE"));
      sw = adapter_state("11_0", NULL);
      CHECK(sw.level == D3D12_CAPS_LEVEL_11_0);
      CHECK(sink_contains("fl level: items=11_1 switch=11_0 compute_only=0 "
                          "answer=11_0"));
   }

   /* 最终等级 11_0：1006 的复制队列时间戳报真，摘要写 TRUE。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      struct d3d12_caps_switch_state sw = adapter_state(NULL, NULL);
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 40);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0031 *)buf)
                  ->CopyQueueTimestampQueriesSupported == TRUE);
      CHECK(sink_contains("CopyQueueTimestampQueriesSupported=TRUE"));
   }

   /* 层级 3 的等级门槛由 1006 的回答路径按最终等级判：缺省上限 11_0 把逐项最高档
    * 11_1 压到 11_0，所以 1006 报 2 并写一行 level=11_0。原因行在打开适配器时
    * 不写（行首是 pfnGetCaps）；同一进程再查不多写。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      struct d3d12_caps_switch_state sw = adapter_state(NULL, NULL);
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

      CHECK(sw.level == D3D12_CAPS_LEVEL_11_0);
      CHECK(sink_count("fl level:") == 1);
      CHECK(sink_count("fl check:") == 3);
      CHECK(sink_count("pfnGetCaps:") == 0);

      memset(buf, 0, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
                  ->ResourceBindingTier == 2);
      CHECK(sink_count("resource binding tier 3 needs") == 1);
   }

   d3d12_log_reset_for_test();
   sink_reset();
   {
      struct d3d12_caps_switch_state sw = adapter_state("11_0", NULL);
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

      CHECK(sw.level == D3D12_CAPS_LEVEL_11_0);
      CHECK(sink_count("pfnGetCaps:") == 0);

      memset(buf, 0, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
                  ->ResourceBindingTier == 2);
      CHECK(sink_count("Type=1006 ResourceBindingTier=2: resource binding tier "
                       "3 needs featureLevel 11_1 (level=11_0), answered 2") ==
            1);
      CHECK(sink_count("level=1_0_CORE") == 0);

      memset(buf, 0, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(sink_count("resource binding tier 3 needs") == 1);
   }

   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 1c 的逐项比对：1006 的绑定层级、平铺层级、OutputMergerLogicOp 与视口号
 * 输出、1082 的四个值、1060 的行主序、1004 的类型化 UAV 读、1012 的最高一档、
 * 1066 的只计算回答逐个与判定输入比对；逻辑运算的两项按 G610 的架构号为真与
 * 11 种格式，强制采样数路径按架构号 10 与后端表的入口为真，类型化 UAV 的格式数
 * 尚无回答来源，为 0。硬件事实取开发板实测的 G610。 */
static void
check_fl_inputs_match(const struct d3d12_caps_switch_state *sw)
{
   struct d3d12_fl_inputs in;
   D3D12DDIARG_GETCAPS caps;
   unsigned char buf[256];

   d3d12_caps_fl_inputs(sw, &in);
   /* 11_0：G610 上三个图形阶段与 16 个视口，行主序与 1082 的四个值照回答。 */
   CHECK(in.compute_only == (sw->compute_only ? 1 : 0));
   CHECK(in.graphics_stages == 1);
   CHECK(in.max_viewports == D3D12_FL_VIEWPORTS);
   CHECK(in.row_major == 0);
   CHECK(in.max_views >= D3D12_CAPS_RUNTIME_MIN_VIEW_HEAP);
   CHECK(in.max_samplers >= D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP);
   CHECK(in.max_samplers_with_static >=
         D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP_WITH_STATIC);
   /* 1012 的最高一档：按表值判到 6.9（开发板 GPU 号 0xa8670005 的架构 10）。 */
   CHECK(d3d12_fl_shader_model_code(in.shader_model) == 0x69);
   /* 绑定层级 3 要等级 11_1：快照的等级不低于 11_1 时判定输入取回答值 3，否则
    * 停在 2（缺省上限 11_0，本组的三份快照都是 2）。 */
   CHECK(in.binding_tier ==
         (sw->level >= D3D12_CAPS_LEVEL_11_1 ? 3 : 2));

   /* 1006（124 字节，开发板实测的查询大小）：四项与判定输入相等。 */
   memset(buf, 0, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);
   {
      const D3D12DDI_D3D12_OPTIONS_DATA_0089 *options =
         (const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf;

      CHECK(options->ResourceBindingTier == in.binding_tier);
      CHECK(options->TiledResourcesTier == in.tiled_tier);
      CHECK(options->OutputMergerLogicOp == in.logic_op);
      CHECK(options
                  ->VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation
               == in.graphics_stages);
   }

   /* 1082（16 字节）：四个值与判定输入相等。 */
   memset(buf, 0, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0102, buf, 16);
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);
   {
      const D3D12DDI_OPTIONS_DATA_0102 *options =
         (const D3D12DDI_OPTIONS_DATA_0102 *)buf;

      CHECK(options->SupportedSampleCountsWithNoOutputs ==
            in.no_output_samples);
      CHECK(options->MaxSamplerDescriptorHeapSize == in.max_samplers);
      CHECK(options->MaxSamplerDescriptorHeapSizeWithStaticSamplers ==
            in.max_samplers_with_static);
      CHECK(options->MaxViewDescriptorHeapSize == in.max_views);
   }

   /* 1060（20 字节）：行主序纹理报假，与判定输入相等。 */
   memset(buf, 0, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, buf, 20);
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 *)buf)
               ->SupportsRowMajorTexture == FALSE);
   CHECK(in.row_major ==
         (int)((const D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 *)buf)
            ->SupportsRowMajorTexture);

   /* 1004（64 字节）：类型化 UAV 的附加格式报真，与判定输入相等。 */
   memset(buf, 0, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_SHADER, buf, 64);
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_SHADER_CAPS_0003 *)buf)
               ->TypedUAVLoadAdditionalFormats == TRUE);
   CHECK(in.typed_uav_load ==
         (int)((const D3D12DDI_SHADER_CAPS_0003 *)buf)
            ->TypedUAVLoadAdditionalFormats);

   /* 1012：列表的最后一项就是判定输入的最高一档。 */
   {
      D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 data;
      D3D12DDI_SHADER_MODEL models[16];
      UINT count = (UINT)N_ELEMENTS(models);

      memset(&data, 0, sizeof(data));
      memset(models, 0, sizeof(models));
      data.pNumShaderModelsSupported = &count;
      data.pShaderModelsSupported = models;
      caps = make_caps(D3D12DDICAPS_TYPE_0011_SHADER_MODELS, &data,
                       (UINT)sizeof(data));
      CHECK(d3d12_caps_get(sw, &caps) == S_OK);
      CHECK(count != 0);
      CHECK(d3d12_fl_shader_model_code((unsigned)models[count - 1]) ==
            d3d12_fl_shader_model_code(in.shader_model));
   }

   /* 1066：只计算回答与判定输入相等。 */
   memset(buf, 0, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY, buf, 4);
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);
   CHECK(*(const BOOL *)buf == (in.compute_only ? TRUE : FALSE));

   /* 逻辑运算：G610 的适配器事实下能力为真、11 种格式都报；强制采样数路径按
    * 架构号 10 与后端表的入口为真，类型化 UAV 的格式数由格式能力的回答接上。 */
   CHECK(in.logic_op == 1);
   CHECK(in.logic_op_formats == 11);
   CHECK(in.tir == 1);
   CHECK(in.typed_uav_formats == 0);
   CHECK(in.typed_uav_load == 1);
}

/* 用例 1c：逐项判定的输入与各能力回答同一来源。输入取适配器打开之后的快照
 * （最终等级已写回），开关取未设、11_1、12_0 三种；后两种的开关上限不低于逐项最高
 * 档，最终等级仍是 11_1，绑定层级因此与 1006 的回答相等（3）。没有硬件事实时另取
 * 一份，三个阶段不满足、视口数按 1。 */
static void
case_fl_inputs(void)
{
   /* 三份快照：缺省 11_0、开关 11_0、核心级。11_1 与 12_0 已不是开关的取值
    * （按不设处理，上限仍是缺省 11_0），不再在这一组里输入。 */
   static const struct {
      const char *text;
      enum d3d12_caps_level level;
   } switches[] = {
      { NULL, D3D12_CAPS_LEVEL_11_0 },
      { "11_0", D3D12_CAPS_LEVEL_11_0 },
      { "core", D3D12_CAPS_LEVEL_1_0_CORE },
   };
   struct d3d12_caps_switch_state no_hw = decide("core", NULL);
   struct d3d12_fl_inputs in_no_hw;
   size_t i;

   d3d12_caps_set_test_gs_switch(1);

   for (i = 0; i < N_ELEMENTS(switches); i++) {
      struct d3d12_caps_switch_state sw =
         adapter_state(switches[i].text, NULL);

      d3d12_log_reset_for_test();
      sink_reset();
      CHECK(sw.level == switches[i].level);
      CHECK(sw.level_set == (switches[i].text != NULL));
      check_fl_inputs_match(&sw);
   }

   /* 没有硬件事实：三个阶段不满足，视口数按 1。 */
   no_hw.hw.valid = 0;
   no_hw.hw.gpu_id = 0;
   no_hw.hw.shader_present = 0;
   d3d12_caps_fl_inputs(&no_hw, &in_no_hw);
   CHECK(in_no_hw.graphics_stages == 0);
   CHECK(in_no_hw.max_viewports == 1);
   CHECK(in_no_hw.vertex_stores == 0);

   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 3：1007 的回答与大小核对。开发板实测 DataSize=4、pInfo=NULL。 */
static void
case_pipeline_support(void)
{
   struct d3d12_caps_switch_state level_default = adapter_state(NULL, NULL);
   struct d3d12_caps_switch_state core = decide("core", NULL);
   struct d3d12_caps_switch_state generic = decide("generic", NULL);
   struct d3d12_caps_switch_state level_11_0 = decide("11_0", NULL);
   struct d3d12_caps_switch_state unknown = decide("11_2", NULL);
   D3D12DDIARG_GETCAPS caps;
   D3D12DDI_3DPIPELINELEVEL level;
   unsigned char buf[16];
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();

   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_3DPIPELINESUPPORT;
   caps.DataSize = sizeof(D3D12DDI_3DPIPELINELEVEL); /* 开发板实测 4 */
   caps.pInfo = NULL;                                /* 开发板实测 */

   /* 开关未设：上限取缺省 11_0，逐项判定的最高档 11_1 被压到 11_0。 */
   memset(&level, 0, sizeof(level));
   caps.pData = &level;
   CHECK(d3d12_caps_get(&level_default, &caps) == S_OK);
   CHECK(level == D3D12DDI_3DPIPELINELEVEL_11_0);
   CHECK(sink_contains("pfnGetCaps: Type=1007 DataSize=4 answer=11_0"));

   d3d12_log_reset_for_test();
   sink_reset();
   memset(&level, 0, sizeof(level));
   caps.pData = &level;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(level == D3D12DDI_3DPIPELINELEVEL_1_0_CORE);
   CHECK(sink_contains("pfnGetCaps: Type=1007 DataSize=4 answer=1_0_CORE"));

   level = (D3D12DDI_3DPIPELINELEVEL)0;
   CHECK(d3d12_caps_get(&generic, &caps) == S_OK);
   CHECK(level == D3D12DDI_3DPIPELINELEVEL_1_0_GENERIC);

   /* 开关 11_0 的上限低于逐项判定的最高档，报 11_0。 */
   d3d12_log_reset_for_test();
   sink_reset();
   level = (D3D12DDI_3DPIPELINELEVEL)0;
   CHECK(d3d12_caps_get(&level_11_0, &caps) == S_OK);
   CHECK(level == D3D12DDI_3DPIPELINELEVEL_11_0);
   CHECK(sink_contains("pfnGetCaps: Type=1007 DataSize=4 answer=11_0"));

   /* 开关取未认出的值时按不设处理（上限仍是缺省 11_0，如 "11_2"）。 */
   level = (D3D12DDI_3DPIPELINELEVEL)0;
   CHECK(d3d12_caps_get(&unknown, &caps) == S_OK);
   CHECK(level == D3D12DDI_3DPIPELINELEVEL_11_0);

   /* 回答按 DataSize 清零：预先填满 0xAA，回答只有枚举本身，其余字节为 0。 */
   memset(buf, 0xAA, sizeof(buf));
   caps.pData = buf;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(buf[0] == D3D12DDI_3DPIPELINELEVEL_1_0_CORE);
   CHECK(buf[1] == 0 && buf[2] == 0 && buf[3] == 0);

   /* 只收 4：0、3、8 各返回 E_INVALIDARG，行内写出可收的大小；同一原因只写一行。 */
   {
      static const UINT sizes[] = { 0, 3, 8 };

      for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
         memset(buf, 0xAA, sizeof(buf));
         caps.DataSize = sizes[i];
         caps.pData = buf;
         CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
         CHECK(buf[0] == 0xAA); /* 拒绝时不写 pData */
      }
      CHECK(sink_count("pfnGetCaps: invalid argument: Type=1007 DataSize=0 "
                       "pData=non-NULL (accepted DataSize=4)") == 1);
      CHECK(sink_count("pfnGetCaps: invalid argument: Type=1007") == 1);
   }

   /* pData 为空一次：与上一条同一原因键，不再写行，返回值仍是 E_INVALIDARG。 */
   caps.DataSize = sizeof(D3D12DDI_3DPIPELINELEVEL);
   caps.pData = NULL;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_count("pfnGetCaps: invalid argument: Type=1007") == 1);
}

/* 用例 4：1074 的回答。输入等级取头文件全部取值（1、2、10～14）与 0、3～9、99；
 * 驱动等级取逐项判定的 11_0（未设开关）、普通级与开关取未认出的值（按核心级）。
 * 开发板实测 DataSize=8、pInfo=NULL。 */
static void
case_pipeline_support1(void)
{
   static const unsigned inputs[] = {
      1, 2, 10, 11, 12, 13, 14, 0, 3, 99, 3, 4, 5, 6, 7, 8, 9
   };
   struct d3d12_caps_switch_state level_default = adapter_state(NULL, NULL);
   struct d3d12_caps_switch_state generic = decide("generic", NULL);
   struct d3d12_caps_switch_state core = decide("core", NULL);
   struct d3d12_caps_switch_state unknown = decide("11_2", NULL);
   D3D12DDIARG_GETCAPS caps;
   D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 data;
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();

   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1;
   caps.DataSize = sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081); /* 实测 8 */
   caps.pInfo = NULL;                                             /* 实测 */
   caps.pData = &data;

   for (i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++) {
      unsigned in = inputs[i];
      unsigned want_default =
         d3d12_caps_input_level_known(in) && in < 10 ? in : 10;
      unsigned want_generic =
         d3d12_caps_input_level_known(in) && in < 1 ? in : 1;
      unsigned want_core =
         d3d12_caps_input_level_known(in) && in < 2 ? in : 2;

      memset(&data, 0, sizeof(data));
      data.HighestRuntimeSupportedFeatureLevel =
         (D3D12DDI_3DPIPELINELEVEL)in;
      CHECK(d3d12_caps_get(&level_default, &caps) == S_OK);
      CHECK((unsigned)data.MaximumDriverSupportedFeatureLevel == want_default);
      /* 输出不高于输入（输入合法时）。 */
      if (d3d12_caps_input_level_known(in))
         CHECK((unsigned)data.MaximumDriverSupportedFeatureLevel <= in);

      memset(&data, 0, sizeof(data));
      data.HighestRuntimeSupportedFeatureLevel =
         (D3D12DDI_3DPIPELINELEVEL)in;
      CHECK(d3d12_caps_get(&generic, &caps) == S_OK);
      CHECK((unsigned)data.MaximumDriverSupportedFeatureLevel == want_generic);

      memset(&data, 0, sizeof(data));
      data.HighestRuntimeSupportedFeatureLevel =
         (D3D12DDI_3DPIPELINELEVEL)in;
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK((unsigned)data.MaximumDriverSupportedFeatureLevel == want_core);
   }

   /* 开关取未认出的值时按不设处理：输入 11_1 也回缺省 11_0。 */
   memset(&data, 0, sizeof(data));
   data.HighestRuntimeSupportedFeatureLevel = (D3D12DDI_3DPIPELINELEVEL)11;
   CHECK(d3d12_caps_get(&unknown, &caps) == S_OK);
   CHECK((unsigned)data.MaximumDriverSupportedFeatureLevel ==
         (unsigned)D3D12DDI_3DPIPELINELEVEL_11_0);

   /* 输入 14（开发板实测的运行时输入）：未设开关时返回 11_0。 */
   memset(&data, 0, sizeof(data));
   data.HighestRuntimeSupportedFeatureLevel = (D3D12DDI_3DPIPELINELEVEL)14;
   CHECK(d3d12_caps_get(&level_default, &caps) == S_OK);
   CHECK((unsigned)data.MaximumDriverSupportedFeatureLevel ==
         (unsigned)D3D12DDI_3DPIPELINELEVEL_11_0);

   /* 非法输入按驱动等级回答，写一行首个取值（0），之后计数不再写行。 */
   CHECK(sink_count("HighestRuntimeSupportedFeatureLevel=0 is not a "
                    "D3D12DDI_3DPIPELINELEVEL value") == 1);
   CHECK(sink_count("is not a D3D12DDI_3DPIPELINELEVEL value") == 1);

   /* 只收 8：大小 4 与 pData 为空各返回 E_INVALIDARG，同一原因只写一行。 */
   memset(&data, 0, sizeof(data));
   caps.DataSize = 4;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   caps.DataSize = sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081);
   caps.pData = NULL;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_count("pfnGetCaps: invalid argument: Type=1074") == 1);
   CHECK(sink_contains("Type=1074 DataSize=4 pData=non-NULL (accepted "
                       "DataSize=8)"));
}

/* 用例 5：1066 的回答与大小核对。头文件没有写这一类的结构，按 BOOL。 */
static void
case_compute_only(void)
{
   struct d3d12_caps_switch_state off = decide("core", "0");
   struct d3d12_caps_switch_state on = decide("core", "1");
   D3D12DDIARG_GETCAPS caps;
   unsigned char buf[8];
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();

   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY;
   caps.DataSize = sizeof(BOOL); /* 4 */
   caps.pData = buf;

   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&off, &caps) == S_OK);
   CHECK(*(BOOL *)buf == FALSE);
   CHECK(buf[1] == 0 && buf[2] == 0 && buf[3] == 0);
   CHECK(sink_contains("pfnGetCaps: Type=1066 DataSize=4 "
                       "answer=compute_only=FALSE"));

   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&on, &caps) == S_OK);
   CHECK(*(BOOL *)buf == TRUE);

   /* DataSize 取 1、8 与 pData 为空各返回 E_INVALIDARG。 */
   {
      static const UINT sizes[] = { 1, 8 };

      for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
         caps.DataSize = sizes[i];
         CHECK(d3d12_caps_get(&on, &caps) == E_INVALIDARG);
      }
      caps.DataSize = sizeof(BOOL);
      caps.pData = NULL;
      CHECK(d3d12_caps_get(&on, &caps) == E_INVALIDARG);
      CHECK(sink_count("pfnGetCaps: invalid argument: Type=1066") == 1);
      CHECK(sink_contains("accepted DataSize=4)"));
   }
}

/* 用例 6：1002 内存架构。头文件两版结构（12 与 20 字节）都收；UMA 为真，
 * IOCoherent 按实体架构（arm64 为假，与开发板实测一致；x86/amd64 为真，amd64
 * 运行时的要求，偏离硬件回答写一行原因），CacheCoherent 与两个序列化层级为
 * 假或 0；节点号只收 0。 */
static void
case_memory_architecture(void)
{
   static const UINT sizes[] = {
      sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS),
      sizeof(D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041),
   };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[32];
   UINT node;
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(sizes); i++) {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, buf, sizes[i]);
      D3D12DDI_MEMORY_ARCHITECTURE_CAPS *base =
         (D3D12DDI_MEMORY_ARCHITECTURE_CAPS *)buf;

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(base->UMA == TRUE);
      CHECK(base->IOCoherent ==
            (d3d12_caps_iocoherent_for_entity_arch() ? TRUE : FALSE));
      CHECK(base->CacheCoherent == FALSE);
      CHECK(bytes_are_zero(buf, 8, sizes[i]));
      CHECK(buf[sizes[i]] == 0xAA); /* 超出 DataSize 的字节不动 */
      if (i == 1) {
         D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 *v41 =
            (D3D12DDI_MEMORY_ARCHITECTURE_CAPS_0041 *)buf;

         CHECK(v41->HeapSerializationTier ==
               D3D12DDI_HEAP_SERIALIZATION_TIER_0041_0);
         CHECK(v41->ResourceSerializationTier ==
               D3D12DDI_RESOURCE_SERIALIZATION_TIER_0041_0);
      }
   }
   CHECK(sink_contains("Type=1002 DataSize=12 answer=UMA=TRUE"));
   CHECK(sink_contains(d3d12_caps_iocoherent_for_entity_arch()
                          ? "IOCoherent=TRUE CacheCoherent=FALSE"
                          : "IOCoherent=FALSE CacheCoherent=FALSE"));
   /* 开发板实测：
    * pfnGetCaps: Type=1002 DataSize=20 answer=UMA=TRUE IOCoherent=FALSE
    * CacheCoherent=FALSE tiers=0 —— 两个实体的旧回答都是假；x86/amd64 实体改为
    * 真（amd64 运行时对 UMA 加假判 0x887A0020），偏离回答写一行原因，同一实体
    * 只写一次；arm64 实体没有这一行。 */
   if (d3d12_caps_iocoherent_for_entity_arch()) {
      CHECK(sink_count("IOCoherent=TRUE on the x86/amd64 entity") == 1);
      memset(buf, 0xAA, sizeof(buf));
      {
         D3D12DDIARG_GETCAPS caps = make_caps(
            D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, buf, sizes[1]);

         CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      }
      CHECK(sink_count("IOCoherent=TRUE on the x86/amd64 entity") == 1);
   } else {
      CHECK(sink_count("IOCoherent=TRUE on the x86/amd64 entity") == 0);
   }

   /* 节点号：0 收，1 拒（只写一行），pInfo 为空按节点 0。 */
   node = 0;
   {
      D3D12DDIARG_GETCAPS caps = make_caps(
         D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, buf, sizes[1]);

      caps.pInfo = &node;
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      node = 1;
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(buf[0] == 0xAA); /* 拒绝时不写 pData */
      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(sink_count("Type=1002 node=1") == 1);
      caps.pInfo = NULL;
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   }

   /* 不对的大小 16（不是任何一版）。 */
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, buf, 16);

      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(sink_contains("accepted DataSize=12,20"));
   }
}

/* 用例 7：1004 着色器能力。六版结构都收：最低精度 16 位、类型化 UAV 的附加格式
 * 支持；0012 及以后的版本另有波操作、波宽 16 与总通道数 64，0015 及以后再有
 * 64 位整数支持，0042 及以后有原生 16 位，0082 及以后有两项 64 位原子（组共享
 * 与类型化资源，最高档 6.9 都报真）与网格导数（架构 10、几何与网格开关打开、
 * 最高档 6.9 不低于 6.6，报真）、波矩阵乘层级（不支持），
 * 0084 及以后有描述符堆
 * 资源的 64 位原子（最高档 6.9 报真，截到 6.5 报假），其余项为 0。
 * 同一名字段在六版里取同一值。 */
static void
case_shader(void)
{
   static const UINT sizes[] = {
      sizeof(D3D12DDI_SHADER_CAPS_0003), sizeof(D3D12DDI_SHADER_CAPS_0012),
      sizeof(D3D12DDI_SHADER_CAPS_0015), sizeof(D3D12DDI_SHADER_CAPS_0042),
      sizeof(D3D12DDI_SHADER_CAPS_0082), sizeof(D3D12DDI_SHADER_CAPS_0084),
   };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char answers[N_ELEMENTS(sizes)][64];
   unsigned char buf[96];
   size_t i;

   /* 网格导数按几何着色器与网格两个开关回答；本用例固定两个开关为 1，不读这台
    * 电脑的 RK_VK_GS 与 RK_VK_MESH，结束时恢复。 */
   d3d12_caps_set_test_gs_switch(1);
   d3d12_caps_set_test_mesh_switch(1);

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(sizes); i++) {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_SHADER, buf, sizes[i]);
      D3D12DDI_SHADER_CAPS_0003 *base = (D3D12DDI_SHADER_CAPS_0003 *)buf;

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      /* 六版共有的字段：最低精度 16 位，模板参考值支持，类型化 UAV 的附加格式
       * 支持。 */
      CHECK(base->MinPrecision == D3D12DDI_SHADER_MIN_PRECISION_16_BIT);
      CHECK(base->ShaderSpecifiedStencilRef == TRUE);
      CHECK(base->TypedUAVLoadAdditionalFormats == TRUE);
      CHECK(base->ROVs == FALSE);
      CHECK(bytes_are_zero(buf, 4, 8));   /* 双精度 */
      CHECK(buf[8] == 1 && bytes_are_zero(buf, 9, 12)); /* 模板参考值 */
      CHECK(bytes_are_zero(buf, 16, 20)); /* ROVs */
      if (sizes[i] >= sizeof(D3D12DDI_SHADER_CAPS_0012)) {
         D3D12DDI_SHADER_CAPS_0012 *wave =
            (D3D12DDI_SHADER_CAPS_0012 *)buf;

         CHECK(wave->WaveOps == TRUE);
         CHECK(wave->WaveLaneCountMin == 16);
         CHECK(wave->WaveLaneCountMax == 16);
         CHECK(wave->TotalLaneCount == 64);
         if (sizes[i] >= sizeof(D3D12DDI_SHADER_CAPS_0015))
            CHECK(((D3D12DDI_SHADER_CAPS_0015 *)buf)->Int64Ops == TRUE);
         /* 原生 16 位：判定 6.9 不低于 6.2，三项表值都为真。 */
         if (sizes[i] >= sizeof(D3D12DDI_SHADER_CAPS_0042))
            CHECK(((D3D12DDI_SHADER_CAPS_0042 *)buf)->Native16BitOps == TRUE);
         if (sizes[i] >= sizeof(D3D12DDI_SHADER_CAPS_0082)) {
            D3D12DDI_SHADER_CAPS_0082 *caps82 =
               (D3D12DDI_SHADER_CAPS_0082 *)buf;

            /* 组共享与类型化资源的 64 位原子在最高档 6.9 不低于 6.6、表值的
             * shaderSharedInt64Atomics 与 shaderImageInt64Atomics 为真时报真。 */
            CHECK(caps82->AtomicInt64OnTypedResource == TRUE);
            CHECK(caps82->AtomicInt64OnGroupShared == TRUE);
            CHECK(caps82->DerivativesInMeshAndAmplificationShaders == TRUE);
            CHECK(caps82->WaveMMATier == D3D12DDI_WAVE_MMA_TIER_NOT_SUPPORTED);
            /* 类型化资源的 64 位原子 */
            CHECK(buf[44] == 1 && bytes_are_zero(buf, 45, 48));
            /* 网格与放大着色器的导数 */
            CHECK(buf[52] == 1 && bytes_are_zero(buf, 53, 56));
            CHECK(bytes_are_zero(buf, 56, 60)); /* 波矩阵乘层级 */
            if (sizes[i] >= sizeof(D3D12DDI_SHADER_CAPS_0084))
               CHECK(((D3D12DDI_SHADER_CAPS_0084 *)buf)
                        ->AtomicInt64OnDescriptorHeapResource == TRUE);
         }
      }
      CHECK(buf[sizes[i]] == 0xAA); /* 超出 DataSize 的字节不动 */
      memcpy(answers[i], buf, sizeof(answers[i]));
   }

   /* 同一名字段在六版里取同一值：0003 的 20 字节逐字节相同，0012 起的五版的
    * 前 36 字节逐字节相同。 */
   for (i = 1; i < N_ELEMENTS(sizes); i++)
      CHECK(memcmp(answers[i], answers[0], 20) == 0);
   for (i = 2; i < N_ELEMENTS(sizes); i++)
      CHECK(memcmp(answers[i], answers[1], 36) == 0);

   /* 模板参考值一位不随驱动等级变：缺省的 11_0 一组与核心级的一组逐字节相同。
    * 运行时只在驱动报的最高等级不低于 11_1 时采用这一位（模块文档 caps/design.md
    * 的"1004 的模板参考值"），驱动一侧的回答与等级无关。 */
   {
      struct d3d12_caps_switch_state level_default = adapter_state(NULL, NULL);
      D3D12DDIARG_GETCAPS caps = make_caps(D3D12DDICAPS_TYPE_SHADER, buf,
                                          sizeof(D3D12DDI_SHADER_CAPS_0003));

      CHECK(level_default.level == D3D12_CAPS_LEVEL_11_0);
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&level_default, &caps) == S_OK);
      CHECK(((D3D12DDI_SHADER_CAPS_0003 *)buf)->ShaderSpecifiedStencilRef ==
            TRUE);
      CHECK(memcmp(buf, answers[0], 20) == 0);
   }

   /* 关键行只写第一次，这一行是 20 字节那版；0003 版没有波宽字段。 */
   CHECK(sink_contains("Type=1004 DataSize=20 answer=MinPrecision=16_BIT "
                       "StencilRef=TRUE TypedUAVLoad=TRUE"));

   /* 开发板实测：运行时用 Type=1004、DataSize=64（_0084 版）查询，按原样输入。
    * 详细开关打开时每次回答都有一行详细行，摘要在这行里。 */
   {
      char old_verbose[1024];
      DWORD n_verbose = GetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                                old_verbose,
                                                sizeof(old_verbose));
      int had_verbose = n_verbose > 0 && n_verbose < sizeof(old_verbose);
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_SHADER, buf, 64);
      D3D12DDI_SHADER_CAPS_0084 *data =
         (D3D12DDI_SHADER_CAPS_0084 *)buf;

      caps.pInfo = NULL; /* 开发板实测 */
      CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(data->MinPrecision == D3D12DDI_SHADER_MIN_PRECISION_16_BIT);
      CHECK(data->ShaderSpecifiedStencilRef == TRUE);
      CHECK(data->TypedUAVLoadAdditionalFormats == TRUE);
      CHECK(data->WaveOps == TRUE);
      CHECK(data->WaveLaneCountMin == 16);
      CHECK(data->WaveLaneCountMax == 16);
      CHECK(data->TotalLaneCount == 64);
      CHECK(data->Int64Ops == TRUE);
      CHECK(data->Native16BitOps == TRUE);
      CHECK(data->AtomicInt64OnTypedResource == TRUE);
      CHECK(data->AtomicInt64OnGroupShared == TRUE);
      CHECK(data->DerivativesInMeshAndAmplificationShaders == TRUE);
      CHECK(data->WaveMMATier == D3D12DDI_WAVE_MMA_TIER_NOT_SUPPORTED);
      CHECK(data->AtomicInt64OnDescriptorHeapResource == TRUE);
      /* 类型化资源的 64 位原子 */
      CHECK(buf[44] == 1 && bytes_are_zero(buf, 45, 48));
      /* 网格与放大着色器的导数 */
      CHECK(buf[52] == 1 && bytes_are_zero(buf, 53, 56));
      CHECK(bytes_are_zero(buf, 56, 60)); /* 波矩阵乘层级 */
      CHECK(buf[60] == 1 && bytes_are_zero(buf, 61, 64)); /* 描述符堆的 64 位原子 */
      CHECK(sink_contains("pfnGetCaps: Type=1004 DataSize=64 pData=non-NULL, "
                          "ret=0x00000000 answer=\"MinPrecision=16_BIT "
                          "StencilRef=TRUE TypedUAVLoad=TRUE WaveOps=TRUE "
                          "Int64Ops=TRUE "
                          "wave_min=16 wave_max=16 lanes=64 "
                          "Native16BitOps=TRUE "
                          "AtomicInt64OnTypedResource=TRUE "
                          "AtomicInt64OnGroupShared=TRUE "
                          "AtomicInt64OnDescriptorHeapResource=TRUE\""));
      CHECK(sink_count("AtomicInt64OnTypedResource=FALSE") == 0);
      CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                    had_verbose ? old_verbose : NULL) != 0);
      d3d12_log_reset_for_test();
   }

   /* 0082 版（类型化资源与组共享两项 64 位原子所在的最小一版），缺省输入（开发板
    * 实测的 GPU 号 0xa8670005，判定 6.9）：类型化资源的一位报真，调两次都不写它的
    * 原因行，也不写旧的"前端尚未映射"一行。0082 版的结构没有描述符堆的 64 位原子
    * 一项，结构之后的字节不动。 */
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_SHADER, buf,
                   sizeof(D3D12DDI_SHADER_CAPS_0082));
      D3D12DDI_SHADER_CAPS_0082 *data = (D3D12DDI_SHADER_CAPS_0082 *)buf;

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(data->Native16BitOps == TRUE);
      CHECK(data->AtomicInt64OnTypedResource == TRUE);
      CHECK(data->AtomicInt64OnGroupShared == TRUE);
      CHECK(sink_count("does not yet map") == 0);
      CHECK(sink_count("AtomicInt64OnTypedResource=FALSE") == 0);
      CHECK(sink_count("AtomicInt64OnTypedResource=TRUE: forced") == 0);
      CHECK(buf[sizeof(D3D12DDI_SHADER_CAPS_0082)] == 0xAA);
      /* 0082 版没有描述符堆的一项，不写它的原因行。 */
      CHECK(sink_count("AtomicInt64OnDescriptorHeapResource") == 0);
      d3d12_log_reset_for_test();
   }

   /* 描述符堆资源的 64 位原子在 6.9 报真，不写原因行（0084 版，开发板实测的
    * DataSize=64）；把最高档截到 6.5 时为假，写一行原因（对象、字段、计数与取值），
    * 同一进程只写一次，调两次仍是一行。 */
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_SHADER, buf,
                   sizeof(D3D12DDI_SHADER_CAPS_0084));
      D3D12DDI_SHADER_CAPS_0084 *data = (D3D12DDI_SHADER_CAPS_0084 *)buf;

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(data->AtomicInt64OnDescriptorHeapResource == TRUE);
      CHECK(data->AtomicInt64OnGroupShared == TRUE);
      CHECK(sink_count("AtomicInt64OnDescriptorHeapResource=FALSE") == 0);
      CHECK(sink_count("does not pass the D3D12 runtime check") == 0);
      CHECK(buf[sizeof(D3D12DDI_SHADER_CAPS_0084)] == 0xAA);

      {
         struct d3d12_caps_switch_state sm65 = decide("core", NULL);

         sm65.sm_max = D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
         d3d12_log_reset_for_test();
         sink_reset();
         memset(buf, 0xAA, sizeof(buf));
         CHECK(d3d12_caps_get(&sm65, &caps) == S_OK);
         CHECK(d3d12_caps_get(&sm65, &caps) == S_OK);
         CHECK(data->AtomicInt64OnDescriptorHeapResource == FALSE);
         CHECK(sink_count("pfnGetCaps: Type=1004 "
                          "AtomicInt64OnDescriptorHeapResource=FALSE: 64-bit "
                          "atomics on descriptor heap resources are an optional "
                          "shader model 6.6 feature, the shader model is 6.5") ==
               1);
         CHECK(sink_count("pfnGetCaps: Type=1004 "
                          "AtomicInt64OnDescriptorHeapResource=FALSE") == 1);
         CHECK(sink_count("does not pass the D3D12 runtime check") == 0);
      }
      d3d12_log_reset_for_test();
   }

   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_SHADER, buf, 8);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(buf[0] == 0xAA); /* 拒绝时不写 pData */
      CHECK(sink_contains("accepted DataSize=20,36,40,44,60,64"));
   }

   /* 总通道数按适配器私有信息的核掩码算：核数乘波宽 16。核掩码取 1 核、本板
    * 4 核（0x50005）、全 1 的低 16 位；没有硬件事实（旧内核或设备尚未启动）时
    * 回答一个波宽并写一行原因，同一原因只写第一次。 */
   {
      static const struct {
         int valid;
         uint64_t mask;
         UINT lanes;
      } cores[] = {
         { 1, 0x1u, 16 }, { 1, 0x50005u, 64 }, { 1, 0xffffu, 256 },
         { 1, 0x0u, 16 }, { 0, 0x50005u, 16 }, { 0, 0x0u, 16 },
      };
      struct d3d12_caps_switch_state hw = decide("core", NULL);
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_SHADER, buf,
                   sizeof(D3D12DDI_SHADER_CAPS_0012));

      CHECK(d3d12_caps_core_count(0x50005u) == 4);
      CHECK(d3d12_caps_total_lanes(NULL, 16) == 16);
      for (i = 0; i < N_ELEMENTS(cores); i++) {
         d3d12_log_reset_for_test();
         sink_reset();
         hw.hw.valid = cores[i].valid;
         hw.hw.shader_present = cores[i].mask;
         memset(buf, 0xAA, sizeof(buf));
         CHECK(d3d12_caps_get(&hw, &caps) == S_OK);
         CHECK(((D3D12DDI_SHADER_CAPS_0012 *)buf)->TotalLaneCount ==
               cores[i].lanes);
         CHECK(sink_contains("Type=1004 TotalLaneCount=16: the adapter private "
                             "info carries no shader core mask") ==
               !cores[i].valid);
      }
      d3d12_log_reset_for_test();
      sink_reset();
      hw.hw.valid = 0;
      CHECK(d3d12_caps_get(&hw, &caps) == S_OK);
      CHECK(d3d12_caps_get(&hw, &caps) == S_OK);
      CHECK(sink_count("Type=1004 TotalLaneCount=16: the adapter private "
                       "info carries no shader core mask") == 1);
   }

   d3d12_caps_set_test_gs_switch(-1);
   d3d12_caps_set_test_mesh_switch(1);
}

/* 用例 8：1005 架构信息。分块延迟渲染为真。 */
static void
case_architecture_info(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDI_ARCHITECTURE_INFO_DATA data;
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_ARCHITECTURE_INFO, &data, sizeof(data));
   unsigned char *bytes = (unsigned char *)&data;

   d3d12_log_reset_for_test();
   sink_reset();
   memset(&data, 0xAA, sizeof(data));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data.TileBasedDeferredRenderer == TRUE);
   CHECK(bytes_are_zero(bytes, 4, sizeof(data)));
   CHECK(sink_contains("Type=1005 DataSize=4 "
                       "answer=TileBasedDeferredRenderer=TRUE"));

   caps.DataSize = 8;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_contains("accepted DataSize=4)"));
}

/* 用例 9b：1006 的可编程采样位置层级。ProgrammableSamplePositionsTier 由 0027 版
 * （DataSize=36）引入，在 32 字节处，此后十五版都在同一位移（表里逐版核对）。含该
 * 字段的每一版：返回成功，字段为 NOT_SUPPORTED（0），其余字段与用例 9 相同，回答
 * 行末尾是 ProgrammableSamplePositionsTier=0，原因行写一次（硬件光栅化不按采样位置
 * 表取点）。不含该字段的 28、32 字节两版：DataSize 之外的字节保持 0xAA，回答行与
 * 原因行都不提这一项。核心级查询，所以复制队列时间戳为假。 */
#define CAPS_1006_HEAD                                                         \
   "answer=ResourceBindingTier=2 ResourceHeapTier=2 CrossNodeSharingTier=0"
#define CAPS_1006_PSP " ProgrammableSamplePositionsTier=0"
/* 重心坐标一项由 _0033 版追加在末尾，报真与报假两种。 */
#define CAPS_1006_BARY_TRUE " BarycentricsSupported=TRUE"
#define CAPS_1006_BARY_FALSE " BarycentricsSupported=FALSE"
#define CAPS_1006_CQT " CopyQueueTimestampQueriesSupported=FALSE"
#define CAPS_1006_WBI " WriteBufferImmediateQueueFlags=0x77"
#define CAPS_1006_ALL CAPS_1006_HEAD CAPS_1006_CQT CAPS_1006_WBI CAPS_1006_PSP
/* 增强屏障能力位只在 0089 版（124 字节）有，追加在摘要串末尾。 */
#define CAPS_1006_EB " EnhancedBarriersSupported=1"
#define CAPS_1006_ALL_EB CAPS_1006_ALL CAPS_1006_EB
#define CAPS_1006_EB_LINE                                                      \
   "enhanced barriers supported: pfnBarrier handles all barriers, the "        \
   "runtime no longer calls pfnResourceBarrier"
#define CAPS_1006_PSP_REASON                                                   \
   "Type=1006 ProgrammableSamplePositionsTier=0: programmable sample "         \
   "positions: tier 0 because hardware rasterization does not follow a "       \
   "programmable sample location table"

static void
case_d3d12_options_sample_positions(void)
{
#define PSP_VER(t, expected_size, answer)                                      \
   { sizeof(t), offsetof(t, ProgrammableSamplePositionsTier), expected_size,   \
     answer }
   static const struct {
      size_t size;
      size_t psp_offset;
      UINT expected_size;
      const char *answer;
   } vers[] = {
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0027, 36,
              CAPS_1006_HEAD CAPS_1006_PSP),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0031, 40,
              CAPS_1006_HEAD CAPS_1006_CQT CAPS_1006_PSP),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0032, 44, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0033, 52, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0041, 60, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0052, 64, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0053, 68, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0054, 72, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0062, 92, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0073, 100, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0080, 104, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0081, 108, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0083, 116, CAPS_1006_ALL),
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0086, 120, CAPS_1006_ALL),
      /* 开发板实测的查询大小。 */
      PSP_VER(D3D12DDI_D3D12_OPTIONS_DATA_0089, 124, CAPS_1006_ALL_EB),
   };
#undef PSP_VER
   static const UINT without[] = {
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0025),
   };
   const size_t cqt_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032,
                                   CopyQueueTimestampQueriesSupported);
   const size_t wbi_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032,
                                   WriteBufferImmediateQueueFlags);
   const size_t eb_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089,
                                   EnhancedBarriersSupported);
   const size_t vi_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033,
                                   ViewInstancingTier);
   const size_t rp_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0053,
                                   RenderPassTier);
   const size_t bgp_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0062,
                                    BackgroundProcessingSupported);
   const size_t sfb_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0073,
                                   SamplerFeedbackTier);
   const size_t bary_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033,
                                    BarycentricsSupported);
   /* 核心级的回答用开关 core 明确给出：不设开关时最终等级是逐项判定的结果
    * （本驱动目前是 11_0），核心级只剩这条路径。 */
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[144];
   char line[128];
   size_t i;

   /* 视口号与层号输出能力在架构 10 上按几何着色器开关回答；本用例固定开关为
    * 1，不读这台电脑的 RK_VK_GS，结束时恢复。 */
   d3d12_caps_set_test_gs_switch(1);

   for (i = 0; i < N_ELEMENTS(vers); i++) {
      D3D12DDIARG_GETCAPS caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS,
                                           buf, vers[i].expected_size);
      const UINT size = vers[i].expected_size;
      const int has_bary_size = size >= bary_off + sizeof(BOOL);

      CHECK(vers[i].size == size);
      CHECK(vers[i].psp_offset == 32);
      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      /* 层级字段：4 字节的枚举，值 0。 */
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0027 *)buf)
               ->ProgrammableSamplePositionsTier ==
            D3D12DDI_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED);
      CHECK(bytes_are_zero(buf, 32, 36));
      /* 现有字段不变：两个层级为 2，视口号与层号输出能力在 16 字节处为 1，
       * 其余到复制队列时间戳为 0。 */
      CHECK(buf[0] == 2 && buf[16] == 1);
      CHECK(bytes_are_zero(buf, 1, 16));
      CHECK(bytes_are_zero(buf, 17, 20));
      CHECK(buf[20] == 1 && bytes_are_zero(buf, 21, 24));
      CHECK(buf[24] == 2 && bytes_are_zero(buf, 25, 28) && buf[28] == 1 &&
            bytes_are_zero(buf, 29, 32));
      if (size >= wbi_off + 4) {
         const int has_vi = size >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0033);
         const int has_rp = size >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0053);
         const int has_bgp = size >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0062);
         const int has_eb = size >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089);
         const int has_bary = size >= bary_off + sizeof(BOOL);

         CHECK(bytes_are_zero(buf, 36, wbi_off));
         CHECK(buf[wbi_off] == 0x77 &&
               bytes_are_zero(buf, wbi_off + 1, has_vi ? vi_off : size));
         /* 0033 版起 ViewInstancingTier 为 1，0053 版起 RenderPassTier 为 1，
          * 0062 版起 BackgroundProcessingSupported 为 1，0089 版末尾增强屏障位
          * 为 1，0033 版起 BarycentricsSupported 为 1（排在 ViewInstancingTier
          * 之后、0053 版的 ReservedBufferPlacementSupported 之前）；其余字节为 0。 */
         if (has_vi) {
            const size_t next = has_rp ? rp_off : size;

            CHECK(buf[vi_off] == 1);
            if (has_bary) {
               CHECK(bytes_are_zero(buf, vi_off + 4, bary_off));
               CHECK(buf[bary_off] == 1 &&
                     bytes_are_zero(buf, bary_off + 1, next));
            } else {
               CHECK(bytes_are_zero(buf, vi_off + 4, next));
            }
         }
         if (has_rp)
            check_render_pass_and_rt(buf, rp_off, has_bgp ? bgp_off : size);
         if (has_bgp) {
            const int has_sfb =
               size >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0073);

            CHECK(buf[bgp_off] == 1 &&
                  bytes_are_zero(buf, bgp_off + 1,
                                 has_sfb ? OPTIONS_MESH_OFF
                                         : (has_eb ? eb_off : size)));
            if (has_sfb) {
               CHECK(buf[OPTIONS_MESH_OFF] == 10 &&
                     bytes_are_zero(buf, OPTIONS_MESH_OFF + 1, sfb_off));
            }
            /* _0073 版起 96 字节处是采样器反馈层级：按判定回答，本适配器的
             * 可编程采样位置层级是 0，回答 0。 */
            if (has_sfb) {
               CHECK(buf[sfb_off] == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
                     options_mesh_tail_ok(buf, sfb_off + 4,
                                          has_eb ? eb_off : size));
            }
         }
         /* 0089 版末尾的增强屏障位为 1，其后到 DataSize 为 0。 */
         if (has_eb) {
            CHECK(buf[eb_off] == 1 && bytes_are_zero(buf, eb_off + 1, size));
         }
      } else {
         CHECK(bytes_are_zero(buf, 36, size));
      }
      CHECK(cqt_off + 4 > size || bytes_are_zero(buf, cqt_off, cqt_off + 4));
      CHECK(buf[size] == 0xAA);
      snprintf(line, sizeof(line), "Type=1006 DataSize=%u %s", size,
               vers[i].answer);
      CHECK(sink_contains(line));
      /* 0033 版及以后摘要末尾带重心坐标一项，更早的版本不带。 */
      CHECK(sink_contains(CAPS_1006_BARY_TRUE) == has_bary_size);
      CHECK(sink_count(CAPS_1006_PSP_REASON) == 1);
   }

   /* 原因行同一进程只写一次：不清计数连查两次，第二次不再写。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(sink_count(CAPS_1006_PSP_REASON) == 1);
   }

   /* 不含该字段的两版：哨兵字节不动，回答与原因行都不写这一项。 */
   for (i = 0; i < N_ELEMENTS(without); i++) {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, without[i]);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(buf[0] == 2 && buf[24] == 2);
      /* 28 字节处是 _0025 版加的深度范围测试位：32 字节版为 1，28 字节版没有。 */
      if (without[i] >= 32)
         CHECK(buf[28] == 1 && bytes_are_zero(buf, 32, without[i]));
      else
         CHECK(bytes_are_zero(buf, 28, without[i]));
      CHECK(buf[without[i]] == 0xAA);
      CHECK(buf[35] == 0xAA);
      CHECK(!sink_contains("ProgrammableSamplePositionsTier"));
   }

   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 9c：1006 的增强屏障能力位。EnhancedBarriersSupported 由 0089 版在末尾追加，
 * 位移等于前一版 0086 的 120 字节：报真、摘要串追加一项、写一行说明，调两次仍只
 * 一行。0086 版（120 字节）不含这个字段，预填的 0xCD 从第 120 字节起保持不动，
 * 摘要串与说明行都不提它。124 是开发板实测的查询大小。 */
static void
case_d3d12_options_enhanced_barriers(void)
{
   const size_t wbi_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032,
                                   WriteBufferImmediateQueueFlags);
   const size_t eb_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089,
                                   EnhancedBarriersSupported);
   const size_t eb_size = sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089);
   const size_t vi_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033,
                                   ViewInstancingTier);
   const size_t rp_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0053,
                                   RenderPassTier);
   const size_t bgp_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0062,
                                    BackgroundProcessingSupported);
   const size_t sfb_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0073,
                                   SamplerFeedbackTier);
   /* 核心级的回答用开关 core 明确给出（不设开关时最终等级是逐项判定的 11_0）。 */
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[144];
   D3D12DDIARG_GETCAPS caps;

   CHECK(eb_off == sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086));
   CHECK(eb_size == 124);

   /* 视口号与层号输出能力与两个层级按架构 10、开关打开回答。 */
   d3d12_caps_set_test_gs_switch(1);

   /* 开发板实测的查询大小，核心级：复制队列时间戳为假。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xCD, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, eb_size);
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
            ->EnhancedBarriersSupported == TRUE);
   CHECK(buf[0] == 2 && buf[16] == 1);
   CHECK(bytes_are_zero(buf, 1, 16));
   CHECK(bytes_are_zero(buf, 17, 20));
   CHECK(buf[20] == 1 && bytes_are_zero(buf, 21, 24));
   CHECK(buf[24] == 2 && bytes_are_zero(buf, 25, 28) && buf[28] == 1 &&
         bytes_are_zero(buf, 29, 40));
   CHECK(buf[wbi_off] == 0x77 &&
         bytes_are_zero(buf, wbi_off + 1, vi_off));
   /* 48 是 0033 版起的 BarycentricsSupported（排在 ViewInstancingTier 之后）。 */
   CHECK(buf[vi_off] == 1 && bytes_are_zero(buf, vi_off + 4, 48));
   CHECK(buf[48] == 1 && bytes_are_zero(buf, 49, rp_off));
   check_render_pass_and_rt(buf, rp_off, bgp_off);
   CHECK(buf[bgp_off] == 1 &&
         bytes_are_zero(buf, bgp_off + 1, OPTIONS_MESH_OFF));
   CHECK(buf[OPTIONS_MESH_OFF] == 10 &&
         bytes_are_zero(buf, OPTIONS_MESH_OFF + 1, sfb_off));
   CHECK(buf[sfb_off] == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
         options_mesh_tail_ok(buf, sfb_off + 4, eb_off));
   CHECK(buf[eb_off] == 1 && bytes_are_zero(buf, eb_off + 1, eb_size));
   CHECK(buf[eb_size] == 0xCD);
   CHECK(sink_contains("Type=1006 DataSize=124 answer=ResourceBindingTier=2 "
                       "ResourceHeapTier=2 CrossNodeSharingTier=0 "
                       "CopyQueueTimestampQueriesSupported="
                       "FALSE WriteBufferImmediateQueueFlags=0x77 "
                       "ProgrammableSamplePositionsTier=0" CAPS_1006_EB));
   CHECK(sink_contains("RenderPassTier=1 ViewInstancingTier=1"
                       " BackgroundProcessingSupported=TRUE"));
   CHECK(sink_count(CAPS_1006_EB_LINE) == 1);

   /* 说明行同一进程只写一次：不清计数连查两次，第二次不再写。 */
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
            ->EnhancedBarriersSupported == TRUE);
   CHECK(sink_count(CAPS_1006_EB_LINE) == 1);

   /* 前一版 0086：这个字段不在结构里，回答之后从第 120 字节起与预填值相同，摘要
    * 串与说明行都不提这一项（第 88 字节的后台处理支持位仍为 TRUE）。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xCD, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf,
                    sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(bytes_are_value(buf, sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086),
                         sizeof(buf), 0xCD));
   CHECK(buf[0] == 2 && buf[24] == 2);
   CHECK(buf[wbi_off] == 0x77 && bytes_are_zero(buf, wbi_off + 1, vi_off));
   /* 48 是 0033 版起的 BarycentricsSupported（排在 ViewInstancingTier 之后）。 */
   CHECK(buf[vi_off] == 1 && bytes_are_zero(buf, vi_off + 4, 48));
   CHECK(buf[48] == 1 && bytes_are_zero(buf, 49, rp_off));
   check_render_pass_and_rt(buf, rp_off, bgp_off);
   CHECK(buf[bgp_off] == 1 &&
         bytes_are_zero(buf, bgp_off + 1, OPTIONS_MESH_OFF));
   CHECK(buf[OPTIONS_MESH_OFF] == 10 &&
         bytes_are_zero(buf, OPTIONS_MESH_OFF + 1, sfb_off));
   CHECK(buf[sfb_off] == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
         options_mesh_tail_ok(buf, sfb_off + 4,
                              sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086)));
   CHECK(!sink_contains("EnhancedBarriersSupported"));
   CHECK(sink_count(CAPS_1006_EB_LINE) == 0);

   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 9d：1006 的跨节点共享层级。适配器只有一个节点，CrossNodeSharingTier 显式
 * 回答 NOT_SUPPORTED（0），摘要写出这一项，第一次回答写一行原因，同一进程只写
 * 一次。28 字节是最小版本，124 字节是开发板实测的查询大小；摘要行也是每类只写第
 * 一次，两次查询各清一次计数。 */
#define CAPS_1006_CROSS_NODE_REASON                                            \
   "Type=1006 CrossNodeSharingTier=0 (NOT_SUPPORTED): this adapter has one node"

static void
case_d3d12_options_cross_node(void)
{
   static const UINT sizes[] = { 28, 124 };
   const size_t cross_node_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003, CrossNodeSharingTier);
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[144];
   size_t i;

   /* 4 字节的枚举，在绑定层级与堆层级之间；后续各版只追加字段，位移不变。 */
   CHECK(cross_node_off == 12);
   CHECK(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089, CrossNodeSharingTier) ==
         cross_node_off);

   d3d12_caps_set_test_gs_switch(1);
   for (i = 0; i < N_ELEMENTS(sizes); i++) {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, sizes[i]);
      char line[128];

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf)
                  ->CrossNodeSharingTier ==
               D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED);
      CHECK(bytes_are_zero(buf, cross_node_off, cross_node_off + 4));
      snprintf(line, sizeof(line),
               "Type=1006 DataSize=%u answer=ResourceBindingTier=2 "
               "ResourceHeapTier=2 CrossNodeSharingTier=0",
               sizes[i]);
      CHECK(sink_contains(line));
      CHECK(sink_count(CAPS_1006_CROSS_NODE_REASON) == 1);
   }

   /* 原因行同一进程只写一次：不清计数连查两次，第二次不再写。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf)
                  ->CrossNodeSharingTier ==
               D3D12DDI_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED);
      CHECK(sink_count(CAPS_1006_CROSS_NODE_REASON) == 1);
   }
   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 9e：1006 的 WriteBufferImmediateQueueFlags 按三类视频的"已实现"取值回答。
 * 3D、COMPUTE、COPY 三位（0x7）恒报；三类视频各一位：解码 0x10、处理 0x20、编码
 * 0x40（d3d12umddi.h 的 D3D12DDI_COMMAND_QUEUE_FLAGS）。经
 * d3d12_video_caps_set_test_implemented 覆盖三个常量：
 *   - 三类都未实现：回答 0x7（开发板实测
 *     WriteBufferImmediateQueueFlags=0x7，DataSize=124），每类一行原因，连查两次
 *     仍每类一行；
 *   - 只开一类：只多那一位（0x17、0x27、0x47），另两类各一行原因；
 *   - 三类都已实现：回答 0x77，含视频三位 0x70，不写原因行；
 *   - 恢复常量（三类都为 1）：与三类都已实现相同。
 * 查询大小取开发板实测的 124 字节。 */
#define CAPS_1006_WBI_LACKS "Type=1006 WriteBufferImmediateQueueFlags lacks "

static void
case_d3d12_options_wbi_video(void)
{
   static const struct {
      int decode, process, encode;
      unsigned flags;
      int reasons; /* 原因行条数 */
   } rows[] = {
      { 0, 0, 0, 0x07, 3 },
      { 1, 0, 0, 0x17, 2 },
      { 0, 1, 0, 0x27, 2 },
      { 0, 0, 1, 0x47, 2 },
      { 1, 1, 1, 0x77, 0 },
   };
   const size_t wbi_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032,
                                   WriteBufferImmediateQueueFlags);
   const size_t eb_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089,
                                  EnhancedBarriersSupported);
   const size_t vi_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033,
                                   ViewInstancingTier);
   const size_t rp_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0053,
                                   RenderPassTier);
   const size_t bgp_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0062,
                                    BackgroundProcessingSupported);
   const size_t sfb_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0073,
                                   SamplerFeedbackTier);
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[144];
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);
   char line[96];
   size_t i;

   /* 位的取值照头文件。 */
   CHECK(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE == 0x10);
   CHECK(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS == 0x20);
   CHECK(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE == 0x40);

   d3d12_caps_set_test_gs_switch(1);
   for (i = 0; i < N_ELEMENTS(rows); i++) {
      d3d12_video_caps_set_test_implemented(rows[i].decode, rows[i].process,
                                            rows[i].encode);
      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0032 *)buf)
               ->WriteBufferImmediateQueueFlags ==
            (D3D12DDI_COMMAND_QUEUE_FLAGS)rows[i].flags);
      CHECK(buf[wbi_off] == rows[i].flags &&
            bytes_are_zero(buf, wbi_off + 1, vi_off));
      /* 48 是 0033 版起的 BarycentricsSupported（排在 ViewInstancingTier 之后）。 */
   CHECK(buf[vi_off] == 1 && bytes_are_zero(buf, vi_off + 4, 48));
   CHECK(buf[48] == 1 && bytes_are_zero(buf, 49, rp_off));
      check_render_pass_and_rt(buf, rp_off, bgp_off);
      CHECK(buf[bgp_off] == 1 &&
            bytes_are_zero(buf, bgp_off + 1, OPTIONS_MESH_OFF));
      CHECK(buf[OPTIONS_MESH_OFF] == 10 &&
            bytes_are_zero(buf, OPTIONS_MESH_OFF + 1, sfb_off));
      CHECK(buf[sfb_off] == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
            options_mesh_tail_ok(buf, sfb_off + 4, eb_off));
      CHECK(buf[124] == 0xAA);
      snprintf(line, sizeof(line), " WriteBufferImmediateQueueFlags=0x%x ",
               rows[i].flags);
      CHECK(sink_contains(line));
      CHECK(sink_count(CAPS_1006_WBI_LACKS) == rows[i].reasons);
      CHECK(sink_count(CAPS_1006_WBI_LACKS "VIDEO_DECODE (0x10): "
                       "D3D12_VIDEO_IMPLEMENTED_DECODE=0, this video class "
                       "is not implemented") == !rows[i].decode);
      CHECK(sink_count(CAPS_1006_WBI_LACKS "VIDEO_PROCESS (0x20): "
                       "D3D12_VIDEO_IMPLEMENTED_PROCESS=0") ==
            !rows[i].process);
      CHECK(sink_count(CAPS_1006_WBI_LACKS "VIDEO_ENCODE (0x40): "
                       "D3D12_VIDEO_IMPLEMENTED_ENCODE=0") == !rows[i].encode);
      /* 同一原因只写第一次：不清计数再查一次，条数不变。 */
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(sink_count(CAPS_1006_WBI_LACKS) == rows[i].reasons);
   }

   /* 恢复常量：三类都为 1，回答 0x77。 */
   d3d12_video_caps_set_test_implemented(-1, -1, -1);
   CHECK(d3d12_video_caps_implemented(D3D12_VIDEO_CLASS_DECODE) == 1);
   CHECK(d3d12_video_caps_implemented(D3D12_VIDEO_CLASS_PROCESS) == 1);
   CHECK(d3d12_video_caps_implemented(D3D12_VIDEO_CLASS_ENCODE) == 1);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(buf[wbi_off] == 0x77 && (buf[wbi_off] & 0x70) == 0x70);
   CHECK(sink_count(CAPS_1006_WBI_LACKS) == 0);
   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 9f：1006 的 RaytracingTier 与 PanVK 的光追开关 RK_VK_RT。回答由
 * d3d12_caps_rt_for_adapter 合成：后端报告光追管线时回答 1.2，后端不报告时一律
 * 回答 0 并写一行原因（RK_VK_RT=0、架构号小于 10、没有硬件事实三种依据各一例）。
 * 光线追踪没有前端开关：环境里设已删去的测试开关为 "0"、"1_1"、"on" 时回答仍是
 * 1.2，也不写任何关于它的行（证明不再读取）。1006 在最低含这一项的 _0054 版（72 字节）
 * 与最高版 _0089（开发板实测的 124 字节）上回答，同一大小下两种回答只有这一项不同
 * （这些字节的取值已由用例 9 逐版核对）。硬件事实取开发板实测的 GPU 号
 * 0xa8670005（架构 10）与架构 9 的型号号 0x96000005。 */
static void
case_d3d12_options_raytracing_tier(void)
{
   /* PanVK 的光追开关原文：只有 "0" 关。 */
   static const struct {
      const char *text;
      int on;
   } pipeline_switches[] = {
      { NULL, 1 }, { "", 1 }, { "0", 0 }, { "1", 1 }, { "on", 1 },
   };
   /* 读开关的两份原文：PanVK 的光追开关未设与 "0"（struct d3d12_caps_switches 的
    * 最后一项 rt_pipeline）。 */
   static const struct d3d12_caps_switches rt_pipeline_open = {
      NULL, NULL, NULL, NULL, NULL, NULL, NULL
   };
   static const struct d3d12_caps_switches rt_pipeline_off = {
      NULL, NULL, NULL, NULL, NULL, NULL, "0"
   };
   /* 已删去的测试开关的名字与用它设的三个取值。名字分三段拼出：驱动里不再读它，
    * 源码中因此搜不到这一个整名，本用例设它是为了证明回答不变。 */
   static const char ignored_rt_switch[] = "RK_" "D3D12" "_RT";
   static const char *const ignored_rt_texts[] = { "0", "1_1", "on" };
   const size_t rt_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0054, RaytracingTier);
   unsigned char buf_supported[144];
   unsigned char buf_off[144];
   struct d3d12_caps_switch_state sw;
   struct d3d12_caps_rt_result res;
   D3D12DDIARG_GETCAPS caps;
   char saved_rt[64];
   char saved_vk_rt[64];
   DWORD n_saved_rt;
   DWORD n_saved_vk_rt;
   int had_rt;
   int had_vk_rt;
   size_t i;

   /* 枚举取值照头文件，三个取值都在；_0054 是第一个含这一项的版本。 */
   CHECK(D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED == 0);
   CHECK(D3D12DDI_RAYTRACING_TIER_1_0 == 10);
   CHECK(D3D12DDI_RAYTRACING_TIER_1_1 == 11);
   CHECK(D3D12DDI_RAYTRACING_TIER_1_2 == 12);
   CHECK(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0054) == 72);
   CHECK(rt_off == 68);

   for (i = 0; i < N_ELEMENTS(pipeline_switches); i++)
      CHECK(d3d12_caps_rt_pipeline_switch_from_text(
               pipeline_switches[i].text) == pipeline_switches[i].on);

   /* 合成的四种情况：架构 10 且开关打开回答 1.2；开关关闭、架构 9、没有硬件事实
    * 都回答 0，basis 各写一条。 */
   {
      struct d3d12_caps_adapter_hw hw;

      memset(&hw, 0, sizeof(hw));
      hw.valid = 1;
      hw.gpu_id = 0xa8670005u;
      d3d12_caps_rt_for_adapter(&hw, 1, &res);
      CHECK(res.arch == 10);
      CHECK(res.panvk_pipeline == 1);
      CHECK(res.tier == D3D12_CAPS_RT_TIER_1_2);
      CHECK(res.basis == D3D12_CAPS_RT_SUPPORTED);

      d3d12_caps_rt_for_adapter(&hw, 0, &res);
      CHECK(res.panvk_pipeline == 0);
      CHECK(res.tier == D3D12_CAPS_RT_TIER_NOT_SUPPORTED);
      CHECK(res.basis == D3D12_CAPS_RT_PIPELINE_SWITCH_OFF);

      hw.gpu_id = 0x96000005u;
      d3d12_caps_rt_for_adapter(&hw, 1, &res);
      CHECK(res.arch == 9);
      CHECK(res.panvk_pipeline == 0);
      CHECK(res.tier == D3D12_CAPS_RT_TIER_NOT_SUPPORTED);
      CHECK(res.basis == D3D12_CAPS_RT_ARCH);

      hw.valid = 0;
      d3d12_caps_rt_for_adapter(&hw, 1, &res);
      CHECK(res.tier == D3D12_CAPS_RT_TIER_NOT_SUPPORTED);
      CHECK(res.basis == D3D12_CAPS_RT_NO_HW);
      d3d12_caps_rt_for_adapter(NULL, 1, &res);
      CHECK(res.tier == D3D12_CAPS_RT_TIER_NOT_SUPPORTED);
      CHECK(res.basis == D3D12_CAPS_RT_NO_HW);
   }

   /* 读开关：钩子路径不读这台电脑的环境变量，光线追踪只剩 PanVK 的那一个开关。 */
   d3d12_log_reset_for_test();
   sink_reset();
   {
      struct d3d12_caps_switch_state s;

      d3d12_caps_set_test_switches(&rt_pipeline_open);
      d3d12_caps_read_switches(&s);
      CHECK(s.rt_pipeline_off == 0);
      CHECK(sink_count(ignored_rt_switch) == 0);
      d3d12_caps_set_test_switches(&rt_pipeline_off);
      d3d12_caps_read_switches(&s);
      CHECK(s.rt_pipeline_off == 1);
      d3d12_caps_set_test_switches(NULL);
   }

   /* 环境里设了已删去的测试开关也不读：三种取值下回答仍是 1.2，且不写关于它的行。
    * 环境由调用前的取值还原，同一进程里的其它用例不受影响；RK_VK_RT 一并清空，
    * 避免这台电脑上的取值影响回答。 */
   n_saved_rt =
      GetEnvironmentVariableA(ignored_rt_switch, saved_rt, sizeof(saved_rt));
   had_rt = n_saved_rt > 0 && n_saved_rt < sizeof(saved_rt);
   n_saved_vk_rt =
      GetEnvironmentVariableA("RK_VK_RT", saved_vk_rt, sizeof(saved_vk_rt));
   had_vk_rt = n_saved_vk_rt > 0 && n_saved_vk_rt < sizeof(saved_vk_rt);
   SetEnvironmentVariableA("RK_VK_RT", NULL);
   for (i = 0; i < N_ELEMENTS(ignored_rt_texts); i++) {
      struct d3d12_caps_switch_state s;

      SetEnvironmentVariableA(ignored_rt_switch, ignored_rt_texts[i]);
      d3d12_caps_set_test_switches(NULL);
      d3d12_log_reset_for_test();
      sink_reset();
      d3d12_caps_read_switches(&s);
      s.hw.valid = 1;
      s.hw.gpu_id = 0xa8670005u;
      memset(buf_supported, 0xAA, sizeof(buf_supported));
      caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf_supported, 72);
      CHECK(d3d12_caps_get(&s, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0054 *)buf_supported)
               ->RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_2);
      CHECK(sink_count(ignored_rt_switch) == 0);
   }
   SetEnvironmentVariableA(ignored_rt_switch, had_rt ? saved_rt : NULL);
   SetEnvironmentVariableA("RK_VK_RT", had_vk_rt ? saved_vk_rt : NULL);

   /* _0054（最低含这一项的版本）：架构 10、RK_VK_RT 打开，回答 1.2，不写原因行。 */
   d3d12_log_reset_for_test();
   sink_reset();
   sw = adapter_state(NULL, NULL);
   memset(buf_supported, 0xAA, sizeof(buf_supported));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf_supported, 72);
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0054 *)buf_supported)
            ->RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_2);
   CHECK(sink_contains(" RaytracingTier=12 (1_2)"));
   CHECK(sink_count("RaytracingTier=0 (NOT_SUPPORTED): ") == 0);

   /* RK_VK_RT="0"：回答 0，第一次回答写出原因（架构号与开关原文）。 */
   d3d12_log_reset_for_test();
   sink_reset();
   sw.rt_pipeline_off = 1;
   memset(buf_off, 0xAA, sizeof(buf_off));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf_off, 72);
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0054 *)buf_off)->RaytracingTier ==
         D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   CHECK(sink_contains(" RaytracingTier=0 (NOT_SUPPORTED)"));
   CHECK(sink_count("pfnGetCaps: Type=1006 RaytracingTier=0 (NOT_SUPPORTED): "
                   "RK_VK_RT=0 turns off VK_KHR_ray_tracing_pipeline in PanVK "
                   "(arch 10, RK_VK_RT=\"0\")") == 1);
   /* 同一原因只写第一次：再查一次仍是一行。 */
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(sink_count("RaytracingTier=0 (NOT_SUPPORTED): ") == 1);

   /* 两种回答只有这一项不同：其余字节逐字节相同，缓冲末尾不动。 */
   CHECK(memcmp(buf_supported, buf_off, rt_off) == 0);
   CHECK(memcmp(buf_supported + rt_off + sizeof(D3D12DDI_RAYTRACING_TIER),
                buf_off + rt_off + sizeof(D3D12DDI_RAYTRACING_TIER),
                72 - rt_off - sizeof(D3D12DDI_RAYTRACING_TIER)) == 0);
   CHECK(buf_supported[72] == 0xAA && buf_off[72] == 0xAA);

   /* 架构 9：同样回答 0，原因写架构号。 */
   sw = adapter_state(NULL, NULL);
   sw.hw.gpu_id = 0x96000005u;
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0054 *)buf_off)->RaytracingTier ==
         D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   CHECK(sink_count("pfnGetCaps: Type=1006 RaytracingTier=0 (NOT_SUPPORTED): "
                   "PanVK reports the VK_KHR_ray_tracing_pipeline extension on "
                   "arch 10 and above only (arch 9, RK_VK_RT=not \"0\")") == 1);

   /* 没有硬件事实（旧的内核驱动或设备尚未启动）：回答 0，原因写 hw.valid=0。 */
   sw = adapter_state_no_hw(NULL, NULL);
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0054 *)buf_off)->RaytracingTier ==
         D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   CHECK(sink_count("pfnGetCaps: Type=1006 RaytracingTier=0 (NOT_SUPPORTED): "
                   "the adapter private info carries no GPU id (hw.valid=0), "
                   "the GPU architecture is unknown and PanVK reports the "
                   "VK_KHR_ray_tracing_pipeline extension on arch 10 and above "
                   "only (hw.valid=0)") == 1);

   /* _0089（最高版，开发板实测的 124 字节）：同上两态，只有这一项不同。 */
   sw = adapter_state(NULL, NULL);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf_supported, 0xAA, sizeof(buf_supported));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf_supported, 124);
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf_supported)
            ->RaytracingTier == D3D12DDI_RAYTRACING_TIER_1_2);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf_supported)
            ->EnhancedBarriersSupported == TRUE);
   CHECK(sink_contains(" RaytracingTier=12 (1_2)"));

   d3d12_log_reset_for_test();
   sink_reset();
   sw.rt_pipeline_off = 1;
   memset(buf_off, 0xAA, sizeof(buf_off));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf_off, 124);
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf_off)->RaytracingTier ==
         D3D12DDI_RAYTRACING_TIER_NOT_SUPPORTED);
   CHECK(memcmp(buf_supported, buf_off, rt_off) == 0);
   CHECK(memcmp(buf_supported + rt_off + sizeof(D3D12DDI_RAYTRACING_TIER),
                buf_off + rt_off + sizeof(D3D12DDI_RAYTRACING_TIER),
                124 - rt_off - sizeof(D3D12DDI_RAYTRACING_TIER)) == 0);
   CHECK(buf_off[124] == 0xAA);
   CHECK(sink_contains(" RaytracingTier=0 (NOT_SUPPORTED)"));
}
/* 用例 9：1006 D3D12 选项。头文件十七版结构都收，资源绑定层级为 1、资源堆层级
 * 为 2（层级 2 的堆能混放缓冲与两类纹理）；CopyQueueTimestampQueriesSupported
 * 在含该字段的版本（0031 及以后）按驱动等级回答：核心级与普通级报假并写一行
 * 原因（运行时在这两个等级的设备上不让建 COPY_QUEUE_TIMESTAMP 堆），11_0 报真；
 * WriteBufferImmediateQueueFlags 在含该字段的版本（0032 及以后）报 3D、COMPUTE、
 * COPY 三位与三类视频的三位（0x77，三类视频都已实现；按已实现取值变化的回答见
 * 用例 9e），其余字节为 0。 */
static void
case_d3d12_options(void)
{
   static const UINT sizes[] = {
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0025),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0027),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0031),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0032),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0033),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0041),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0052),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0053),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0054),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0062),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0073),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0080),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0081),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0083),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089),
   };
   const size_t cqt_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032,
                                   CopyQueueTimestampQueriesSupported);
   const size_t wbi_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0032,
                                   WriteBufferImmediateQueueFlags);
   const size_t eb_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089,
                                   EnhancedBarriersSupported);
   const size_t vi_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033,
                                   ViewInstancingTier);
   const size_t rp_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0053,
                                   RenderPassTier);
   const size_t bgp_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0062,
                                    BackgroundProcessingSupported);
   const size_t sfb_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0073,
                                   SamplerFeedbackTier);
   /* 核心级的回答用开关 core 明确给出（不设开关时最终等级是逐项判定的 11_0）。 */
   struct d3d12_caps_switch_state core = decide("core", NULL);
   struct d3d12_caps_switch_state generic = decide("generic", NULL);
   struct d3d12_caps_switch_state level_11_0 = decide("11_0", NULL);
   const size_t vp_rt_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003,
               VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation);
   const size_t logic_op_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003, OutputMergerLogicOp);
   unsigned char buf[144];
   size_t i;

   /* 视口号与层号输出能力在架构 10 上按几何着色器开关回答，网格能力位另按网格
    * 开关；本组固定两个开关为 1，不读这台电脑的 RK_VK_GS 与 RK_VK_MESH，结束时
    * 恢复。 */
   d3d12_caps_set_test_gs_switch(1);
   d3d12_caps_set_test_mesh_switch(1);

   /* MeshShaderTier 由 _0073 版在 92 字节处追加（各版之后同一位移）。 */
   const size_t mesh_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0073,
                                    MeshShaderTier);
   CHECK(mesh_off == 92);
   CHECK(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089, MeshShaderTier) ==
         mesh_off);

   /* 两个层级字段的位移：ViewInstancingTier 由 0033 版在 44 字节处追加，
    * RenderPassTier 由 0053 版在 64 字节处追加（各版之后同一位移，单测逐版核对）。
    * OutputMergerLogicOp 是最小版本的第 6 个字段，偏移 20（开发板实测的 28 与 124
    * 两版都在这一位移）。 */
   CHECK(vi_off == 44);
   CHECK(rp_off == 64);
   CHECK(logic_op_off == 20);
   CHECK(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089, ViewInstancingTier) == vi_off);
   CHECK(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089, RenderPassTier) == rp_off);

   /* 纯判定：只有 11_0 为真。 */
   CHECK(!d3d12_caps_copy_queue_timestamp_for_level(D3D12_CAPS_LEVEL_1_0_CORE));
   CHECK(
      !d3d12_caps_copy_queue_timestamp_for_level(D3D12_CAPS_LEVEL_1_0_GENERIC));
   CHECK(d3d12_caps_copy_queue_timestamp_for_level(D3D12_CAPS_LEVEL_11_0));

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(sizes); i++) {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, sizes[i]);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      /* ResourceBindingTier 在开头，ResourceHeapTier 在 24 字节处（各版相同，
       * d3d12_caps.c 有编译期断言）。 */
      CHECK(buf[0] == 2 && bytes_are_zero(buf, 1, 4));
      CHECK(buf[24] == 2 && bytes_are_zero(buf, 25, 28));
      /* 视口号与层号输出能力在 16 字节处：架构 10 且开关打开为 TRUE。 */
      CHECK(buf[vp_rt_off] == 1 &&
            bytes_are_zero(buf, vp_rt_off + 1, vp_rt_off + 4));
      CHECK(bytes_are_zero(buf, 4, vp_rt_off));
      /* 逻辑运算在 20 字节处：架构 10 为 TRUE（最小版本起各版都有这一字段）。 */
      CHECK(buf[logic_op_off] == 1 &&
            bytes_are_zero(buf, logic_op_off + 1, 24));
      /* 28 字节处是 _0025 版加的深度范围测试位（各驱动等级都报真）；32 字节起
       * 到复制队列时间戳字段之间为 0。28 字节的最小版（_0003）没有这一项，只核
       * 到 DataSize 为止，其后是未动过的填充。 */
      if (sizes[i] >= 32) {
         CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0025 *)buf)
                  ->DepthBoundsTestSupported == TRUE);
         CHECK(buf[28] == 1 &&
               bytes_are_zero(buf, 32,
                              sizes[i] < cqt_off ? sizes[i] : cqt_off));
      } else {
         CHECK(bytes_are_zero(buf, 28, sizes[i]));
      }
      if (sizes[i] >= cqt_off + sizeof(BOOL)) {
         /* 0031 及以后：核心级的复制队列时间戳报假（BOOL，4 字节）。 */
         CHECK(bytes_are_zero(buf, cqt_off, cqt_off + 4));
         if (sizes[i] >= wbi_off + sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS)) {
            /* 0032 及以后：WBI 标志 0x77，其后到该版 DataSize 的字段为 0；
             * 0033 版起有 ViewInstancingTier（架构 10、开关打开、6.5 → 1），
             * 0053 版起有 RenderPassTier（缺省支持 → 1），0089 版末尾的增强
             * 屏障位为 1。 */
            CHECK(buf[wbi_off] == 0x77 &&
                  bytes_are_zero(buf, wbi_off + 1, wbi_off + 4));
            CHECK(bytes_are_zero(
               buf, wbi_off + 4,
               sizes[i] >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0033)
                  ? vi_off
                  : sizes[i]));
            if (sizes[i] >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0033)) {
               const size_t bary_off =
                  offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033,
                           BarycentricsSupported);

               CHECK(buf[vi_off] == 1 &&
                     bytes_are_zero(buf, vi_off + 4, bary_off));
               CHECK(buf[bary_off] == 1 &&
                     bytes_are_zero(
                        buf, bary_off + 1,
                        sizes[i] >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0053)
                           ? rp_off
                           : sizes[i]));
            }
            if (sizes[i] >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0053)) {
               check_render_pass_and_rt(
                  buf, rp_off,
                  sizes[i] >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0062)
                     ? bgp_off
                     : sizes[i]);
            }
            if (sizes[i] >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0062)) {
               const int has_sfb =
                  sizes[i] >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0073);

               CHECK(buf[bgp_off] == 1 &&
                     bytes_are_zero(
                        buf, bgp_off + 1,
                        has_sfb ? mesh_off
                                : (sizes[i] >= sizeof(
                                       D3D12DDI_D3D12_OPTIONS_DATA_0089)
                                     ? eb_off
                                     : sizes[i])));
               /* _0073 版起 92 字节处是 MeshShaderTier：架构 10、几何与网格开关
                * 打开、最高档 6.9 不低于 6.5，回答 TIER_1（10）；96 字节处是
                * 采样器反馈层级：按判定回答，本适配器的可编程采样位置层级是 0，
                * 回答 0。其后全范围层号（_0081 版起）与网格图元统计含剔除图元
                * （_0086 版起）为真，每图元着色速率（_0083 版起）为假。 */
               if (has_sfb) {
                  CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0073 *)buf)
                           ->MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_1);
                  CHECK(buf[mesh_off] == 10 &&
                        bytes_are_zero(buf, mesh_off + 1, sfb_off));
                  CHECK(buf[sfb_off] ==
                           D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
                        bytes_are_zero(buf, sfb_off + 1, sfb_off + 4));
                  CHECK(options_mesh_tail_ok(
                     buf, sfb_off + 4,
                     sizes[i] >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089)
                        ? eb_off
                        : sizes[i]));
               }
            }
            if (sizes[i] >= sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089)) {
               CHECK(buf[eb_off] == 1 &&
                     bytes_are_zero(buf, eb_off + 1, sizes[i]));
            }
         } else {
            /* 只有复制队列时间戳字段的版本（_0031），其后字节为 0。 */
            CHECK(bytes_are_zero(buf, cqt_off + 4, sizes[i]));
         }
      } else {
         /* 更小的版本没有这两个字段，整段为 0。 */
         CHECK(bytes_are_zero(buf, cqt_off, sizes[i]));
      }
      CHECK(buf[sizes[i]] == 0xAA);
   }
   /* 开发板实测的查询是 DataSize=124（十七版中最大的一版）。 */
   CHECK(sizes[sizeof(sizes) / sizeof(sizes[0]) - 1] == 124);
   CHECK(sink_contains("Type=1006 DataSize=28 "
                       "answer=ResourceBindingTier=2 ResourceHeapTier=2 "
                       "CrossNodeSharingTier=0"));

   /* 原因行：核心级报假写一行（对象、字段、取值与原因），十七次查询只写
    * 第一次；不含该字段的 28 字节版不写。 */
   CHECK(sink_count("Type=1006 CopyQueueTimestampQueriesSupported=FALSE: "
                    "driver level 1_0_CORE") == 1);
   sink_reset();
   d3d12_log_reset_for_test();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(!sink_contains("CopyQueueTimestampQueriesSupported"));
      /* 28 字节的最小版（_0003）没有深度范围测试一位，摘要串也不写它。 */
      CHECK(!sink_contains("DepthBoundsTest"));
   }

   /* _0025 版（32 字节）：深度范围测试一位在 28 字节处报真，摘要串末尾写
    * DepthBoundsTest=TRUE；采样位置与复制队列时间戳的更后字段都没有。 */
   sink_reset();
   d3d12_log_reset_for_test();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 32);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0025 *)buf)
               ->DepthBoundsTestSupported == TRUE);
      CHECK(buf[28] == 1 && bytes_are_zero(buf, 32, 32));
      CHECK(sink_contains("Type=1006 DataSize=32 "
                          "answer=ResourceBindingTier=2 ResourceHeapTier=2 "
                          "CrossNodeSharingTier=0"));
      CHECK(sink_contains("DepthBoundsTest=TRUE"));
      CHECK(!sink_contains("WriteBufferImmediateQueueFlags"));
      CHECK(!sink_contains("ProgrammableSamplePositionsTier"));
   }

   /* 关键行每类只写第一次：计数（连同日志窗口）清掉之后单独再查两个代表
    * 大小，核对摘要里的两个新字段。40 字节是 0031（只有复制队列时间戳
    * 字段），124 是开发板实测的查询大小（两个字段都有）。 */
   sink_reset();
   d3d12_log_reset_for_test();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 40);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(sink_contains("Type=1006 DataSize=40 "
                          "answer=ResourceBindingTier=2 ResourceHeapTier=2 "
                          "CrossNodeSharingTier=0 "
                          "CopyQueueTimestampQueriesSupported=FALSE"));
      CHECK(!sink_contains("WriteBufferImmediateQueueFlags"));
      CHECK(!sink_contains("ViewInstancingTier"));
      CHECK(!sink_contains("RenderPassTier"));
   }
   sink_reset();
   d3d12_log_reset_for_test();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(sink_contains("CopyQueueTimestampQueriesSupported=FALSE "
                          "WriteBufferImmediateQueueFlags=0x77"));
      /* 0089 版的两个层级：缺省支持、架构 10 与开关打开、6.5。 */
      CHECK(sink_contains("RenderPassTier=1 ViewInstancingTier=1"));
      /* 开发板实测的查询大小（124）也有深度范围测试一位。 */
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->DepthBoundsTestSupported == TRUE);
      CHECK(sink_contains("DepthBoundsTest=TRUE"));
      CHECK(buf[124] == 0xAA);
   }

   /* 普通级同核心级：字段为 0，原因行写普通级的等级名。 */
   sink_reset();
   d3d12_log_reset_for_test();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&generic, &caps) == S_OK);
      CHECK(bytes_are_zero(buf, cqt_off, cqt_off + 4));
      CHECK(sink_contains("CopyQueueTimestampQueriesSupported=FALSE: driver "
                          "level 1_0_GENERIC"));
   }

   /* 11_0：字段为 1（BOOL，4 字节），摘要写 TRUE，不写原因行；其余字段与
    * 核心级相同。40 字节（只有该字段）与 124 字节（开发板实测的查询大小）
    * 各一次。 */
   sink_reset();
   d3d12_log_reset_for_test();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 40);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&level_11_0, &caps) == S_OK);
      CHECK(buf[cqt_off] == 1 &&
            bytes_are_zero(buf, cqt_off + 1, cqt_off + 4));
      CHECK(bytes_are_zero(buf, cqt_off + 4, 40));
      CHECK(buf[40] == 0xAA);
      CHECK(sink_contains("Type=1006 DataSize=40 "
                          "answer=ResourceBindingTier=2 ResourceHeapTier=2 "
                          "CrossNodeSharingTier=0 "
                          "CopyQueueTimestampQueriesSupported=TRUE"));
      CHECK(!sink_contains("CopyQueueTimestampQueriesSupported=FALSE"));
   }
   sink_reset();
   d3d12_log_reset_for_test();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);
      const size_t bary_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033,
                                       BarycentricsSupported);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&level_11_0, &caps) == S_OK);
      CHECK(buf[24] == 2 && bytes_are_zero(buf, 25, 28) && buf[28] == 1 &&
            bytes_are_zero(buf, 32, cqt_off));
      CHECK(buf[cqt_off] == 1 &&
            bytes_are_zero(buf, cqt_off + 1, cqt_off + 4));
      CHECK(buf[wbi_off] == 0x77 && bytes_are_zero(buf, wbi_off + 1, vi_off));
      CHECK(buf[vi_off] == 1 && bytes_are_zero(buf, vi_off + 4, bary_off));
      CHECK(buf[bary_off] == 1 && bytes_are_zero(buf, bary_off + 1, rp_off));
      check_render_pass_and_rt(buf, rp_off, bgp_off);
      CHECK(buf[bgp_off] == 1 &&
            bytes_are_zero(buf, bgp_off + 1, OPTIONS_MESH_OFF));
      CHECK(buf[OPTIONS_MESH_OFF] == 10 &&
            bytes_are_zero(buf, OPTIONS_MESH_OFF + 1, sfb_off));
      CHECK(buf[sfb_off] == D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED &&
            options_mesh_tail_ok(buf, sfb_off + 4, eb_off));
      CHECK(buf[eb_off] == 1 && bytes_are_zero(buf, eb_off + 1, 124));
      CHECK(buf[124] == 0xAA);
      CHECK(sink_contains("CopyQueueTimestampQueriesSupported=TRUE "
                          "WriteBufferImmediateQueueFlags=0x77"));
      CHECK(!sink_contains("CopyQueueTimestampQueriesSupported=FALSE"));
   }

   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 16);

      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(sink_contains("accepted DataSize=28,32,36,40,44,52,60,64,68,72,"
                          "92,100,104,108,116,120,124"));
   }

   /* 内部设备没有启用 nullDescriptor：绑定层级回答 1，并写一行原因（对象、
    * 字段、取值与原因），同一原因只写第一次。恢复缺省回答 2。 */
   d3d12_caps_set_test_internal_flags(0, -1);
   sink_reset();
   d3d12_log_reset_for_test();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(buf[0] == 1 && bytes_are_zero(buf, 1, 4));
      CHECK(sink_contains("Type=1006 DataSize=28 "
                          "answer=ResourceBindingTier=1 ResourceHeapTier=2 "
                          "CrossNodeSharingTier=0"));
      CHECK(sink_contains("Type=1006 ResourceBindingTier=1: the internal PanVK "
                          "device does not enable nullDescriptor"));
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(buf[0] == 1);
      CHECK(sink_count("Type=1006 ResourceBindingTier=1: the internal PanVK "
                       "device does not enable nullDescriptor") == 1);
   }
   d3d12_caps_set_test_internal_flags(-1, -1);
   sink_reset();
   d3d12_log_reset_for_test();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(buf[0] == 2);
      CHECK(!sink_contains("does not enable nullDescriptor"));
   }

   case_d3d12_options_sample_positions();
   case_d3d12_options_enhanced_barriers();
   case_d3d12_options_cross_node();
   case_d3d12_options_wbi_video();
   case_d3d12_options_raytracing_tier();

   /* 绑定层级按适配器私有信息的 GPU 号判架构：开发板 0xa8670005（v10）、v12 的
    * 0xcc800000、v13 的 0xdd800000 回答 2；JM 的 G57（0x90010000，架构 9）与
    * G52 r1（0x74020000，架构 7）回答 1；没有硬件事实时架构不明，回答 1 并写一行
    * 原因。 */
   {
      static const struct {
         int valid;
         uint32_t gpu_id;
         unsigned char tier;
      } ids[] = {
         { 1, 0xa8670005u, 2 }, { 1, 0xcc800000u, 2 }, { 1, 0xdd800000u, 2 },
         { 1, 0x90010000u, 1 }, { 1, 0x74020000u, 1 }, { 0, 0u, 1 },
      };
      struct d3d12_caps_switch_state hw = decide("core", NULL);
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      for (i = 0; i < N_ELEMENTS(ids); i++) {
         d3d12_log_reset_for_test();
         sink_reset();
         hw.hw.valid = ids[i].valid;
         hw.hw.gpu_id = ids[i].gpu_id;
         memset(buf, 0xAA, sizeof(buf));
         CHECK(d3d12_caps_get(&hw, &caps) == S_OK);
         CHECK(buf[0] == ids[i].tier);
         CHECK(sink_contains("Type=1006 the adapter private info carries no "
                             "GPU id") == !ids[i].valid);
      }
   }

   d3d12_caps_set_test_gs_switch(-1);
   d3d12_caps_set_test_mesh_switch(1);
}

/* 用例 10：1009 每个资源 32 位 GPU 虚拟地址（PanVK 缓冲上限与地址堆都放不下更大
 * 的单个资源）；节点号只收 0。 */
static void
case_gpuva(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDI_GPUVA_CAPS_0004 data;
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_GPUVA_CAPS, &data, sizeof(data));
   UINT node = 0;
   unsigned char *bytes = (unsigned char *)&data;

   d3d12_log_reset_for_test();
   sink_reset();
   caps.pInfo = &node;
   memset(&data, 0xAA, sizeof(data));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data.MaxGPUVirtualAddressBitsPerResource == 32);
   CHECK(bytes_are_zero(bytes, 4, sizeof(data)));
   CHECK(sink_contains("Type=1009 DataSize=4 "
                       "answer=MaxGPUVirtualAddressBitsPerResource=32"));

   node = 1;
   memset(&data, 0xAA, sizeof(data));
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(bytes[0] == 0xAA);
   CHECK(sink_count("Type=1009 node=1") == 1);
   caps.pInfo = NULL;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);

   caps.DataSize = 8;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_contains("accepted DataSize=4)"));
}

/* 运行时对 1012 列表的核对，照 D3D12Core.dll（10.0.26100.9549，x64）建设备
 * 路径里查询 1012 的那个函数逐条写成，次序相同：
 *   1. 列表里没有 5.1：校验串 "For now, driver must include shader model 5.1
 *      support in the list of shader models returned via
 *      D3D12DDICAPS_TYPE_0011_SHADER_MODELS caps query."；
 *   2. 一个正式版模型也没有："Driver did not report any supported shader
 *      models ..."；
 *   3. 正式版按 6.8、6.7 … 6.1、6.0、5.1 从高到低排，报出的第一档之下出现没报
 *      的一档、再往下又有报出的："Driver cannot have gaps in reported support
 *      for release shader models ..."。
 * 试验版（EXPERIMENTAL）取值不进第 2、3 条。任一条成立运行时都按 0x887A0020
 * 终止建设备。返回 NULL 表示收下，否则返回校验串的开头，失败时便于对照。 */
static const char *
runtime_check_shader_models(const D3D12DDI_SHADER_MODEL *models, UINT count)
{
   static const D3D12DDI_SHADER_MODEL release_high_to_low[] = {
      D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
      D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093,
      D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
      D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
      D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062,
      D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054,
      D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042,
      D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
      D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
      D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
   };
   unsigned reported = 0; /* 第 j 位：release_high_to_low[j] 被报出 */
   int has_5_1 = 0;
   int seen = 0;
   int gap = 0;
   UINT i;
   size_t j;

   for (i = 0; i < count; i++) {
      if (models[i] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011)
         has_5_1 = 1;
      for (j = 0; j < N_ELEMENTS(release_high_to_low); j++) {
         if (models[i] == release_high_to_low[j])
            reported |= 1u << j;
      }
   }
   if (!has_5_1)
      return "For now, driver must include shader model 5.1 support";
   if (reported == 0)
      return "Driver did not report any supported shader models";
   for (j = 0; j < N_ELEMENTS(release_high_to_low); j++) {
      if (reported & (1u << j)) {
         if (gap)
            return "Driver cannot have gaps in reported support";
         seen = 1;
      } else if (seen) {
         gap = 1;
      }
   }
   return NULL;
}

/* 照运行时的两次调用取 1012 的回答并过上面的核对。开发板实测这一类每次建设备
 * 调用两次，DataSize 都是 16；运行时第一次给个数 0、数组为空，第二次个数仍是
 * 第一次回来的值、数组是按这个个数清零的缓冲。两次任一失败或个数为 0，运行时
 * 判 "Driver did not respond to D3D12DDICAPS_TYPE_0011_SHADER_MODELS caps query
 * with a list of supported shader models."。返回值同 runtime_check_shader_models；
 * models 与 *count 留下第二次的回答。 */
static const char *
runtime_query_shader_models(const struct d3d12_caps_switch_state *sw,
                            D3D12DDI_SHADER_MODEL *models, UINT capacity,
                            UINT *count)
{
   static const char no_list[] = "Driver did not respond";
   D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 data;
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_0011_SHADER_MODELS, &data, sizeof(data));

   *count = 0;
   data.pNumShaderModelsSupported = count;
   data.pShaderModelsSupported = NULL;
   if (FAILED(d3d12_caps_get(sw, &caps)) || *count == 0)
      return no_list;
   if (*count > capacity)
      return "test buffer smaller than the reported count";
   memset(models, 0, *count * sizeof(models[0]));
   data.pNumShaderModelsSupported = count;
   data.pShaderModelsSupported = models;
   if (FAILED(d3d12_caps_get(sw, &caps)) || *count == 0)
      return no_list;
   return runtime_check_shader_models(models, *count);
}

/* 用例 11：1012 着色器模型的列表。最高一档按 d3d12_sm_rules.h 判定（架构 10
 * 的表值得 6.9），列表是 5.1 与 6.0～6.9 十一项。结构里是两个指针：先回个数、再填
 * 数组；数组为空时只回个数；容量不足时只写容量内的项而计数仍是 11；个数指针为空
 * 时拒绝；指针在清零后放回；没有硬件事实与架构号不在 10、12、13 里时按 6.0 回答
 * 并写一行原因；回答过运行时的核对。 */
static void
case_shader_models(void)
{
   static const D3D12DDI_SHADER_MODEL expected[] = {
      D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
      D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
      D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
      D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042,
      D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054,
      D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062,
      D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
      D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
      D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093,
      D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
      (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118,
   };
   const UINT expected_count = (UINT)N_ELEMENTS(expected);
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 data;
   D3D12DDI_SHADER_MODEL models[16];
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_0011_SHADER_MODELS, &data, sizeof(data));
   UINT count;
   size_t i;
   char line[160];

   d3d12_log_reset_for_test();
   sink_reset();

   /* 个数与数组都给：十一项写入，数量返回 11；第十二个位置留着调用前的值。 */
   count = (UINT)N_ELEMENTS(models);
   memset(models, 0xAA, sizeof(models));
   data.pNumShaderModelsSupported = &count;
   data.pShaderModelsSupported = models;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(count == expected_count);
   for (i = 0; i < expected_count; i++)
      CHECK(models[i] == expected[i]);
   CHECK(models[expected_count] == (D3D12DDI_SHADER_MODEL)0xAAAAAAAA);
   CHECK(data.pNumShaderModelsSupported == &count);
   CHECK(data.pShaderModelsSupported == models);
   /* 架构 10 的表值判到 6.9，没有不满足的条件：不写"停在某一档"的原因行，摘要串
    * 不带 capped_by。 */
   CHECK(sink_count("shader model capped at") == 0);
   CHECK(!sink_contains("capped_by="));
   sm_models_line(line, sizeof(line));
   CHECK(sink_contains(line));

   /* 容量 2：只写前两项，计数仍是 11。 */
   count = 2;
   memset(models, 0xAA, sizeof(models));
   data.pShaderModelsSupported = models;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(count == expected_count);
   CHECK(models[0] == expected[0] && models[1] == expected[1]);
   CHECK(models[2] == (D3D12DDI_SHADER_MODEL)0xAAAAAAAA);

   /* 数组为空：只回个数。 */
   count = 0;
   data.pShaderModelsSupported = NULL;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(count == expected_count);
   CHECK(data.pShaderModelsSupported == NULL);
   /* 回答了三次，一次也没有写"停在某一档"的原因行。 */
   CHECK(sink_count("shader model capped at") == 0);

   /* 个数指针为空：返回 E_INVALIDARG，写原因。 */
   data.pNumShaderModelsSupported = NULL;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_contains("Type=1012 pNumShaderModelsSupported is NULL"));

   /* 不对的大小：sizeof 的一半（64 位是 8，32 位是 4）。 */
   data.pNumShaderModelsSupported = &count;
   caps.DataSize = (UINT)sizeof(data) / 2u;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   snprintf(line, sizeof(line), "accepted DataSize=%u)",
            (unsigned)sizeof(data));
   CHECK(sink_contains(line));

   /* 没有硬件事实（旧内核或设备尚未启动）：按 6.0 回答，两项并写一行原因；
    * 同一原因只写第一次。 */
   {
      struct d3d12_caps_switch_state no_hw = decide("core", NULL);

      no_hw.hw.valid = 0;
      caps.DataSize = sizeof(data);
      d3d12_log_reset_for_test();
      sink_reset();
      for (i = 0; i < 2; i++) {
         count = (UINT)N_ELEMENTS(models);
         memset(models, 0xAA, sizeof(models));
         data.pNumShaderModelsSupported = &count;
         data.pShaderModelsSupported = models;
         CHECK(d3d12_caps_get(&no_hw, &caps) == S_OK);
         CHECK(count == 2);
         CHECK(models[0] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011);
         CHECK(models[1] == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
         CHECK(models[2] == (D3D12DDI_SHADER_MODEL)0xAAAAAAAA);
      }
      CHECK(sink_count("shader model capped at 6.0: the adapter private info "
                       "carries no GPU id") == 1);
      /* 列表过运行时的核对。 */
      CHECK(runtime_query_shader_models(&no_hw, models, N_ELEMENTS(models),
                                        &count) == NULL);
   }

   /* 架构号不在本前端编出函数表的三个架构里（G71 的 GPU 号 0x70000000，
    * pan_arch 得 7）：同样按 6.0 回答，写另一个原因。 */
   {
      struct d3d12_caps_switch_state other = decide("core", NULL);

      other.hw.gpu_id = 0x70000000u;
      d3d12_log_reset_for_test();
      sink_reset();
      count = (UINT)N_ELEMENTS(models);
      memset(models, 0xAA, sizeof(models));
      data.pNumShaderModelsSupported = &count;
      data.pShaderModelsSupported = models;
      CHECK(d3d12_caps_get(&other, &caps) == S_OK);
      CHECK(count == 2);
      CHECK(models[1] == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
      CHECK(sink_contains("shader model capped at 6.0: GPU id 0x70000000 is "
                          "architecture 7"));
   }

   /* 核对本身先用已知结果的列表验一遍。只报 6.0 是已删除的开关的回答，开发板
    * 上两个架构都在 1012 之后被运行时以 0x887A0020 拒绝、立即销毁设备
    * （开发板实测），这里同样判
    * 拒；其余三份按校验串构造：5.1 与 6.0 两种次序都收下，报 6.2 而缺 6.1
    * 判跳档。 */
   {
      static const D3D12DDI_SHADER_MODEL only_6_0[] = {
         D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
      };
      static const D3D12DDI_SHADER_MODEL high_first[] = {
         D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
         D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
      };
      static const D3D12DDI_SHADER_MODEL with_gap[] = {
         D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011,
         D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
         D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042,
      };
      const char *r;

      r = runtime_check_shader_models(only_6_0, N_ELEMENTS(only_6_0));
      CHECK(r != NULL && strstr(r, "shader model 5.1") != NULL);
      CHECK(runtime_check_shader_models(expected, N_ELEMENTS(expected)) ==
            NULL);
      CHECK(runtime_check_shader_models(high_first, N_ELEMENTS(high_first)) ==
            NULL);
      r = runtime_check_shader_models(with_gap, N_ELEMENTS(with_gap));
      CHECK(r != NULL && strstr(r, "gaps") != NULL);
   }

   /* 本驱动的回答按运行时的两次调用取出，过三条核对。 */
   {
      const char *r;

      d3d12_log_reset_for_test();
      sink_reset();
      r = runtime_query_shader_models(&core, models, N_ELEMENTS(models),
                                      &count);
      if (r != NULL)
         fprintf(stderr, "1012 rejected by the runtime rule: %s\n", r);
      CHECK(r == NULL);
      CHECK(count == expected_count);
      for (i = 0; i < expected_count; i++)
         CHECK(models[i] == expected[i]);
      {
         char line[160];

         sm_models_line(line, sizeof(line));
         CHECK(sink_contains(line));
      }
   }
}

/* 按开发板实测的 DataSize 取 1004、1006、1079 与 1012，并把实际回答填成运行时的
 * 一致性核对输入。1006 的 124 字节对应 _0089 版，包含本规则使用的全部字段。 */
static const char *
query_sm_runtime(const struct d3d12_caps_switch_state *sw,
                 D3D12DDI_SHADER_CAPS_0084 *shader,
                 D3D12DDI_SHADER_MODEL *highest,
                 struct d3d12_sm_runtime_fields *fields)
{
   D3D12DDI_SHADER_MODEL models[16];
   D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 data;
   D3D12DDI_D3D12_OPTIONS_DATA_0089 options;
   D3D12DDI_OPTIONS_DATA_0093 options93;
   D3D12DDIARG_GETCAPS caps;
   const char *list_reject;
   UINT count = 0;

   /* 第一次只取个数，第二次按本组用例要求给容量 16。 */
   caps = make_caps(D3D12DDICAPS_TYPE_0011_SHADER_MODELS, &data, sizeof(data));
   data.pNumShaderModelsSupported = &count;
   data.pShaderModelsSupported = NULL;
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);
   if (count == 0 || count > 16)
      return "Driver did not respond";
   count = 16;
   memset(models, 0, sizeof(models));
   data.pShaderModelsSupported = models;
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);
   list_reject = runtime_check_shader_models(models, count);
   CHECK(list_reject == NULL);
   if (list_reject != NULL)
      return list_reject;
   *highest = models[count - 1];

   memset(shader, 0xAA, sizeof(*shader));
   caps = make_caps(D3D12DDICAPS_TYPE_SHADER, shader, 64);
   CHECK(sizeof(*shader) == 64);
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);

   memset(&options, 0xAA, sizeof(options));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, &options, sizeof(options));
   CHECK(sizeof(options) == 124);
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);

   memset(&options93, 0xAA, sizeof(options93));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0093, &options93,
                    sizeof(options93));
   CHECK(sizeof(options93) == 8);
   CHECK(d3d12_caps_get(sw, &caps) == S_OK);

   memset(fields, 0, sizeof(*fields));
   fields->native_16bit_ops = shader->Native16BitOps != FALSE;
   fields->atomic_int64_typed_resource =
      shader->AtomicInt64OnTypedResource != FALSE;
   fields->atomic_int64_group_shared = shader->AtomicInt64OnGroupShared != FALSE;
   fields->derivatives_in_mesh_amp =
      shader->DerivativesInMeshAndAmplificationShaders != FALSE;
   fields->wave_mma_tier = (unsigned)shader->WaveMMATier;
   fields->view_instancing_tier = (unsigned)options.ViewInstancingTier;
   fields->barycentrics = options.BarycentricsSupported != FALSE;
   fields->raytracing_tier = (unsigned)options.RaytracingTier;
   fields->vrs_tier = (unsigned)options.VariableShadingRateTier;
   fields->mesh_shader_tier = (unsigned)options.MeshShaderTier;
   fields->sampler_feedback_tier = (unsigned)options.SamplerFeedbackTier;
   fields->advanced_texture_ops = options93.AdvancedTextureOpsSupported != FALSE;
   fields->writeable_msaa_textures =
      options93.WriteableMSAATexturesSupported != FALSE;
   return d3d12_sm_runtime_reject(*highest, fields);
}

/* 用例 11b：三个着色器模型诊断开关与 1004、1012 的联动。缺省及只截断、只置假的
 * 全部组合都过运行时核对；强制置真用于复现不一致回答，且假优先。字段的组合按层级 0
 * 核（PanVK 的光追开关关掉），层级 1.1 要求着色器模型 6.5 这一条单核一组。 */
static void
case_sm_capability_switches(void)
{
   static const D3D12DDI_SHADER_MODEL max_models[] = {
      (D3D12DDI_SHADER_MODEL)0,
      D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011,
      D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033,
      D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042,
      D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054,
      D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062,
      D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
      D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082,
      D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093,
      D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108,
      (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118,
   };
   static const unsigned false_masks[] = {
      0, D3D12_SM_FIELD_NATIVE16, D3D12_SM_FIELD_GROUP_SHARED_INT64,
      D3D12_SM_FIELD_TYPED_INT64, D3D12_SM_FIELD_ALL,
   };
   D3D12DDI_SHADER_CAPS_0084 shader;
   D3D12DDI_SHADER_MODEL highest;
   struct d3d12_sm_runtime_fields fields;
   const char *reject;
   unsigned i, j;

   /* 网格层级与网格导数按几何着色器与网格两个开关回答；本用例固定两个开关为 1，
    * 结束时恢复。 */
   d3d12_caps_set_test_gs_switch(1);
   d3d12_caps_set_test_mesh_switch(1);

   for (i = 0; i < N_ELEMENTS(max_models); i++) {
      for (j = 0; j < N_ELEMENTS(false_masks); j++) {
         struct d3d12_caps_switch_state s = sm_state();
         D3D12DDI_SHADER_MODEL expected = max_models[i];

         s.sm_max = (unsigned)max_models[i];
         s.sm_false = false_masks[j];
         if (expected == 0)
            expected = (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118;
         d3d12_log_reset_for_test();
         sink_reset();
         reject = query_sm_runtime(&s, &shader, &highest, &fields);
         CHECK(reject == NULL);
         CHECK(highest == expected);
         CHECK(shader.Native16BitOps ==
               (expected >= D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042 &&
                (false_masks[j] & D3D12_SM_FIELD_NATIVE16) == 0));
         CHECK(shader.AtomicInt64OnGroupShared ==
               (expected >= D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082 &&
                (false_masks[j] & D3D12_SM_FIELD_GROUP_SHARED_INT64) == 0));
         CHECK(shader.AtomicInt64OnTypedResource ==
               (expected >= D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082 &&
                (false_masks[j] & D3D12_SM_FIELD_TYPED_INT64) == 0));
         CHECK(shader.AtomicInt64OnDescriptorHeapResource ==
               (expected >= D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082));
         /* 网格层级要 6.5，网格导数要 6.6（运行时的两条校验串）：截断到更低
          * 一档时随之报 0 与假，回答仍过运行时核对。 */
         CHECK(fields.mesh_shader_tier ==
               (expected >= D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071
                   ? (unsigned)D3D12DDI_MESH_SHADER_TIER_1
                   : 0u));
         CHECK(shader.DerivativesInMeshAndAmplificationShaders ==
               (expected >= D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082));
         CHECK(sink_count("does not pass the D3D12 runtime check") == 0);
      }
   }

   /* 强制组共享原子为真、同时把最高档截到 6.5：逐字段复现开发板失败回答
    * （6.5 与 AtomicInt64OnGroupShared=TRUE 不一致），自检写运行时校验串。 */
   {
      struct d3d12_caps_switch_state s = sm_state();

      s.sm_max = D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
      s.sm_true = D3D12_SM_FIELD_GROUP_SHARED_INT64;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(highest == D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071);
      CHECK(shader.MinPrecision == D3D12DDI_SHADER_MIN_PRECISION_16_BIT);
      CHECK(shader.ShaderSpecifiedStencilRef == TRUE);
      CHECK(shader.TypedUAVLoadAdditionalFormats == TRUE);
      CHECK(shader.WaveOps == TRUE);
      CHECK(shader.WaveLaneCountMin == 16 && shader.WaveLaneCountMax == 16);
      CHECK(shader.TotalLaneCount == 64);
      CHECK(shader.Int64Ops == TRUE);
      CHECK(shader.Native16BitOps == TRUE);
      CHECK(shader.AtomicInt64OnTypedResource == FALSE);
      CHECK(shader.AtomicInt64OnGroupShared == TRUE);
      CHECK(shader.DerivativesInMeshAndAmplificationShaders == FALSE);
      CHECK(shader.WaveMMATier == D3D12DDI_WAVE_MMA_TIER_NOT_SUPPORTED);
      CHECK(shader.AtomicInt64OnDescriptorHeapResource == FALSE);
      CHECK(reject != NULL && strcmp(reject, SM_ERR_66) == 0);
      CHECK(sink_count("Type=1004 answer with shader model 6.5 does not pass "
                       "the D3D12 runtime check") == 1);
      CHECK(sink_count(SM_ERR_66) == 1);
      CHECK(sink_count("AtomicInt64OnGroupShared=TRUE: forced by "
                       "RK_D3D12_SM_TRUE") == 1);
   }

   /* 同一字段同时置真与置假：假优先，自检通过。 */
   {
      struct d3d12_caps_switch_state s = sm_state();

      s.sm_false = D3D12_SM_FIELD_GROUP_SHARED_INT64;
      s.sm_true = D3D12_SM_FIELD_GROUP_SHARED_INT64;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(shader.AtomicInt64OnGroupShared == FALSE);
      CHECK(reject == NULL);
   }

   /* 类型化资源的 64 位原子：强制置真并截到 6.5 时报真，自检写 6.6 的校验串与
    * 强制置真一行；强制置假时 6.9 也报假并写一行；同时置真与置假时假优先，自检
    * 通过。 */
   {
      struct d3d12_caps_switch_state s = sm_state();

      s.sm_max = D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
      s.sm_true = D3D12_SM_FIELD_TYPED_INT64;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(highest == D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071);
      CHECK(shader.AtomicInt64OnTypedResource == TRUE);
      CHECK(shader.AtomicInt64OnGroupShared == FALSE);
      CHECK(reject != NULL && strcmp(reject, SM_ERR_66) == 0);
      CHECK(sink_count(SM_ERR_66) == 1);
      CHECK(sink_count("pfnGetCaps: Type=1004 "
                       "AtomicInt64OnTypedResource=TRUE: forced by "
                       "RK_D3D12_SM_TRUE, the shader model is 6.5 (the D3D12 "
                       "runtime requires 6.6 for this field)") == 1);
      CHECK(sink_count("AtomicInt64OnTypedResource=FALSE") == 0);
   }
   {
      struct d3d12_caps_switch_state s = sm_state();

      s.sm_false = D3D12_SM_FIELD_TYPED_INT64;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(highest == (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
      CHECK(shader.AtomicInt64OnTypedResource == FALSE);
      CHECK(shader.AtomicInt64OnGroupShared == TRUE);
      CHECK(reject == NULL);
      CHECK(sink_count("pfnGetCaps: Type=1004 "
                       "AtomicInt64OnTypedResource=FALSE: forced by "
                       "RK_D3D12_SM_FALSE") == 1);
      CHECK(sink_count("AtomicInt64OnTypedResource=FALSE: ") == 1);

      s.sm_true = D3D12_SM_FIELD_TYPED_INT64;
      s.sm_max = D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(shader.AtomicInt64OnTypedResource == FALSE);
      CHECK(reject == NULL);
   }

   /* 原生 16 位被强制置真，可以复现另一条运行时拒绝。 */
   {
      struct d3d12_caps_switch_state s = sm_state();

      s.sm_max = D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033;
      s.sm_true = D3D12_SM_FIELD_NATIVE16;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(shader.Native16BitOps == TRUE);
      CHECK(reject != NULL && strcmp(reject, SM_ERR_62_NATIVE) == 0);
      CHECK(sink_count("does not pass the D3D12 runtime check") == 1);
      CHECK(sink_count("Native16BitOps=TRUE: forced by RK_D3D12_SM_TRUE") == 1);
   }

   /* 截到 6.2：摘要与截断原因行各一次；容量不足只截写数组，不截计数。 */
   {
      struct d3d12_caps_switch_state s = sm_state();
      D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 data;
      D3D12DDI_SHADER_MODEL models[16];
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_0011_SHADER_MODELS, &data, sizeof(data));
      UINT count;

      s.sm_max = D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(reject == NULL);
      CHECK(highest == D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042);
      CHECK(sink_contains("models=5_1,6_0,6_1,6_2 count=4 "
                          "capped_by=RK_D3D12_SM_MAX"));
      CHECK(sink_count("shader model capped at 6.2 by RK_D3D12_SM_MAX (the GPU "
                       "table allows 6.9)") == 1);

      count = 2;
      memset(models, 0xAA, sizeof(models));
      data.pNumShaderModelsSupported = &count;
      data.pShaderModelsSupported = models;
      CHECK(d3d12_caps_get(&s, &caps) == S_OK);
      CHECK(count == 4);
      CHECK(models[0] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011);
      CHECK(models[1] == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
      CHECK(models[2] == (D3D12DDI_SHADER_MODEL)0xAAAAAAAA);
   }

   /* 截到 6.5：列表是 5.1 与 6.0～6.5 七项，即开发板现装包的回答；0011 与 1004
    * 共用截断后的档位，三项 64 位原子都为假并各写一行原因（连查两次仍各一行）。 */
   {
      struct d3d12_caps_switch_state s = sm_state();
      D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 data;
      D3D12DDI_SHADER_CAPS_0084 shader65;
      D3D12DDI_SHADER_MODEL models[16];
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_0011_SHADER_MODELS, &data, sizeof(data));
      UINT count = (UINT)N_ELEMENTS(models);

      s.sm_max = D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
      d3d12_log_reset_for_test();
      sink_reset();
      memset(models, 0, sizeof(models));
      data.pNumShaderModelsSupported = &count;
      data.pShaderModelsSupported = models;
      CHECK(d3d12_caps_get(&s, &caps) == S_OK);
      CHECK(count == 7);
      CHECK(models[6] == D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071);
      CHECK(sink_contains("models=5_1,6_0,6_1,6_2,6_3,6_4,6_5 count=7 "
                          "capped_by=RK_D3D12_SM_MAX"));
      CHECK(sink_count("shader model capped at 6.5 by RK_D3D12_SM_MAX (the GPU "
                       "table allows 6.9)") == 1);

      caps = make_caps(D3D12DDICAPS_TYPE_SHADER, &shader65, 64);
      CHECK(d3d12_caps_get(&s, &caps) == S_OK);
      CHECK(d3d12_caps_get(&s, &caps) == S_OK);
      CHECK(shader65.AtomicInt64OnTypedResource == FALSE);
      CHECK(sink_count("pfnGetCaps: Type=1004 "
                       "AtomicInt64OnTypedResource=FALSE: the GPU supports "
                       "64-bit atomics on typed resources "
                       "(shaderImageInt64Atomics), but the D3D12 runtime "
                       "requires shader model 6.6 for this field and fails "
                       "device creation with 0x887a0020 otherwise; the shader "
                       "model is 6.5") == 1);
      CHECK(sink_count("AtomicInt64OnTypedResource=FALSE: ") == 1);
      CHECK(sink_count("does not pass the D3D12 runtime check") == 0);
      CHECK(shader65.AtomicInt64OnGroupShared == FALSE);
      CHECK(shader65.AtomicInt64OnDescriptorHeapResource == FALSE);
      CHECK(sink_count("pfnGetCaps: Type=1004 "
                       "AtomicInt64OnGroupShared=FALSE: the GPU supports 64-bit "
                       "atomics on group shared memory") == 1);
      CHECK(sink_count("pfnGetCaps: Type=1004 "
                       "AtomicInt64OnDescriptorHeapResource=FALSE: 64-bit "
                       "atomics on descriptor heap resources are an optional "
                       "shader model 6.6 feature, the shader model is 6.5") == 1);
   }

   /* 开关给到判定结果 6.9 不再向下截，回答与缺省逐字段相同。 */
   {
      struct d3d12_caps_switch_state s = sm_state();
      D3D12DDI_SHADER_CAPS_0084 defaults;

      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &defaults, &highest, &fields);
      CHECK(reject == NULL);
      s.sm_max = D3D12_SM_6_9_RELEASE_0118;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(reject == NULL);
      CHECK(highest == (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
      CHECK(memcmp(&shader, &defaults, sizeof(shader)) == 0);
      CHECK(sink_contains("models=5_1,6_0,6_1,6_2,6_3,6_4,6_5,6_6,6_7,6_8,6_9 "
                          "count=11"));
      CHECK(!sink_contains("capped_by="));
      CHECK(sink_count("by RK_D3D12_SM_MAX") == 0);
   }

   /* 开关给到 6.8：比判定结果 6.9 低一档，按开关截断，摘要写
    * capped_by=RK_D3D12_SM_MAX 并写一行截断原因。 */
   {
      struct d3d12_caps_switch_state s = sm_state();

      s.sm_max = D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(reject == NULL);
      CHECK(highest == D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
      CHECK(sink_contains("models=5_1,6_0,6_1,6_2,6_3,6_4,6_5,6_6,6_7,6_8 "
                          "count=10 capped_by=RK_D3D12_SM_MAX"));
      CHECK(sink_count("shader model capped at 6.8 by RK_D3D12_SM_MAX (the GPU "
                       "table allows 6.9)") == 1);
   }

   /* 层级 1.1 要求着色器模型 6.5（d3d12_sm_rules.h 的运行时核对）：上面的组合按
    * 层级 0 核字段，这一组按开发板实测的应答（硬件事实有效、架构 10、PanVK 的光追
    * 开关打开，回答 12）核这一条：截到 6.2 自检失败并写出校验串，截到 6.5 通过。 */
   {
      struct d3d12_caps_switch_state s = decide("core", NULL);

      s.sm_max = D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042;
      d3d12_log_reset_for_test();
      sink_reset();
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(fields.raytracing_tier == D3D12DDI_RAYTRACING_TIER_1_2);
      CHECK(reject != NULL && strcmp(reject, SM_ERR_RT_11) == 0);
      s.sm_max = D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071;
      reject = query_sm_runtime(&s, &shader, &highest, &fields);
      CHECK(reject == NULL);
   }

   d3d12_caps_set_test_gs_switch(-1);
   d3d12_caps_set_test_mesh_switch(1);
}

/* 用例 11c：6.9 的 DDI 构建号截断与 1004 的必需能力自检。适配器的判定输入取缺省
 * （架构 10 的表值，判到 6.9），用单测钩子只把构建号换成 110 与 118：
 * - 构建号 110：1012 截到 6.8（十项），回答行写 capped_by=DDI build 0118，截断原因
 *   行调两次只写一次；
 * - 构建号 118：1012 十一项（到 6.9），没有截断；
 * - 6.9 且 RK_D3D12_SM_FALSE 把 Native16BitOps 置假：1004 的自检写一行原因，回答
 *   照旧为假。 */
static void
case_sm69_ddi(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 data;
   D3D12DDI_SHADER_MODEL models[16];
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_0011_SHADER_MODELS, &data, sizeof(data));
   D3D12DDI_SHADER_CAPS_0084 shader;
   UINT count;
   unsigned i;

   /* 构建号 110：截到 6.8。 */
   d3d12_caps_set_test_sm_inputs(NULL, 110);
   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < 2; i++) {
      count = (UINT)N_ELEMENTS(models);
      memset(models, 0xAA, sizeof(models));
      data.pNumShaderModelsSupported = &count;
      data.pShaderModelsSupported = models;
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(count == 10);
      CHECK(models[9] == D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
      CHECK(models[10] == (D3D12DDI_SHADER_MODEL)0xAAAAAAAA);
   }
   CHECK(sink_count("shader model capped at 6.8: "
                    "D3D12DDI_SHADER_MODEL_6_9_RELEASE_0118 needs DDI build "
                    "0118, this driver reports DDI build 110") == 1);
   CHECK(sink_contains("models=5_1,6_0,6_1,6_2,6_3,6_4,6_5,6_6,6_7,6_8 "
                       "count=10 capped_by=DDI build 0118"));

   /* 构建号 118：不截断，列表十一项。 */
   d3d12_caps_set_test_sm_inputs(NULL, 118);
   d3d12_log_reset_for_test();
   sink_reset();
   count = (UINT)N_ELEMENTS(models);
   memset(models, 0xAA, sizeof(models));
   data.pNumShaderModelsSupported = &count;
   data.pShaderModelsSupported = models;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(count == 11);
   CHECK(models[10] == (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
   CHECK(sink_count("needs DDI build 0118") == 0);
   CHECK(!sink_contains("capped_by="));

   /* 6.9 与 Native16BitOps 置假：1004 的自检写一行原因，回答照旧。 */
   {
      struct d3d12_caps_switch_state s = decide("core", NULL);

      s.sm_false = D3D12_SM_FIELD_NATIVE16;
      d3d12_caps_set_test_sm_inputs(NULL, 0);
      d3d12_log_reset_for_test();
      sink_reset();
      memset(&shader, 0xAA, sizeof(shader));
      caps = make_caps(D3D12DDICAPS_TYPE_SHADER, &shader, 64);
      CHECK(sizeof(shader) == 64);
      CHECK(d3d12_caps_get(&s, &caps) == S_OK);
      CHECK(shader.Native16BitOps == FALSE);
      CHECK(sink_count("Type=1004 answer with shader model 6.9 lacks "
                       "Native16BitOps") == 1);
      CHECK(sink_count("Native16BitOps=FALSE: forced by RK_D3D12_SM_FALSE") ==
            1);
   }

   /* GPU 不支持 shaderImageInt64Atomics（架构 10 的表值去掉长向量、截到 6.8，再
    * 只改这一项）：6.8 也报假，写一行"GPU 不支持"的原因，连查两次仍是一行；强制
    * 置真不能置真。 */
   {
      struct d3d12_sm_inputs no_image;
      struct d3d12_caps_switch_state s = decide("core", NULL);

      if (!d3d12_sm_inputs_for_arch(D3D12_ARCH_V10, &no_image)) {
         CHECK(0);
         return;
      }
      no_image.long_vector = false;
      no_image.max_vector_components = 4;
      no_image.image_int64_atomics = false;
      d3d12_caps_set_test_sm_inputs(&no_image, 0);
      d3d12_log_reset_for_test();
      sink_reset();
      memset(&shader, 0xAA, sizeof(shader));
      caps = make_caps(D3D12DDICAPS_TYPE_SHADER, &shader, 64);
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(shader.AtomicInt64OnTypedResource == FALSE);
      CHECK(shader.AtomicInt64OnGroupShared == TRUE);
      CHECK(sink_count("pfnGetCaps: Type=1004 AtomicInt64OnTypedResource=FALSE: "
                       "the GPU does not support 64-bit atomics on storage "
                       "images and texel buffers, the table value of "
                       "shaderImageInt64Atomics is false") == 1);
      CHECK(sink_count("AtomicInt64OnTypedResource=FALSE: ") == 1);

      s.sm_true = D3D12_SM_FIELD_TYPED_INT64;
      memset(&shader, 0xAA, sizeof(shader));
      CHECK(d3d12_caps_get(&s, &caps) == S_OK);
      CHECK(shader.AtomicInt64OnTypedResource == FALSE);
      CHECK(sink_count("AtomicInt64OnTypedResource=TRUE") == 0);
   }

   d3d12_caps_set_test_sm_inputs(NULL, 0);
   d3d12_log_reset_for_test();
   sink_reset();
}

/* 用例 12：1013、1062、1067、1069 的清零回答；1059 另核节点号。 */
static void
case_zero_answers(void)
{
   static const struct {
      D3D12DDICAPS_TYPE type;
      UINT size;
      const char *answer;
   } simple[] = {
      { D3D12DDICAPS_TYPE_OPTIONS1_0103,
        sizeof(D3D12DDI_OPTIONS_DATA_0103), "answer=WorkGraphsTier=0" },
      { D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY,
        sizeof(D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023),
        "answer=SupportedQueueFlagsForGlobalRealtimeQueues=0" },
      { D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS,
        sizeof(D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050),
        "answer=ComputeQueuesPer3DQueue=0" },
      { D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM, sizeof(BOOL),
        "answer=parallelism=FALSE" },
   };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[16];
   UINT node = 0;
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(simple); i++) {
      D3D12DDIARG_GETCAPS caps =
         make_caps(simple[i].type, buf, simple[i].size);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(bytes_are_zero(buf, 0, simple[i].size));
      CHECK(buf[simple[i].size] == 0xAA);
      CHECK(sink_contains(simple[i].answer));

      /* 不对的大小：加 4 不是任何一版。 */
      caps.DataSize = simple[i].size + 4;
      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   }

   /* 1059：清零回答，节点号 0 收、1 拒；不对的大小 8 返回 E_INVALIDARG，行内写
    * 可收的大小，且不写 pData。 */
   {
      D3D12DDIARG_GETCAPS caps = make_caps(
         D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES, buf,
         sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS));

      caps.pInfo = &node;
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(bytes_are_zero(buf, 0, sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS)));
      CHECK(sink_contains("Type=1059 DataSize=4 answer=queue_flags=0"));
      caps.DataSize = 8;
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(buf[0] == 0xAA);
      CHECK(sink_contains("Type=1059 DataSize=8 pData=non-NULL "
                          "(accepted DataSize=4)"));
      caps.DataSize = sizeof(D3D12DDI_COMMAND_QUEUE_FLAGS);
      node = 1;
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(buf[0] == 0xAA);
      CHECK(sink_count("Type=1059 node=1") == 1);
      node = 0;
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   }
}

/* 一类在它的各版结构大小上的清零回答：每种大小都返回 S_OK，DataSize 内的字节全为
 * 0，超出 DataSize 的字节不动；另核一个不是任何一版的大小返回 E_INVALIDARG。 */
static void
check_zero_sizes(const struct d3d12_caps_switch_state *sw,
                 D3D12DDICAPS_TYPE type, const UINT *sizes, size_t n,
                 UINT bad_size)
{
   unsigned char buf[256];
   size_t i;

   for (i = 0; i < n; i++) {
      D3D12DDIARG_GETCAPS caps = make_caps(type, buf, sizes[i]);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(sw, &caps) == S_OK);
      CHECK(bytes_are_zero(buf, 0, sizes[i]));
      CHECK(buf[sizes[i]] == 0xAA);
   }
   {
      D3D12DDIARG_GETCAPS caps = make_caps(type, buf, bad_size);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(sw, &caps) == E_INVALIDARG);
      CHECK(buf[0] == 0xAA); /* 拒绝时不写 pData */
   }
}

/* 用例 13：纹理布局与交错的两代类型（1000、1001、1003、1010、1060、1061）。
 * 1000 与 1060 的结构形式全为 0（行主序纹理报假），1003 报
 * 行主序的四个子能力与 NONE 标志，其余类型与数组形式回答全为 0。 */
static void
case_texture_layouts(void)
{
   static const UINT sizes_1001[] = {
      sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0003),
      sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0004),
   };
   static const UINT sizes_1010[] = { sizeof(D3D12DDI_SWIZZLE_PATTERN) * 6 };
   static const UINT sizes_1061[] = {
      sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0022),
   };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   UINT info[2] = { D3D12DDI_TL_ROW_MAJOR, D3D12DDI_FUNCUNIT_COMBINED };
   D3D12DDIARG_GETCAPS caps;
   unsigned char buf[256];

   d3d12_log_reset_for_test();
   sink_reset();

   /* 1000 的两版回答都全为 0：第一版（12 字节）没有行主序字段；0001 版
    * （16 字节）的行主序为假——内核驱动不报跨适配器纹理，报真时运行时在 11_0
    * 等级拒绝建设备（开发板实测：建设备返回 0x887a0020）。 */
   {
      D3D12DDI_TEXTURE_LAYOUT_CAPS *v0;
      D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 *v1;

      caps = make_caps(D3D12DDICAPS_TYPE_TEXTURE_LAYOUT, buf,
                       sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS));
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      v0 = (D3D12DDI_TEXTURE_LAYOUT_CAPS *)buf;
      CHECK(v0->DeviceDependentLayoutCount == 0);
      CHECK(v0->DeviceDependentSwizzleCount == 0);
      CHECK(v0->Supports64KStandardSwizzle == FALSE);
      CHECK(buf[sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS)] == 0xAA);
      CHECK(sink_contains("Type=1000 DataSize=12 answer=layouts=0 swizzles=0 "
                          "64KB_swizzle=FALSE (no row-major field in this "
                          "version)"));

      caps.DataSize = sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001);
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      v1 = (D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 *)buf;
      CHECK(v1->DeviceDependentLayoutCount == 0);
      CHECK(v1->DeviceDependentSwizzleCount == 0);
      CHECK(v1->Supports64KStandardSwizzle == FALSE);
      CHECK(v1->SupportsRowMajorTexture == FALSE);
      CHECK(buf[sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001)] == 0xAA);
      /* 同一类型的关键行只写第一次；16 字节这一版不再写行。 */
      CHECK(sink_count("Type=1000 DataSize=16") == 0);

      caps.DataSize = 8;
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(buf[0] == 0xAA);
      CHECK(sink_contains("Type=1000 DataSize=8 pData=non-NULL (accepted "
                          "DataSize=12,16)"));

      /* 16 字节这一版作为这一类型的第一次查询时，关键行的摘要带行主序
       * 一项。 */
      d3d12_log_reset_for_test();
      sink_reset();
      caps.DataSize = sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001);
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(sink_contains("Type=1000 DataSize=16 answer=layouts=0 swizzles=0 "
                          "row_major=FALSE 64KB_swizzle=FALSE"));
   }
   check_zero_sizes(&core, D3D12DDICAPS_TYPE_SWIZZLE_PATTERN, sizes_1001,
                    N_ELEMENTS(sizes_1001), 96);
   CHECK(sink_contains("Type=1001 DataSize=100 answer=swizzle desc=0"));
   check_zero_sizes(&core, D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1, sizes_1010,
                    N_ELEMENTS(sizes_1010), 28);

   /* 1060 的结构形式（20 字节）与 1000 的 0001 版同一回答：个数 0，64KB 标准
    * 交错、行主序与可索引的交错图案都为假；72 字节的数组形式全为 0。20 字节
    * 是开发板实测的查询大小（11_0 等级建设备时）。 */
   {
      D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 *caps_0026;

      caps = make_caps(D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, buf,
                       sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0026));
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      caps_0026 = (D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 *)buf;
      CHECK(caps_0026->DeviceDependentLayoutCount == 0);
      CHECK(caps_0026->DeviceDependentSwizzleCount == 0);
      CHECK(caps_0026->Supports64KStandardSwizzle == FALSE);
      CHECK(caps_0026->SupportsRowMajorTexture == FALSE);
      CHECK(caps_0026->IndexableSwizzlePatterns == FALSE);
      CHECK(buf[sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0026)] == 0xAA);
      CHECK(sink_contains("Type=1060 DataSize=20 answer=layouts=0 swizzles=0 "
                          "row_major=FALSE 64KB_swizzle=FALSE"));

      caps.DataSize = 24;
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(buf[0] == 0xAA);
   }
   check_zero_sizes(&core, D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN, sizes_1061,
                    N_ELEMENTS(sizes_1061), 236);
   CHECK(sink_contains("Type=1061 DataSize=232 answer=swizzle desc=0"));

   /* 1003：pInfo 是 {行主序, 功能单元}。行主序的合法二元组（开发板实测的
    * {ROW_MAJOR, 0}）与非法取值都回答同一组子能力：两个 SubCaps 的
    * MaxElementSize=16、三个对齐=64、Flags=NONE。非法取值另写一行。 */
   {
      D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *layout_caps;

      caps = make_caps(D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS, buf,
                       sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS));
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK); /* pInfo 为空 */
      layout_caps = (D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *)buf;
      CHECK(layout_caps->SubCaps[0].MaxElementSize == 16);
      CHECK(layout_caps->SubCaps[0].BaseOffsetAlignment == 64);
      CHECK(layout_caps->SubCaps[0].PitchAlignment == 64);
      CHECK(layout_caps->SubCaps[0].DepthPitchAlignment == 64);
      CHECK(layout_caps->SubCaps[1].MaxElementSize == 16);
      CHECK(layout_caps->SubCaps[1].PitchAlignment == 64);
      CHECK(layout_caps->Flags == D3D12DDI_ROW_MAJOR_LAYOUT_FLAG_NONE);
      CHECK(buf[sizeof(D3D12DDI_ROW_MAJOR_LAYOUT_CAPS)] == 0xAA);
      CHECK(sink_contains("Type=1003 pInfo=NULL layout=0 functional unit=0"));
      CHECK(sink_contains("Type=1003 DataSize=20 answer=MaxElementSize=16 "
                          "BaseOffsetAlignment=64 PitchAlignment=64 "
                          "DepthPitchAlignment=64 flags=0"));

      caps.pInfo = info;
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      layout_caps = (D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *)buf;
      CHECK(layout_caps->SubCaps[0].PitchAlignment == 64);
      CHECK(layout_caps->SubCaps[1].DepthPitchAlignment == 64);
      CHECK(sink_count("Type=1003 pInfo=set") == 0); /* 合法二元组不写行 */
      info[1] = 3;
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      /* 同一类型只写第一次：第一次（pInfo 为空）已用过这一行的原因键，之后
       * 的非法二元组不再写行。 */
      CHECK(sink_count("Type=1003 pInfo=") == 1);
      info[0] = 2;
      info[1] = D3D12DDI_FUNCUNIT_COMBINED;
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      layout_caps = (D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *)buf;
      CHECK(layout_caps->SubCaps[0].MaxElementSize == 16);
      CHECK(sink_count("Type=1003 pInfo=") == 1);
      caps.pInfo = NULL;
      caps.DataSize = 24;
      CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
      CHECK(sink_contains("accepted DataSize=20)"));
   }

   /* 1010、1060（数组形式）、1061：pInfo 是下标。个数为 0 时写下标，仍按 0
    * 回答，每个类型只写一次。 */
   info[0] = 0;
   caps = make_caps(D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1, buf,
                    sizeof(D3D12DDI_SWIZZLE_PATTERN) * 6);
   caps.pInfo = info;
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(bytes_are_zero(buf, 0, sizeof(D3D12DDI_SWIZZLE_PATTERN) * 6));
   CHECK(sink_contains("Type=1010 device-dependent layout index=0 but the "
                       "driver reports 0 of them"));
   CHECK(sink_contains("Type=1010 DataSize=24 answer=swizzle patterns=0"));

   caps = make_caps(D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, buf,
                    sizeof(D3D12DDI_SWIZZLE_PATTERN) * 6 * 3);
   caps.pInfo = info;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(bytes_are_zero(buf, 0, sizeof(D3D12DDI_SWIZZLE_PATTERN) * 6 * 3));
   CHECK(sink_contains("Type=1060 device-dependent layout index=0"));

   caps = make_caps(D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN, buf,
                    sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0022));
   caps.pInfo = info;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(bytes_are_zero(buf, 0, sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0022)));
   CHECK(sink_contains("Type=1061 device-dependent swizzle index=0"));
}

/* 用例 14：1057、1072、1073 的 NodeIndex 在结构里，节点 0 收入、1 拒绝；1073
 * 的数组容量与指针随清零归 0，容量内的数组一个也不写。 */
static void
case_protected_session_types(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030 support;
   D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPE_COUNT_DATA_0074 count;
   D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPES_DATA_0074 types;
   GUID guids[2];
   D3D12DDIARG_GETCAPS caps;
   char line[160];

   d3d12_log_reset_for_test();
   sink_reset();

   memset(&support, 0, sizeof(support));
   caps = make_caps(D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT,
                    &support, sizeof(support));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(support.Support ==
         D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_FLAG_0030_NONE);
   CHECK(sink_contains("Type=1057 DataSize=8 answer=Support=0 (NONE)"));
   support.NodeIndex = 1;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_count("Type=1057 NodeIndex=1") == 1);
   caps.DataSize = 4;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_contains("Type=1057 DataSize=4 pData=non-NULL (accepted "
                       "DataSize=8)"));

   memset(&count, 0, sizeof(count));
   caps = make_caps(
      D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT, &count,
      sizeof(count));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(count.Count == 0);
   CHECK(sink_contains("Type=1072 DataSize=8 answer=Count=0"));
   count.NodeIndex = 1;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_count("Type=1072 NodeIndex=1") == 1);

   /* 1072：不对的大小返回 E_INVALIDARG，行内写可收的大小，且不写 pData。 */
   count.NodeIndex = 0;
   caps.DataSize = 12;
   memset(&count, 0xAA, sizeof(count));
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(count.Count == 0xAAAAAAAAu);
   CHECK(sink_contains("Type=1072 DataSize=12 pData=non-NULL (accepted "
                       "DataSize=8)"));

   memset(guids, 0xAA, sizeof(guids));
   memset(&types, 0, sizeof(types));
   types.NodeIndex = 0;
   types.Count = 2;
   types.pTypes = guids;
   caps = make_caps(D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPES,
                    &types, sizeof(types));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(types.Count == 0);
   CHECK(types.pTypes == NULL);
   CHECK(((const unsigned char *)guids)[0] == 0xAA); /* 数组一个也不写 */
   /* 1073 的结构里一个指针，DataSize 随指针宽度变化：期望按头文件的 sizeof。 */
   snprintf(line, sizeof(line), "Type=1073 DataSize=%u answer=types=0",
            (unsigned)sizeof(types));
   CHECK(sink_contains(line));
   types.NodeIndex = 1;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_contains("Type=1073 NodeIndex=1"));
   caps.DataSize = (UINT)sizeof(types) - 4u;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   snprintf(line, sizeof(line), "accepted DataSize=%u)",
            (unsigned)sizeof(types));
   CHECK(sink_contains(line));
}

/* 用例 15：带输入的 1068、1075、1085。回答均为不支持，入参写进关键行。 */
static void
case_input_answers(void)
{
   static const unsigned mma_types[] = { 0, 1, 2 };
   static const unsigned dims[] = { 0, 1, 2 };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDICAPS_QUERY_META_COMMAND_CAPS_0061 command;
   D3D12DDI_WAVE_MMA_DATA_0103 mma;
   D3D12DDI_FEATURE_DATA_PLACED_RESOURCE_SUPPORT_INFO_106 placed;
   D3D12DDIARG_GETCAPS caps;
   char line[200];
   size_t i, j;

   d3d12_log_reset_for_test();
   sink_reset();

   /* 1068：GUID 与输入、输出数据的指针与大小都在入参里，回答全为 0。 */
   memset(&command, 0, sizeof(command));
   command.CommandId.Data1 = 0x12345678;
   command.CommandId.Data2 = 0x9ABC;
   command.CommandId.Data3 = 0xDEF0;
   command.CommandId.Data4[0] = 0x11;
   command.CommandId.Data4[7] = 0x77;
   command.QueryInputDataSizeInBytes = 64;
   caps = make_caps(D3D12DDICAPS_TYPE_QUERY_META_COMMAND_CAPS_0061, &command,
                    sizeof(command));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(command.pQueryOutputData == NULL);
   CHECK(command.QueryOutputDataSizeInBytes == 0);
   /* 1068 的结构里有输入与输出的指针，DataSize 随指针宽度变化：期望按头文件的
    * sizeof。 */
   snprintf(line, sizeof(line),
            "Type=1068 DataSize=%u answer=output=0 "
            "CommandId=12345678-9abc-def0-1100-000000000077",
            (unsigned)sizeof(command));
   CHECK(sink_contains(line));
   caps.DataSize = (UINT)sizeof(command) - 8u;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);

   /* 1075：输入数据类型 0～2、维度 0～2 各一遍，Supported 一律为假。 */
   caps = make_caps(D3D12DDICAPS_TYPE_0103_WAVE_MMA, &mma, sizeof(mma));
   for (i = 0; i < N_ELEMENTS(mma_types); i++) {
      for (j = 0; j < N_ELEMENTS(dims); j++) {
         memset(&mma, 0xAA, sizeof(mma));
         mma.InputDataType = (D3D12DDI_WAVE_MMA_INPUT_DATATYPE)mma_types[i];
         mma.M = (D3D12DDI_WAVE_MMA_DIMENSION)dims[j];
         mma.N = (D3D12DDI_WAVE_MMA_DIMENSION)dims[j];
         CHECK(d3d12_caps_get(&core, &caps) == S_OK);
         CHECK(mma.Supported == FALSE);
         CHECK(mma.K == 0);
         CHECK(mma.AccumDataTypes == 0);
         CHECK(mma.RequiredWaveLaneCountMin == 0);
         CHECK(mma.RequiredWaveLaneCountMax == 0);
      }
   }
   CHECK(sink_contains("Type=1075 DataSize=32 answer=Supported=FALSE "
                       "InputDataType=0 M=0 N=0"));
   CHECK(sink_count("Type=1075 DataSize=32 answer=") == 1);
   caps.DataSize = 28;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);

   /* 1085：格式、资源类型、内存池、CPU 页属性与节点掩码是入参，回答假。 */
   memset(&placed, 0, sizeof(placed));
   placed.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   placed.ResourceType = D3D12DDI_RT_BUFFER;
   placed.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   placed.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   placed.CreationNodeMask = 1;
   placed.VisibleNodeMask = 1;
   caps = make_caps(D3D12DDI_FEATURE_PLACED_RESOURCE_SUPPORT_INFO_106, &placed,
                    sizeof(placed));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(placed.Supported == FALSE);
   CHECK(sink_contains("Type=1085 DataSize=28 answer=Supported=FALSE "
                       "Format=28 Type=1 Pool=1 Page=2 nodes=1/1"));
   caps.DataSize = 24;
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
}

/* 用例 16：1071、1078、1084、1086 的回答（1070 归用例 16i；1088 归
 * 用例 16c，1081 归用例 16d，1080 归用例 16h；1077、1079、1091 归用例
 * 16e～16g；1087 报非零，归用例 16b）。1071 的判定在这里是缺省（内能力位为 0），
 * 回答 FALSE；开关打开且能力位在的回答归 case_batched_markers_answer。 */
static void
case_zero_answers_more(void)
{
   static const struct {
      D3D12DDICAPS_TYPE type;
      UINT size;
      const char *answer;
   } rows[] = {
      { D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS, sizeof(BOOL),
        "answer=SupportedBatchedMarkers=FALSE" },
      { D3D12DDICAPS_TYPE_OPTIONS_0091, sizeof(D3D12DDI_OPTIONS_DATA_0091),
        "answer=unsupported (zeros)" },
      { D3D12DDI_FEATURE_D3D12_PREDICATION_106,
        sizeof(D3D12DDI_FEATURE_DATA_PREDICATION_106),
        "answer=Supported=FALSE" },
      { D3D12DDI_FEATURE_HARDWARE_COPY_106,
        sizeof(D3D12DDI_FEATURE_DATA_HARDWARE_COPY_106),
        "answer=Supported=FALSE" },
   };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(rows); i++) {
      UINT size = rows[i].size;
      char line[128];

      check_zero_sizes(&core, rows[i].type, &size, 1, size + 4);
      snprintf(line, sizeof(line), "Type=%lu DataSize=%u %s",
               (unsigned long)rows[i].type, (unsigned)size, rows[i].answer);
      CHECK(sink_contains(line));
   }
}

/* 1071 按判定回答：开关打开且内核 VERSION 载荷置历史缓冲能力位（开发板实测
 * 0x20）→ TRUE；开关为 0 或能力位缺（旧内核、VERSION 查询失败）→ FALSE。输出是
 * 4 字节的 BOOL；DataSize 0、3、8 与改动前相同（E_INVALIDARG，pData 不动）。 */
static void
case_batched_markers_answer(void)
{
   struct d3d12_caps_switch_state on = decide("core", NULL);
   struct d3d12_caps_switch_state off = decide("core", NULL);
   const D3D12DDICAPS_TYPE type =
      D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS;
   D3D12DDIARG_GETCAPS caps;
   BOOL out;

   on.markers = 1;
   on.markers_known = 1;
   on.kernel_caps = D3D12_CAPS_KERNEL_CAP_HISTORY_BUFFER;
   off.markers = 0;
   off.markers_known = 1;
   off.kernel_caps = D3D12_CAPS_KERNEL_CAP_HISTORY_BUFFER;

   d3d12_log_reset_for_test();
   sink_reset();

   out = FALSE;
   caps = make_caps(type, &out, sizeof(out));
   CHECK(d3d12_caps_get(&on, &caps) == S_OK);
   CHECK(out == TRUE);
   CHECK(sink_contains("Type=1071 DataSize=4 "
                       "answer=SupportedBatchedMarkers=TRUE"));

   out = TRUE;
   caps = make_caps(type, &out, sizeof(out));
   /* 同一进程同一类型只写第一次关键行，第二次起只在详细开关下写：换一份回答
    * 之前清一次登记。 */
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(d3d12_caps_get(&off, &caps) == S_OK);
   CHECK(out == FALSE);
   CHECK(sink_contains("Type=1071 DataSize=4 "
                       "answer=SupportedBatchedMarkers=FALSE"));

   /* 开关打开、内核能力位缺：FALSE（没有历史缓冲的旧内核）。 */
   on.kernel_caps = 0;
   out = TRUE;
   caps = make_caps(type, &out, sizeof(out));
   CHECK(d3d12_caps_get(&on, &caps) == S_OK);
   CHECK(out == FALSE);

   /* DataSize 不是 4：与改动前一样返回 E_INVALIDARG，pData 不被写。 */
   out = (BOOL)0x12345678;
   caps = make_caps(type, &out, 0);
   CHECK(d3d12_caps_get(&on, &caps) == E_INVALIDARG);
   CHECK(out == (BOOL)0x12345678);
   caps = make_caps(type, &out, 3);
   CHECK(d3d12_caps_get(&on, &caps) == E_INVALIDARG);
   CHECK(out == (BOOL)0x12345678);
   caps = make_caps(type, &out, 8);
   CHECK(d3d12_caps_get(&on, &caps) == E_INVALIDARG);
   CHECK(out == (BOOL)0x12345678);
}

/* 用例 16b：1087 的重建层级报 1（TIER_1）。DataSize 取结构大小与少 1 字节：前者
 * 返回 S_OK 并写出 RecreateAtTier=1，后者按大小规则返回 E_INVALIDARG、不写 pData。
 * 层级 1 表示驱动可以按资源描述的 CreateAtVirtualAddress 建堆与缓冲；纹理仍按
 * 规范拒绝（d3d12_texture_rules.h）。 */
static void
case_recreate_at_tier(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDI_OPTIONS_DATA_0109 data;
   D3D12DDIARG_GETCAPS caps;

   d3d12_log_reset_for_test();
   sink_reset();

   memset(&data, 0xAA, sizeof(data));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0109, &data, sizeof(data));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data.RecreateAtTier == D3D12DDI_RECREATE_AT_TIER_1);
   CHECK(data.RecreateAtTier == 1);
   CHECK(sink_contains("Type=1087 DataSize=4 answer=RecreateAtTier=1 "
                       "(TIER_1)"));

   memset(&data, 0xAA, sizeof(data));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0109, &data, sizeof(data) - 1);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(((const unsigned char *)&data)[0] == 0xAA);
   CHECK(sink_contains("Type=1087 DataSize=3 pData=non-NULL (accepted "
                       "DataSize=4)"));
}

/* 用例 16i：采样器反馈的层级（1070 与 1006 的 SamplerFeedbackTier）。判定次序见
 * d3d12_caps.c 的 caps_sampler_feedback_from：
 * - 本适配器的可编程采样位置层级是 0（开发板实测 1006 的回答行
 *   ProgrammableSamplePositionsTier=0），运行时不把 ResolveSubresourceRegion 交给
 *   驱动，转码不可用：1070 的 DataSize=4（头文件的枚举大小）回答 0，摘要
 *   SamplerFeedbackTier=0 (NOT_SUPPORTED)，原因行写出 ProgrammableSamplePositionsTier=0；
 *   DataSize 3 与 8 不是该类的结构大小，按现有规则返回 E_INVALIDARG、不写 pData，
 *   原因行列出可收的大小 4。
 * - 1006：_0073 版（100 字节）与 _0089 版（124 字节，开发板实测的查询大小）在
 *   96 字节处写 0，同一原因在 1006 下只写一次；_0025 版（32 字节）没有这一项，
 *   96 字节处的预填值不动。
 * - 后端（按架构号的表值）不报 shaderInt64：1070 与 1006 都回答 0，各写一行原因，
 *   句中有 "64-bit integer shader support is missing"，不写可编程采样位置的原因
 *   （判定次序在它之前）。
 * - 报出的着色器模型截到 6.4：同样回答 0，原因行写 6.4 低于 6.5（运行时对 1006 的
 *   这一项有这条核对），同样不写可编程采样位置的原因。
 * 层级取 1 时回答 0.9 的一例没有写：层级由 caps_programmable_sample_positions_tier
 * 给出，是 d3d12_caps.c 内部的静态函数，d3d12_caps.h 没有注入它的测试入口。 */
static void
case_sampler_feedback(void)
{
   const size_t sfb_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0073, SamplerFeedbackTier);
   struct d3d12_caps_switch_state core = decide("core", NULL);
   struct d3d12_caps_switch_state low = decide("core", NULL);
   struct d3d12_sm_inputs in;
   unsigned char buf[144];
   D3D12DDIARG_GETCAPS caps;

   CHECK(sizeof(D3D12DDI_SAMPLER_FEEDBACK_TIER) == 4);
   CHECK(sfb_off == 96);
   CHECK(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089, SamplerFeedbackTier) ==
         sfb_off);

   /* 1070：枚举大小回答 0，原因是可编程采样位置层级为 0。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073, buf,
                    sizeof(D3D12DDI_SAMPLER_FEEDBACK_TIER));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(*(const D3D12DDI_SAMPLER_FEEDBACK_TIER *)buf ==
         D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED);
   CHECK(buf[sizeof(D3D12DDI_SAMPLER_FEEDBACK_TIER)] == 0xAA);
   CHECK(sink_contains("Type=1070 DataSize=4 "
                       "answer=SamplerFeedbackTier=0 (NOT_SUPPORTED)"));
   CHECK(sink_count("pfnGetCaps: Type=1070 SamplerFeedbackTier=0 "
                    "(NOT_SUPPORTED): the adapter reports "
                    "ProgrammableSamplePositionsTier=0, the D3D12 runtime "
                    "removes the command list on ResolveSubresourceRegion "
                    "without calling the driver, and ResolveSubresourceRegion "
                    "is the only way to encode or decode a feedback map") == 1);

   /* 3 与 8 不是该类的结构大小：拒绝且不写 pData。 */
   caps.DataSize = 3;
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
   CHECK(sink_contains("Type=1070 DataSize=3 pData=non-NULL (accepted "
                       "DataSize=4)"));
   caps.DataSize = 8;
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);

   /* 1006 的 _0073 版：96 字节处写 0，其后到 DataSize 为 0；原因行写一次。 */
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf,
                    sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0073));
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0073 *)buf)->SamplerFeedbackTier ==
         D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED);
   CHECK(bytes_are_zero(buf, sfb_off, sfb_off + 4));
   CHECK(buf[sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0073)] == 0xAA);

   /* 开发板实测的查询大小 124 原样输入；同一原因不再写第二行。 */
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)->SamplerFeedbackTier ==
         D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED);
   CHECK(bytes_are_zero(buf, sfb_off, sfb_off + 4));
   CHECK(buf[124] == 0xAA);
   CHECK(sink_count("pfnGetCaps: Type=1006 SamplerFeedbackTier=0 "
                    "(NOT_SUPPORTED): the adapter reports "
                    "ProgrammableSamplePositionsTier=0") == 1);

   /* _0025（32 字节）：结构里没有这一项，96 字节处不动。 */
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf,
                    sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0025));
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(buf[sfb_off] == 0xAA);

   /* 着色器模型截到 6.4：1070 与 1006 都回答 0，各写一行原因。 */
   low.sm_max = D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062;
   d3d12_log_reset_for_test();
   sink_reset();
   caps = make_caps(D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073, buf,
                    sizeof(D3D12DDI_SAMPLER_FEEDBACK_TIER));
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&low, &caps) == S_OK);
   CHECK(*(const D3D12DDI_SAMPLER_FEEDBACK_TIER *)buf ==
         D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED);
   CHECK(sink_contains("Type=1070 SamplerFeedbackTier=0 (NOT_SUPPORTED): the "
                       "reported shader model 6.4 is below 6.5"));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf,
                    sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0073));
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&low, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0073 *)buf)->SamplerFeedbackTier ==
         D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED);
   CHECK(sink_count("Type=1006 SamplerFeedbackTier=0 (NOT_SUPPORTED): the "
                    "reported shader model 6.4 is below 6.5") == 1);
   CHECK(!sink_contains("ProgrammableSamplePositionsTier=0, the D3D12 runtime"));

   /* 后端不报 shaderInt64：1070 与 1006 都回答 0，原因写缺 64 位整数着色器支持；
    * 同一原因只写第一次。 */
   if (!d3d12_sm_inputs_for_arch(D3D12_ARCH_V10, &in)) {
      CHECK(0);
      return;
   }
   in.shader_int64 = false;
   d3d12_caps_set_test_sm_inputs(&in, 0);
   d3d12_log_reset_for_test();
   sink_reset();
   caps = make_caps(D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073, buf,
                    sizeof(D3D12DDI_SAMPLER_FEEDBACK_TIER));
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(*(const D3D12DDI_SAMPLER_FEEDBACK_TIER *)buf ==
         D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED);
   CHECK(sink_contains("Type=1070 SamplerFeedbackTier=0 (NOT_SUPPORTED): "
                       "64-bit integer shader support is missing"));
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)->SamplerFeedbackTier ==
         D3D12DDI_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED);
   CHECK(sink_count("Type=1006 SamplerFeedbackTier=0 (NOT_SUPPORTED): "
                    "64-bit integer shader support is missing") == 1);
   CHECK(!sink_contains("ProgrammableSamplePositionsTier=0, the D3D12 runtime"));
   d3d12_caps_set_test_sm_inputs(NULL, 0);
   d3d12_log_reset_for_test();
   sink_reset();
}

/* 用例 16h：1080（D3D12DDI_OPTIONS_DATA_0098，4 字节，开发板实测的 DataSize）报
 * L1MemoryFullyCpuAccessible 为真。这一位是运行时判断能不能建 GPU 上传堆的依据，
 * 集成显卡上恒为真；每个驱动等级都报真；超出 DataSize 的字节不动，不是结构大小
 * 的 DataSize 被拒绝且不写 pData。 */
static void
case_options_0098(void)
{
   static const char *const levels[] = { NULL, "core", "generic", "11_0" };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[16];
   D3D12DDIARG_GETCAPS caps;
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(levels); i++) {
      struct d3d12_caps_switch_state sw = decide(levels[i], NULL);

      memset(buf, 0xAA, sizeof(buf));
      caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0098, buf,
                       sizeof(D3D12DDI_OPTIONS_DATA_0098));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((D3D12DDI_OPTIONS_DATA_0098 *)buf)
               ->L1MemoryFullyCpuAccessible == TRUE);
      CHECK(buf[sizeof(D3D12DDI_OPTIONS_DATA_0098)] == 0xAA);
   }
   CHECK(sink_contains("Type=1080 DataSize=4 "
                       "answer=L1MemoryFullyCpuAccessible=TRUE"));

   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0098, buf, 8);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
}

/* 用例 16d：1081（D3D12DDI_OPTIONS_DATA_0101，4 字节，开发板实测的 DataSize）报
 * ComputeOnlyCustomHeapSupported 为真。运行时在核心级设备上按这一位决定上传堆、
 * 回读堆与自定义堆上的缓冲有没有 GPU 地址：开发板实测报假时上传堆缓冲的
 * GetGPUVirtualAddress 是 0，默认堆缓冲是 0x1fffd0000。每个驱动等级都报真；
 * 超出 DataSize 的字节不动，不是结构大小的 DataSize 被拒绝且不写 pData。 */
static void
case_options_0101(void)
{
   static const char *const levels[] = { NULL, "core", "generic", "11_0" };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[16];
   D3D12DDIARG_GETCAPS caps;
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(levels); i++) {
      struct d3d12_caps_switch_state sw = decide(levels[i], NULL);

      memset(buf, 0xAA, sizeof(buf));
      caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0101, buf,
                       sizeof(D3D12DDI_OPTIONS_DATA_0101));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((D3D12DDI_OPTIONS_DATA_0101 *)buf)
               ->ComputeOnlyCustomHeapSupported == TRUE);
      CHECK(buf[sizeof(D3D12DDI_OPTIONS_DATA_0101)] == 0xAA);
   }
   CHECK(sink_contains("Type=1081 DataSize=4 "
                       "answer=ComputeOnlyCustomHeapSupported=TRUE"));

   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0101, buf, 8);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
}

/* 用例 16b：1082（D3D12DDI_OPTIONS_DATA_0102，16 字节，开发板实测
 * DataSize=16）。采样器堆上限 4080、带静态采样器时 2048、视图堆 1000000，三个
 * 等级回答相同；无输出渲染支持的采样数按架构号取 0x1d（架构 10，与无附件渲染
 * 的采样数上限同一函数），核心级、11_0、11_1 三档相同；超出 DataSize 的字节不
 * 动；大小不对时拒绝。回答要通过运行时对本驱动每个等级的判定，不写
 * "does not pass"一行。没有硬件事实（架构号不明）时这一位报 0 并写一行原因。
 *
 * 运行时的判定（d3d12_caps_options_0102_runtime_reject）另按原样输入开发板
 * 实测的旧回答 samplers=2048 static_samplers=2048 views=1000000
 * samples_no_out=0：核心级与普通级通过（开发板实测建出设备），11_0 判
 * MaxSamplerDescriptorHeapSize 过小（开发板实测 1082 之后设备被销毁，hr
 * 0x887a0020）。 */
static void
case_options_0102(void)
{
   /* 三档：核心级、11_0、11_1。decide 只判开关、不运行逐项判定，sw.level 就是开关
    * 本身，因此三档各自走到 1082 的自检；NULL 在这里等于"开关未设"，逐项判定会
    * 把它抬到 11_1，不能用来代表核心级。 */
   static const char *const levels[] = { "core", "11_0", "11_1" };
   struct d3d12_caps_switch_state no_hw = decide("core", NULL);
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[32];
   D3D12DDIARG_GETCAPS caps;
   D3D12DDI_OPTIONS_DATA_0102 *data;
   const char *reason;
   unsigned i;

   for (i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
      struct d3d12_caps_switch_state sw = decide(levels[i], NULL);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0102, buf,
                       sizeof(D3D12DDI_OPTIONS_DATA_0102));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      data = (D3D12DDI_OPTIONS_DATA_0102 *)buf;
      CHECK(data->MaxSamplerDescriptorHeapSize == 4080);
      CHECK(data->MaxSamplerDescriptorHeapSizeWithStaticSamplers == 2048);
      CHECK(data->MaxViewDescriptorHeapSize == 1000000);
      /* 架构 10 的 0x1d 就是无附件渲染按架构取的那一个值（1、4、8、16）。 */
      CHECK(data->SupportedSampleCountsWithNoOutputs == 0x1d);
      CHECK(data->SupportedSampleCountsWithNoOutputs ==
            d3d12_fsc_no_attachment_sample_counts(D3D12_ARCH_V10));
      CHECK(buf[sizeof(D3D12DDI_OPTIONS_DATA_0102)] == 0xAA);
      CHECK(sink_contains("Type=1082 DataSize=16 answer=samplers=4080 "
                          "static_samplers=2048 views=1000000 "
                          "samples_no_out=29"));
      CHECK(!sink_contains("does not pass"));
      /* 架构 10 的回答不为 0，不写原因行。 */
      CHECK(!sink_contains("SupportedSampleCountsWithNoOutputs=0"));
      CHECK(d3d12_caps_options_0102_runtime_reject(
               (unsigned)sw.level, data->SupportedSampleCountsWithNoOutputs,
               data->MaxSamplerDescriptorHeapSize,
               data->MaxSamplerDescriptorHeapSizeWithStaticSamplers,
               data->MaxViewDescriptorHeapSize) == NULL);
   }

   /* 没有硬件事实：架构号不明，这一位报 0 并写一行原因（对象、字段与取值）。 */
   no_hw.hw.valid = 0;
   no_hw.hw.gpu_id = 0;
   no_hw.hw.shader_present = 0;
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0102, buf,
                    sizeof(D3D12DDI_OPTIONS_DATA_0102));
   CHECK(d3d12_caps_get(&no_hw, &caps) == S_OK);
   data = (D3D12DDI_OPTIONS_DATA_0102 *)buf;
   CHECK(data->SupportedSampleCountsWithNoOutputs == 0);
   CHECK(sink_contains("Type=1082 SupportedSampleCountsWithNoOutputs=0: "
                       "hw.valid=0 arch=0"));
   CHECK(sink_contains("the runtime requires 1, 4, 8 and 16 from feature "
                       "level 11_1"));
   /* 同一原因只写一行。 */
   CHECK(d3d12_caps_get(&no_hw, &caps) == S_OK);
   CHECK(sink_count("SupportedSampleCountsWithNoOutputs=0: hw.valid=0 arch=0") ==
         1);

   /* 回答的三个上限就是建堆与布局用的那组宏。 */
   CHECK(D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS == 4080u);
   CHECK(D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS_WITH_STATIC == 2048u);
   CHECK(D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS == 1000000u);

   /* 开发板实测的旧回答（2048、2048、1000000、0）。 */
   CHECK(d3d12_caps_options_0102_runtime_reject(D3D12_CAPS_LEVEL_1_0_CORE, 0,
                                                2048, 2048, 1000000) == NULL);
   CHECK(d3d12_caps_options_0102_runtime_reject(D3D12_CAPS_LEVEL_1_0_GENERIC,
                                                0, 2048, 2048,
                                                1000000) == NULL);
   reason = d3d12_caps_options_0102_runtime_reject(D3D12_CAPS_LEVEL_11_0, 0,
                                                   2048, 2048, 1000000);
   CHECK(reason != NULL &&
         strstr(reason, "MaxSamplerDescriptorHeapSize is too small") != NULL);

   /* 每条判定的边界。视图堆：各等级都核，999999 不过。 */
   reason = d3d12_caps_options_0102_runtime_reject(D3D12_CAPS_LEVEL_1_0_CORE,
                                                   0, 4080, 2048, 999999);
   CHECK(reason != NULL && strstr(reason, "MaxViewDescriptorHeapSize") != NULL);
   /* 采样器堆：11_0 上 3999 不过、4000 过。 */
   CHECK(d3d12_caps_options_0102_runtime_reject(D3D12_CAPS_LEVEL_11_0, 0, 3999,
                                                2048, 1000000) != NULL);
   CHECK(d3d12_caps_options_0102_runtime_reject(D3D12_CAPS_LEVEL_11_0, 0, 4000,
                                                2048, 1000000) == NULL);
   /* 带静态采样器：2047 不过；大于采样器堆上限不过；相等过。 */
   reason = d3d12_caps_options_0102_runtime_reject(D3D12_CAPS_LEVEL_11_0, 0,
                                                   4000, 2047, 1000000);
   CHECK(reason != NULL && strstr(reason, "WithStaticSamplers") != NULL);
   CHECK(d3d12_caps_options_0102_runtime_reject(D3D12_CAPS_LEVEL_11_0, 0, 4000,
                                                4001, 1000000) != NULL);
   CHECK(d3d12_caps_options_0102_runtime_reject(D3D12_CAPS_LEVEL_11_0, 0, 4000,
                                                4000, 1000000) == NULL);
   /* 无输出渲染的采样数：11_0 不核；11_1（数值 11）起要含 0x1d 四位。 */
   reason = d3d12_caps_options_0102_runtime_reject(11, 0, 4080, 2048, 1000000);
   CHECK(reason != NULL && strstr(reason, "no-output") != NULL);
   CHECK(d3d12_caps_options_0102_runtime_reject(11, 0x1c, 4080, 2048,
                                                1000000) != NULL);
   CHECK(d3d12_caps_options_0102_runtime_reject(11, 0x1d, 4080, 2048,
                                                1000000) == NULL);
   CHECK(d3d12_caps_options_0102_runtime_reject(14, 0x1f, 4080, 2048,
                                                1000000) == NULL);

   /* 不对的大小 12（不是任何一版）。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0102, buf, 12);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(sink_contains("accepted DataSize=16"));
}

/* 用例 16c：1088（D3D12DDI_OPTIONS_DATA_0110，4 字节，开发板实测 DataSize=4）。
 * 命令签名收三类动作参数，带状态参数的签名也执行，间接执行的层级报 1_1（11）；
 * 超出 DataSize 的字节不动；大小不对时拒绝。 */
static void
case_options_0110(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[8];
   D3D12DDIARG_GETCAPS caps;
   D3D12DDI_OPTIONS_DATA_0110 *data;

   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0110, buf,
                    sizeof(D3D12DDI_OPTIONS_DATA_0110));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   data = (D3D12DDI_OPTIONS_DATA_0110 *)buf;
   CHECK(data->ExecuteIndirectTier == D3D12DDI_EXECUTE_INDIRECT_TIER_1_1);
   CHECK(data->ExecuteIndirectTier != D3D12DDI_EXECUTE_INDIRECT_TIER_1_0);
   CHECK(buf[sizeof(D3D12DDI_OPTIONS_DATA_0110)] == 0xAA);
   CHECK(sink_contains("Type=1088 DataSize=4 "
                       "answer=ExecuteIndirectTier=11 (1_1)"));

   /* 不对的大小 0 与 8（不是该类型的任一版结构大小）。 */
   {
      static const UINT bad[] = { 0, 8 };
      size_t i;

      for (i = 0; i < N_ELEMENTS(bad); i++) {
         caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0110, buf, bad[i]);
         memset(buf, 0xAA, sizeof(buf));
         CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
         CHECK(buf[0] == 0xAA); /* 拒绝时不写 pData */
      }
      CHECK(sink_contains("accepted DataSize=4"));
   }
}

/* 用例 16e：1077（D3D12DDI_OPTIONS_DATA_0090，4 字节，开发板实测的 DataSize）
 * 的 RelaxedFormatCastingSupported。可转换格式已实现，缺省回答真，其余字段 0；
 * 单测设置函数把它置假时回答假（1079 与 1091 的前提）。 */
static void
case_options_0090(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[8];
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_OPTIONS_0090, buf,
                sizeof(D3D12DDI_OPTIONS_DATA_0090));
   D3D12DDI_OPTIONS_DATA_0090 *data;

   CHECK(sizeof(D3D12DDI_OPTIONS_DATA_0090) == 4);
   d3d12_caps_set_test_relaxed_format_casting(-1);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   data = (D3D12DDI_OPTIONS_DATA_0090 *)buf;
   CHECK(data->RelaxedFormatCastingSupported == TRUE);
   CHECK(buf[sizeof(D3D12DDI_OPTIONS_DATA_0090)] == 0xAA);
   CHECK(sink_contains("Type=1077 DataSize=4 "
                       "answer=RelaxedFormatCastingSupported=TRUE"));

   d3d12_caps_set_test_relaxed_format_casting(0);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data->RelaxedFormatCastingSupported == FALSE);
   CHECK(sink_contains("Type=1077 DataSize=4 "
                       "answer=RelaxedFormatCastingSupported=FALSE"));
   d3d12_caps_set_test_relaxed_format_casting(-1);

   /* 不对的大小 8 不是这一类的结构大小。 */
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0090, buf, 8);
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
}

/* 用例 16f：1079（D3D12DDI_OPTIONS_DATA_0093，两个 BOOL，8 字节）：高级纹理
 * 操作按最高档、maintenance8 与 1077 的可转换格式回答；可写多重采样纹理按最高档、
 * 多重采样存储图像与两个采样数掩码的覆盖关系回答。为假的一项写一行原因。 */
static void
case_options_0093(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDI_SHADER_CAPS_0084 shader;
   D3D12DDI_SHADER_MODEL highest;
   struct d3d12_sm_runtime_fields fields;
   unsigned char buf[16];
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_OPTIONS_0093, buf,
                sizeof(D3D12DDI_OPTIONS_DATA_0093));
   D3D12DDI_OPTIONS_DATA_0093 *data;

   CHECK(sizeof(D3D12DDI_OPTIONS_DATA_0093) == 8);
   d3d12_caps_set_test_relaxed_format_casting(0);
   d3d12_caps_set_test_msaa_sample_counts(0, 0);

   /* 第 6 行：可转换格式置假，高级纹理操作随之为假；可写多重采样纹理以高级
    * 纹理操作为前提，也为假。两项的原因行同一进程各只有一行，第二次查询不再写。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   data = (D3D12DDI_OPTIONS_DATA_0093 *)buf;
   CHECK(data->AdvancedTextureOpsSupported == FALSE);
   CHECK(data->WriteableMSAATexturesSupported == FALSE);
   CHECK(buf[sizeof(D3D12DDI_OPTIONS_DATA_0093)] == 0xAA);
   CHECK(sink_contains("Type=1079 DataSize=8 "
                       "answer=AdvancedTextureOpsSupported=FALSE "
                       "WriteableMSAATexturesSupported=FALSE"));
   CHECK(sink_count("RelaxedFormatCastingSupported (type 1077) is answered "
                    "FALSE") == 1);
   CHECK(sink_count("Type=1079 AdvancedTextureOpsSupported=FALSE") == 1);
   CHECK(sink_count("Type=1079 WriteableMSAATexturesSupported=FALSE: "
                    "AdvancedTextureOpsSupported is answered FALSE, and the "
                    "D3D12 runtime rejects every pipeline state whose shader "
                    "stores to an RWTexture2DMS") == 1);
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(sink_count("Type=1079 WriteableMSAATexturesSupported=FALSE: "
                    "AdvancedTextureOpsSupported is answered FALSE") == 1);
   /* 第 14 行：这一份回答与 1004 的回答一起过运行时的一致性核对。 */
   CHECK(query_sm_runtime(&core, &shader, &highest, &fields) == NULL);

   /* 第 7 行：可转换格式置真，两项都真。 */
   d3d12_caps_set_test_relaxed_format_casting(1);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data->AdvancedTextureOpsSupported == TRUE);
   CHECK(data->WriteableMSAATexturesSupported == TRUE);
   CHECK(sink_contains("AdvancedTextureOpsSupported=TRUE "
                       "WriteableMSAATexturesSupported=TRUE"));
   CHECK(sink_count("AdvancedTextureOpsSupported=FALSE") == 0);
   d3d12_caps_set_test_relaxed_format_casting(-1);

   /* 第 8 行：最高档截到 6.6（低于 6.7），两项都假，原因行写档位。 */
   {
      struct d3d12_caps_switch_state sm66 = decide("core", NULL);

      sm66.sm_max = D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082;
      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sm66, &caps) == S_OK);
      CHECK(data->AdvancedTextureOpsSupported == FALSE);
      CHECK(data->WriteableMSAATexturesSupported == FALSE);
      CHECK(sink_contains("Type=1079 AdvancedTextureOpsSupported=FALSE: the "
                          "D3D12 runtime requires shader model 6.7 for this "
                          "field, the shader model is 6.6"));
      CHECK(sink_contains("Type=1079 WriteableMSAATexturesSupported=FALSE: the "
                          "D3D12 runtime requires shader model 6.7 for this "
                          "field, the shader model is 6.6"));
   }

   /* 第 9 行：后端只报存储图像的 1 倍采样数、彩色图像报 1、4、8、16 时，覆盖
    * 关系不成立，可写多重采样纹理为假；原因行写两个掩码的取值。 */
   d3d12_caps_set_test_msaa_sample_counts(0x1u, 0x1du);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data->WriteableMSAATexturesSupported == FALSE);
   CHECK(data->AdvancedTextureOpsSupported == TRUE);
   CHECK(sink_contains("Type=1079 WriteableMSAATexturesSupported=FALSE: the "
                       "storage image sample counts 0x1 do not cover the color "
                       "sample counts 0x1d"));
   d3d12_caps_set_test_msaa_sample_counts(0, 0);

   /* 不对的大小 4 不是这一类的结构大小。 */
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0093, buf, 4);
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
}

/* 用例 16g：1091（D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110，两个 BOOL，8 字节）。
 * 运行时只在最高档为 6.8 时查询这一类；回答仍按规则填。ExtendedCommandInfo
 * 只要 6.8；扩展的比较采样另要 1079 的高级纹理操作为真。 */
static void
case_shader_model_6_8_options(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[16];
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110, buf,
                sizeof(D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110));
   D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110 *data;

   CHECK(sizeof(D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110) == 8);
   d3d12_caps_set_test_relaxed_format_casting(0);

   /* 第 10 行：可转换格式置假，高级纹理操作为假；扩展命令信息只要 6.8。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   data = (D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110 *)buf;
   CHECK(data->ExtendedCommandInfoSupported == TRUE);
   CHECK(data->SampleCmpGradientAndBiasSupported == FALSE);
   CHECK(buf[sizeof(D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110)] == 0xAA);
   CHECK(sink_contains("Type=1091 DataSize=8 "
                       "answer=ExtendedCommandInfoSupported=TRUE "
                       "SampleCmpGradientAndBiasSupported=FALSE"));
   CHECK(sink_count("Type=1091 SampleCmpGradientAndBiasSupported=FALSE") == 1);

   /* 第 11 行：可转换格式置真，两项都真。 */
   d3d12_caps_set_test_relaxed_format_casting(1);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data->ExtendedCommandInfoSupported == TRUE);
   CHECK(data->SampleCmpGradientAndBiasSupported == TRUE);
   CHECK(sink_contains("ExtendedCommandInfoSupported=TRUE "
                       "SampleCmpGradientAndBiasSupported=TRUE"));
   d3d12_caps_set_test_relaxed_format_casting(-1);

   /* 第 12 行：最高档截到 6.7，两项都假，原因行写档位。 */
   {
      struct d3d12_caps_switch_state sm67 = decide("core", NULL);

      sm67.sm_max = D3D12DDI_SHADER_MODEL_6_7_RELEASE_0093;
      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sm67, &caps) == S_OK);
      CHECK(data->ExtendedCommandInfoSupported == FALSE);
      CHECK(data->SampleCmpGradientAndBiasSupported == FALSE);
      CHECK(sink_contains("Type=1091 ExtendedCommandInfoSupported=FALSE "
                          "SampleCmpGradientAndBiasSupported=FALSE: the D3D12 "
                          "runtime queries this type only at shader model 6.8 "
                          "and above, the reported shader model is 6.7"));
   }

   /* 不对的大小 4 不是这一类的结构大小。 */
   caps = make_caps(D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110, buf, 4);
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
}

/* 用例 17：头文件注明已移到视频能力的 1058、1063、1064、1065 返回 E_NOTIMPL，
 * 写出对象与原因，同一类型只写一次；大小不核对。 */
static void
case_video_moved(void)
{
   static const D3D12DDICAPS_TYPE moved[] = {
      D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_SUPPORT,
      D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_COUNT,
      D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_SUPPORT,
      D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_TRANSFORM_SUPPORT,
   };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[8];
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(moved); i++) {
      D3D12DDIARG_GETCAPS caps = make_caps(moved[i], buf, sizeof(buf));

      CHECK(d3d12_caps_get(&core, &caps) == E_NOTIMPL);
      CHECK(d3d12_caps_get(&core, &caps) == E_NOTIMPL);
      CHECK(sink_count("moved to the video caps (D3D12DDI_CAPS_TYPE_VIDEO)") ==
            (int)i + 1);
   }
   CHECK(sink_contains("Type=1058 DataSize=8 pData=non-NULL is deprecated in "
                       "the WDK header and moved to the video caps"));
   CHECK(sink_count("return E_NOTIMPL (0x80004001)") == 4);
   /* 这些类型不核对大小：大小不对时仍是 E_NOTIMPL，不是 E_INVALIDARG。 */
   CHECK(sink_count("accepted DataSize") == 0);
}

/* 用例 18：49 类全表。逐类按其结构与大小查询一次，返回值与关键行的摘要与
 * design.md 的回答表逐项相同。1003 的 pInfo 为空（仍按行主序回答子能力）、下标类
 * 的 pInfo 也为空（按 0 回答）；1012 的两个指针在查询前装好，其余结构的输入字段
 * 清零。 */
static void
case_full_table(void)
{
   static const struct {
      D3D12DDICAPS_TYPE type;
      UINT size;
      const char *answer; /* 移到视频的 4 类为空 */
   } rows[] = {
      { D3D12DDICAPS_TYPE_TEXTURE_LAYOUT, 12,
        "answer=layouts=0 swizzles=0 64KB_swizzle=FALSE (no row-major field in "
        "this version)" },
      { D3D12DDICAPS_TYPE_SWIZZLE_PATTERN, 100,
        "answer=swizzle desc=0 (no device-dependent pattern)" },
      { D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, 12,
        "answer=UMA=TRUE IOCoherent=FALSE CacheCoherent=FALSE tiers=0" },
      { D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS, 20,
        "answer=MaxElementSize=16 BaseOffsetAlignment=64 PitchAlignment=64 "
        "DepthPitchAlignment=64 flags=0" },
      { D3D12DDICAPS_TYPE_SHADER, 20,
        "answer=MinPrecision=16_BIT StencilRef=TRUE TypedUAVLoad=TRUE" },
      { D3D12DDICAPS_TYPE_ARCHITECTURE_INFO, 4,
        "answer=TileBasedDeferredRenderer=TRUE" },
      { D3D12DDICAPS_TYPE_D3D12_OPTIONS, 28,
        "answer=ResourceBindingTier=2 ResourceHeapTier=2 CrossNodeSharingTier=0" },
      { D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, 4, "answer=11_0" },
      { D3D12DDICAPS_TYPE_GPUVA_CAPS, 4,
        "answer=MaxGPUVirtualAddressBitsPerResource=32" },
      { D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1, 24,
        "answer=swizzle patterns=0" },
      { D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
        (UINT)sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011),
        "answer=models=5_1,6_0,6_1,6_2,6_3,6_4,6_5,6_6,6_7,6_8,6_9 count=11" },
      { D3D12DDICAPS_TYPE_OPTIONS1_0103, 4, "answer=WorkGraphsTier=0" },
      { D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT, 8,
        "answer=Support=0 (NONE)" },
      { D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_SUPPORT, 52, NULL },
      { D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES, 4,
        "answer=queue_flags=0" },
      { D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT, 20,
        "answer=layouts=0 swizzles=0 row_major=FALSE 64KB_swizzle=FALSE" },
      { D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN, 232,
        "answer=swizzle desc=0" },
      { D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY, 4,
        "answer=SupportedQueueFlagsForGlobalRealtimeQueues=0" },
      { D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_COUNT, 8, NULL },
      { D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_SUPPORT, 16, NULL },
      { D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_TRANSFORM_SUPPORT, 96, NULL },
      { D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY, 4,
        "answer=compute_only=FALSE" },
      { D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS, 4,
        "answer=ComputeQueuesPer3DQueue=0" },
      { D3D12DDICAPS_TYPE_QUERY_META_COMMAND_CAPS_0061,
        (UINT)sizeof(D3D12DDICAPS_QUERY_META_COMMAND_CAPS_0061),
        "answer=output=0 CommandId=00000000-0000-0000-0000-000000000000" },
      { D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM, 4,
        "answer=parallelism=FALSE" },
      { D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073, 4,
        "answer=SamplerFeedbackTier=0 (NOT_SUPPORTED)" },
      { D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS, 4,
        "answer=SupportedBatchedMarkers=FALSE" },
      { D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT, 8,
        "answer=Count=0" },
      { D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPES,
        (UINT)sizeof(D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPES_DATA_0074),
        "answer=types=0" },
      { D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1, 8,
        "answer=11_0 (input 0)" },
      { D3D12DDICAPS_TYPE_0103_WAVE_MMA, 32,
        "answer=Supported=FALSE InputDataType=0 M=0 N=0" },
      { D3D12DDICAPS_TYPE_OPTIONS_0090, 4,
        "answer=RelaxedFormatCastingSupported=TRUE" },
      { D3D12DDICAPS_TYPE_OPTIONS_0091, 16, "answer=unsupported (zeros)" },
      { D3D12DDICAPS_TYPE_OPTIONS_0093, 8,
        "answer=AdvancedTextureOpsSupported=TRUE "
        "WriteableMSAATexturesSupported=TRUE" },
      { D3D12DDICAPS_TYPE_OPTIONS_0098, 4,
        "answer=L1MemoryFullyCpuAccessible=TRUE" },
      { D3D12DDICAPS_TYPE_OPTIONS_0101, 4,
        "answer=ComputeOnlyCustomHeapSupported=TRUE" },
      { D3D12DDICAPS_TYPE_OPTIONS_0102, 16,
        "answer=samplers=4080 static_samplers=2048 views=1000000 "
        "samples_no_out=29" },
      { D3D12DDI_FEATURE_D3D12_PREDICATION_106, 4,
        "answer=Supported=FALSE" },
      { D3D12DDI_FEATURE_PLACED_RESOURCE_SUPPORT_INFO_106, 28,
        "answer=Supported=FALSE Format=0 Type=0 Pool=0 Page=0 nodes=0/0" },
      { D3D12DDI_FEATURE_HARDWARE_COPY_106, 4, "answer=Supported=FALSE" },
      { D3D12DDICAPS_TYPE_OPTIONS_0109, 4,
        "answer=RecreateAtTier=1 (TIER_1)" },
      { D3D12DDICAPS_TYPE_OPTIONS_0110, 4,
        "answer=ExecuteIndirectTier=11 (1_1)" },
      { D3D12DDICAPS_TYPE_TIGHT_ALIGNMENT_TIER_0111, 4,
        "answer=SupportTier=1 (TIER_1)" },
      { D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_TIER_0111, 4,
        "answer=GuidTextureLayoutTier=0 (NOT_SUPPORTED)" },
      { D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_0111,
        (UINT)sizeof(D3D12DDI_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_DATA_0111),
        "answer=GuidSupported=FALSE AllowedAccess=0" },
      { D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110, 8,
        "answer=ExtendedCommandInfoSupported=TRUE "
        "SampleCmpGradientAndBiasSupported=TRUE" },
      { D3D12DDICAPS_TYPE_0112_NATIVE_FENCE_SUPPORT,
        (UINT)sizeof(D3D12DDICAPS_NATIVE_FENCE_SUPPORT_DATA_0112),
        "answer=NativeGpuFenceSupported=FALSE" },
      { D3D12DDI_APPLICATION_SPECIFIC_DRIVER_STATE_113,
        (UINT)sizeof(D3D12DDI_FEATURE_DATA_APPLICATION_SPECIFIC_DRIVER_STATE_113),
        "answer=Supported=TRUE" },
      { D3D12DDICAPS_TYPE_OPTIONS_0118,
        (UINT)sizeof(D3D12DDI_OPTIONS_DATA_0118),
        "answer=ShaderExecutionReorderingActuallyReorders=FALSE" },
   };
   struct d3d12_caps_switch_state core = adapter_state(NULL, NULL);
   D3D12DDI_SHADER_MODEL models[16];
   UINT model_count = (UINT)N_ELEMENTS(models);
   unsigned char buf[256];
   size_t i;

   CHECK(N_ELEMENTS(rows) == 49);
   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(rows); i++) {
      D3D12DDIARG_GETCAPS caps = make_caps(rows[i].type, buf, rows[i].size);
      char line[160];

      /* 清零：带输入的类从结构里读字段（节点号、矩阵维度等），输入按 0 给。 */
      memset(buf, 0, sizeof(buf));
      if (rows[i].type == D3D12DDICAPS_TYPE_0011_SHADER_MODELS) {
         D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *data =
            (D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *)buf;

         data->pNumShaderModelsSupported = &model_count;
         data->pShaderModelsSupported = models;
      }
      if (rows[i].answer == NULL) {
         CHECK(d3d12_caps_get(&core, &caps) == E_NOTIMPL);
         continue;
      }
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      /* 1002 的 IOCoherent 按实体架构取（回答函数同一处判定）；answer 列存的是
       * arm64 实体的开发板实测（x86/amd64 实体为 IOCoherent=TRUE），不直接比。 */
      if (rows[i].type == D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE) {
         snprintf(line, sizeof(line),
                  "Type=%lu DataSize=%u answer=UMA=TRUE IOCoherent=%s "
                  "CacheCoherent=FALSE tiers=0",
                  (unsigned long)rows[i].type, (unsigned)rows[i].size,
                  d3d12_caps_iocoherent_text());
         CHECK(sink_contains(line));
         continue;
      }
      snprintf(line, sizeof(line), "Type=%lu DataSize=%u %s",
               (unsigned long)rows[i].type, (unsigned)rows[i].size,
               rows[i].answer);
      CHECK(sink_contains(line));
   }
}


/* 用例：0111 的三类能力（1089 紧密对齐的层级、1090 GUID 纹理布局的层级、1092
 * GUID 布局的支持查询）。1089 返回 TIER_1，1090 是清零回答，第三类的输入
 * （pCreateResource 与 AllowedAccess）只读、回答只写输出的 GuidSupported。
 * DataSize 少 1 字节各拒绝一次，行内写出可收的大小。 */
static void
case_caps_0111(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDIARG_CREATERESOURCE_0111 desc;
   D3D12DDI_TIGHT_ALIGNMENT_TIER_DATA_0111 tight;
   D3D12DDI_GUID_TEXTURE_LAYOUT_TIER_DATA_0111 guid_tier;
   D3D12DDI_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_DATA_0111 guid_support;
   D3D12DDIARG_GETCAPS caps;
   unsigned char buf[64];
   char expected[128];

   /* 资源描述取开发板实测的形状（缓冲 Width=65536、行主序）；布局取 GUID，
    * 支持查询问的正是这种描述。 */
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = 65536;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = D3D12DDI_TL_GUID;

   d3d12_log_reset_for_test();
   sink_reset();

   /* 1089：层级 1（TIER_1，缓冲支持），DataSize 内的其余字节仍为 0。 */
   memset(&tight, 0xAA, sizeof(tight));
   caps = make_caps(D3D12DDICAPS_TYPE_TIGHT_ALIGNMENT_TIER_0111, &tight,
                    (UINT)sizeof(tight));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(tight.SupportTier == D3D12DDI_TIGHT_ALIGNMENT_TIER_1);
   CHECK(sink_contains("Type=1089 DataSize=4 answer=SupportTier=1 (TIER_1)"));

   /* 1090：层级 0（NOT_SUPPORTED）。 */
   memset(&guid_tier, 0xAA, sizeof(guid_tier));
   caps = make_caps(D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_TIER_0111,
                    &guid_tier, (UINT)sizeof(guid_tier));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(guid_tier.GuidTextureLayoutTier ==
         D3D12DDI_GUID_TEXTURE_LAYOUT_TIER_NOT_SUPPORTED);
   CHECK(sink_contains("Type=1090 DataSize=4 answer=GuidTextureLayoutTier=0 "
                       "(NOT_SUPPORTED)"));

   /* 1092：GuidSupported 写假，输入的 pCreateResource 与 AllowedAccess 原样
    * 保留。 */
   memset(&guid_support, 0xAA, sizeof(guid_support));
   guid_support.pCreateResource = &desc;
   guid_support.AllowedAccess = D3D12DDI_BARRIER_ACCESS_COMMON;
   caps = make_caps(D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_0111,
                    &guid_support, (UINT)sizeof(guid_support));
   CHECK(caps.DataSize ==
         (UINT)sizeof(D3D12DDI_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_DATA_0111));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(guid_support.GuidSupported == FALSE);
   CHECK(guid_support.pCreateResource == &desc);
   CHECK(guid_support.AllowedAccess == D3D12DDI_BARRIER_ACCESS_COMMON);
   snprintf(expected, sizeof(expected),
            "Type=1092 DataSize=%u answer=GuidSupported=FALSE AllowedAccess=0",
            (unsigned)sizeof(guid_support));
   CHECK(sink_contains(expected));

   /* DataSize 少 1 字节：三类各拒绝一次，pData 不被改写，行内写出可收的大小。 */
   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_TIGHT_ALIGNMENT_TIER_0111, buf,
                    (UINT)sizeof(tight) - 1);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
   caps = make_caps(D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_TIER_0111, buf,
                    (UINT)sizeof(guid_tier) - 1);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
   memset(&guid_support, 0xAA, sizeof(guid_support));
   guid_support.pCreateResource = &desc;
   guid_support.AllowedAccess = D3D12DDI_BARRIER_ACCESS_COMMON;
   caps = make_caps(D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_0111,
                    &guid_support, (UINT)sizeof(guid_support) - 1);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(guid_support.GuidSupported != FALSE);
   snprintf(expected, sizeof(expected),
            "Type=1089 DataSize=%u pData=non-NULL (accepted DataSize=4)",
            (unsigned)(sizeof(tight) - 1));
   CHECK(sink_contains(expected));
   snprintf(expected, sizeof(expected),
            "Type=1090 DataSize=%u pData=non-NULL (accepted DataSize=4)",
            (unsigned)(sizeof(guid_tier) - 1));
   CHECK(sink_contains(expected));
   snprintf(expected, sizeof(expected),
            "Type=1092 DataSize=%u pData=non-NULL (accepted DataSize=%u)",
            (unsigned)(sizeof(guid_support) - 1),
            (unsigned)sizeof(guid_support));
   CHECK(sink_contains(expected));
}

/* 用例：0112 档的原生栅栏支持类（1093）。结构只有一个输出的 BOOL；回答写假，
 * DataSize 少 1 字节时拒绝、pData 不被改写，行内写出可收的大小。 */
static void
case_caps_0112(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDICAPS_NATIVE_FENCE_SUPPORT_DATA_0112 data;
   D3D12DDIARG_GETCAPS caps;
   unsigned char buf[8];
   char expected[128];

   d3d12_log_reset_for_test();
   sink_reset();

   memset(&data, 0xAA, sizeof(data));
   caps = make_caps(D3D12DDICAPS_TYPE_0112_NATIVE_FENCE_SUPPORT, &data,
                    (UINT)sizeof(data));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data.NativeGpuFenceSupported == FALSE);
   snprintf(expected, sizeof(expected),
            "Type=1093 DataSize=%u answer=NativeGpuFenceSupported=FALSE",
            (unsigned)sizeof(data));
   CHECK(sink_contains(expected));

   /* DataSize 少 1 字节：拒绝，pData 不被改写。 */
   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_0112_NATIVE_FENCE_SUPPORT, buf,
                    (UINT)sizeof(data) - 1);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
   snprintf(expected, sizeof(expected),
            "Type=1093 DataSize=%u pData=non-NULL (accepted DataSize=%u)",
            (unsigned)(sizeof(data) - 1), (unsigned)sizeof(data));
   CHECK(sink_contains(expected));
}

/* 用例：0113 档的应用特定驱动状态类（1094）。结构只有一个输出的 BOOL；回答写
 * 真，DataSize 少 1 字节时拒绝、pData 不被改写，行内写出可收的大小。 */
static void
case_caps_0113(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDI_FEATURE_DATA_APPLICATION_SPECIFIC_DRIVER_STATE_113 data;
   D3D12DDIARG_GETCAPS caps;
   unsigned char buf[8];
   char expected[128];

   d3d12_log_reset_for_test();
   sink_reset();

   memset(&data, 0xAA, sizeof(data));
   caps = make_caps(D3D12DDI_APPLICATION_SPECIFIC_DRIVER_STATE_113, &data,
                    (UINT)sizeof(data));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data.Supported == TRUE);
   snprintf(expected, sizeof(expected),
            "Type=1094 DataSize=%u answer=Supported=TRUE",
            (unsigned)sizeof(data));
   CHECK(sink_contains(expected));

   /* DataSize 少 1 字节：拒绝，pData 不被改写。 */
   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDI_APPLICATION_SPECIFIC_DRIVER_STATE_113, buf,
                    (UINT)sizeof(data) - 1);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
   snprintf(expected, sizeof(expected),
            "Type=1094 DataSize=%u pData=non-NULL (accepted DataSize=%u)",
            (unsigned)(sizeof(data) - 1), (unsigned)sizeof(data));
   CHECK(sink_contains(expected));
}

/* 用例：0118 档的着色器执行重排类（1095）与平铺资源层级。1095 的结构
 * D3D12DDI_OPTIONS_DATA_0118 只有一个输出的 BOOL：回答写假，DataSize 少 1 字节
 * 时拒绝、pData 不被改写，行内写出可收的大小。
 *
 * 平铺资源层级在 1006 的回答里（D3D12DDI_D3D12_OPTIONS_DATA_0003 的
 * TiledResourcesTier）。这一项由适配器的硬件事实决定，不读建设备时选中的档：
 * 0110、0117、0118 三档下读同一份回答。D3D12DDI_TILED_RESOURCES_TIER_0117_4
 * 只在 0117 及以上才允许报，本驱动不报；这里断言它不是 4（本组在开关 "0" 下
 * 运行，取值 NOT_SUPPORTED）。 */
static void
case_caps_0118(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDI_OPTIONS_DATA_0118 data;
   D3D12DDI_D3D12_OPTIONS_DATA_0089 options;
   D3D12DDIARG_GETCAPS caps;
   unsigned char buf[8];
   char expected[160];
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();

   memset(&data, 0xAA, sizeof(data));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0118, &data, (UINT)sizeof(data));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(data.ShaderExecutionReorderingActuallyReorders == FALSE);
   snprintf(expected, sizeof(expected),
            "Type=1095 DataSize=%u answer="
            "ShaderExecutionReorderingActuallyReorders=FALSE",
            (unsigned)sizeof(data));
   CHECK(sink_contains(expected));

   /* DataSize 少 1 字节：拒绝，pData 不被改写。 */
   memset(buf, 0xAA, sizeof(buf));
   caps = make_caps(D3D12DDICAPS_TYPE_OPTIONS_0118, buf,
                    (UINT)sizeof(data) - 1);
   CHECK(d3d12_caps_get(&core, &caps) == E_INVALIDARG);
   CHECK(buf[0] == 0xAA);
   snprintf(expected, sizeof(expected),
            "Type=1095 DataSize=%u pData=non-NULL (accepted DataSize=%u)",
            (unsigned)(sizeof(data) - 1), (unsigned)sizeof(data));
   CHECK(sink_contains(expected));

   /* 平铺资源层级：三次查询代表 0110、0117、0118 三档（1006 的回答不随档变），
    * 每次都不是 4。 */
   for (i = 0; i < 3; i++) {
      memset(&options, 0xAA, sizeof(options));
      caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, &options,
                       (UINT)sizeof(options));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(options.TiledResourcesTier == D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED);
      CHECK(options.TiledResourcesTier != D3D12DDI_TILED_RESOURCES_TIER_0117_4);
   }
}

/* 用例 23：开发板实测的查询序列按原样逐类输入。序列取开发板上
 * d3d12probe -device（RK_D3D12=1）的驱动日志：x64 实体到 1002 为止，arm64 实体续 1003、
 * 1059、1082；x64 实体缺这三类是运行时在 1002 的回答之后销毁了设备。开发板上运行时
 * 给的入参（1074 的输入等级 14、1012 的两次调用、1002 与 1059 的节点 0、1003 的
 * {行主序, 功能单元 0}）按原样装好，每一类收下并返回 S_OK。 */
static void
case_board_query_sequence(void)
{
   static const struct {
      D3D12DDICAPS_TYPE type;
      UINT size; /* 开发板实测的 DataSize */
   } board[] = {
      { D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1, 8 },
      { D3D12DDICAPS_TYPE_D3D12_OPTIONS, 124 },
      { D3D12DDICAPS_TYPE_OPTIONS_0090, 4 },
      { D3D12DDICAPS_TYPE_OPTIONS_0091, 16 },
      { D3D12DDICAPS_TYPE_OPTIONS_0093, 8 },
      { D3D12DDICAPS_TYPE_OPTIONS_0098, 4 },
      { D3D12DDICAPS_TYPE_OPTIONS_0101, 4 },
      { D3D12DDICAPS_TYPE_OPTIONS1_0103, 4 },
      { D3D12DDICAPS_TYPE_OPTIONS_0109, 4 },
      { D3D12DDICAPS_TYPE_OPTIONS_0110, 4 },
      { D3D12DDICAPS_TYPE_SHADER, 64 },
      /* 1012：开发板上 64 位的运行时给 16；32 位运行时按同一份头文件是 sizeof
       * （两个指针），8 字节 [推断]。 */
      { D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
        (UINT)sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011) },
      { D3D12DDICAPS_TYPE_ARCHITECTURE_INFO, 4 },
      { D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY, 4 },
      { D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS, 4 },
      { D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, 20 },
      /* arm64 实体的续后三类；x64 实体没有这三类。 */
      { D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS, 20 },
      { D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES, 4 },
      { D3D12DDICAPS_TYPE_OPTIONS_0102, 16 },
   };
   struct d3d12_caps_switch_state core = adapter_state(NULL, NULL);
   D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 pl1;
   D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 sm;
   D3D12DDI_SHADER_MODEL models[16];
   UINT sm_count;
   UINT node = 0; /* 开发板上 1002 与 1059 的 *pInfo 是节点 0 */
   UINT info_1003[2] = { D3D12DDI_TL_ROW_MAJOR, 0 };
   unsigned char buf[256];
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(board); i++) {
      D3D12DDIARG_GETCAPS caps = make_caps(board[i].type, buf, board[i].size);

      memset(buf, 0, sizeof(buf));
      caps.pInfo = NULL;
      if (board[i].type == D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1) {
         /* 开发板上运行时给的输入等级：回答行写着 (input 14)。 */
         caps.pData = &pl1;
         pl1.HighestRuntimeSupportedFeatureLevel = 14;
      } else if (board[i].type == D3D12DDICAPS_TYPE_0011_SHADER_MODELS) {
         caps.pData = &sm;
         sm_count = 0;
         sm.pNumShaderModelsSupported = &sm_count;
         sm.pShaderModelsSupported = NULL; /* 第一次只回个数 */
      } else if (board[i].type == D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE ||
                 board[i].type ==
                    D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES) {
         caps.pInfo = &node;
      } else if (board[i].type == D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS) {
         caps.pInfo = info_1003;
      }
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      if (board[i].type == D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1) {
         /* 开关未设：驱动等级是逐项判定的 11_1，输出取它与输入的较低者。 */
         CHECK(sink_contains(
            "Type=1074 DataSize=8 answer=11_0 (input 14)"));
      } else if (board[i].type == D3D12DDICAPS_TYPE_0011_SHADER_MODELS) {
         /* 开发板上同一类调用两次：先个数（返回 11），后数组（填 5.1 与
          * 6.0～6.9）。 */
         CHECK(sm_count == 11);
         sm_count = (UINT)N_ELEMENTS(models);
         memset(models, 0, sizeof(models));
         sm.pShaderModelsSupported = models;
         CHECK(d3d12_caps_get(&core, &caps) == S_OK);
         CHECK(models[0] == D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011);
         CHECK(models[1] == D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011);
         CHECK(models[6] == D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071);
         CHECK(models[9] == D3D12DDI_SHADER_MODEL_6_8_RELEASE_0108);
         CHECK(models[10] == (D3D12DDI_SHADER_MODEL)D3D12_SM_6_9_RELEASE_0118);
         CHECK(sm_count == 11);
         CHECK(runtime_check_shader_models(models, sm_count) == NULL);
      } else if (board[i].type == D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE) {
         D3D12DDI_MEMORY_ARCHITECTURE_CAPS *ma =
            (D3D12DDI_MEMORY_ARCHITECTURE_CAPS *)buf;

         /* 开发板上回答四字段：UMA=TRUE、CacheCoherent=FALSE、两个层级 0 两架构
          * 相同；IOCoherent 开发板上为假，x86/amd64 实体按 amd64 运行时的要求报真
          * （见用例 6 的说明）。 */
         CHECK(ma->UMA == TRUE);
         CHECK(ma->CacheCoherent == FALSE);
         CHECK(sink_contains(
            "Type=1002 DataSize=20 answer=UMA=TRUE IOCoherent="));
      } else if (board[i].type == D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS) {
         /* 开发板上 1003 的 DataSize 是 20、pInfo 是 {行主序, 功能单元 0}：
          * 回答行主序的两组子能力与 NONE 标志。 */
         const D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *layout_caps =
            (const D3D12DDI_ROW_MAJOR_LAYOUT_CAPS *)buf;

         CHECK(layout_caps->SubCaps[0].MaxElementSize == 16);
         CHECK(layout_caps->SubCaps[0].PitchAlignment == 64);
         CHECK(layout_caps->SubCaps[0].DepthPitchAlignment == 64);
         CHECK(layout_caps->Flags == D3D12DDI_ROW_MAJOR_LAYOUT_FLAG_NONE);
         CHECK(sink_contains("Type=1003 DataSize=20 answer=MaxElementSize=16"));
      }
   }
}

/* 用例 19：表外取值逐项一次；表外类型连续输入 1,000 次只写 1 行，汇总计数为
 * 1,000。 */
static void
case_unsupported_types(void)
{
   static const D3D12DDICAPS_TYPE unknown[] = {
      (D3D12DDICAPS_TYPE)0,    (D3D12DDICAPS_TYPE)1008,
      (D3D12DDICAPS_TYPE)1011, (D3D12DDICAPS_TYPE)1014,
      (D3D12DDICAPS_TYPE)1056, (D3D12DDICAPS_TYPE)1076,
      (D3D12DDICAPS_TYPE)1083, (D3D12DDICAPS_TYPE)2000,
   };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[8];
   size_t i;

   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(unknown); i++) {
      D3D12DDIARG_GETCAPS caps = make_caps(unknown[i], buf, sizeof(buf));

      CHECK(d3d12_caps_get(&core, &caps) == E_NOTIMPL);
   }
   CHECK(sink_count("pfnGetCaps: unsupported Type=") == 8);

   /* 表外类型 999 连续 1,000 次：只写第一行，汇总写 x1000。 */
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps((D3D12DDICAPS_TYPE)999, buf, sizeof(buf));

      for (i = 0; i < 1000; i++)
         CHECK(d3d12_caps_get(&core, &caps) == E_NOTIMPL);
      CHECK(sink_count("pfnGetCaps: unsupported Type=999 ") == 1);
      CHECK(sink_count("pfnGetCaps: unsupported Type=") == 9);
      d3d12_log_summary("caps test");
      CHECK(sink_contains("d3d12_caps_get:999:unsupported x1000"));
   }
}

/* 用例 20：表外类型返回 E_NOTIMPL，按类型只写一次；pCaps 为空返回 E_INVALIDARG。 */
static void
case_dispatch(void)
{
   struct d3d12_caps_switch_state core = decide("core", NULL);
   D3D12DDIARG_GETCAPS caps;
   unsigned char buf[8];

   d3d12_log_reset_for_test();
   sink_reset();

   caps = make_caps((D3D12DDICAPS_TYPE)999, buf, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == E_NOTIMPL);
   /* 同一类型再问一次：不写第二行。 */
   CHECK(d3d12_caps_get(&core, &caps) == E_NOTIMPL);
   CHECK(sink_count("pfnGetCaps: unsupported Type=999 ") == 1);
   CHECK(sink_contains("pData=non-NULL (not in the answer table)"));

   /* pCaps 为空。 */
   CHECK(d3d12_caps_get(&core, NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnGetCaps: invalid argument: pCaps is NULL"));
   /* 开关快照为空时按缺省回答（等级上限 11_0、非只计算）。 */
   caps = make_caps(D3D12DDICAPS_TYPE_3DPIPELINESUPPORT, buf,
                    sizeof(D3D12DDI_3DPIPELINELEVEL));
   CHECK(d3d12_caps_get(NULL, &caps) == S_OK);
   CHECK(*(D3D12DDI_3DPIPELINELEVEL *)buf ==
         D3D12DDI_3DPIPELINELEVEL_11_0);
}

/* 用例 21：日志。每类第一次回答写一行关键行；详细开关打开时每次写一行详细行。 */
static void
case_logging(void)
{
   /* 开关未设：1007 报缺省上限 11_0。 */
   struct d3d12_caps_switch_state core = adapter_state(NULL, NULL);
   D3D12DDIARG_GETCAPS caps;
   D3D12DDI_3DPIPELINELEVEL level;
   char old_verbose[1024];
   DWORD n_verbose;
   int had_verbose;

   /* 详细开关关闭：一次回答只有一行关键行，第二次不再写。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(&caps, 0, sizeof(caps));
   caps.Type = D3D12DDICAPS_TYPE_3DPIPELINESUPPORT;
   caps.DataSize = sizeof(D3D12DDI_3DPIPELINELEVEL);
   caps.pData = &level;
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(sink_count("pfnGetCaps: Type=1007 DataSize=4 answer=11_0") == 1);
   CHECK(sink_count("pfnGetCaps: Type=1007 DataSize=4 pData=") == 0);

   /* 详细开关打开（环境变量，按真实来源读）：每次一行详细行。 */
   n_verbose = GetEnvironmentVariableA("RK_D3D12_VERBOSE", old_verbose,
                                       sizeof(old_verbose));
   had_verbose = n_verbose > 0 && n_verbose < sizeof(old_verbose);
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1") != 0);
   d3d12_log_reset_for_test();
   sink_reset();
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(sink_count("pfnGetCaps: Type=1007 DataSize=4 pData=non-NULL, "
                    "ret=0x00000000") == 2);
   CHECK(SetEnvironmentVariableA("RK_D3D12_VERBOSE",
                                 had_verbose ? old_verbose : NULL) != 0);
}

/* 用例 22：原因键。49 类能力各用 4 种后缀，另加带节点号的 6 类、带输入的 5 类
 * 与移到视频的 4 类，29 种表类型各取一次，合计 49 × 4 + 6 + 5 + 4 + 29 = 240
 * 个键。每个键都写进同一块栈上缓冲交给 D3D12_LOG_ONCE：写出的串是"类型号 +
 * 后缀"，240 个键各写一行；同样的 240 个键再交一遍（缓冲地址相同、内容按序
 * 重写），一行也不多写，汇总行逐个计 x2。能力的 49 个取值按 WDK 10.0.26100.6584 的
 * d3d12umddi.h 枚举顺序取；表类型取 0～27（含头文件没有的 5、6、18）与 100。 */
static void
case_type_key_pool(void)
{
   static const D3D12DDICAPS_TYPE caps[] = {
      D3D12DDICAPS_TYPE_TEXTURE_LAYOUT,
      D3D12DDICAPS_TYPE_SWIZZLE_PATTERN,
      D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE,
      D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS,
      D3D12DDICAPS_TYPE_SHADER,
      D3D12DDICAPS_TYPE_ARCHITECTURE_INFO,
      D3D12DDICAPS_TYPE_D3D12_OPTIONS,
      D3D12DDICAPS_TYPE_3DPIPELINESUPPORT,
      D3D12DDICAPS_TYPE_GPUVA_CAPS,
      D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1,
      D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
      D3D12DDICAPS_TYPE_OPTIONS1_0103,
      D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT,
      D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_SUPPORT,
      D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES,
      D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT,
      D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN,
      D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY,
      D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_COUNT,
      D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_SUPPORT,
      D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_TRANSFORM_SUPPORT,
      D3D12DDICAPS_TYPE_0033_ADAPTER_COMPUTE_ONLY,
      D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS,
      D3D12DDICAPS_TYPE_QUERY_META_COMMAND_CAPS_0061,
      D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM,
      D3D12DDICAPS_TYPE_SAMPLER_FEEDBACK_0073,
      D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS,
      D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT,
      D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPES,
      D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1,
      D3D12DDICAPS_TYPE_0103_WAVE_MMA,
      D3D12DDICAPS_TYPE_OPTIONS_0090,
      D3D12DDICAPS_TYPE_OPTIONS_0091,
      D3D12DDICAPS_TYPE_OPTIONS_0093,
      D3D12DDICAPS_TYPE_OPTIONS_0098,
      D3D12DDICAPS_TYPE_OPTIONS_0101,
      D3D12DDICAPS_TYPE_OPTIONS_0102,
      D3D12DDI_FEATURE_D3D12_PREDICATION_106,
      D3D12DDI_FEATURE_PLACED_RESOURCE_SUPPORT_INFO_106,
      D3D12DDI_FEATURE_HARDWARE_COPY_106,
      D3D12DDICAPS_TYPE_OPTIONS_0109,
      D3D12DDICAPS_TYPE_OPTIONS_0110,
      D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110,
      D3D12DDICAPS_TYPE_TIGHT_ALIGNMENT_TIER_0111,
      D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_TIER_0111,
      D3D12DDICAPS_TYPE_GUID_TEXTURE_LAYOUT_GUID_SUPPORT_0111,
      D3D12DDICAPS_TYPE_0112_NATIVE_FENCE_SUPPORT,
      D3D12DDI_APPLICATION_SPECIFIC_DRIVER_STATE_113,
      D3D12DDICAPS_TYPE_OPTIONS_0118,
   };
   static const char *const suffixes[] = {
      ":answer", ":invalid", ":unsupported", ":failed",
   };
   /* 实际还用到的后缀：带节点号的 6 类用 :node，带输入的 5 类用 :arg，移到视频
    * 的 4 类用 :video。 */
   static const D3D12DDICAPS_TYPE node_types[] = {
      D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE,
      D3D12DDICAPS_TYPE_GPUVA_CAPS,
      D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES,
      D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT,
      D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT,
      D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPES,
   };
   static const D3D12DDICAPS_TYPE arg_types[] = {
      D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS,
      D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1,
      D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
      D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT,
      D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN,
   };
   static const D3D12DDICAPS_TYPE video_types[] = {
      D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_SUPPORT,
      D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_COUNT,
      D3D12DDICAPS_TYPE_0030_CONTENT_PROTECTION_SYSTEM_SUPPORT,
      D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_TRANSFORM_SUPPORT,
   };
   char key[D3D12_TYPE_KEY_LEN];
   char want[D3D12_TYPE_KEY_LEN];
   char line[64];
   size_t i, j, n, pass;

   for (pass = 0; pass < 2; pass++) {
      if (pass == 0) {
         d3d12_log_reset_for_test();
         sink_reset();
      }
      n = 0;
      for (i = 0; i < N_ELEMENTS(caps); i++) {
         for (j = 0; j < N_ELEMENTS(suffixes); j++) {
            CHECK(d3d12_type_key_format(key, sizeof(key),
                                        (unsigned long)caps[i],
                                        suffixes[j]) == key);
            snprintf(want, sizeof(want), "%lu%s", (unsigned long)caps[i],
                     suffixes[j]);
            CHECK(strcmp(key, want) == 0);
            D3D12_LOG_ONCE(key, "type key [%s]", key);
            n++;
         }
      }
      for (i = 0; i < 29; i++) {
         unsigned value = i < 28 ? (unsigned)i : 100u;

         d3d12_type_key_format(key, sizeof(key), value, "");
         snprintf(want, sizeof(want), "%u", value);
         CHECK(strcmp(key, want) == 0);
         D3D12_LOG_ONCE(key, "type key [%s]", key);
         n++;
      }
      for (i = 0; i < N_ELEMENTS(node_types); i++) {
         d3d12_type_key_format(key, sizeof(key), (unsigned long)node_types[i],
                               ":node");
         snprintf(want, sizeof(want), "%lu:node", (unsigned long)node_types[i]);
         CHECK(strcmp(key, want) == 0);
         D3D12_LOG_ONCE(key, "type key [%s]", key);
         n++;
      }
      for (i = 0; i < N_ELEMENTS(arg_types); i++) {
         d3d12_type_key_format(key, sizeof(key), (unsigned long)arg_types[i],
                               ":arg");
         snprintf(want, sizeof(want), "%lu:arg", (unsigned long)arg_types[i]);
         CHECK(strcmp(key, want) == 0);
         D3D12_LOG_ONCE(key, "type key [%s]", key);
         n++;
      }
      for (i = 0; i < N_ELEMENTS(video_types); i++) {
         d3d12_type_key_format(key, sizeof(key), (unsigned long)video_types[i],
                               ":video");
         snprintf(want, sizeof(want), "%lu:video",
                  (unsigned long)video_types[i]);
         CHECK(strcmp(key, want) == 0);
         D3D12_LOG_ONCE(key, "type key [%s]", key);
         n++;
      }
      CHECK(n == N_ELEMENTS(caps) * N_ELEMENTS(suffixes) + 29 +
                    N_ELEMENTS(node_types) + N_ELEMENTS(arg_types) +
                    N_ELEMENTS(video_types));
      /* 两遍之后仍是每个键一行：键按内容去重，与缓冲地址无关。 */
      CHECK(sink_count("type key [") == (int)n);
   }

   /* 后缀为空指针时按空串处理；最长的键（10 位类型号加 ":unsupported"）装得下。 */
   d3d12_type_key_format(key, sizeof(key), 1007ul, NULL);
   CHECK(strcmp(key, "1007") == 0);
   d3d12_type_key_format(key, sizeof(key), 4294967295ul, ":unsupported");
   CHECK(strcmp(key, "4294967295:unsupported") == 0);

   /* 汇总：每个键计 x2，抽查能力、表类型与视频三类各一个。 */
   d3d12_log_summary("UnitTest");
   snprintf(line, sizeof(line), "case_type_key_pool:%lu:answer x2",
            (unsigned long)D3D12DDICAPS_TYPE_SHADER);
   CHECK(sink_contains(line));
   CHECK(sink_contains("case_type_key_pool:100 x2"));
   snprintf(line, sizeof(line), "case_type_key_pool:%lu:video x2",
            (unsigned long)D3D12DDICAPS_TYPE_0030_CRYPTO_SESSION_SUPPORT);
   CHECK(sink_contains(line));
}

/* 用例 25c：1006 的资源绑定层级。纯函数 d3d12_caps_bind_tier 按设计次序判 1、
 * 2、3，按架构号的表值取 PanVK 物理设备在架构 10、12、13 上报的同一组特性与
 * 三项每阶段上限；1006 的回答用这两份结果，缺省核心级停在 featureLevel 11_1。 */
static void
case_bind_tier(void)
{
   static const unsigned levels[] = {1, 2, 10, 11, 12, 13, 14, 0};
   static const UINT sizes[] = {124, 28};
   struct d3d12_caps_bind_tier_inputs table;
   struct d3d12_caps_bind_tier_inputs base;
   struct d3d12_caps_bind_tier_inputs in;
   /* 1006 的核心级回答用开关 core 明确给出（不设开关时最终等级是逐项判定的
    * 11_0，那条路径由用例 1b、1c 覆盖）。 */
   struct d3d12_caps_switch_state core = decide("core", NULL);
   const char *unmet = NULL;
   unsigned char buf[144];
   unsigned i;

   /* 按架构号的表值：三个架构一份，三项每阶段上限是 PanVK 的 1 << 20
    * （MAX_PER_SET_* 在 PAN_ARCH 9 及以上取 MAX_DESCRIPTORS），不低于整个堆
    * （D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS）。 */
   CHECK(d3d12_caps_bind_tier_inputs_for_arch(10, D3D12_CAPS_LEVEL_11_1,
                                              &table));
   CHECK(table.null_descriptor && table.mutable_descriptor_type &&
         table.uab_uniform_buffer && table.uab_storage_buffer &&
         table.uab_storage_image && table.uab_storage_texel_buffer &&
         table.partially_bound);
   CHECK(table.max_uab_uniform_buffers == 1048576u &&
         table.max_uab_storage_buffers == 1048576u &&
         table.max_uab_storage_images == 1048576u);
   CHECK(table.max_uab_uniform_buffers >= D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS &&
         table.max_uab_storage_buffers >= D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS &&
         table.max_uab_storage_images >= D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS);
   /* 表值里的等级取调用方给的驱动等级。 */
   CHECK(table.level == D3D12_CAPS_LEVEL_11_1);
   CHECK(d3d12_caps_bind_tier_inputs_for_arch(12, D3D12_CAPS_LEVEL_11_1, &in));
   CHECK(memcmp(&table, &in, sizeof(table)) == 0);
   CHECK(d3d12_caps_bind_tier_inputs_for_arch(13, D3D12_CAPS_LEVEL_11_1, &in));
   CHECK(memcmp(&table, &in, sizeof(table)) == 0);
   /* 其它架构号没有表值（JM 的 v9 与 Bifrost 的 v7 没有 CSF 函数表）。 */
   CHECK(!d3d12_caps_bind_tier_inputs_for_arch(9, D3D12_CAPS_LEVEL_11_1, &in));
   CHECK(!d3d12_caps_bind_tier_inputs_for_arch(7, D3D12_CAPS_LEVEL_11_1, &in));

   /* 等级低于 11_1 停在 featureLevel 11_1：核心级与测试用的 11_0。 */
   CHECK(d3d12_caps_bind_tier_inputs_for_arch(10, D3D12_CAPS_LEVEL_1_0_CORE,
                                              &in));
   CHECK(d3d12_caps_bind_tier(&in, &unmet) == 2);
   CHECK(strcmp(unmet, "featureLevel 11_1") == 0);
   CHECK(d3d12_caps_bind_tier_inputs_for_arch(10, D3D12_CAPS_LEVEL_11_0, &in));
   CHECK(d3d12_caps_bind_tier(&in, &unmet) == 2);
   CHECK(strcmp(unmet, "featureLevel 11_1") == 0);

   /* 等级 11_1（本驱动不报）与其余表值都满足，判 3，没有不满足的条件名。 */
   CHECK(d3d12_caps_bind_tier_inputs_for_arch(10, D3D12_CAPS_LEVEL_11_1, &in));
   CHECK(d3d12_caps_bind_tier(&in, &unmet) == 3);
   CHECK(unmet == NULL);
   base = in;

   /* 层级 2 的条件：nullDescriptor 一项不满足返回 1。 */
   base.null_descriptor = 0;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 1);
   CHECK(strcmp(unmet, "nullDescriptor") == 0);

   /* 层级 3 的其余条件各一条，按次序：先是特性，后是三项上限。 */
   base = in;
   base.mutable_descriptor_type = 0;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 2);
   CHECK(strcmp(unmet, "mutableDescriptorType") == 0);
   base = in;
   base.uab_uniform_buffer = 0;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 2);
   CHECK(strcmp(unmet, "descriptorBindingUniformBufferUpdateAfterBind") == 0);
   base = in;
   base.uab_storage_buffer = 0;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 2);
   CHECK(strcmp(unmet, "descriptorBindingStorageBufferUpdateAfterBind") == 0);
   base = in;
   base.uab_storage_image = 0;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 2);
   CHECK(strcmp(unmet, "descriptorBindingStorageImageUpdateAfterBind") == 0);
   base = in;
   base.uab_storage_texel_buffer = 0;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 2);
   CHECK(strcmp(unmet,
                "descriptorBindingStorageTexelBufferUpdateAfterBind") == 0);
   base = in;
   base.partially_bound = 0;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 2);
   CHECK(strcmp(unmet, "descriptorBindingPartiallyBound") == 0);

   /* 三项上限差一个就停在对应的那一条；取等号（1,000,000）仍判 3。 */
   base = in;
   base.max_uab_uniform_buffers = D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS - 1;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 2);
   CHECK(strcmp(unmet,
                "maxPerStageDescriptorUpdateAfterBindUniformBuffers") == 0);
   base = in;
   base.max_uab_storage_buffers = D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS - 1;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 2);
   CHECK(strcmp(unmet,
                "maxPerStageDescriptorUpdateAfterBindStorageBuffers") == 0);
   base = in;
   base.max_uab_storage_images = D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS - 1;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 2);
   CHECK(strcmp(unmet,
                "maxPerStageDescriptorUpdateAfterBindStorageImages") == 0);
   base = in;
   base.max_uab_uniform_buffers = D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS;
   base.max_uab_storage_buffers = D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS;
   base.max_uab_storage_images = D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS;
   CHECK(d3d12_caps_bind_tier(&base, &unmet) == 3);
   CHECK(unmet == NULL);

   /* 等级取头文件里的全部取值与非法值 0（其余同表值）：11 及以上判 3，其余
    * 停在 featureLevel 11_1。 */
   for (i = 0; i < N_ELEMENTS(levels); i++) {
      CHECK(d3d12_caps_bind_tier_inputs_for_arch(10, levels[i], &in));
      CHECK(d3d12_caps_bind_tier(&in, &unmet) ==
            (levels[i] >= D3D12_CAPS_LEVEL_11_1 ? 3 : 2));
      if (levels[i] >= D3D12_CAPS_LEVEL_11_1)
         CHECK(unmet == NULL);
      else
         CHECK(strcmp(unmet, "featureLevel 11_1") == 0);
   }

   /* 1006 的回答：缺省开关是核心级，架构 10 的表值停在 featureLevel 11_1，
    * 回答 2；开发板实测的 124 与 28 两版各一次，结构之后的字节不动，同一原因
    * 两次只写一行。 */
   d3d12_log_reset_for_test();
   sink_reset();
   for (i = 0; i < N_ELEMENTS(sizes); i++) {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, sizes[i]);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(buf[0] == 2 && buf[24] == 2);
      CHECK(buf[sizes[i]] == 0xAA);
   }
   CHECK(sink_count("Type=1006 ResourceBindingTier=2: resource binding tier 3 "
                    "needs featureLevel 11_1 (level=1_0_CORE), "
                    "answered 2") == 1);

   /* 内部设备没有启用 nullDescriptor：回答 1，原有原因行原文不变，不写层级 3
    * 的原因行。 */
   d3d12_caps_set_test_internal_flags(0, -1);
   d3d12_log_reset_for_test();
   sink_reset();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(buf[0] == 1 && bytes_are_zero(buf, 1, 4));
      CHECK(sink_contains("Type=1006 ResourceBindingTier=1: the internal PanVK "
                          "device does not enable nullDescriptor"));
      CHECK(sink_count("resource binding tier 3 needs") == 0);
   }
   d3d12_caps_set_test_internal_flags(-1, -1);
}

/* 用例：网格着色器的能力位（d3d12_caps_rules.h 的四个纯函数与
 * d3d12_caps_mesh_for_adapter，期望值按网格绘制的组数规则）。
 * 1. 层级：meshShader 与 taskShader 都为真才是 TIER_1（10）。
 * 2. 全范围层号：(10, 2048, 2048) 真，(10, 8, 2048) 假，(0, 2048, 2048) 假；DDI
 *    的层级枚举只有 0 与 10，1、9 这类未定义的取值按不支持。
 * 3. 导数：层级 1、6.6 及以上且 meshAndTaskShaderDerivatives 为真才为真。
 * 4. 开关原文：只有 "0" 关闭。
 * 5. 适配器的判定按次序给出依据：没有硬件事实、架构 12 与 13、几何开关关闭、
 *    网格开关关闭、6.4（低于 6.5）、6.5（层级 1 而导数为假）、6.9（全部为真）。
 * 6. 经 pfnGetCaps：开发板实测的 1006 DataSize=124 与 1004 DataSize=64 两种查询，
 *    网格开关关闭时层级与三项为 0、导数为假，各写一行原因，同一原因只写一次；
 *    打开时层级 10，全范围层号与含剔除图元为真，每图元着色速率为假。
 * 7. 运行时的校验串：6.4 报层级 1 被拒，6.5 报层级 1 通过。 */
static void
case_mesh_caps(void)
{
   const size_t mesh_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089, MeshShaderTier);
   const size_t full_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089,
               MeshShaderSupportsFullRangeRenderTargetArrayIndex);
   const size_t vrs_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089,
               MeshShaderPerPrimitiveShadingRateSupported);
   const size_t culled_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089,
               MSPrimitivesPipelineStatisticIncludesCulledPrimitives);
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_caps_mesh_result res;
   struct d3d12_caps_switch_state sw;
   struct d3d12_sm_runtime_fields fields;
   const char *reject;
   unsigned char buf[144];

   /* 1. 层级的真值表。 */
   CHECK(d3d12_caps_mesh_tier(1, 1) == 10u);
   CHECK(d3d12_caps_mesh_tier(1, 0) == 0u);
   CHECK(d3d12_caps_mesh_tier(0, 1) == 0u);
   CHECK(d3d12_caps_mesh_tier(0, 0) == 0u);
   CHECK(D3D12_CAPS_MESH_SHADER_TIER_1 ==
         (unsigned)D3D12DDI_MESH_SHADER_TIER_1);

   /* 2. 全范围层号。 */
   CHECK(d3d12_caps_mesh_full_range_rtai(10u, 2048u, 2048u) == 1);
   CHECK(d3d12_caps_mesh_full_range_rtai(10u, 8u, 2048u) == 0);
   CHECK(d3d12_caps_mesh_full_range_rtai(0u, 2048u, 2048u) == 0);
   CHECK(d3d12_caps_mesh_full_range_rtai(1u, 2048u, 2048u) == 0);
   CHECK(d3d12_caps_mesh_full_range_rtai(9u, 2048u, 2048u) == 0);
   CHECK(d3d12_caps_mesh_full_range_rtai(
            10u, D3D12_CAPS_PANVK_MAX_MESH_OUTPUT_LAYERS,
            D3D12_CAPS_PANVK_MAX_FRAMEBUFFER_LAYERS) == 1);

   /* 3. 导数。 */
   CHECK(d3d12_caps_mesh_derivatives(
            10u, (unsigned)D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082, 1) == 1);
   CHECK(d3d12_caps_mesh_derivatives(
            10u, (unsigned)D3D12_SM_6_9_RELEASE_0118, 1) == 1);
   CHECK(d3d12_caps_mesh_derivatives(
            10u, (unsigned)D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, 1) == 0);
   CHECK(d3d12_caps_mesh_derivatives(
            10u, (unsigned)D3D12_SM_6_9_RELEASE_0118, 0) == 0);
   CHECK(d3d12_caps_mesh_derivatives(
            0u, (unsigned)D3D12_SM_6_9_RELEASE_0118, 1) == 0);
   CHECK(d3d12_caps_mesh_derivatives(
            9u, (unsigned)D3D12_SM_6_9_RELEASE_0118, 1) == 0);

   /* 4. 开关原文。 */
   CHECK(d3d12_caps_mesh_switch_from_text(NULL) == 1);
   CHECK(d3d12_caps_mesh_switch_from_text("0") == 0);
   CHECK(d3d12_caps_mesh_switch_from_text("1") == 1);
   CHECK(d3d12_caps_mesh_switch_from_text("off") == 1);

   /* 5. 适配器的判定。 */
   d3d12_caps_mesh_for_adapter(NULL, 1, 1, (unsigned)D3D12_SM_6_9_RELEASE_0118,
                               &res);
   CHECK(res.basis == D3D12_CAPS_MESH_NO_HW && res.tier == 0u &&
         res.panvk_mesh == 0 && res.arch == 0u);
   memset(&hw, 0, sizeof(hw));
   d3d12_caps_mesh_for_adapter(&hw, 1, 1, (unsigned)D3D12_SM_6_9_RELEASE_0118,
                               &res);
   CHECK(res.basis == D3D12_CAPS_MESH_NO_HW && res.tier == 0u);
   hw.valid = 1;
   hw.gpu_id = 0xcc800000u;
   d3d12_caps_mesh_for_adapter(&hw, 1, 1, (unsigned)D3D12_SM_6_9_RELEASE_0118,
                               &res);
   CHECK(res.basis == D3D12_CAPS_MESH_ARCH && res.arch == 12u &&
         res.tier == 0u);
   hw.gpu_id = 0xdd800000u;
   d3d12_caps_mesh_for_adapter(&hw, 1, 1, (unsigned)D3D12_SM_6_9_RELEASE_0118,
                               &res);
   CHECK(res.basis == D3D12_CAPS_MESH_ARCH && res.arch == 13u &&
         res.tier == 0u);
   /* 开发板实测的 GPU 号 0xa8670005（架构 10）。 */
   hw.gpu_id = 0xa8670005u;
   d3d12_caps_mesh_for_adapter(&hw, 0, 1, (unsigned)D3D12_SM_6_9_RELEASE_0118,
                               &res);
   CHECK(res.basis == D3D12_CAPS_MESH_GS_OFF && res.arch == 10u &&
         res.tier == 0u && res.panvk_mesh == 0);
   d3d12_caps_mesh_for_adapter(&hw, 1, 0, (unsigned)D3D12_SM_6_9_RELEASE_0118,
                               &res);
   CHECK(res.basis == D3D12_CAPS_MESH_SWITCH_OFF && res.tier == 0u &&
         res.panvk_mesh == 0);
   d3d12_caps_mesh_for_adapter(
      &hw, 1, 1, (unsigned)D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062, &res);
   CHECK(res.basis == D3D12_CAPS_MESH_SM_LOW && res.panvk_mesh == 1 &&
         res.tier == 0u && !res.full_range_rtai && !res.culled_primitives &&
         !res.derivatives);
   d3d12_caps_mesh_for_adapter(
      &hw, 1, 1, (unsigned)D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071, &res);
   CHECK(res.basis == D3D12_CAPS_MESH_SUPPORTED && res.tier == 10u &&
         res.full_range_rtai && res.culled_primitives && !res.derivatives);
   d3d12_caps_mesh_for_adapter(&hw, 1, 1, (unsigned)D3D12_SM_6_9_RELEASE_0118,
                               &res);
   CHECK(res.basis == D3D12_CAPS_MESH_SUPPORTED && res.tier == 10u &&
         res.full_range_rtai && res.culled_primitives && res.derivatives);

   /* 6. 经 pfnGetCaps（开发板实测的两个 DataSize）。网格开关关闭。 */
   d3d12_caps_set_test_gs_switch(1);
   d3d12_caps_set_test_mesh_switch(0);
   sw = decide("core", NULL);
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);
      D3D12DDIARG_GETCAPS shader_caps =
         make_caps(D3D12DDICAPS_TYPE_SHADER, buf, 64);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)->MeshShaderTier ==
            D3D12DDI_MESH_SHADER_TIER_NOT_SUPPORTED);
      CHECK(bytes_are_zero(buf, mesh_off, mesh_off + 4));
      CHECK(bytes_are_zero(buf, full_off, full_off + 4));
      CHECK(bytes_are_zero(buf, vrs_off, vrs_off + 4));
      CHECK(bytes_are_zero(buf, culled_off, culled_off + 4));
      CHECK(sink_count("Type=1006 MeshShaderTier=0: RK_VK_MESH=0 turns off "
                       "meshShader and taskShader in PanVK (GPU id 0xa8670005 "
                       "arch 10, shader model 6.9)") == 1);
      CHECK(sink_contains(" MeshShaderTier=0"));

      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &shader_caps) == S_OK);
      CHECK(((const D3D12DDI_SHADER_CAPS_0084 *)buf)
               ->DerivativesInMeshAndAmplificationShaders == FALSE);
      CHECK(sink_count("Type=1004 DerivativesInMeshAndAmplificationShaders="
                       "FALSE: RK_VK_MESH=0 turns off") == 1);
   }

   /* 网格开关打开：层级 10，全范围层号与含剔除图元为真，每图元着色速率为假，
    * 写一行说明、不写原因。 */
   d3d12_caps_set_test_mesh_switch(1);
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);
      const D3D12DDI_D3D12_OPTIONS_DATA_0089 *o =
         (const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf;

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(o->MeshShaderTier == D3D12DDI_MESH_SHADER_TIER_1);
      CHECK(o->MeshShaderSupportsFullRangeRenderTargetArrayIndex == TRUE);
      CHECK(o->MeshShaderPerPrimitiveShadingRateSupported == FALSE);
      CHECK(o->MSPrimitivesPipelineStatisticIncludesCulledPrimitives == TRUE);
      CHECK(sink_count("Type=1006 MeshShaderTier=10 (TIER_1): GPU id "
                       "0xa8670005 is arch 10") == 1);
      CHECK(sink_count("MeshShaderTier=0:") == 0);
      CHECK(sink_contains(" MeshShaderTier=10"));
   }

   /* 架构 12 的适配器：层级 0，原因写出架构号。 */
   sw.hw.gpu_id = 0xcc800000u;
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(bytes_are_zero(buf, mesh_off, mesh_off + 4));
      CHECK(sink_count("Type=1006 MeshShaderTier=0: PanVK reports meshShader "
                       "and taskShader on arch 10 only (GPU id 0xcc800000 "
                       "arch 12") == 1);
   }
   d3d12_caps_set_test_gs_switch(-1);
   d3d12_caps_set_test_mesh_switch(1);

   /* 7. 运行时的校验串。 */
   memset(&fields, 0, sizeof(fields));
   fields.mesh_shader_tier = 10u;
   reject = d3d12_sm_runtime_reject(D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062,
                                    &fields);
   CHECK(reject != NULL &&
         strcmp(reject, "Drivers that support mesh shader 1.0 must expose "
                        "shader model 6.5.") == 0);
   CHECK(d3d12_sm_runtime_reject(D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071,
                                 &fields) == NULL);
}

/* 用例 24：1006 的视口号与层号输出能力（
 * VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation）。
 * 字段在最小的 0003 版里（16 字节处），各版 DataSize 都写得到。回答按适配器的
 * 硬件事实与 PanVK 的几何着色器开关判定，本用例逐个输入四种依据。 */
static void
case_vp_rt_index(void)
{
   const size_t vp_rt_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003,
               VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation);
   struct d3d12_caps_switch_state sw;
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_caps_vp_rt_result res;
   unsigned char buf[144];

   /* 1. 开发板实测的 GPU 号（架构 10）与开关打开：字段 TRUE，摘要含 =TRUE，
    * 没有这一位的原因行。 */
   sw = decide("core", NULL);
   d3d12_caps_set_test_gs_switch(1);
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(buf[vp_rt_off] == 1 &&
            bytes_are_zero(buf, vp_rt_off + 1, vp_rt_off + 4));
      CHECK(sink_contains("VPAndRTArrayIndexFromAnyShaderFeedingRasterizer"
                          "SupportedWithoutGSEmulation=TRUE"));
      CHECK(!sink_contains("SupportedWithoutGSEmulation=FALSE:"));
   }

   /* 2. 开关关闭：字段 FALSE，摘要含 =FALSE，原因行写出取值与 RK_VK_GS=0；
    * 连查两次仍只一行。 */
   d3d12_caps_set_test_gs_switch(0);
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(buf[vp_rt_off] == 0);
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(buf[vp_rt_off] == 0);
      CHECK(sink_contains("VPAndRTArrayIndexFromAnyShaderFeedingRasterizer"
                          "SupportedWithoutGSEmulation=FALSE"));
      CHECK(sink_contains("Type=1006 VPAndRTArrayIndexFromAnyShaderFeeding"
                          "RasterizerSupportedWithoutGSEmulation=FALSE:"));
      CHECK(sink_contains("RK_VK_GS=0"));
      CHECK(sink_count("SupportedWithoutGSEmulation=FALSE:") == 1);
   }
   d3d12_caps_set_test_gs_switch(1);

   /* 3. 架构 12：字段 FALSE，原因行写出 arch 12。 */
   sw = decide("core", NULL);
   sw.hw.gpu_id = 0xcc800000u;
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(buf[vp_rt_off] == 0);
      CHECK(sink_contains("arch 12"));
      CHECK(sink_count("SupportedWithoutGSEmulation=FALSE:") == 1);
   }

   /* 4. 没有硬件事实（hw.valid=0）：字段 FALSE，原因行写出 hw.valid=0。 */
   sw = decide("core", NULL);
   sw.hw.valid = 0;
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(buf[vp_rt_off] == 0);
      CHECK(sink_contains("hw.valid=0"));
      CHECK(sink_count("SupportedWithoutGSEmulation=FALSE:") == 1);
   }

   /* 5. 开关原文的判定：只有 "0" 关闭；未设与其它取值都打开。 */
   CHECK(d3d12_caps_gs_switch_from_text(NULL) == 1);
   CHECK(d3d12_caps_gs_switch_from_text("0") == 0);
   CHECK(d3d12_caps_gs_switch_from_text("1") == 1);
   CHECK(d3d12_caps_gs_switch_from_text("off") == 1);

   /* 6. 适配器的判定：架构 10 且开关打开为真；开关关闭、架构 12、架构 13 与
    * 没有硬件事实为假，依据按判定次序。 */
   memset(&hw, 0, sizeof(hw));
   hw.valid = 1;
   hw.gpu_id = 0xa8670005u;
   d3d12_caps_vp_rt_index_for_adapter(&hw, 1, &res);
   CHECK(res.supported == 1);
   CHECK(res.basis == D3D12_CAPS_VP_RT_SUPPORTED);
   CHECK(res.arch == 10u);
   d3d12_caps_vp_rt_index_for_adapter(&hw, 0, &res);
   CHECK(res.supported == 0);
   CHECK(res.basis == D3D12_CAPS_VP_RT_GS_OFF);
   CHECK(res.arch == 10u);
   hw.gpu_id = 0xcc800000u;
   d3d12_caps_vp_rt_index_for_adapter(&hw, 1, &res);
   CHECK(res.supported == 0);
   CHECK(res.basis == D3D12_CAPS_VP_RT_ARCH);
   CHECK(res.arch == 12u);
   hw.gpu_id = 0xdd800000u;
   d3d12_caps_vp_rt_index_for_adapter(&hw, 1, &res);
   CHECK(res.supported == 0);
   CHECK(res.basis == D3D12_CAPS_VP_RT_ARCH);
   CHECK(res.arch == 13u);
   hw.valid = 0;
   d3d12_caps_vp_rt_index_for_adapter(&hw, 1, &res);
   CHECK(res.supported == 0);
   CHECK(res.basis == D3D12_CAPS_VP_RT_NO_HW);
   CHECK(res.arch == 0u);
   d3d12_caps_vp_rt_index_for_adapter(NULL, 1, &res);
   CHECK(res.supported == 0);
   CHECK(res.basis == D3D12_CAPS_VP_RT_NO_HW);

   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 24c：1006 的逻辑运算（OutputMergerLogicOp）。字段是最小 0003 版的第 6 个
 * 字段（偏移 20），各版 DataSize 都写得到。回答按适配器的架构号判定：开发板实测
 * 的 G610（架构 10）报 TRUE 并写一行说明；架构 12 与没有硬件事实时报 FALSE，各写
 * 一行原因（GPU 号与架构号、hw.valid=0 与 PanVK 的判据），同一原因连查两次只写
 * 一行；开发板实测的 28 与 124 两版都写这一字段，结构之后的字节不动。纯函数逐个
 * 输入三种依据。 */
static void
case_logic_op(void)
{
   const size_t logic_op_off =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0003, OutputMergerLogicOp);
   struct d3d12_caps_switch_state sw;
   struct d3d12_caps_adapter_hw hw;
   struct d3d12_caps_logic_op_result res;
   unsigned char buf[144];

   /* 位移：与头文件的 0003 与 0089 两版同一位移（开发板实测的 28 与 124 字节）。 */
   CHECK(logic_op_off == 20);
   CHECK(offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089, OutputMergerLogicOp) == 20);

   /* 1. 开发板实测的 GPU 号（架构 10）：28 与 124 两版都写 TRUE，摘要末尾是
    * =TRUE，写一行说明。 */
   sw = decide("core", NULL);
   {
      static const UINT sizes[] = { 28, 124 };
      unsigned i;

      d3d12_log_reset_for_test();
      sink_reset();
      for (i = 0; i < N_ELEMENTS(sizes); i++) {
         D3D12DDIARG_GETCAPS caps =
            make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, sizes[i]);

         memset(buf, 0xAA, sizeof(buf));
         CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
         CHECK(buf[logic_op_off] == 1 &&
               bytes_are_zero(buf, logic_op_off + 1, logic_op_off + 4));
         CHECK(buf[sizes[i]] == 0xAA);
      }
      CHECK(sink_contains("Type=1006 OutputMergerLogicOp=TRUE: GPU id "
                          "0xa8670005 is arch 10"));
      CHECK(sink_contains(" OutputMergerLogicOp=TRUE"));
      CHECK(sink_count("Type=1006 OutputMergerLogicOp=TRUE: ") == 1);
   }

   /* 2. 架构 12：字段 FALSE，原因行写出 GPU 号与架构号；连查两次只写一行。 */
   sw = decide("core", NULL);
   sw.hw.gpu_id = 0xcc800000u;
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf)
                ->OutputMergerLogicOp == FALSE);
      CHECK(sink_contains("Type=1006 OutputMergerLogicOp=FALSE: GPU id "
                          "0xcc800000 is arch 12, PanVK reports logicOp on arch "
                          "10 only"));
      CHECK(sink_contains(" OutputMergerLogicOp=FALSE"));
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(sink_count("Type=1006 OutputMergerLogicOp=FALSE: ") == 1);
   }

   /* 3. 没有硬件事实（hw.valid=0）：字段 FALSE，原因行写出 hw.valid=0。 */
   sw = decide("core", NULL);
   sw.hw.valid = 0;
   sw.hw.gpu_id = 0;
   sw.hw.shader_present = 0;
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 28);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf)
                ->OutputMergerLogicOp == FALSE);
      CHECK(sink_contains("Type=1006 OutputMergerLogicOp=FALSE: the adapter "
                          "private info carries no GPU id (hw.valid=0)"));
      CHECK(sink_count("Type=1006 OutputMergerLogicOp=FALSE: ") == 1);
   }

   /* 4. 适配器的判定：架构 10 为真；架构 12、13 与没有硬件事实为假，依据按判定
    * 次序写出。 */
   memset(&hw, 0, sizeof(hw));
   hw.valid = 1;
   hw.gpu_id = 0xa8670005u;
   d3d12_caps_logic_op_for_adapter(&hw, &res);
   CHECK(res.supported == 1);
   CHECK(res.basis == D3D12_CAPS_LOGIC_OP_SUPPORTED);
   CHECK(res.arch == 10u);
   hw.gpu_id = 0xcc800000u;
   d3d12_caps_logic_op_for_adapter(&hw, &res);
   CHECK(res.supported == 0);
   CHECK(res.basis == D3D12_CAPS_LOGIC_OP_ARCH);
   CHECK(res.arch == 12u);
   hw.gpu_id = 0xdd800000u;
   d3d12_caps_logic_op_for_adapter(&hw, &res);
   CHECK(res.supported == 0);
   CHECK(res.basis == D3D12_CAPS_LOGIC_OP_ARCH);
   CHECK(res.arch == 13u);
   hw.valid = 0;
   d3d12_caps_logic_op_for_adapter(&hw, &res);
   CHECK(res.supported == 0);
   CHECK(res.basis == D3D12_CAPS_LOGIC_OP_NO_HW);
   CHECK(res.arch == 0u);
   d3d12_caps_logic_op_for_adapter(NULL, &res);
   CHECK(res.supported == 0);
   CHECK(res.basis == D3D12_CAPS_LOGIC_OP_NO_HW);
}

/* 用例 24b：1006 的两个层级与扩展特性 10 的判定一致。
 * - 纯判定：架构 10、开关打开、6.5 返回 1（更高档同样返回 1）；开关关闭返回 0
 *   （basis RK_VK_GS=0）；
 *   架构 9 与 12 返回 0（basis ARCH）；6.0 返回 0（basis SM_LOW）；没有硬件事实返回 0。
 * - 1006：缺省两个层级都是 1，摘要末尾是这两项；开关 "0" 时 RenderPassTier 为 0
 *   并写一行原因（开关名与取值），ViewInstancingTier 不受它影响；RK_VK_GS=0、
 *   架构 9 与 12、RK_D3D12_SM_MAX 截到 6.0 时 ViewInstancingTier 为 0 并各写一行
 *   原因。
 * - 判定一致：同一开关快照（单测钩子）下，扩展特性 10 的报不报与
 *   RenderPassTier != 0 相同；开关未设与 "0" 各一遍。 */
static void
case_render_pass_tiers(void)
{
   static const struct d3d12_caps_switches rp_on = {
      NULL, NULL, NULL, NULL, NULL, NULL
   };
   static const struct d3d12_caps_switches rp_off = {
      NULL, NULL, NULL, NULL, NULL, "0"
   };
   static const struct d3d12_caps_switches sm_60 = {
      NULL, NULL, "6_0", NULL, NULL, NULL
   };
   const size_t vi_tier_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0033,
                                        ViewInstancingTier);
   const size_t rp_tier_off = offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0053,
                                        RenderPassTier);
   struct d3d12_caps_switch_state sw;
   struct d3d12_caps_adapter_hw hw;
   D3D12DDI_HDEVICE hdev;
   D3D12DDIARG_GETCAPS caps;
   unsigned char buf[144];

   memset(&hdev, 0, sizeof(hdev));
   memset(&hw, 0, sizeof(hw));
   hw.valid = 1;
   hw.gpu_id = 0xa8670005u;
   hw.shader_present = 0x50005u;

   /* 纯判定：开关原文只有 "0" 关闭。 */
   CHECK(d3d12_caps_render_pass_from_text(NULL) == 1);
   CHECK(d3d12_caps_render_pass_from_text("0") == 0);
   CHECK(d3d12_caps_render_pass_from_text("1") == 1);
   CHECK(d3d12_caps_render_pass_from_text("off") == 1);

   /* 纯判定：开发板实测的 GPU 号（架构 10）与 6.5 时返回 1。 */
   CHECK(d3d12_caps_view_instancing_tier(&hw, 1, 0x00060055u) == 1);
   CHECK(d3d12_caps_view_instancing_tier(&hw, 0, 0x00060055u) == 0);
   CHECK(d3d12_caps_view_instancing_tier(&hw, 1, 0x00060005u) == 0);
   hw.gpu_id = 0x90000000u;
   CHECK(d3d12_caps_view_instancing_tier(&hw, 1, 0x00060085u) == 0);
   hw.gpu_id = 0xcc800000u;
   CHECK(d3d12_caps_view_instancing_tier(&hw, 1, 0x00060085u) == 0);
   hw.gpu_id = 0xa8670005u;
   hw.valid = 0;
   CHECK(d3d12_caps_view_instancing_tier(&hw, 1, 0x00060085u) == 0);
   CHECK(d3d12_caps_view_instancing_tier(NULL, 1, 0x00060085u) == 0);

   /* 缺省（开关未设、几何着色器开关打开、架构 10、6.9）：两个层级都是 1，
    * 扩展特性 10 报，摘要末尾是这两项。 */
   d3d12_caps_set_test_switches(&rp_on);
   d3d12_caps_set_test_gs_switch(1);
   d3d12_caps_read_switches(&sw);
   sw.hw = hw;
   sw.hw.valid = 1;
   CHECK(d3d12_caps_render_pass_supported(&sw) == 1);
   CHECK(d3d12_caps_render_pass_feature_supported(hdev) == 1);
   caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->RenderPassTier == D3D12DDI_RENDER_PASS_TIER_1);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->ViewInstancingTier == D3D12DDI_VIEW_INSTANCING_TIER_1);
   CHECK(buf[vi_tier_off] == 1 && buf[rp_tier_off] == 1);
   CHECK(sink_contains("RenderPassTier=1 ViewInstancingTier=1"));
   CHECK(sink_contains("Type=1006 ViewInstancingTier=1: GPU id 0xa8670005 is "
                       "arch 10"));

   /* 开关 "0"：RenderPassTier 为 0 并写一行原因；ViewInstancingTier 仍为 1。
    * 扩展特性 10 不报，与 RenderPassTier != 0 相同。 */
   d3d12_caps_set_test_switches(&rp_off);
   d3d12_caps_read_switches(&sw);
   sw.hw = hw;
   sw.hw.valid = 1;
   CHECK(d3d12_caps_render_pass_supported(&sw) == 0);
   CHECK(d3d12_caps_render_pass_feature_supported(hdev) == 0);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->RenderPassTier == D3D12DDI_RENDER_PASS_TIER_NOT_SUPPORTED);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->ViewInstancingTier == D3D12DDI_VIEW_INSTANCING_TIER_1);
   CHECK(sink_contains("RenderPassTier=0 ViewInstancingTier=1"));
   CHECK(sink_contains("Type=1006 RenderPassTier=0: RK_D3D12_RPASS=\"0\""));
   CHECK(d3d12_caps_render_pass_feature_supported(hdev) ==
         ((((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)->RenderPassTier != 0)
             ? 1
             : 0));

   /* 几何着色器开关关闭：ViewInstancingTier 为 0，原因行写 RK_VK_GS=0。 */
   d3d12_caps_set_test_switches(&rp_on);
   d3d12_caps_read_switches(&sw);
   sw.hw = hw;
   sw.hw.valid = 1;
   d3d12_caps_set_test_gs_switch(0);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->ViewInstancingTier == D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED);
   CHECK(sink_contains("ViewInstancingTier=0: RK_VK_GS=0"));
   d3d12_caps_set_test_gs_switch(1);

   /* 架构 9 与 12：ViewInstancingTier 为 0，原因行写出架构号。 */
   sw.hw.gpu_id = 0x90000000u;
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->ViewInstancingTier == D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED);
   CHECK(sink_contains("ViewInstancingTier=0: GPU id 0x90000000 is arch 9"));
   sw.hw.gpu_id = 0xcc800000u;
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(sink_contains("ViewInstancingTier=0: GPU id 0xcc800000 is arch 12"));

   /* RK_D3D12_SM_MAX 截到 6.0：ViewInstancingTier 为 0，原因行写 6.0 低于 6.1。 */
   d3d12_caps_set_test_switches(&sm_60);
   d3d12_caps_read_switches(&sw);
   sw.hw = hw;
   sw.hw.valid = 1;
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->ViewInstancingTier == D3D12DDI_VIEW_INSTANCING_TIER_NOT_SUPPORTED);
   CHECK(sink_contains("the reported shader model 6.0 is below 6.1"));

   d3d12_caps_set_test_switches(NULL);
   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 25：1006 的摘要串在开发板实测的 124 字节下完整。摘要缓冲是 512 字节
 * （D3D12_CAPS_SUMMARY_MAX）：11_0 级的摘要约 439 字节、核心级约 440 字节、核心级
 * 且视口号与层号一项报假时约 441 字节（末尾六项是 RenderPassTier、
 * ViewInstancingTier、BackgroundProcessingSupported、OutputMergerLogicOp、
 * BarycentricsSupported 与 RaytracingTier），都在缓冲之内。缓冲长 192 字节时摘要
 * 写到 191 个字符为止：固定部分 63 字节、复制队列时间戳一项 41、立即写入一项 36、
 * 可编程采样位置一项 34，合计 174，其后只容下 " EnhancedBarriers"，停在
 * EnhancedBarriersSupported 一项中间，其后的视口号与层号一项以及末尾各项都写不
 * 进来。报真时另写一行说明，写出 GPU 号、架构号与 PanVK 在同一状态下报出的
 * 三项；连查两次仍只一行。没有硬件事实时末尾的逻辑运算为 FALSE，另写一行原因。 */
#define CAPS_1006_VP_TRUE                                                      \
   " VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation=TRUE"
#define CAPS_1006_VP_FALSE                                                     \
   " VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation=FALSE"
#define CAPS_1006_TIERS                                                        \
   " RenderPassTier=1 ViewInstancingTier=1"
#define CAPS_1006_BGP " BackgroundProcessingSupported=TRUE"
#define CAPS_1006_LOGIC_OP_TRUE " OutputMergerLogicOp=TRUE"
#define CAPS_1006_LOGIC_OP_FALSE " OutputMergerLogicOp=FALSE"
#define CAPS_1006_LOGIC_OP_FALSE_LINE "Type=1006 OutputMergerLogicOp=FALSE: "
#define CAPS_1006_BARY_TRUE_LINE "Type=1006 BarycentricsSupported=TRUE: "
#define CAPS_1006_BARY_FALSE_LINE "Type=1006 BarycentricsSupported=FALSE: "
#define CAPS_1006_TIER_VI_OFF " RenderPassTier=1 ViewInstancingTier=0"
#define CAPS_1006_CQT_TRUE " CopyQueueTimestampQueriesSupported=TRUE"
#define CAPS_1006_VP_TRUE_LINE                                                 \
   "Type=1006 VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupported"        \
   "WithoutGSEmulation=TRUE: "

static void
case_summary_complete(void)
{
   /* 核心级与 11_0 的摘要各查一次：核心级用开关 core 明确给出（不设开关时最终
    * 等级是逐项判定的 11_0）。 */
   struct d3d12_caps_switch_state core = decide("core", NULL);
   struct d3d12_caps_switch_state level_11_0 = decide("11_0", NULL);
   unsigned char buf[144];
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

   /* 开发板实测的 GPU 号与查询大小；开关固定为 1，不读这台电脑的 RK_VK_GS。 */
   d3d12_caps_set_test_gs_switch(1);

   /* 11_0 级：复制队列时间戳报真，摘要末尾含两层级与后台处理支持位。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&level_11_0, &caps) == S_OK);
   CHECK(buf[124] == 0xAA);
   CHECK(sink_contains("Type=1006 DataSize=124 " CAPS_1006_HEAD
                       CAPS_1006_CQT_TRUE CAPS_1006_WBI CAPS_1006_PSP
                       CAPS_1006_EB CAPS_1006_VP_TRUE CAPS_1006_TIERS
                       CAPS_1006_BGP CAPS_1006_LOGIC_OP_TRUE));
   /* 重心坐标一项排在深度范围测试之后，单独核对。 */
   CHECK(sink_contains(CAPS_1006_BARY_TRUE));
   CHECK(!sink_contains("the answer summary may be truncated"));
   CHECK(sink_contains(CAPS_1006_BARY_TRUE_LINE
                       "GPU id 0xa8670005 is arch 10, RK_VK_GS is not "
                       "\"0\" and the reported shader model is at least 6.1, "
                       "PanVK reports VK_KHR_fragment_shader_barycentric and the "
                       "internal device enables fragmentShaderBarycentric"));
   CHECK(sink_contains(CAPS_1006_VP_TRUE_LINE
                       "GPU id 0xa8670005 is arch 10 and RK_VK_GS is not "
                       "\"0\", PanVK reports shaderOutputViewportIndex, "
                       "shaderOutputLayer and "
                       "VK_EXT_shader_viewport_index_layer in this state"));
   /* 说明行同一进程只写一次：不清计数连查两次，第二次不再写。 */
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&level_11_0, &caps) == S_OK);
   CHECK(sink_count(CAPS_1006_VP_TRUE_LINE) == 1);

   /* 核心级：复制队列时间戳报假，摘要末尾仍完整。 */
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(sink_contains("Type=1006 DataSize=124 " CAPS_1006_HEAD CAPS_1006_CQT
                       CAPS_1006_WBI CAPS_1006_PSP CAPS_1006_EB
                       CAPS_1006_VP_TRUE CAPS_1006_TIERS CAPS_1006_BGP
                       CAPS_1006_LOGIC_OP_TRUE));
   CHECK(sink_contains(CAPS_1006_BARY_TRUE));

   /* 开关关闭：摘要末尾是视口层号报假与后台处理支持位，没有 =TRUE: 说明行。 */
   d3d12_caps_set_test_gs_switch(0);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(sink_contains("Type=1006 DataSize=124 " CAPS_1006_HEAD CAPS_1006_CQT
                       CAPS_1006_WBI CAPS_1006_PSP CAPS_1006_EB
                       CAPS_1006_VP_FALSE CAPS_1006_TIER_VI_OFF
                       CAPS_1006_BGP CAPS_1006_LOGIC_OP_TRUE));
   CHECK(sink_contains(CAPS_1006_BARY_FALSE));
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
            ->BarycentricsSupported == FALSE);
   CHECK(sink_contains(CAPS_1006_BARY_FALSE_LINE
                       "RK_VK_GS=0 turns off geometry shaders"));
   CHECK(sink_count(CAPS_1006_VP_TRUE_LINE) == 0);
   CHECK(sink_count("SupportedWithoutGSEmulation=FALSE:") == 1);
   /* 重心坐标的原因行同一原因只写一次：不清计数再查一次，仍是一行。 */
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(sink_count(CAPS_1006_BARY_FALSE_LINE) == 1);

   /* 没有硬件事实：视口号一项与逻辑运算都报假，各写一行原因；逻辑运算的原因行
    * 写出 hw.valid=0 与"PanVK 只在架构 10 报 logicOp"。 */
   {
      struct d3d12_caps_switch_state no_hw = adapter_state_no_hw(NULL, NULL);

      d3d12_caps_set_test_gs_switch(1);
      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&no_hw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
                   ->OutputMergerLogicOp == FALSE);
      CHECK(sink_contains(CAPS_1006_LOGIC_OP_FALSE_LINE
                          "the adapter private info carries no GPU id "
                          "(hw.valid=0)"));
      CHECK(sink_contains(CAPS_1006_LOGIC_OP_FALSE));
      CHECK(!sink_contains(CAPS_1006_LOGIC_OP_TRUE));
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->BarycentricsSupported == FALSE);
      CHECK(sink_contains(CAPS_1006_BARY_FALSE_LINE
                          "the adapter private info carries no GPU id "
                          "(hw.valid=0)"));
      /* 同一原因只写一次：不清计数再查一次。 */
      CHECK(d3d12_caps_get(&no_hw, &caps) == S_OK);
      CHECK(sink_count(CAPS_1006_LOGIC_OP_FALSE_LINE) == 1);
   }

   /* 架构 9：PanVK 只在架构 10、12、13 报重心坐标，回答假并写架构号。 */
   {
      struct d3d12_caps_switch_state v9 = decide("core", NULL);

      v9.hw.valid = 1;
      v9.hw.gpu_id = 0x90000005u;
      d3d12_caps_set_test_gs_switch(1);
      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&v9, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->BarycentricsSupported == FALSE);
      CHECK(sink_contains(CAPS_1006_BARY_FALSE_LINE
                          "GPU id 0x90000005 is arch 9, PanVK reports "
                          "barycentrics on arch 10, 12 and 13 only"));
      CHECK(!sink_contains(CAPS_1006_BARY_TRUE));
   }

   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 26：把摘要缓冲临时设成 192 字节（加长之前的长度），核对截断原因行。
 * 192 字节下 1006 的 124 字节版摘要写到 191 个字符为止，停在
 * EnhancedBarriersSupported 一项中间，其后的视口号与层号一项以及末尾三项都写不
 * 进来；分派处写一行原因，同一类型只写一次，pData 的回答不变。恢复实际长度后
 * 摘要完整，不再写这一行。 */
static void
case_summary_over_limit(void)
{
   const int before = truncation_lines;
   /* 核心级的摘要用开关 core 明确给出（不设开关时最终等级是逐项判定的 11_0）。 */
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[144];
   D3D12DDIARG_GETCAPS caps =
      make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

   d3d12_caps_set_test_gs_switch(1);
   d3d12_caps_set_test_summary_size(192);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   /* 结构仍然回答：0089 版末尾的增强屏障位仍为真；摘要行被截断。 */
   CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
            ->EnhancedBarriersSupported == TRUE);
   CHECK(!sink_contains("EnhancedBarriersSupported=1 VPAndRTArrayIndex"));
   CHECK(sink_contains("Type=1006 DataSize=124: the answer summary filled the "
                       "192-byte summary buffer, the answer summary may be "
                       "truncated; the fields written to pData are not "
                       "affected"));
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(truncation_lines == before + 1);

   d3d12_caps_set_test_summary_size(0);
   d3d12_log_reset_for_test();
   sink_reset();
   memset(buf, 0xAA, sizeof(buf));
   CHECK(d3d12_caps_get(&core, &caps) == S_OK);
   CHECK(sink_contains("Type=1006 DataSize=124 " CAPS_1006_HEAD CAPS_1006_CQT
                       CAPS_1006_WBI CAPS_1006_PSP CAPS_1006_EB
                       CAPS_1006_VP_TRUE CAPS_1006_TIERS CAPS_1006_BGP
                       CAPS_1006_LOGIC_OP_TRUE));
   CHECK(sink_contains(CAPS_1006_BARY_TRUE));
   CHECK(truncation_lines == before + 1);

   d3d12_caps_set_test_gs_switch(-1);
}

/* 用例 9f：1006 的后台处理支持位（BackgroundProcessingSupported）。0062 版起在
 * 88 字节处引入，共七版结构同偏移，本驱动全报 TRUE 且摘要末尾写这一项；0062 之
 * 前的版本不写这一项，其余字段不变。 */
static void
case_d3d12_options_background_processing(void)
{
   static const struct {
      size_t size;
      size_t bgp_offset;
   } vers[] = {
      { sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0062),
        offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0062,
                 BackgroundProcessingSupported) },
      { sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0073),
        offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0073,
                 BackgroundProcessingSupported) },
      { sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0080),
        offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0080,
                 BackgroundProcessingSupported) },
      { sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0081),
        offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0081,
                 BackgroundProcessingSupported) },
      { sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0083),
        offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0083,
                 BackgroundProcessingSupported) },
      { sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0086),
        offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0086,
                 BackgroundProcessingSupported) },
      { sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089),
        offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0089,
                 BackgroundProcessingSupported) },
   };
   static const UINT without[] = {
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0025),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0027),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0031),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0032),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0033),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0041),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0052),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0053),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0054),
   };
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[144];
   size_t i;

   for (i = 0; i < N_ELEMENTS(vers); i++) {
      D3D12DDIARG_GETCAPS caps = make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS,
                                           buf, (UINT)vers[i].size);

      CHECK(vers[i].bgp_offset == 88);
      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0062 *)buf)
               ->BackgroundProcessingSupported == TRUE);
      CHECK(buf[88] == 1 && bytes_are_zero(buf, 89, 92));
      CHECK(buf[vers[i].size] == 0xAA);
      CHECK(sink_contains("BackgroundProcessingSupported=TRUE"));
   }

   for (i = 0; i < N_ELEMENTS(without); i++) {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, without[i]);

      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(buf[without[i]] == 0xAA);
      CHECK(!sink_contains("BackgroundProcessingSupported"));
   }
}

/* 用例 27：1006 的 TiledResourcesTier（层级判定与开关 RK_D3D12_TILED_TIER）。
 * 硬件事实取开发板实测的 Mali-G610（gpu_id 0xa8670005，架构 10）。判定的规则在
 * d3d12_tile_rules.h，逐条不满足由 d3d12_tile_rules_test 覆盖；这里核适配器一侧
 * 给出的输入与回答、原因行与去重：
 * - 开关未设：核心级、11_0（开发板的两种配置）与 11_1 都答 1；层级 2 停在带状态
 *   的缓冲读一条，不满足的条件列出 mip 尾（B 表项 300x200，上界 0 早于层级 2
 *   的打包起点 1）与 mip 尾不能核对（C、D、E 的上界等于打包起点），核心级与
 *   11_0 另列功能等级，11_1 不列。
 * - 开关 "0" 答 0、摘要不含这一项；"1"、"2"、"3" 都答 1（只向下截断）；"-1"、
 *   "foo"、"01" 答 0 并写一行取值原因。
 * - 没有硬件事实、架构 7、RK_VK_SPARSE=0：层级 1 不满足，答 0，原因各不相同。
 * - 同一原因只写一次，原因不同时各写一次；判定不到 2，不写三维平铺一行。
 * - 逐项判定的 12_0 一项取同一回答（have=1）。
 * - 没有快照时的输入：入口、驻留表与着色器降级为真，缓冲带状态读、稀疏特性与
 *   功能等级为假。
 * 含 SRVOnlyTiledResourceTier3 的版本（_0052 及以后）这一位为假，_0003 不写出界。 */
static void
case_tiled_resources_tier(void)
{
   static const struct {
      const char *env;
      D3D12DDI_TILED_RESOURCES_TIER expected;
      int invalid;
   } cases[] = {
      { NULL, D3D12DDI_TILED_RESOURCES_TIER_1, 0 },
      { "0", D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED, 0 },
      { "1", D3D12DDI_TILED_RESOURCES_TIER_1, 0 },
      { "2", D3D12DDI_TILED_RESOURCES_TIER_1, 0 },
      { "3", D3D12DDI_TILED_RESOURCES_TIER_1, 0 },
      { "-1", D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED, 1 },
      { "foo", D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED, 1 },
      { "01", D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED, 1 },
   };
   /* _0003 没有 SRVOnlyTiledResourceTier3；_0052 与开发板实测的 124 字节 _0089
    * 含这一位。 */
   static const UINT sizes[] = {
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0052),
      sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089),
   };
   static const char tier2_line[] =
      "tier 1: met; tier 2: status-returning loads from raw and structured "
      "buffers cannot be translated";
   static const char mip_b[] =
      "; mip tail case B (300x200 format 28 MipLevels=9): backend tail starts "
      "at or before level 0, tier 2 packs from level 1";
   const size_t srv_only_offset =
      offsetof(D3D12DDI_D3D12_OPTIONS_DATA_0052, SRVOnlyTiledResourceTier3);
   struct d3d12_caps_switch_state core = decide("core", NULL);
   struct d3d12_caps_switch_state l110 = decide("11_0", NULL);
   struct d3d12_caps_switch_state sw;
   struct d3d12_tile_tier_inputs in;
   unsigned char buf[144];
   char old_val[1024];
   char old_sparse[64];
   char expected[256];
   DWORD old_len;
   int had_old, had_sparse;
   size_t i;
   size_t j;

   old_len = GetEnvironmentVariableA("RK_D3D12_TILED_TIER", old_val,
                                     sizeof(old_val));
   had_old = old_len > 0 && old_len < sizeof(old_val);
   old_len = GetEnvironmentVariableA("RK_VK_SPARSE", old_sparse,
                                     sizeof(old_sparse));
   had_sparse = old_len > 0 && old_len < sizeof(old_sparse);
   CHECK(SetEnvironmentVariableA("RK_VK_SPARSE", NULL) != 0);

   d3d12_caps_set_test_gs_switch(1);
   for (i = 0; i < N_ELEMENTS(cases); i++) {
      CHECK(SetEnvironmentVariableA("RK_D3D12_TILED_TIER", cases[i].env) != 0);
      for (j = 0; j < N_ELEMENTS(sizes); j++) {
         D3D12DDIARG_GETCAPS caps =
            make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, sizes[j]);
         const D3D12DDI_D3D12_OPTIONS_DATA_0003 *opt =
            (const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf;

         d3d12_log_reset_for_test();
         sink_reset();
         memset(buf, 0xAA, sizeof(buf));
         CHECK(d3d12_caps_get(&core, &caps) == S_OK);
         CHECK(opt->TiledResourcesTier == cases[i].expected);
         CHECK(buf[sizes[j]] == 0xAA);
         if (sizes[j] >= srv_only_offset + sizeof(BOOL)) {
            const D3D12DDI_D3D12_OPTIONS_DATA_0052 *opt52 = (const void *)buf;

            CHECK(opt52->SRVOnlyTiledResourceTier3 == FALSE);
         }

         /* 回答行：层级、判定的层级与开关原文。 */
         snprintf(expected, sizeof(expected),
                  "pfnGetCaps: Type=1006 TiledResourcesTier=%u (judged 1, "
                  "RK_D3D12_TILED_TIER=%s): ",
                  (unsigned)cases[i].expected,
                  cases[i].env != NULL ? cases[i].env : "unset");
         CHECK(sink_count(expected) == 1);
         CHECK(sink_contains(tier2_line));
         CHECK(sink_contains("(unmet: buffer_feedback, mip_tail, "
                             "mip_tail_unknown, feature_level)"));
         CHECK(sink_contains(mip_b));
         /* 摘要只在层级不为 0 时带这一项：层级 1 时原因行与摘要各一处，层级 0
          * 时只有原因行。 */
         if (cases[i].expected != 0)
            CHECK(sink_count(" TiledResourcesTier=1") == 2);
         else
            CHECK(sink_count(" TiledResourcesTier=0") == 1);
         CHECK(sink_count("volume tiled resources") == 0);
         CHECK(sink_count("forced by RK_D3D12_TILED_TIER") == 0);

         /* 再次查询不重复写。 */
         CHECK(d3d12_caps_get(&core, &caps) == S_OK);
         CHECK(sink_count("pfnGetCaps: Type=1006 TiledResourcesTier=") == 1);

         if (cases[i].invalid) {
            snprintf(expected, sizeof(expected),
                     "caps switch: RK_D3D12_TILED_TIER=\"%s\": unknown value",
                     cases[i].env);
            CHECK(sink_count(expected) == 1);
         } else {
            CHECK(sink_count("caps switch: RK_D3D12_TILED_TIER=") == 0);
         }
      }
   }

   /* 开发板的 11_0 配置：同一组原因，原因行与核心级的去重键相同（等级只在
    * 不满足条件里体现，两者都列 feature_level）。11_1 不列功能等级，原因不同，
    * 另写一行。 */
   CHECK(SetEnvironmentVariableA("RK_D3D12_TILED_TIER", NULL) != 0);
   d3d12_log_reset_for_test();
   sink_reset();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

      CHECK(d3d12_caps_get(&l110, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf)
               ->TiledResourcesTier == D3D12DDI_TILED_RESOURCES_TIER_1);
      CHECK(sink_contains("(unmet: buffer_feedback, mip_tail, "
                          "mip_tail_unknown, feature_level)"));
      sw = l110;
      sw.level = D3D12_CAPS_LEVEL_11_1;
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf)
               ->TiledResourcesTier == D3D12DDI_TILED_RESOURCES_TIER_1);
      CHECK(sink_count("pfnGetCaps: Type=1006 TiledResourcesTier=1") == 2);
      CHECK(sink_contains("(unmet: buffer_feedback, mip_tail, "
                          "mip_tail_unknown)"));

      /* 没有硬件事实：稀疏特性不可得，层级 0。 */
      sw = core;
      sw.hw.valid = 0;
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf)
               ->TiledResourcesTier ==
            D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED);
      CHECK(sink_contains("TiledResourcesTier=0 (judged 0, "
                          "RK_D3D12_TILED_TIER=unset): tier 1: the sparse "
                          "feature report of the backend is not available"));
      CHECK(sink_contains("mip_tail_unknown"));

      /* 架构 7：本前端没有它的表值，同一原因。 */
      sw = core;
      sw.hw.gpu_id = 0x70000000u;
      d3d12_log_reset_for_test();
      sink_reset();
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf)
               ->TiledResourcesTier ==
            D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED);
      CHECK(sink_contains("tier 1: the sparse feature report of the backend "
                          "is not available"));

      /* RK_VK_SPARSE=0：PanVK 不报稀疏三项，停在 sparseBinding。 */
      CHECK(SetEnvironmentVariableA("RK_VK_SPARSE", "0") != 0);
      d3d12_log_reset_for_test();
      sink_reset();
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0003 *)buf)
               ->TiledResourcesTier ==
            D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED);
      CHECK(sink_contains("tier 1: the backend does not report sparseBinding"));
      CHECK(sink_contains("(unmet: tier1, "));
      CHECK(SetEnvironmentVariableA("RK_VK_SPARSE", NULL) != 0);
   }

   /* 适配器一侧的输入：G610、核心级。 */
   d3d12_caps_tiled_tier_inputs(&core, &in);
   CHECK(in.entries && in.features_known && in.sparse_binding &&
         in.sparse_residency_buffer && in.sparse_residency_image_2d &&
         in.residency_standard_2d_block_shape && in.filter_minmax);
   CHECK(in.residency_table && in.shader_lowering && !in.buffer_feedback);
   CHECK(!in.level_11_1);
   CHECK(in.switch_cap == D3D12_TILE_TIER_NO_CAP);
   /* mip 尾上界取层级 1 的打包起点：A 4、B 0、C 3、D 3、E 5。 */
   CHECK(in.mip_tails[0].known && in.mip_tails[0].upper_bound &&
         in.mip_tails[0].first_lod == 4u);
   CHECK(in.mip_tails[1].first_lod == 0u);
   CHECK(in.mip_tails[2].first_lod == 3u);
   CHECK(in.mip_tails[3].first_lod == 3u);
   CHECK(in.mip_tails[4].first_lod == 5u);
   d3d12_caps_tiled_tier_inputs(&l110, &in);
   CHECK(!in.level_11_1);
   sw = l110;
   sw.level = D3D12_CAPS_LEVEL_11_1;
   d3d12_caps_tiled_tier_inputs(&sw, &in);
   CHECK(in.level_11_1);
   /* 没有快照（没有适配器）：稀疏特性、mip 尾与功能等级都未知。 */
   d3d12_caps_tiled_tier_inputs(NULL, &in);
   CHECK(in.entries && !in.features_known && !in.level_11_1);
   CHECK(!in.mip_tails[0].known);

   /* 逐项判定的 12_0 一项取同一回答：开关未设、G610，12_0 停在 tiled_tier2，
    * 实际值 1。 */
   d3d12_log_reset_for_test();
   sink_reset();
   sw = adapter_state(NULL, NULL);
   CHECK(sw.level == D3D12_CAPS_LEVEL_11_0);
   CHECK(sink_count("fl check: 12_0 unmet item=tiled_tier2 field=tiled_tier "
                    "need=2 have=1") == 1);

   d3d12_caps_set_test_gs_switch(-1);
   CHECK(SetEnvironmentVariableA("RK_D3D12_TILED_TIER",
                                 had_old ? old_val : NULL) != 0);
   CHECK(SetEnvironmentVariableA("RK_VK_SPARSE",
                                 had_sparse ? old_sparse : NULL) != 0);
}

/* 用例 28：1006 的 TiledResourcesTier 不超过 2。判定层级经单测钩子替换（开发板的
 * G610 上判定为 1，层级 2 停在带状态的缓冲读）；开关未设，不截断。DataSize 取
 * 开发板实测的 124（_0089，含 SRVOnlyTiledResourceTier3）。 */
static void
case_tiled_resources_tier_cap(void)
{
   static const struct {
      int judged;
      D3D12DDI_TILED_RESOURCES_TIER expected;
      int reason; /* 是否写三维平铺的原因行 */
   } cases[] = {
      { 0, D3D12DDI_TILED_RESOURCES_TIER_NOT_SUPPORTED, 0 },
      { 1, D3D12DDI_TILED_RESOURCES_TIER_1, 0 },
      { 2, D3D12DDI_TILED_RESOURCES_TIER_2, 1 },
      { 3, D3D12DDI_TILED_RESOURCES_TIER_2, 1 },
   };
   static const char reason[] =
      "volume tiled resources need the standard 3D tile shapes; Mali v10 "
      "layouts split a 32 bpp 32x32x16 tile into 2 KiB pieces, below the "
      "4 KiB GPU page";
   struct d3d12_caps_switch_state core = decide("core", NULL);
   unsigned char buf[144];
   char old_val[1024];
   char expected[256];
   DWORD old_len;
   int had_old;
   size_t i;

   old_len = GetEnvironmentVariableA("RK_D3D12_TILED_TIER", old_val,
                                     sizeof(old_val));
   had_old = old_len > 0 && old_len < sizeof(old_val);
   CHECK(SetEnvironmentVariableA("RK_D3D12_TILED_TIER", NULL) != 0);
   d3d12_caps_set_test_gs_switch(1);

   for (i = 0; i < N_ELEMENTS(cases); i++) {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);
      const D3D12DDI_D3D12_OPTIONS_DATA_0089 *opt =
         (const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf;

      d3d12_caps_set_test_tiled_judged(cases[i].judged);
      d3d12_log_reset_for_test();
      sink_reset();
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(opt->TiledResourcesTier == cases[i].expected);
      CHECK(opt->SRVOnlyTiledResourceTier3 == FALSE);
      CHECK(buf[124] == 0xAA);

      snprintf(expected, sizeof(expected),
               "pfnGetCaps: Type=1006 TiledResourcesTier=%u (judged %d, "
               "RK_D3D12_TILED_TIER=unset): ",
               (unsigned)cases[i].expected, cases[i].judged);
      CHECK(sink_count(expected) == 1);
      CHECK(sink_count(reason) == (cases[i].reason ? 1 : 0));
      if (cases[i].reason) {
         snprintf(expected, sizeof(expected),
                  "pfnGetCaps: Type=1006 TiledResourcesTier=%u: volume tiled "
                  "resources need the standard 3D tile shapes; Mali v10 "
                  "layouts split a 32 bpp 32x32x16 tile into 2 KiB pieces, "
                  "below the 4 KiB GPU page (the judged tier is %d)",
                  (unsigned)cases[i].expected, cases[i].judged);
         CHECK(sink_count(expected) == 1);
      }

      /* 再次查询：回答不变，原因行不重复。 */
      memset(buf, 0xAA, sizeof(buf));
      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(opt->TiledResourcesTier == cases[i].expected);
      CHECK(sink_count(reason) == (cases[i].reason ? 1 : 0));
   }

   /* 开关 "1" 截断强制的判定 3：回答 1，判定仍达到 2，原因行照写一次。 */
   CHECK(SetEnvironmentVariableA("RK_D3D12_TILED_TIER", "1") != 0);
   d3d12_caps_set_test_tiled_judged(3);
   d3d12_log_reset_for_test();
   sink_reset();
   {
      D3D12DDIARG_GETCAPS caps =
         make_caps(D3D12DDICAPS_TYPE_D3D12_OPTIONS, buf, 124);

      CHECK(d3d12_caps_get(&core, &caps) == S_OK);
      CHECK(((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)
               ->TiledResourcesTier == D3D12DDI_TILED_RESOURCES_TIER_1);
      CHECK(sink_count(reason) == 1);
   }

   d3d12_caps_set_test_tiled_judged(-1);
   d3d12_caps_set_test_gs_switch(-1);
   CHECK(SetEnvironmentVariableA("RK_D3D12_TILED_TIER",
                                 had_old ? old_val : NULL) != 0);
}

int
main(void)
{
   char old_tiled[1024];
   DWORD n_tiled;
   int had_tiled;

   n_tiled = GetEnvironmentVariableA("RK_D3D12_TILED_TIER", old_tiled,
                                     sizeof(old_tiled));
   had_tiled = n_tiled > 0 && n_tiled < sizeof(old_tiled);
   /* 其余用例核对的是平铺资源以外的字段与摘要：开关取 "0"，回答与没有平铺资源
    * 时逐字节相同（层级判定只由用例 27 核对）。 */
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", "0");

   d3d12_log_set_sink(sink_collect, NULL);
   /* 网格能力位按 PanVK 的网格开关回答：各用例按开关打开核对，不读这台电脑的
    * RK_VK_MESH；单独改开关的用例结束时恢复为打开。 */
   d3d12_caps_set_test_mesh_switch(1);

   case_switch_pure();
   case_switch_read();
   case_markers_switch();
   case_fl_level();
   case_fl_inputs();
   case_pipeline_support();
   case_pipeline_support1();
   case_compute_only();
   case_memory_architecture();
   case_shader();
   case_architecture_info();
   case_d3d12_options();
   case_d3d12_options_background_processing();
   case_tiled_resources_tier();
   case_tiled_resources_tier_cap();
   case_bind_tier();
   case_vp_rt_index();
   case_mesh_caps();
   case_logic_op();
   case_render_pass_tiers();
   case_summary_complete();
   case_gpuva();
   case_shader_models();
   case_sm_capability_switches();
   case_sm69_ddi();
   case_zero_answers();
   case_texture_layouts();
   case_protected_session_types();
   case_input_answers();
   case_zero_answers_more();
   case_batched_markers_answer();
   case_recreate_at_tier();
   case_sampler_feedback();
   case_options_0098();
   case_options_0101();
   case_options_0102();
   case_options_0110();
   case_options_0090();
   case_options_0093();
   case_shader_model_6_8_options();
   case_caps_0111();
   case_caps_0112();
   case_caps_0113();
   case_caps_0118();
   case_video_moved();
   case_full_table();
   case_board_query_sequence();
   case_unsupported_types();
   case_dispatch();
   case_logging();
   case_type_key_pool();

   /* 以上用例覆盖了回答表里每个类型的每一版 DataSize：没有一条摘要写满缓冲。
    * 之后单独检查截断检测本身。 */
   CHECK(truncation_lines == 0);
   case_summary_over_limit();

   d3d12_log_set_sink(NULL, NULL);
   d3d12_caps_set_test_mesh_switch(-1);
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER",
                           had_tiled ? old_tiled : NULL);

   printf("d3d12_caps_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
