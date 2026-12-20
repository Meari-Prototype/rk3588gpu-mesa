/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 十张 DDI 表（DXGI 三版、视频五张）的桩的单测（meson test，套件 d3d12，名称按
 * 被测模块的文档号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_ddi_stubs.cpp、d3d12_video_area.c 与生成的名单头
 * d3d12_ddi_members.h。用例与模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 的"桩的
 * 返回值"与"日志行"逐条对应：
 *   1. 十张表（DXGI 1.4、1.5、1.6.1 与视频五张各一张）填完后每一项非空；命令
 *      队列表的 pfnUnused 与 pfnUnused2 是 void* 占位，填完后为空指针，不写
 *      日志、不计数；视频队列表没有占位项。
 *   2. 每一项各调用一次（实参值初始化为零）：HRESULT 返回 E_NOTIMPL，void 无返
 *      回值，CalcPrivate*Size 一族返回 64，其余返回零初始化的值；GPU 地址与 SIZE_T
 *      是同一底层类型，只有 pfnCheckResourceVirtualAddress 返回 0。视频表的
 *      CalcPrivate*Size 一族都是 (D3D12DDI_HDEVICE, const T *) 形状，与设备
 *      核心表走同一组特化。
 *   3. 扩展特性表（0096 版）的两个查询装的是按登记表回答的真函数（实现与全部
 *      用例在 d3d12_ext_features.c 与 d3d12_ext_features_test.c）：上限低于登记
 *      表里恒报的着色器缓存（特性 4）时返回 S_OK 并报 0 个特性或版本，计数指针为
 *      空时写一行原因并返回 E_INVALIDARG；另两项是桩，返回 E_NOTIMPL。
 *   4. 设备核心表没有按签名形状特化的例外：pfnQueryNodeMap、
 *      pfnCheckFormatSupport、pfnCheckDriverMatchingIdentifier 与元命令三项在桩
 *      表里都是通用桩，真函数由各区在填表时覆盖（用例在 d3d12_ddi_tables_test.c）。
 *   5. 每项第一次调用写一行关键行（表名与成员名），第二次不再写；同一张表内
 *      成员名不重复。
 *   6. 计数汇总按成员名列出 x2。
 *   7. 填表本身不写日志。
 *   8. DXGI 三版的槽 9、16、20 在原型不同处指向不同类型：1.4 的槽 9 是
 *      pfnOfferResources，1.5 与 1.6.1 是 pfnOfferResources1；1.6.1 的槽 16、
 *      20 的参数结构与 1.5 不同。用 std::is_same 在编译期核对。
 *   9. 视频成员名单与永久桩名单（D3D12_DDI_VIDEO_PERMANENT_STUBS）：成员数
 *      26、15、15、18、5，成员数乘指针宽度等于各结构的 sizeof；永久桩 21 项、
 *      按表 10、3、3、5，名字与生成器的输出逐项相同，且都是所属表的成员。
 *  10. 三张视频命令列表表与视频队列表填桩后逐项调用：三张列表表的 14 个同名
 *      成员共用一条日志与一个计数（例如 pfnCloseCommandList 调三次只写一行）。
 *  11. video 区收全空的容器（五个视频指针全空）：不崩、不写日志。
 *  12. 永久桩被 video 区覆盖的范围：设备视频表的 10 项（运动估计 6、扩展命令
 *      4）仍指向桩；解码、处理、编码三张命令列表表的 11 项（各 2 项扩展命令、
 *      编码表另有运动估计与运动矢量解析、三张表各 1 项受保护会话）换成
 *      d3d12_video_list_cmds.c 的置错实现，不再指向桩。
 *
 * 输入说明：本模块的 DDI 没有开发板实测值（运行时的 FillDDITable 未被调用），
 * 逐项调用时把实参值初始化为零。日志全程走输出钩子
 * （d3d12_log_set_sink），不写真实日志文件。
 */
// 文档：D12-LOAD-DDI

#include "d3d12_ddi_stubs.h"

#include "d3d12_ddi_areas.h"
#include "d3d12_ddi_members.h"
#include "d3d12_log.h"

#include <stdio.h>
#include <string.h>
#include <type_traits>
#include <windows.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_log_test.c）。 */
static char sink_buf[64 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

/* 行内出现 " <成员名>," 的次数：日志行的正文是
 * "ddi stub: <表名> <成员名>, not implemented"。成员名之间可能是前缀关系
 * （pfnBlt 与 pfnBlt1），用前后分隔符定界。 */
static int
count_member_lines(const char *member)
{
   char needle[64];
   const char *p;
   int n = 0;

   snprintf(needle, sizeof(needle), " %s,", member);
   p = sink_buf;
   while ((p = strstr(p, needle)) != NULL) {
      n++;
      p += strlen(needle);
   }
   return n;
}

/* 缓冲里出现 needle 的次数（可重叠不计，与 count_member_lines 同口径）。 */
static int
count_occurrences(const char *needle)
{
   const char *p = sink_buf;
   int n = 0;

   while ((p = strstr(p, needle)) != NULL) {
      n++;
      p += strlen(needle);
   }
   return n;
}

/* 缓冲里出现 needle 一次以上。 */
static int
sink_contains(const char *needle)
{
   return strstr(sink_buf, needle) != NULL;
}

/* 一个返回值是否全零（值初始化）。返回值里的结构没有填充字节。 */
template <typename R>
static bool
is_zero_value(const R &v)
{
   unsigned char zero[sizeof(R)] = {};

   return memcmp(&v, zero, sizeof(R)) == 0;
}

/* 以零初始化的实参调用一个桩，按返回值规则核对。 */
template <typename R, typename... Args>
static bool
call_and_check(R (APIENTRY *fn)(Args...))
{
   return is_zero_value(fn(Args{}...));
}

template <typename... Args>
static bool
call_and_check(HRESULT (APIENTRY *fn)(Args...))
{
   return fn(Args{}...) == E_NOTIMPL;
}

template <typename... Args>
static bool
call_and_check(void (APIENTRY *fn)(Args...))
{
   fn(Args{}...);
   return true;
}

/* CalcPrivate*Size 一族：三个签名形状各一个重载，返回 64。 */
template <typename T>
static bool
call_and_check(SIZE_T (APIENTRY *fn)(D3D12DDI_HDEVICE, const T *))
{
   return fn(D3D12DDI_HDEVICE{}, static_cast<const T *>(NULL)) == 64;
}

static bool
call_and_check(SIZE_T (APIENTRY *fn)(D3D12DDI_HDEVICE,
                                     D3D12DDI_HPIPELINELIBRARY))
{
   return fn(D3D12DDI_HDEVICE{}, D3D12DDI_HPIPELINELIBRARY{}) == 64;
}

static bool
call_and_check(SIZE_T (APIENTRY *fn)(D3D12DDI_HDEVICE, GUID, UINT,
                                     const void *, SIZE_T))
{
   return fn(D3D12DDI_HDEVICE{}, GUID{}, 0, NULL, 0) == 64;
}

/* 以零初始化的实参调用一个桩，丢弃返回值。 */
template <typename R, typename... Args>
static void
call_stub(R (APIENTRY *fn)(Args...))
{
   (void)fn(Args{}...);
}

/* ---- DXGI 三版的同槽位类型 ------------------------------------------------ */

/* 槽 9、16、20 在原型不同处指向不同类型；类型相同的槽位也核对，避免把三版
 * 当成同一份名单。std::is_same 在编译期判定。 */
static_assert(!std::is_same<
                 decltype(DXGI1_4_DDI_BASE_FUNCTIONS::pfnOfferResources),
                 decltype(DXGI1_5_DDI_BASE_FUNCTIONS::pfnOfferResources1)>::value,
              "DXGI 1.4 and 1.5 slot 9 must have different types");
static_assert(!std::is_same<
                 decltype(DXGI1_5_DDI_BASE_FUNCTIONS::pfnPresent1),
                 decltype(DXGI1_6_1_DDI_BASE_FUNCTIONS::pfnPresent1)>::value,
              "DXGI 1.5 and 1.6.1 slot 16 must have different types");
static_assert(!std::is_same<
                 decltype(DXGI1_5_DDI_BASE_FUNCTIONS::pfnPresentMultiplaneOverlay1),
                 decltype(DXGI1_6_1_DDI_BASE_FUNCTIONS::pfnPresentMultiplaneOverlay1)>::value,
              "DXGI 1.5 and 1.6.1 slot 20 must have different types");
static_assert(std::is_same<
                 decltype(DXGI1_4_DDI_BASE_FUNCTIONS::pfnPresent1),
                 decltype(DXGI1_5_DDI_BASE_FUNCTIONS::pfnPresent1)>::value,
              "DXGI 1.4 and 1.5 slot 16 must have the same type");
static_assert(std::is_same<
                 decltype(DXGI1_5_DDI_BASE_FUNCTIONS::pfnOfferResources1),
                 decltype(DXGI1_6_1_DDI_BASE_FUNCTIONS::pfnOfferResources1)>::value,
              "DXGI 1.5 and 1.6.1 slot 9 must have the same type");

/* ---- 设备核心、命令列表、命令队列、DXGI 与扩展特性：填充与返回值 ------------ */

static void
case_fill_and_return(void)
{
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 list;
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue;
   DXGI1_4_DDI_BASE_FUNCTIONS dxgi_1_4;
   DXGI1_5_DDI_BASE_FUNCTIONS dxgi_1_5;
   DXGI1_6_1_DDI_BASE_FUNCTIONS dxgi_1_6_1;
   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 ext;

   /* 填表不写日志。 */
   sink_reset();
   d3d12_ddi_stubs_device_core(&core);
   d3d12_ddi_stubs_command_list(&list);
   d3d12_ddi_stubs_command_queue(&queue);
   d3d12_ddi_stubs_dxgi_1_4(&dxgi_1_4);
   d3d12_ddi_stubs_dxgi_1_5(&dxgi_1_5);
   d3d12_ddi_stubs_dxgi_1_6_1(&dxgi_1_6_1);
   d3d12_ddi_stubs_extended_features_0096(&ext);
   CHECK(sink_len == 0);

   /* 每一项非空；返回值符合规则。 */
#define CHECK_CORE(member, index)                                            \
   do {                                                                      \
      CHECK(core.member != NULL);                                           \
      if (core.member != NULL)                                              \
         CHECK(call_and_check(core.member));                                \
   } while (0);
   D3D12_DDI_DEVICE_CORE_MEMBERS(CHECK_CORE)
#undef CHECK_CORE

#define CHECK_LIST(member, index)                                            \
   do {                                                                      \
      CHECK(list.member != NULL);                                           \
      if (list.member != NULL)                                              \
         CHECK(call_and_check(list.member));                                \
   } while (0);
   D3D12_DDI_COMMAND_LIST_MEMBERS(CHECK_LIST)
#undef CHECK_LIST

#define CHECK_DXGI_1_4(member, index)                                        \
   do {                                                                      \
      CHECK(dxgi_1_4.member != NULL);                                       \
      if (dxgi_1_4.member != NULL)                                          \
         CHECK(call_and_check(dxgi_1_4.member));                            \
   } while (0);
   D3D12_DDI_DXGI_1_4_MEMBERS(CHECK_DXGI_1_4)
#undef CHECK_DXGI_1_4

#define CHECK_DXGI_1_5(member, index)                                        \
   do {                                                                      \
      CHECK(dxgi_1_5.member != NULL);                                       \
      if (dxgi_1_5.member != NULL)                                          \
         CHECK(call_and_check(dxgi_1_5.member));                            \
   } while (0);
   D3D12_DDI_DXGI_1_5_MEMBERS(CHECK_DXGI_1_5)
#undef CHECK_DXGI_1_5

#define CHECK_DXGI_1_6_1(member, index)                                      \
   do {                                                                      \
      CHECK(dxgi_1_6_1.member != NULL);                                     \
      if (dxgi_1_6_1.member != NULL)                                        \
         CHECK(call_and_check(dxgi_1_6_1.member));                          \
   } while (0);
   D3D12_DDI_DXGI_1_6_1_MEMBERS(CHECK_DXGI_1_6_1)
#undef CHECK_DXGI_1_6_1

   /* 命令队列表：5 个函数指针与 2 个 void* 占位。占位为空指针。 */
   CHECK(queue.pfnUnused == NULL);
   CHECK(queue.pfnUnused2 == NULL);
   CHECK(queue.pfnExecuteCommandLists != NULL);
   CHECK(queue.pfnUpdateTileMappings != NULL);
   CHECK(queue.pfnCopyTileMappings != NULL);
   CHECK(queue.pfnSignalFence != NULL);
   CHECK(queue.pfnWaitForFence != NULL);
   CHECK(call_and_check(queue.pfnExecuteCommandLists));
   CHECK(call_and_check(queue.pfnUpdateTileMappings));
   CHECK(call_and_check(queue.pfnCopyTileMappings));
   CHECK(call_and_check(queue.pfnSignalFence));
   CHECK(call_and_check(queue.pfnWaitForFence));

   /* 扩展特性表：四项都非空。两个查询是按登记表回答的真函数：上限取 3
    * （特性号 3，见下），低于登记表里恒报的着色器缓存（特性 4），假设备句柄
    * 为空时 VIDEO（特性 2）不报，因此返回 S_OK 并报 0 个；另两项是桩，返回
    * E_NOTIMPL（四个函数的全部答复见 d3d12_ext_features_test.c）。 */
   CHECK(ext.pfnGetSupportedExtendedFeatures != NULL);
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions != NULL);
   CHECK(ext.pfnEnableExtendedFeature != NULL);
   CHECK(ext.pfnSetExtendedFeatureCallbacks != NULL);
   {
      UINT32 features = 7;
      UINT32 versions = 7;

      /* 特性号 3 在 0110 版头里写作 D3D12DDI_FEATURE_0020_PASS_EXPERIMENT，
       * WDK 10.0.28000 的头删去了这个名称（枚举只剩 2、4～12），这里按特性号
       * 直接用：本段只按下限判答复，与名称无关。 */
      CHECK(ext.pfnGetSupportedExtendedFeatures(
               D3D12DDI_HDEVICE{}, (D3D12DDI_FEATURE_0020)3,
               &features, NULL) == S_OK);
      CHECK(features == 0);
      features = 7;
      CHECK(ext.pfnGetSupportedExtendedFeatures(
               D3D12DDI_HDEVICE{}, (D3D12DDI_FEATURE_0020)3,
               &features, (D3D12DDI_FEATURE_0020 *)NULL) == S_OK);
      CHECK(features == 0);
      /* 计数指针为空：无处写个数，返回 E_INVALIDARG。 */
      CHECK(ext.pfnGetSupportedExtendedFeatures(
               D3D12DDI_HDEVICE{}, (D3D12DDI_FEATURE_0020)3, NULL,
               NULL) == E_INVALIDARG);

      CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
               D3D12DDI_HDEVICE{}, (D3D12DDI_FEATURE_0020)3,
               &versions, NULL) == S_OK);
      CHECK(versions == 0);
      CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
               D3D12DDI_HDEVICE{}, (D3D12DDI_FEATURE_0020)3, NULL,
               NULL) == E_INVALIDARG);
   }
   CHECK(call_and_check(ext.pfnEnableExtendedFeature));
   CHECK(call_and_check(ext.pfnSetExtendedFeatureCallbacks));

   /* 空表不崩溃。 */
   d3d12_ddi_stubs_device_core(NULL);
   d3d12_ddi_stubs_command_list(NULL);
   d3d12_ddi_stubs_command_queue(NULL);
   d3d12_ddi_stubs_dxgi_1_4(NULL);
   d3d12_ddi_stubs_dxgi_1_5(NULL);
   d3d12_ddi_stubs_dxgi_1_6_1(NULL);
   d3d12_ddi_stubs_extended_features_0096(NULL);

   /* 调用桩之后：每个成员名一行。 */
   CHECK(count_member_lines("pfnCheckFormatSupport") == 1);
   CHECK(count_member_lines("pfnCalcPrivateElementLayoutSize") == 1);
   CHECK(count_member_lines("pfnCheckResourceVirtualAddress") == 1);
   CHECK(count_member_lines("pfnUnused") == 0);
   CHECK(count_member_lines("pfnUnused2") == 0);
}

/* ---- 设备核心、命令列表、命令队列、DXGI 与扩展特性：日志的只写一次与计数 ----- */

/* 第一遍每项写一行，第二遍不再写；随后核对汇总。各表之间重置日志状态，避免
 * DXGI 三版的同名项跨表共用计数影响行数。 */
static void
case_logging(void)
{
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 list;
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queue;
   DXGI1_4_DDI_BASE_FUNCTIONS dxgi_1_4;
   DXGI1_5_DDI_BASE_FUNCTIONS dxgi_1_5;
   DXGI1_6_1_DDI_BASE_FUNCTIONS dxgi_1_6_1;
   D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 ext;

   d3d12_ddi_stubs_device_core(&core);

   sink_reset();
#define CALL_CORE(member, index) call_stub(core.member);
   D3D12_DDI_DEVICE_CORE_MEMBERS(CALL_CORE)
#undef CALL_CORE

   /* 桩表里每一项都是通用桩，pfnQueryNodeMap 也不例外：每项一行。 */
#define CHECK_CORE_ONE(member, index)                                        \
   CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_DEVICE_CORE_MEMBERS(CHECK_CORE_ONE)
#undef CHECK_CORE_ONE

   /* 第二遍：计数增加，不再写行。 */
#define CALL_CORE_AGAIN(member, index) call_stub(core.member);
   D3D12_DDI_DEVICE_CORE_MEMBERS(CALL_CORE_AGAIN)
#undef CALL_CORE_AGAIN

#define RECHECK_CORE_ONE(member, index)                                      \
   CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_DEVICE_CORE_MEMBERS(RECHECK_CORE_ONE)
#undef RECHECK_CORE_ONE
   CHECK(count_occurrences("pfnQueryNodeMap: ") == 0);

   d3d12_ddi_stubs_command_list(&list);
   sink_reset();
#define CALL_LIST(member, index) call_stub(list.member);
   D3D12_DDI_COMMAND_LIST_MEMBERS(CALL_LIST)
#undef CALL_LIST
#define CALL_LIST_AGAIN(member, index) call_stub(list.member);
   D3D12_DDI_COMMAND_LIST_MEMBERS(CALL_LIST_AGAIN)
#undef CALL_LIST_AGAIN
#define CHECK_LIST_ONE(member, index) \
   CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_COMMAND_LIST_MEMBERS(CHECK_LIST_ONE)
#undef CHECK_LIST_ONE

   d3d12_ddi_stubs_dxgi_1_4(&dxgi_1_4);
   sink_reset();
#define CALL_DXGI_1_4(member, index) call_stub(dxgi_1_4.member);
   D3D12_DDI_DXGI_1_4_MEMBERS(CALL_DXGI_1_4)
#undef CALL_DXGI_1_4
#define CALL_DXGI_1_4_AGAIN(member, index) call_stub(dxgi_1_4.member);
   D3D12_DDI_DXGI_1_4_MEMBERS(CALL_DXGI_1_4_AGAIN)
#undef CALL_DXGI_1_4_AGAIN
#define CHECK_DXGI_1_4_ONE(member, index) \
   CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_DXGI_1_4_MEMBERS(CHECK_DXGI_1_4_ONE)
#undef CHECK_DXGI_1_4_ONE

   d3d12_ddi_stubs_dxgi_1_5(&dxgi_1_5);
   sink_reset();
#define CALL_DXGI_1_5(member, index) call_stub(dxgi_1_5.member);
   D3D12_DDI_DXGI_1_5_MEMBERS(CALL_DXGI_1_5)
#undef CALL_DXGI_1_5
#define CALL_DXGI_1_5_AGAIN(member, index) call_stub(dxgi_1_5.member);
   D3D12_DDI_DXGI_1_5_MEMBERS(CALL_DXGI_1_5_AGAIN)
#undef CALL_DXGI_1_5_AGAIN
#define CHECK_DXGI_1_5_ONE(member, index) \
   CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_DXGI_1_5_MEMBERS(CHECK_DXGI_1_5_ONE)
#undef CHECK_DXGI_1_5_ONE

   d3d12_ddi_stubs_dxgi_1_6_1(&dxgi_1_6_1);
   sink_reset();
#define CALL_DXGI_1_6_1(member, index) call_stub(dxgi_1_6_1.member);
   D3D12_DDI_DXGI_1_6_1_MEMBERS(CALL_DXGI_1_6_1)
#undef CALL_DXGI_1_6_1
#define CALL_DXGI_1_6_1_AGAIN(member, index) call_stub(dxgi_1_6_1.member);
   D3D12_DDI_DXGI_1_6_1_MEMBERS(CALL_DXGI_1_6_1_AGAIN)
#undef CALL_DXGI_1_6_1_AGAIN
#define CHECK_DXGI_1_6_1_ONE(member, index) \
   CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_DXGI_1_6_1_MEMBERS(CHECK_DXGI_1_6_1_ONE)
#undef CHECK_DXGI_1_6_1_ONE

   /* 扩展特性表：两个桩各写一行桩行；两个查询是真函数，实参全零（计数指针
    * 为空）时各写一行原因。 */
   d3d12_ddi_stubs_extended_features_0096(&ext);
   sink_reset();
#define CALL_EXT(member, index) call_stub(ext.member);
   D3D12_DDI_EXTENDED_FEATURES_0096_MEMBERS(CALL_EXT)
#undef CALL_EXT
#define CALL_EXT_AGAIN(member, index) call_stub(ext.member);
   D3D12_DDI_EXTENDED_FEATURES_0096_MEMBERS(CALL_EXT_AGAIN)
#undef CALL_EXT_AGAIN
   CHECK(count_member_lines("pfnEnableExtendedFeature") == 1);
   CHECK(count_member_lines("pfnSetExtendedFeatureCallbacks") == 1);
   CHECK(count_member_lines("pfnGetSupportedExtendedFeatures") == 0);
   CHECK(count_occurrences("pfnGetSupportedExtendedFeatures: invalid argument: "
                           "device ") == 1);
   CHECK(count_occurrences("pfnGetSupportedExtendedFeatureVersions: invalid "
                           "argument: device ") == 1);

   d3d12_log_summary("UnitTest");
   CHECK(strstr(sink_buf,
                "ddi_get_supported_extended_features:null count x2") != NULL);
   CHECK(strstr(sink_buf,
                "ddi_get_supported_extended_feature_versions:null count x2") !=
         NULL);
   CHECK(strstr(sink_buf, "ddi_stub_log:pfnEnableExtendedFeature x2") != NULL);
   CHECK(strstr(sink_buf, "ddi_stub_log:pfnSetExtendedFeatureCallbacks x2") !=
         NULL);

   /* 命令队列表较小，在这里核对计数汇总：每个函数指针 x2，占位不出现。 */
   d3d12_ddi_stubs_command_queue(&queue);
   sink_reset();
   call_stub(queue.pfnExecuteCommandLists);
   call_stub(queue.pfnUpdateTileMappings);
   call_stub(queue.pfnCopyTileMappings);
   call_stub(queue.pfnSignalFence);
   call_stub(queue.pfnWaitForFence);
   call_stub(queue.pfnExecuteCommandLists);
   call_stub(queue.pfnUpdateTileMappings);
   call_stub(queue.pfnCopyTileMappings);
   call_stub(queue.pfnSignalFence);
   call_stub(queue.pfnWaitForFence);
   CHECK(count_member_lines("pfnExecuteCommandLists") == 1);
   CHECK(count_member_lines("pfnUpdateTileMappings") == 1);
   CHECK(count_member_lines("pfnCopyTileMappings") == 1);
   CHECK(count_member_lines("pfnSignalFence") == 1);
   CHECK(count_member_lines("pfnWaitForFence") == 1);
   CHECK(count_member_lines("pfnUnused") == 0);
   CHECK(count_member_lines("pfnUnused2") == 0);

   d3d12_log_summary("UnitTest");
   CHECK(strstr(sink_buf, "summary UnitTest:") != NULL);
   CHECK(strstr(sink_buf,
                "ddi_stub_log:pfnExecuteCommandLists x2") != NULL);
   CHECK(strstr(sink_buf, "ddi_stub_log:pfnUpdateTileMappings x2") != NULL);
   CHECK(strstr(sink_buf, "ddi_stub_log:pfnCopyTileMappings x2") != NULL);
   CHECK(strstr(sink_buf, "ddi_stub_log:pfnSignalFence x2") != NULL);
   CHECK(strstr(sink_buf, "ddi_stub_log:pfnWaitForFence x2") != NULL);
}

/* ---- 有确定答复的查询不在桩里 -------------------------------------------- */

/* 桩表里这几项都是通用桩：void 查询不写输出，元命令枚举返回 E_NOTIMPL 且不写
 * 个数。设备上由各区覆盖成真函数（d3d12_ddi_tables_test.c 的"有确定答复的查询"
 * 一组），这里核对桩本身没有按签名形状特化、只写通用的桩行。 */
static void
case_definite_queries_are_plain_stubs(void)
{
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   UINT map[2] = { 0xAAAAAAAAu, 0xAAAAAAAAu };
   UINT flags = 0xdeadbeef;
   UINT count = 7;

   d3d12_ddi_stubs_device_core(&core);
   sink_reset();
   core.pfnQueryNodeMap(D3D12DDI_HDEVICE{}, 2, map);
   CHECK(map[0] == 0xAAAAAAAAu && map[1] == 0xAAAAAAAAu);
   core.pfnCheckFormatSupport(D3D12DDI_HDEVICE{}, DXGI_FORMAT_R8G8B8A8_UNORM,
                              &flags);
   CHECK(flags == 0xdeadbeef);
   (void)core.pfnCheckDriverMatchingIdentifier(
      D3D12DDI_HDEVICE{},
      D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE, NULL);
   CHECK(core.pfnEnumerateMetaCommands(D3D12DDI_HDEVICE{}, &count, NULL) ==
         E_NOTIMPL);
   CHECK(count == 7);
   CHECK(sink_contains("ddi stub: device core pfnQueryNodeMap, not implemented"));
   CHECK(sink_contains("ddi stub: device core pfnCheckFormatSupport, not "
                       "implemented"));
   CHECK(sink_contains("ddi stub: device core pfnCheckDriverMatchingIdentifier, "
                       "not implemented"));
   CHECK(sink_contains("ddi stub: device core pfnEnumerateMetaCommands, not "
                       "implemented"));
}

/* ---- 视频五张表：永久桩名单 ------------------------------------------------- */

/* 永久桩名单的收集器：每项是"表宏名, 成员名"。名单由生成器按成员名规则产出，
 * 次序按表的次序、表内按成员序号（生成器输出）。 */
struct ddi_video_stub_entry {
   const char *table;
   const char *member;
};

static const struct ddi_video_stub_entry ddi_video_stub_list[] = {
#define PS(table, member) { #table, #member },
   D3D12_DDI_VIDEO_PERMANENT_STUBS(PS)
#undef PS
};

/* 四张有永久桩的视频表的成员名：核对名单的每项都是所属表的成员。 */
static const char *const ps_device_members[] = {
#define PS_NAMES(member, index) #member,
   D3D12_DDI_VIDEO_DEVICE_MEMBERS(PS_NAMES)
#undef PS_NAMES
};

static const char *const ps_decode_members[] = {
#define PS_NAMES(member, index) #member,
   D3D12_DDI_VIDEO_DECODE_LIST_MEMBERS(PS_NAMES)
#undef PS_NAMES
};

static const char *const ps_process_members[] = {
#define PS_NAMES(member, index) #member,
   D3D12_DDI_VIDEO_PROCESS_LIST_MEMBERS(PS_NAMES)
#undef PS_NAMES
};

static const char *const ps_encode_members[] = {
#define PS_NAMES(member, index) #member,
   D3D12_DDI_VIDEO_ENCODE_LIST_MEMBERS(PS_NAMES)
#undef PS_NAMES
};

static bool
name_in_list(const char *name, const char *const *list, size_t count)
{
   for (size_t i = 0; i < count; i++) {
      if (strcmp(list[i], name) == 0)
         return true;
   }
   return false;
}

static void
case_video_permanent_stubs(void)
{
   /* 生成器的 21 项，按表的次序、表内按成员序号：设备 10、解码 3、处理 3、
    * 编码 5，视频队列表没有。 */
   static const char *const expected[] = {
      "pfnCalcPrivateVideoMotionEstimatorSize",
      "pfnCreateVideoMotionEstimator",
      "pfnDestroyVideoMotionEstimator",
      "pfnCalcPrivateVideoMotionVectorHeapSize",
      "pfnCreateVideoMotionVectorHeap",
      "pfnDestroyVideoMotionVectorHeap",
      "pfnCalcPrivateVideoExtensionCommandSize",
      "pfnCreateVideoExtensionCommand",
      "pfnDestroyVideoExtensionCommand",
      "pfnExecuteDeviceVideoExtensionCommand",
      "pfnSetProtectedResourceSession",
      "pfnInitializeVideoExtensionCommand",
      "pfnExecuteVideoExtensionCommand",
      "pfnSetProtectedResourceSession",
      "pfnInitializeVideoExtensionCommand",
      "pfnExecuteVideoExtensionCommand",
      "pfnEstimateMotion",
      "pfnSetProtectedResourceSession",
      "pfnResolveVideoMotionVectorHeap",
      "pfnInitializeVideoExtensionCommand",
      "pfnExecuteVideoExtensionCommand",
   };
   unsigned device_count = 0, decode_count = 0, process_count = 0,
            encode_count = 0;
   size_t total = sizeof(ddi_video_stub_list) / sizeof(ddi_video_stub_list[0]);

   CHECK(D3D12_DDI_VIDEO_PERMANENT_STUB_COUNT == 21);
   CHECK(total == D3D12_DDI_VIDEO_PERMANENT_STUB_COUNT);
   CHECK(total == sizeof(expected) / sizeof(expected[0]));
   for (size_t i = 0; i < total; i++) {
      const struct ddi_video_stub_entry *e = &ddi_video_stub_list[i];

      CHECK(strcmp(e->member, expected[i]) == 0);
      if (strcmp(e->table, "D3D12_DDI_VIDEO_DEVICE") == 0) {
         device_count++;
         CHECK(name_in_list(e->member, ps_device_members,
                            sizeof(ps_device_members) /
                               sizeof(ps_device_members[0])));
      } else if (strcmp(e->table, "D3D12_DDI_VIDEO_DECODE_LIST") == 0) {
         decode_count++;
         CHECK(name_in_list(e->member, ps_decode_members,
                            sizeof(ps_decode_members) /
                               sizeof(ps_decode_members[0])));
      } else if (strcmp(e->table, "D3D12_DDI_VIDEO_PROCESS_LIST") == 0) {
         process_count++;
         CHECK(name_in_list(e->member, ps_process_members,
                            sizeof(ps_process_members) /
                               sizeof(ps_process_members[0])));
      } else if (strcmp(e->table, "D3D12_DDI_VIDEO_ENCODE_LIST") == 0) {
         encode_count++;
         CHECK(name_in_list(e->member, ps_encode_members,
                            sizeof(ps_encode_members) /
                               sizeof(ps_encode_members[0])));
      } else {
         CHECK(!"permanent stub list has an unknown table");
      }
   }
   CHECK(device_count == 10);
   CHECK(decode_count == 3);
   CHECK(process_count == 3);
   CHECK(encode_count == 5);
}

/* ---- 视频五张表：填充与返回值 ----------------------------------------------- */

static void
case_video_fill_and_return(void)
{
   D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 device;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 decode;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 process;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 encode;
   D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 queue;

   /* 填表不写日志。 */
   sink_reset();
   d3d12_ddi_stubs_video_device(&device);
   d3d12_ddi_stubs_video_decode_list(&decode);
   d3d12_ddi_stubs_video_process_list(&process);
   d3d12_ddi_stubs_video_encode_list(&encode);
   d3d12_ddi_stubs_video_queue(&queue);
   CHECK(sink_len == 0);

   /* 每一项非空；以零实参调用按返回值规则核对。视频队列表没有 void* 占位，
    * 五项都是函数指针。 */
#define CHECK_DEVICE(member, index)                                          \
   do {                                                                      \
      CHECK(device.member != NULL);                                         \
      if (device.member != NULL)                                            \
         CHECK(call_and_check(device.member));                              \
   } while (0);
   D3D12_DDI_VIDEO_DEVICE_MEMBERS(CHECK_DEVICE)
#undef CHECK_DEVICE

#define CHECK_DECODE(member, index)                                          \
   do {                                                                      \
      CHECK(decode.member != NULL);                                         \
      if (decode.member != NULL)                                            \
         CHECK(call_and_check(decode.member));                              \
   } while (0);
   D3D12_DDI_VIDEO_DECODE_LIST_MEMBERS(CHECK_DECODE)
#undef CHECK_DECODE

#define CHECK_PROCESS(member, index)                                         \
   do {                                                                      \
      CHECK(process.member != NULL);                                        \
      if (process.member != NULL)                                           \
         CHECK(call_and_check(process.member));                             \
   } while (0);
   D3D12_DDI_VIDEO_PROCESS_LIST_MEMBERS(CHECK_PROCESS)
#undef CHECK_PROCESS

#define CHECK_ENCODE(member, index)                                          \
   do {                                                                      \
      CHECK(encode.member != NULL);                                         \
      if (encode.member != NULL)                                            \
         CHECK(call_and_check(encode.member));                              \
   } while (0);
   D3D12_DDI_VIDEO_ENCODE_LIST_MEMBERS(CHECK_ENCODE)
#undef CHECK_ENCODE

#define CHECK_QUEUE(member, index)                                           \
   do {                                                                      \
      CHECK(queue.member != NULL);                                          \
      if (queue.member != NULL)                                             \
         CHECK(call_and_check(queue.member));                               \
   } while (0);
   D3D12_DDI_VIDEO_QUEUE_MEMBERS(CHECK_QUEUE)
#undef CHECK_QUEUE

   /* 每个成员名一行（三张列表表的 14 个同名成员共用）。表名是填表调用次序里
    * 第一个调到该成员的表。 */
   CHECK(count_member_lines("pfnGetCaps") == 1);
   CHECK(count_member_lines("pfnDecodeFrame") == 1);
   CHECK(count_member_lines("pfnProcessFrame") == 1);
   CHECK(count_member_lines("pfnEncodeFrame") == 1);
   CHECK(count_member_lines("pfnCloseCommandList") == 1);
   CHECK(count_member_lines("pfnExecuteCommandLists") == 1);
   CHECK(sink_contains("ddi stub: video device pfnGetCaps, not implemented"));
   CHECK(sink_contains("ddi stub: video decode list pfnDecodeFrame, not "
                       "implemented"));
   CHECK(sink_contains("ddi stub: video process list pfnProcessFrame, not "
                       "implemented"));
   CHECK(sink_contains("ddi stub: video encode list pfnEncodeFrame, not "
                       "implemented"));
   CHECK(sink_contains("ddi stub: video queue pfnExecuteCommandLists, not "
                       "implemented"));
   /* CalcPrivate*Size 一族返回 64 也写同一格式的桩行。 */
   CHECK(sink_contains("ddi stub: video device pfnCalcPrivateVideoDecoderSize, "
                       "not implemented"));
   CHECK(sink_contains("ddi stub: video encode list pfnResolveEncoderOutputMetadata, "
                       "not implemented"));

   /* 空表不崩溃。 */
   d3d12_ddi_stubs_video_device(NULL);
   d3d12_ddi_stubs_video_decode_list(NULL);
   d3d12_ddi_stubs_video_process_list(NULL);
   d3d12_ddi_stubs_video_encode_list(NULL);
   d3d12_ddi_stubs_video_queue(NULL);
}

/* ---- 视频五张表：日志的只写一次与三张列表表的重名 --------------------------- */

/* 各表第一遍每项写一行、第二遍不再写。三张列表表连着调用（中间不清日志）：
 * 14 个同名成员共用一条日志与一个计数；设备视频表与视频队列表先清一次日志，
 * 让行数只反映本组调用。 */
static void
case_video_logging(void)
{
   D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 device;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 decode;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 process;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 encode;
   D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020 queue;

   d3d12_ddi_stubs_video_device(&device);
   d3d12_ddi_stubs_video_decode_list(&decode);
   d3d12_ddi_stubs_video_process_list(&process);
   d3d12_ddi_stubs_video_encode_list(&encode);
   d3d12_ddi_stubs_video_queue(&queue);

   /* 设备视频表：每项一行，第二遍不写。 */
   sink_reset();
#define CALL(member, index) call_stub(device.member);
   D3D12_DDI_VIDEO_DEVICE_MEMBERS(CALL)
#undef CALL
#define CALL(member, index) call_stub(device.member);
   D3D12_DDI_VIDEO_DEVICE_MEMBERS(CALL)
#undef CALL
#define ONE(member, index) CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_VIDEO_DEVICE_MEMBERS(ONE)
#undef ONE

   /* 三张列表表连着调用：同名成员共用一条日志与一个计数。 */
   sink_reset();
#define CALL(member, index) call_stub(decode.member);
   D3D12_DDI_VIDEO_DECODE_LIST_MEMBERS(CALL)
#undef CALL
#define CALL(member, index) call_stub(process.member);
   D3D12_DDI_VIDEO_PROCESS_LIST_MEMBERS(CALL)
#undef CALL
#define CALL(member, index) call_stub(encode.member);
   D3D12_DDI_VIDEO_ENCODE_LIST_MEMBERS(CALL)
#undef CALL
#define CALL(member, index) call_stub(decode.member);
   D3D12_DDI_VIDEO_DECODE_LIST_MEMBERS(CALL)
#undef CALL
#define CALL(member, index) call_stub(process.member);
   D3D12_DDI_VIDEO_PROCESS_LIST_MEMBERS(CALL)
#undef CALL
#define CALL(member, index) call_stub(encode.member);
   D3D12_DDI_VIDEO_ENCODE_LIST_MEMBERS(CALL)
#undef CALL
#define ONE(member, index) CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_VIDEO_DECODE_LIST_MEMBERS(ONE)
#undef ONE
#define ONE(member, index) CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_VIDEO_PROCESS_LIST_MEMBERS(ONE)
#undef ONE
#define ONE(member, index) CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_VIDEO_ENCODE_LIST_MEMBERS(ONE)
#undef ONE
   /* 共用成员的行是第一次调到它的表（解码列表）。 */
   CHECK(sink_contains("ddi stub: video decode list pfnCloseCommandList, not "
                       "implemented"));
   CHECK(sink_contains("ddi stub: video decode list pfnSetProtectedResourceSession, "
                       "not implemented"));
   CHECK(sink_contains("ddi stub: video process list pfnProcessFrame, not "
                       "implemented"));
   CHECK(sink_contains("ddi stub: video encode list pfnEstimateMotion, not "
                       "implemented"));
   CHECK(sink_contains("ddi stub: video encode list pfnResolveVideoMotionVectorHeap, "
                       "not implemented"));

   /* 视频队列表：五个成员各一行，第二遍不写。 */
   sink_reset();
#define CALL(member, index) call_stub(queue.member);
   D3D12_DDI_VIDEO_QUEUE_MEMBERS(CALL)
#undef CALL
#define CALL(member, index) call_stub(queue.member);
   D3D12_DDI_VIDEO_QUEUE_MEMBERS(CALL)
#undef CALL
#define ONE(member, index) CHECK(count_member_lines(#member) == 1);
   D3D12_DDI_VIDEO_QUEUE_MEMBERS(ONE)
#undef ONE
   CHECK(count_member_lines("pfnUnused") == 0);
   CHECK(count_member_lines("pfnUnused2") == 0);
}

/* ---- video 区：全空的容器 --------------------------------------------------- */

static void
case_video_area_empty(void)
{
   struct d3d12_ddi_tables tables;

   /* 运行时没填视频表时五个指针全空：区直接返回，不崩、不写日志。 */
   memset(&tables, 0, sizeof(tables));
   sink_reset();
   d3d12_ddi_area_video(&tables);
   CHECK(sink_len == 0);
}

/* ---- video 区：永久桩被覆盖的范围 ------------------------------------------- */

/* 设备视频表的 10 项永久桩不归 video 区，三张命令列表表的 11 项由本包的置错
 * 实现覆盖（页首第 12 条）。两份相同的桩表：一份留作桩的原值，一份交给 video
 * 区装表。 */
static void
case_video_list_stub_coverage(void)
{
   D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0 device_stub, device_area;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094 decode_stub, decode_area;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094 process_stub, process_area;
   D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094 encode_stub, encode_area;
   struct d3d12_ddi_tables tables;

   d3d12_ddi_stubs_video_device(&device_stub);
   d3d12_ddi_stubs_video_decode_list(&decode_stub);
   d3d12_ddi_stubs_video_process_list(&process_stub);
   d3d12_ddi_stubs_video_encode_list(&encode_stub);
   memcpy(&device_area, &device_stub, sizeof(device_area));
   memcpy(&decode_area, &decode_stub, sizeof(decode_area));
   memcpy(&process_area, &process_stub, sizeof(process_area));
   memcpy(&encode_area, &encode_stub, sizeof(encode_area));

   memset(&tables, 0, sizeof(tables));
   tables.video_device = &device_area;
   tables.video_decode_list = &decode_area;
   tables.video_process_list = &process_area;
   tables.video_encode_list = &encode_area;
   sink_reset();
   d3d12_ddi_area_video(&tables);
   CHECK(sink_len == 0);

   /* 设备视频表：运动估计 6 项与扩展命令 4 项仍是桩。 */
   CHECK(device_area.pfnCalcPrivateVideoMotionEstimatorSize ==
         device_stub.pfnCalcPrivateVideoMotionEstimatorSize);
   CHECK(device_area.pfnCreateVideoMotionEstimator ==
         device_stub.pfnCreateVideoMotionEstimator);
   CHECK(device_area.pfnDestroyVideoMotionEstimator ==
         device_stub.pfnDestroyVideoMotionEstimator);
   CHECK(device_area.pfnCalcPrivateVideoMotionVectorHeapSize ==
         device_stub.pfnCalcPrivateVideoMotionVectorHeapSize);
   CHECK(device_area.pfnCreateVideoMotionVectorHeap ==
         device_stub.pfnCreateVideoMotionVectorHeap);
   CHECK(device_area.pfnDestroyVideoMotionVectorHeap ==
         device_stub.pfnDestroyVideoMotionVectorHeap);
   CHECK(device_area.pfnCalcPrivateVideoExtensionCommandSize ==
         device_stub.pfnCalcPrivateVideoExtensionCommandSize);
   CHECK(device_area.pfnCreateVideoExtensionCommand ==
         device_stub.pfnCreateVideoExtensionCommand);
   CHECK(device_area.pfnDestroyVideoExtensionCommand ==
         device_stub.pfnDestroyVideoExtensionCommand);
   CHECK(device_area.pfnExecuteDeviceVideoExtensionCommand ==
         device_stub.pfnExecuteDeviceVideoExtensionCommand);

   /* 解码列表表：受保护会话与两个扩展命令。 */
   CHECK(decode_area.pfnSetProtectedResourceSession !=
         decode_stub.pfnSetProtectedResourceSession);
   CHECK(decode_area.pfnInitializeVideoExtensionCommand !=
         decode_stub.pfnInitializeVideoExtensionCommand);
   CHECK(decode_area.pfnExecuteVideoExtensionCommand !=
         decode_stub.pfnExecuteVideoExtensionCommand);

   /* 处理列表表：同一组三项。 */
   CHECK(process_area.pfnSetProtectedResourceSession !=
         process_stub.pfnSetProtectedResourceSession);
   CHECK(process_area.pfnInitializeVideoExtensionCommand !=
         process_stub.pfnInitializeVideoExtensionCommand);
   CHECK(process_area.pfnExecuteVideoExtensionCommand !=
         process_stub.pfnExecuteVideoExtensionCommand);

   /* 编码列表表：受保护会话、两个扩展命令、运动估计与运动矢量解析。 */
   CHECK(encode_area.pfnEstimateMotion != encode_stub.pfnEstimateMotion);
   CHECK(encode_area.pfnSetProtectedResourceSession !=
         encode_stub.pfnSetProtectedResourceSession);
   CHECK(encode_area.pfnResolveVideoMotionVectorHeap !=
         encode_stub.pfnResolveVideoMotionVectorHeap);
   CHECK(encode_area.pfnInitializeVideoExtensionCommand !=
         encode_stub.pfnInitializeVideoExtensionCommand);
   CHECK(encode_area.pfnExecuteVideoExtensionCommand !=
         encode_stub.pfnExecuteVideoExtensionCommand);
}

/* ---- 名单与表结构的完整性 ------------------------------------------------- */

static void
case_member_counts(void)
{
   /* 生成的头文件的项数与头文件一致；编译期断言在 d3d12_ddi_stubs.cpp 里，
    * 这里核对运行期可见的数。DXGI 三版各一份名单，视频队列表三种表类型共用
    * 一份名单。 */
   CHECK(D3D12_DDI_DEVICE_CORE_MEMBER_COUNT == 124);
   CHECK(D3D12_DDI_COMMAND_LIST_MEMBER_COUNT == 75);
   CHECK(D3D12_DDI_COMMAND_QUEUE_MEMBER_COUNT == 7);
   CHECK(D3D12_DDI_DXGI_1_4_MEMBER_COUNT == 21);
   CHECK(D3D12_DDI_DXGI_1_5_MEMBER_COUNT == 22);
   CHECK(D3D12_DDI_DXGI_1_6_1_MEMBER_COUNT == 22);
   CHECK(D3D12_DDI_EXTENDED_FEATURES_0096_MEMBER_COUNT == 4);
   CHECK(D3D12_DDI_VIDEO_DEVICE_MEMBER_COUNT == 26);
   CHECK(D3D12_DDI_VIDEO_DECODE_LIST_MEMBER_COUNT == 15);
   CHECK(D3D12_DDI_VIDEO_PROCESS_LIST_MEMBER_COUNT == 15);
   CHECK(D3D12_DDI_VIDEO_ENCODE_LIST_MEMBER_COUNT == 18);
   CHECK(D3D12_DDI_VIDEO_QUEUE_MEMBER_COUNT == 5);

   /* 成员数乘指针宽度等于各结构的大小（x86 上指针 4 字节同样成立）。 */
   CHECK(D3D12_DDI_VIDEO_DEVICE_MEMBER_COUNT * sizeof(void *) ==
         sizeof(D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0));
   CHECK(D3D12_DDI_VIDEO_DECODE_LIST_MEMBER_COUNT * sizeof(void *) ==
         sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094));
   CHECK(D3D12_DDI_VIDEO_PROCESS_LIST_MEMBER_COUNT * sizeof(void *) ==
         sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094));
   CHECK(D3D12_DDI_VIDEO_ENCODE_LIST_MEMBER_COUNT * sizeof(void *) ==
         sizeof(D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094));
   CHECK(D3D12_DDI_VIDEO_QUEUE_MEMBER_COUNT * sizeof(void *) ==
         sizeof(D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020));
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);

   case_member_counts();
   case_fill_and_return();
   case_logging();
   case_definite_queries_are_plain_stubs();
   case_video_permanent_stubs();
   case_video_fill_and_return();
   case_video_logging();
   case_video_area_empty();
   case_video_list_stub_coverage();

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_ddi_stubs_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
