/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXGI 表项的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_present_area.c 与 d3d12_dxgi.c，取值与标志位的换算在
 * d3d12_present_rules.h。用例与模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/ 的 design.md
 * 逐条对应：
 *   1. 经呈现区按运行时给的两种表大小装表：168 字节是一版（1.4）、176 字节是
 *      一版（1.6.1），各装一次，再经表里的函数指针调用三个入口；未装的项仍是
 *      填桩时的指针。
 *   2. 伽马能力：四个标量与点位表（首点 0、中点 0.5、末点 1、逐点不减）。
 *   3. 出参指针为空：pArgs 为空、pGammaCapabilities 为空，各写一行原因。
 *   4. 自定义呈现时长：经假 kmod 设备的 Escape 0xC42 取内核的回答。三种应答各核
 *      一格——(416593, 500000, 0) 原样写进两个出参；(0, 0, 原因码 2) 回答 0/0 并写
 *      "target not capable"；Escape 发不出去（返回码 0xC000000D）与信封被拒
 *      （status 0xC000000D）各回答 0/0 并写出原因与返回码。内核设备经后端表的
 *      kmod_device_get 取：设备上没有 kmod 设备、设备没有后端表时都 0/0 并写原因；头文件里的特殊取值（请求 0、1、0xFFFFFFFF，源号 1 与
 *      D3DDDI_ID_UNINITIALIZED）原样转交；日志前 3 次全写、之后每 256 次一行。
 *      真实输入取开发板实测的源号 0 与三个请求时长 416667、417083、333333。
 *   5. 驻留集修剪：TrimFlags 三个位逐个、全 0、三位全置与保留位，回答都是收下。
 *   6. VidPnSourceId：0、1 与 D3DDDI_ID_UNINITIALIZED（0xFFFFFFFF）。
 *   7. 显示模式、优先级与驻留：三项解引用设备对象取内核回调表，用例自备设备
 *      对象、两张回调表与只够建一只普通堆的后端；假运行时的三个内核回调记录
 *      交下去的分配句柄与优先级。显示模式：可显示资源的子资源 0 与 1、不能显示
 *      资源的纹理、资源为空、资源没有建出、可显示资源没有分配、回调为空、回调
 *      失败（0x80070057 与 0xC01E0004 原样返回）；判定表的每个取值另按纯函数核
 *      一遍。优先级：DXGI_RESOURCE_PRIORITY_* 五档（0x28000000～0xC8000000，与
 *      D3DDDI_ALLOCATIONPRIORITY_* 同值）、0 与 0xFFFFFFFF 都原样交给回调，另核
 *      资源为空、没有分配、回调为空与回调失败。驻留：三个回答与三个表外取值、资源数 0 与 8、
 *      数组为空、回调为空与回调失败。
 *   8. 让出与收回：四个入口经表调用后，假核心层的 pfnOfferAllocationsCb 与内核
 *      回调表的同步 pfnReclaimAllocationsCb 收到的分配数组（资源按资源对象交给
 *      核心表的实现，换成它所在堆的分配）与优先级，带分页队列的
 *      pfnReclaimAllocations2Cb 一次也不调；让出的 Priority 0～5 逐个输入（0 与 5
 *      拒绝、1～4 收下，原因行署名 DXGI 入口）；pfnOfferResources1 的 Flags 每一位；
 *      收回的结果数组（1.4 表写 BOOL、1.6.1 表写 D3DDDI_RECLAIM_RESULT）与重复资源的
 *      去重；资源数 0、pResources 为空、资源句柄为空、资源没有建出、资源没有堆；
 *      结果数组为空；回调失败与 E_PENDING 的返回码与结果数组不变；同步回调返回
 *      移除码时设备置位并记下 pfnReclaimAllocationsCb、回其它失败码不置位；同步
 *      回调缺项；设备句柄为空。
 *   9. 八个 D3D12 不经过的入口（pfnPresent、pfnPresent1、
 *      pfnPresentMultiplaneOverlay、pfnPresentMultiplaneOverlay1、pfnBlt、pfnBlt1、
 *      pfnResolveSharedResource、pfnRotateResourceIdentities）：经 1.4 表各调用
 *      两次，返回 DXGI_DDI_ERR_UNSUPPORTED，原因只写第一次；1.6.1 表装上原型不同的
 *      版本。
 *  10. 多平面能力：把 gdi32 的三个入口换成假实现，显示适配器由假后端的
 *      display_adapter 一项给出；两个平面数各取 0、1、3、8、9 逐一核折算（min、
 *      上限 8、能力组）；取不到导出、内核查询失败、源号越界（2 与
 *      D3DDDI_ID_UNINITIALIZED）、找不到显示适配器、设备没有这一项各一次；组能力与
 *      能力用同一次内核查询，组 0 的平面数、两个倍率与换算后的能力位（内核 0x54 →
 *      0xA2），组号越界与内核报 0 个平面时五项为 0；颜色空间核对对
 *      DXGI_COLOR_SPACE_TYPE 的每个取值（0～24 与 CUSTOM）都返回 Supported=FALSE，
 *      原因只写第一次。
 *
 * 输入说明：DXGI 入口未在开发板上被调用过（开发板实测运行时到
 * 建交换链缓冲失败为止没有要 DXGI 表），因此按头文件把"未定""未指定"一类取值
 * 与表外取值逐个输入：VidPnSourceId 取 D3DDDI_ID_UNINITIALIZED，请求的时长取
 * 0xFFFFFFFF，驻留回答取 0、4 与 0xFFFFFFFF，让出优先级取 0～5，让出标志取
 * 0x0、0x1、0x80000000 与 0xFFFFFFFF。多平面能力的内核回答按开发板的同一组取值
 * 的档位给：注册表 `Mpo` 不存在（缺省 1，内核按每口的层池报平面数，最多 3 个）；
 * 适配器按开发板实测的两个输出（\\.\DISPLAY1 与 \\.\DISPLAY2）给 2 个显示源。
 * 日志走输出钩子（d3d12_log_set_sink），不写日志文件。可显示资源按开发板实测的
 * 交换链缓冲描述建（堆 Flags=0x36 含 PRIMARY、资源 Layout=1、Flags=0x11），分配
 * 句柄取开发板实测的 0x40000740（内核日志的 dxg 分配句柄，模块文档 memory/heaps/
 * 的 testing.md）。
 */
// 文档：D12-PRES-DXGI

#include "d3d12_dxgi.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_ddi_stubs.h"
#include "d3d12_ddi_tables.h"
#include "d3d12_device.h"
#include "d3d12_displayable.h"
#include "d3d12_fake_kmod.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_present_backend.h"
#include "d3d12_present_rules.h"
#include "d3d12_resource.h"
#include "d3d12_rt_backend.h"
#include "d3d12_shader_backend.h"
#include "d3d12_sparse_backend.h"
#include "d3d12_texture.h"

#include "lib/kmod/pan_wddm_kmod.h"

#include <dxgi.h>
#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                     \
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

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 行内出现 sub 的次数：用来核"同一原因只写第一次"与每次调用写出几行。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t len = strlen(sub);
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* 两张 DXGI 表共用一个缓冲：填表只写本次那一版，联合体保证指针按结构对齐。 */
union d3d12_dxgi_test_tables {
   DXGI1_4_DDI_BASE_FUNCTIONS dxgi_1_4;
   DXGI1_6_1_DDI_BASE_FUNCTIONS dxgi_1_6_1;
};

static struct d3d12_ddi_tables_state state;

/* 一只清零的设备对象：没有 kmod 设备、没有后端。呈现时长的入口只读设备上的
 * kmod 设备一项，表里那一次用它对核取不到内核回答时的应答。 */
static struct d3d12_device no_kmod_dev;

/* 经填表入口按一种表大小装表（填桩之后由呈现区覆盖）。表大小是运行时给的，
 * 两条分支各走一次。 */
static void
fill_dxgi(void *table, SIZE_T size)
{
   D3D12DDI_HRTTABLE h;

   h.handle = NULL;
   CHECK(d3d12_ddi_tables_fill(&state, D3D12DDI_TABLE_TYPE_DXGI, table, size, 0,
                               h) == S_OK);
}

/* 一个已装好的 DXGI 表里本模块的三个入口。两个版本的同名项原型相同，装表后
 * 取出的函数指针按同一组类型调用。 */
struct dxgi_present_entries {
   HRESULT(APIENTRY *get_gamma_caps)(DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *);
   HRESULT(APIENTRY *check_present_duration_support)(
      DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT *);
   HRESULT(APIENTRY *trim_residency_set)(DXGI_DDI_ARG_TRIMRESIDENCYSET *);
};

/* 三个入口各调用一次，核对回答。 */
static void
check_answers(const struct dxgi_present_entries *entries)
{
   DXGI_GAMMA_CONTROL_CAPABILITIES caps;
   DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT duration;
   DXGI_DDI_ARG_TRIMRESIDENCYSET trim;
   char want[96];
   unsigned i;

   /* 伽马能力：四个标量与点位表。 */
   memset(&caps, 0xA5, sizeof(caps));
   {
      DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS args;

      memset(&args, 0, sizeof(args));
      args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)0x1000;
      args.pGammaCapabilities = &caps;
      sink_reset();
      CHECK(entries->get_gamma_caps(&args) == S_OK);
      CHECK(caps.ScaleAndOffsetSupported == TRUE);
      CHECK(caps.MinConvertedValue == 0.0f);
      CHECK(caps.MaxConvertedValue == 1.0f);
      CHECK(caps.NumGammaControlPoints == 1025);
      CHECK(caps.ControlPointPositions[0] == 0.0f);
      CHECK(caps.ControlPointPositions[512] == 0.5f);
      CHECK(caps.ControlPointPositions[1024] == 1.0f);
      for (i = 1; i < 1025; i++)
         CHECK(caps.ControlPointPositions[i] >= caps.ControlPointPositions[i - 1]);
      CHECK(sink_contains("pfnGetGammaCaps: ScaleAndOffsetSupported=1 "
                          "MinConvertedValue=0 MaxConvertedValue=1 "
                          "NumGammaControlPoints=1025 ControlPointPositions=1025 "
                          "at i/1024"));
      snprintf(want, sizeof(want), "hDevice=%p", (void *)(UINT_PTR)0x1000);
      CHECK(sink_contains(want));
   }

   /* 自定义呈现时长：这台设备没有 kmod 设备（表里那一条用一只清零的设备对象），
    * 发不出 Escape，两个最接近值写 0 并写原因。 */
   memset(&duration, 0, sizeof(duration));
   duration.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&no_kmod_dev;
   duration.VidPnSourceId = 1;
   duration.DesiredPresentDuration = 166666;
   duration.ClosestSmallerDuration = 0xdd;
   duration.ClosestLargerDuration = 0xee;
   sink_reset();
   CHECK(entries->check_present_duration_support(&duration) == S_OK);
   CHECK(duration.ClosestSmallerDuration == 0);
   CHECK(duration.ClosestLargerDuration == 0);
   CHECK(sink_contains("DesiredPresentDuration=166666"));
   CHECK(sink_contains("ClosestSmallerDuration=0 ClosestLargerDuration=0"));
   CHECK(sink_contains("reason=no wddm kmod device"));

   /* 驻留集修剪：三位全置，收下。 */
   memset(&trim, 0, sizeof(trim));
   trim.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)0x1000;
   trim.TrimFlags.Value = 0x7;
   trim.NumBytesToTrim = 0x123456789;
   sink_reset();
   CHECK(entries->trim_residency_set(&trim) == S_OK);
   CHECK(sink_contains("pfnTrimResidencySet: accepted"));
   CHECK(sink_contains("TrimFlags=0x7 PeriodicTrim=1 RestartPeriodicTrim=1 "
                       "TrimToBudget=1 Reserved=0x0 NumBytesToTrim=4886718345"));
}

/* ---- 1. 两种表大小各装一次表 ---- */

/* 装好的两张表留在文件作用域：本组核项，后面的让出、收回与不支持入口三组都经
 * 表里的函数指针调用。 */
static union d3d12_dxgi_test_tables filled_1_4;
static union d3d12_dxgi_test_tables filled_1_6_1;

static void
case_tables(void)
{
   static DXGI1_4_DDI_BASE_FUNCTIONS stub;
   static DXGI1_6_1_DDI_BASE_FUNCTIONS stub_1_6_1;
   struct dxgi_present_entries entries;

   memset(&state, 0, sizeof(state));
   sink_reset();

   /* 1.4（168 字节）：十九项是呈现区的实现，其余项仍是填桩时的指针。 */
   memset(&filled_1_4, 0, sizeof(filled_1_4));
   fill_dxgi(&filled_1_4.dxgi_1_4, sizeof(DXGI1_4_DDI_BASE_FUNCTIONS));
   d3d12_ddi_stubs_dxgi_1_4(&stub);
   CHECK(filled_1_4.dxgi_1_4.pfnGetGammaCaps == d3d12_dxgi_get_gamma_caps);
   CHECK(filled_1_4.dxgi_1_4.pfnCheckPresentDurationSupport ==
         d3d12_dxgi_check_present_duration_support);
   CHECK(filled_1_4.dxgi_1_4.pfnTrimResidencySet ==
         d3d12_dxgi_trim_residency_set);
   CHECK(filled_1_4.dxgi_1_4.pfnSetDisplayMode == d3d12_dxgi_set_display_mode);
   CHECK(filled_1_4.dxgi_1_4.pfnSetResourcePriority ==
         d3d12_dxgi_set_resource_priority);
   CHECK(filled_1_4.dxgi_1_4.pfnQueryResourceResidency ==
         d3d12_dxgi_query_resource_residency);
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources ==
         d3d12_dxgi_offer_resources);
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources ==
         d3d12_dxgi_reclaim_resources);
   CHECK(filled_1_4.dxgi_1_4.pfnGetMultiplaneOverlayCaps ==
         d3d12_dxgi_get_multiplane_overlay_caps);
   CHECK(filled_1_4.dxgi_1_4.pfnGetMultiplaneOverlayGroupCaps ==
         d3d12_dxgi_get_multiplane_overlay_group_caps);
   CHECK(filled_1_4.dxgi_1_4.pfnCheckMultiplaneOverlayColorSpaceSupport ==
         d3d12_dxgi_check_multiplane_overlay_color_space_support);
   CHECK(filled_1_4.dxgi_1_4.pfnPresent == d3d12_dxgi_present);
   CHECK(filled_1_4.dxgi_1_4.pfnRotateResourceIdentities ==
         d3d12_dxgi_rotate_resource_identities);
   CHECK(filled_1_4.dxgi_1_4.pfnBlt == d3d12_dxgi_blt);
   CHECK(filled_1_4.dxgi_1_4.pfnResolveSharedResource ==
         d3d12_dxgi_resolve_shared_resource);
   CHECK(filled_1_4.dxgi_1_4.pfnBlt1 == d3d12_dxgi_blt1);
   CHECK(filled_1_4.dxgi_1_4.pfnPresentMultiplaneOverlay ==
         d3d12_dxgi_present_multiplane_overlay);
   CHECK(filled_1_4.dxgi_1_4.pfnPresent1 == d3d12_dxgi_present1);
   CHECK(filled_1_4.dxgi_1_4.pfnPresentMultiplaneOverlay1 ==
         d3d12_dxgi_present_multiplane_overlay1);
   /* 两个保留项仍由填桩时的指针回答（1.3 表起这两个槽不再是函数）。 */
   CHECK(filled_1_4.dxgi_1_4.pfnReserved1 == stub.pfnReserved1);
   entries.get_gamma_caps = filled_1_4.dxgi_1_4.pfnGetGammaCaps;
   entries.check_present_duration_support =
      filled_1_4.dxgi_1_4.pfnCheckPresentDurationSupport;
   entries.trim_residency_set = filled_1_4.dxgi_1_4.pfnTrimResidencySet;
   check_answers(&entries);

   /* 1.6.1（176 字节）：装到同样的十六项，槽 9、21 与槽 16、20 的版本各一个。 */
   memset(&filled_1_6_1, 0, sizeof(filled_1_6_1));
   fill_dxgi(&filled_1_6_1.dxgi_1_6_1, sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS));
   d3d12_ddi_stubs_dxgi_1_6_1(&stub_1_6_1);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnGetGammaCaps == d3d12_dxgi_get_gamma_caps);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnCheckPresentDurationSupport ==
         d3d12_dxgi_check_present_duration_support);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnTrimResidencySet ==
         d3d12_dxgi_trim_residency_set);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnSetDisplayMode ==
         d3d12_dxgi_set_display_mode);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnSetResourcePriority ==
         d3d12_dxgi_set_resource_priority);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnQueryResourceResidency ==
         d3d12_dxgi_query_resource_residency);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnOfferResources1 ==
         d3d12_dxgi_offer_resources1);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnReclaimResources ==
         d3d12_dxgi_reclaim_resources);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnReclaimResources1 ==
         d3d12_dxgi_reclaim_resources1);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnGetMultiplaneOverlayCaps ==
         d3d12_dxgi_get_multiplane_overlay_caps);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnGetMultiplaneOverlayGroupCaps ==
         d3d12_dxgi_get_multiplane_overlay_group_caps);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnCheckMultiplaneOverlayColorSpaceSupport ==
         d3d12_dxgi_check_multiplane_overlay_color_space_support);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnPresent == d3d12_dxgi_present);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnRotateResourceIdentities ==
         d3d12_dxgi_rotate_resource_identities);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnBlt == d3d12_dxgi_blt);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnResolveSharedResource ==
         d3d12_dxgi_resolve_shared_resource);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnBlt1 == d3d12_dxgi_blt1);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnPresentMultiplaneOverlay ==
         d3d12_dxgi_present_multiplane_overlay);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnPresent1 == d3d12_dxgi_present1_1_6_1);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnPresentMultiplaneOverlay1 ==
         d3d12_dxgi_present_multiplane_overlay1_1_6_1);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnReserved2 == stub_1_6_1.pfnReserved2);
   entries.get_gamma_caps = filled_1_6_1.dxgi_1_6_1.pfnGetGammaCaps;
   entries.check_present_duration_support =
      filled_1_6_1.dxgi_1_6_1.pfnCheckPresentDurationSupport;
   entries.trim_residency_set = filled_1_6_1.dxgi_1_6_1.pfnTrimResidencySet;
   check_answers(&entries);
}

/* ---- 2. 出参指针为空 ---- */

static void
case_null_outputs(void)
{
   DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS caps_args;
   DXGI_DDI_HDEVICE hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)0x2000;

   sink_reset();

   /* pGammaCapabilities 为空：写原因，一项也不写。 */
   memset(&caps_args, 0, sizeof(caps_args));
   caps_args.hDevice = hDevice;
   CHECK(d3d12_dxgi_get_gamma_caps(&caps_args) == E_INVALIDARG);
   CHECK(sink_contains("pfnGetGammaCaps: invalid argument: pGammaCapabilities "
                       "is NULL"));
   CHECK(sink_contains("(field pGammaCapabilities)"));
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));

   /* 三个入口的 pArgs 为空各一次；同一原因只写第一次。 */
   CHECK(d3d12_dxgi_get_gamma_caps(NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnGetGammaCaps: invalid argument: pArgs is NULL"));
   CHECK(d3d12_dxgi_get_gamma_caps(NULL) == E_INVALIDARG);
   CHECK(d3d12_dxgi_check_present_duration_support(NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnCheckPresentDurationSupport: invalid argument: pArgs "
                       "is NULL"));
   CHECK(d3d12_dxgi_trim_residency_set(NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnTrimResidencySet: invalid argument: pArgs is NULL"));
}

/* ---- 3. 呈现时长：内核的回答经 Escape 0xC42 取返回 ---- */

/* 假 kmod 设备：只要 escape 一项（建设备时 4 次 DEV_QUERY 全 0），0xC42 按 fk 里的
 * 应答回。结构里有 1 MiB 的假映射区，放静态存储。 */
static struct d3d12_fake_kmod pdur_fk;
static struct d3d12_device pdur_dev;

/* 入口经后端表的 kmod_device_get 取内核设备（d3d12_device.h）；本组的表只装这一项，
 * 回设备上挂的那一个（与假后端 tests/d3d12_fake_backend.c 同一做法）。 */
static struct pan_kmod_dev *
pdur_kmod_device_get(struct d3d12_device *dev)
{
   return dev != NULL ? dev->kmod_device : NULL;
}

/* 本文件几份字面初始化的表用不到的子表：全空，表项一个也没有（后端表的五个子表
 * 指针在每份表里都非空）。 */
static const struct d3d12_cmd_backend empty_cmd = { NULL };
static const struct d3d12_shader_backend empty_shader = { NULL };
static const struct d3d12_rt_backend empty_rt = { NULL };
static const struct d3d12_sparse_backend empty_sparse = { NULL };
static const struct d3d12_present_backend empty_present = { NULL };

static const struct d3d12_device_backend pdur_backend = {
   .kmod_device_get = pdur_kmod_device_get,
   .cmd = &empty_cmd,
   .shader = &empty_shader,
   .rt = &empty_rt,
   .sparse = &empty_sparse,
   .present = &empty_present,
};

static void
case_present_duration(void)
{
   /* 开发板实测的三个请求时长与源号（开发板实测） */
   static const UINT32 board_durations[] = {416667u, 417083u, 333333u};
   static const D3DDDI_VIDEO_PRESENT_SOURCE_ID sources[] = {
      0, 1, D3DDDI_ID_UNINITIALIZED};
   static const UINT32 durations[] = {0, 1, 166666, 0xFFFFFFFFu};
   DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT args;
   struct pan_kmod_dev *kdev;
   char expected[200];
   unsigned i;

   d3d12_fake_kmod_init(&pdur_fk);
   kdev = d3d12_fake_kmod_build_dev(&pdur_fk, &pdur_fk.escape_xport);
   CHECK(kdev != NULL);
   memset(&pdur_dev, 0, sizeof(pdur_dev));
   pdur_dev.backend = &pdur_backend;
   pdur_dev.kmod_device = kdev;

   /* a. 内核收下并给出两个最接近值：原样写进两个出参。请求按开发板实测的三个时长
    *    与源号 0 输入。 */
   pdur_fk.present_duration_smaller = 416593;
   pdur_fk.present_duration_larger = 500000;
   pdur_fk.present_duration_reason = 0;
   for (i = 0; i < sizeof(board_durations) / sizeof(board_durations[0]); i++) {
      memset(&args, 0xdd, sizeof(args));
      args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&pdur_dev;
      args.VidPnSourceId = 0;   /* 开发板实测 */
      args.DesiredPresentDuration = board_durations[i];   /* 开发板实测 */
      sink_reset();
      CHECK(d3d12_dxgi_check_present_duration_support(&args) == S_OK);
      CHECK(args.ClosestSmallerDuration == 416593);
      CHECK(args.ClosestLargerDuration == 500000);
      snprintf(expected, sizeof(expected), "VidPnSourceId=0 "
               "DesiredPresentDuration=%u", (unsigned)board_durations[i]);
      CHECK(sink_contains(expected));
      CHECK(sink_contains("ClosestSmallerDuration=416593 "
                          "ClosestLargerDuration=500000"));
      CHECK(sink_contains("reason=ok"));
   }
   CHECK(pdur_fk.present_duration_calls == 3);

   /* b. 内核说本源的链路不支持可变刷新率（原因码 2）：两个回答 0，原因写名字。 */
   pdur_fk.present_duration_smaller = 0;
   pdur_fk.present_duration_larger = 0;
   pdur_fk.present_duration_reason = 2;
   memset(&args, 0xdd, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&pdur_dev;
   args.VidPnSourceId = 0;
   args.DesiredPresentDuration = 416667;
   sink_reset();
   CHECK(d3d12_dxgi_check_present_duration_support(&args) == S_OK);
   CHECK(args.ClosestSmallerDuration == 0);
   CHECK(args.ClosestLargerDuration == 0);
   CHECK(sink_contains("ClosestSmallerDuration=0 ClosestLargerDuration=0"));
   CHECK(sink_contains("reason=target not capable"));

   /* c. Escape 发不出去（运行时回调返回 0xC000000D）：两个回答 0，原因与返回码写出。 */
   pdur_fk.present_duration_nt = 0xC000000Du;
   memset(&args, 0xdd, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&pdur_dev;
   args.VidPnSourceId = 0;
   args.DesiredPresentDuration = 417083;
   sink_reset();
   CHECK(d3d12_dxgi_check_present_duration_support(&args) == S_OK);
   CHECK(args.ClosestSmallerDuration == 0);
   CHECK(args.ClosestLargerDuration == 0);
   CHECK(sink_contains("reason=escape send failed"));
   CHECK(sink_contains("nt=0xc000000d"));

   /* d. 信封被内核拒绝（status 非 0）：同样 0/0，原因分得出来。 */
   pdur_fk.present_duration_nt = 0;
   pdur_fk.present_duration_status = 0xC000000Du;
   memset(&args, 0xdd, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&pdur_dev;
   args.VidPnSourceId = 0;
   args.DesiredPresentDuration = 333333;
   sink_reset();
   CHECK(d3d12_dxgi_check_present_duration_support(&args) == S_OK);
   CHECK(args.ClosestSmallerDuration == 0);
   CHECK(args.ClosestLargerDuration == 0);
   CHECK(sink_contains("reason=escape refused"));
   CHECK(sink_contains("status=0xc000000d"));

   /* e. 设备上没有 kmod 设备：不发 Escape，写原因。 */
   pdur_fk.present_duration_status = 0;
   pdur_dev.kmod_device = NULL;
   memset(&args, 0xdd, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&pdur_dev;
   args.VidPnSourceId = 0;
   args.DesiredPresentDuration = 416667;
   sink_reset();
   CHECK(d3d12_dxgi_check_present_duration_support(&args) == S_OK);
   CHECK(args.ClosestSmallerDuration == 0);
   CHECK(args.ClosestLargerDuration == 0);
   CHECK(sink_contains("reason=no wddm kmod device"));
   pdur_dev.kmod_device = kdev;

   /*    设备没有后端表（kmod 设备挂着也取不到）：同样不发 Escape，写同一个原因。 */
   pdur_dev.backend = NULL;
   memset(&args, 0xdd, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&pdur_dev;
   args.VidPnSourceId = 0;
   args.DesiredPresentDuration = 416667;
   sink_reset();
   CHECK(d3d12_dxgi_check_present_duration_support(&args) == S_OK);
   CHECK(args.ClosestSmallerDuration == 0);
   CHECK(args.ClosestLargerDuration == 0);
   CHECK(sink_contains("reason=no wddm kmod device"));
   pdur_dev.backend = &pdur_backend;

   /* f. 头文件里的特殊取值与表外取值：请求时长 0、1、0xFFFFFFFF 与源号 1、
    *    D3DDDI_ID_UNINITIALIZED 都原样转交（应答由假内核给，路由与 a 相同）。 */
   pdur_fk.present_duration_smaller = 416593;
   pdur_fk.present_duration_larger = 500000;
   for (i = 0; i < sizeof(durations) / sizeof(durations[0]); i++) {
      unsigned s;

      for (s = 0; s < sizeof(sources) / sizeof(sources[0]); s++) {
         memset(&args, 0xdd, sizeof(args));
         args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&pdur_dev;
         args.VidPnSourceId = sources[s];
         args.DesiredPresentDuration = durations[i];
         sink_reset();
         CHECK(d3d12_dxgi_check_present_duration_support(&args) == S_OK);
         CHECK(args.ClosestSmallerDuration == 416593);
         CHECK(args.ClosestLargerDuration == 500000);
         snprintf(expected, sizeof(expected), "VidPnSourceId=%u "
                  "DesiredPresentDuration=%u", (unsigned)sources[s],
                  (unsigned)durations[i]);
         CHECK(sink_contains(expected));
      }
   }
   /* 未初始化源号的取值来自头文件，不是自己设想的值。 */
   CHECK(D3DDDI_ID_UNINITIALIZED == 0xFFFFFFFFu);

   /* g. 日志节奏：前 3 次全写，之后每 256 次一行。 */
   sink_reset();
   for (i = 0; i < 260; i++) {
      memset(&args, 0, sizeof(args));
      args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&pdur_dev;
      args.VidPnSourceId = 0;
      args.DesiredPresentDuration = 416667;
      CHECK(d3d12_dxgi_check_present_duration_support(&args) == S_OK);
   }
   CHECK(sink_count("pfnCheckPresentDurationSupport #1:") == 1);
   CHECK(sink_count("pfnCheckPresentDurationSupport #2:") == 1);
   CHECK(sink_count("pfnCheckPresentDurationSupport #3:") == 1);
   CHECK(sink_count("pfnCheckPresentDurationSupport #4:") == 0);
   CHECK(sink_count("pfnCheckPresentDurationSupport #255:") == 0);
   CHECK(sink_count("pfnCheckPresentDurationSupport #256:") == 1);
   CHECK(sink_count("pfnCheckPresentDurationSupport #") == 4);

   pdur_dev.kmod_device = NULL;
   pan_kmod_dev_destroy(kdev);
}

/* ---- 4. 修剪标志的三个位 ---- */

static void
case_trim_flags(void)
{
   static const UINT32 values[] = {0x0, 0x1, 0x2, 0x4, 0x8, 0x7, 0xFFFFFFFFu};
   DXGI_DDI_ARG_TRIMRESIDENCYSET args;
   char expected[160];
   unsigned i;

   for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
      memset(&args, 0xdd, sizeof(args));
      args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)0x4000;
      args.TrimFlags.Value = values[i];
      args.NumBytesToTrim = (UINT64)i * 4096;
      sink_reset();
      CHECK(d3d12_dxgi_trim_residency_set(&args) == S_OK);
      snprintf(expected, sizeof(expected),
               "TrimFlags=0x%x PeriodicTrim=%u RestartPeriodicTrim=%u "
               "TrimToBudget=%u Reserved=0x%x",
               (unsigned)values[i], (unsigned)(values[i] & 0x1u),
               (unsigned)((values[i] >> 1) & 0x1u),
               (unsigned)((values[i] >> 2) & 0x1u),
               (unsigned)(values[i] >> 3));
      CHECK(sink_contains(expected));
      CHECK(sink_contains("no residency set is tracked by the driver and "
                          "nothing is evicted"));
   }
}

/* ---- 5. 多平面能力 ---- */

/* 多平面能力的两个入口只问内核，要问的适配器由设备后端表的 display_adapter
 * 一项给出。单测把三个 gdi32 入口换成假实现（d3d12_dxgi_set_mpo_kmt_for_test），
 * 后端表换成只有这一项的假后端：
 *   - 显示适配器按开发板实测的两个输出（\\.\DISPLAY1 与 \\.\DISPLAY2）带 2 个显示
 *     源，LUID 由用例给；找不到时返回 E_FAIL；
 *   - 内核能力查询按用例写两个平面数并记下交下去的适配器句柄与源号；
 *   - 导出缺失的用例把 get_caps 留空，调用失败的用例让 get_caps 返回
 *     0xC000000D（STATUS_INVALID_PARAMETER）。 */

struct fake_mpo_state {
   int display_calls;
   int open_calls;
   int close_calls;
   int get_caps_calls;
   HRESULT display_hr;
   LUID display_luid;
   unsigned num_sources;
   NTSTATUS open_nt;
   NTSTATUS get_caps_nt;
   UINT max_planes;
   UINT max_rgb_planes;
   UINT overlay_caps;
   LUID opened_luid;
   D3DKMT_HANDLE opened_adapter;
   D3DKMT_HANDLE closed_adapter;
   D3DKMT_HANDLE queried_adapter;
   D3DDDI_VIDEO_PRESENT_SOURCE_ID queried_source;
};

static struct fake_mpo_state fake_mpo;

static HRESULT
fake_mpo_display_adapter(struct d3d12_device *dev, LUID *out_luid,
                         unsigned *out_num_sources)
{
   (void)dev;
   fake_mpo.display_calls++;
   if (FAILED(fake_mpo.display_hr))
      return fake_mpo.display_hr;
   *out_luid = fake_mpo.display_luid;
   *out_num_sources = fake_mpo.num_sources;
   return S_OK;
}

static NTSTATUS APIENTRY
fake_mpo_open_adapter(D3DKMT_OPENADAPTERFROMLUID *open)
{
   fake_mpo.open_calls++;
   if (open == NULL)
      return (NTSTATUS)0xC000000DL;
   fake_mpo.opened_luid = open->AdapterLuid;
   open->hAdapter = 0x00000123u;
   fake_mpo.opened_adapter = open->hAdapter;
   return fake_mpo.open_nt;
}

static NTSTATUS APIENTRY
fake_mpo_close_adapter(const D3DKMT_CLOSEADAPTER *close)
{
   fake_mpo.close_calls++;
   fake_mpo.closed_adapter = close != NULL ? close->hAdapter : 0;
   return 0;
}

static NTSTATUS APIENTRY
fake_mpo_get_caps(D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS *query)
{
   fake_mpo.get_caps_calls++;
   if (query == NULL)
      return (NTSTATUS)0xC000000DL;
   fake_mpo.queried_adapter = query->hAdapter;
   fake_mpo.queried_source = query->VidPnSourceId;
   query->MaxPlanes = fake_mpo.max_planes;
   query->MaxRGBPlanes = fake_mpo.max_rgb_planes;
   query->MaxYUVPlanes = 0;
   /* 内核的每源能力：0x54 是垂直翻转、拉伸 RGB 与双线性滤波三位，两个倍率是
    * float 8.0 与 1.0（内核文档的取值）。 */
   query->OverlayCaps.Value = fake_mpo.overlay_caps;
   query->MaxStretchFactor = 8.0f;
   query->MaxShrinkFactor = 1.0f;
   return fake_mpo.get_caps_nt;
}

/* 显示适配器带 2 个显示源、LUID 0x2222；内核按开发板的缺省档报 3 个
 * 平面、能力位 0x54。 */
static void
fake_mpo_reset(void)
{
   memset(&fake_mpo, 0, sizeof(fake_mpo));
   fake_mpo.display_hr = S_OK;
   fake_mpo.display_luid.LowPart = 0x2222;
   fake_mpo.num_sources = 2;
   fake_mpo.max_planes = 3;
   fake_mpo.max_rgb_planes = 3;
   fake_mpo.overlay_caps = 0x54;
}

static const struct d3d12_present_backend mpo_present = {
   .display_adapter = fake_mpo_display_adapter,
};
static const struct d3d12_device_backend mpo_backend = {
   .cmd = &empty_cmd,
   .shader = &empty_shader,
   .rt = &empty_rt,
   .sparse = &empty_sparse,
   .present = &mpo_present,
};
/* 没有 display_adapter 一项的后端表（主表与各子表的表项全为空）。 */
static const struct d3d12_present_backend mpo_present_without_item = {
   .display_adapter = NULL,
};
static const struct d3d12_device_backend mpo_backend_without_item = {
   .cmd = &empty_cmd,
   .shader = &empty_shader,
   .rt = &empty_rt,
   .sparse = &empty_sparse,
   .present = &mpo_present_without_item,
};
static struct d3d12_device mpo_dev;

static struct d3d12_dxgi_mpo_kmt fake_mpo_kmt;
static DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS mpo_args;

/* 设备对象只装后端表：两个多平面入口只读它的 display_adapter 一项。 */
static DXGI_DDI_HDEVICE
mpo_device(const struct d3d12_device_backend *backend)
{
   memset(&mpo_dev, 0, sizeof(mpo_dev));
   mpo_dev.backend = backend;
   return (DXGI_DDI_HDEVICE)(UINT_PTR)&mpo_dev;
}

static void
fake_mpo_kmt_full(void)
{
   memset(&fake_mpo_kmt, 0, sizeof(fake_mpo_kmt));
   fake_mpo_kmt.open_adapter = fake_mpo_open_adapter;
   fake_mpo_kmt.close_adapter = fake_mpo_close_adapter;
   fake_mpo_kmt.get_caps = fake_mpo_get_caps;
}

/* 装一次假表并调用一次能力查询，返回入口的返回值。 */
static HRESULT
mpo_caps_call(D3DDDI_VIDEO_PRESENT_SOURCE_ID source)
{
   d3d12_dxgi_set_mpo_kmt_for_test(&fake_mpo_kmt);
   memset(&mpo_args, 0xdd, sizeof(mpo_args));
   mpo_args.hDevice = mpo_device(&mpo_backend);
   mpo_args.VidPnSourceId = source;
   mpo_args.MultiplaneOverlayCaps.MaxPlanes = 0xdead;
   mpo_args.MultiplaneOverlayCaps.NumCapabilityGroups = 0xdead;
   sink_reset();
   return d3d12_dxgi_get_multiplane_overlay_caps(&mpo_args);
}

static void
case_multiplane_caps(void)
{
   /* 两个平面数各取 0、1、3、8、9，逐一核折算：任一项为 0 报 0 个平面，否则取
    * 两者的小值、上限 8，能力组随之报 1 或 0。 */
   static const UINT values[] = {0, 1, 3, 8, 9};
   char expected[192];
   unsigned i;
   unsigned j;

   for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
      for (j = 0; j < sizeof(values) / sizeof(values[0]); j++) {
         UINT planes;
         unsigned min;

         fake_mpo_reset();
         fake_mpo.max_planes = values[i];
         fake_mpo.max_rgb_planes = values[j];
         fake_mpo_kmt_full();
         CHECK(mpo_caps_call(1) == S_OK);

         min = values[i] < values[j] ? values[i] : values[j];
         planes = min > 8 ? 8 : min;
         CHECK(mpo_args.MultiplaneOverlayCaps.MaxPlanes == planes);
         CHECK(mpo_args.MultiplaneOverlayCaps.NumCapabilityGroups ==
               (planes > 0 ? 1u : 0u));
         CHECK(fake_mpo.display_calls == 1);
         CHECK(fake_mpo.get_caps_calls == 1);
         /* 交下去的适配器是后端给出的那一台，源号原样；按 LUID 打开的句柄查完
          * 关掉，不另枚举、不另开别的句柄。 */
         CHECK(fake_mpo.opened_luid.LowPart == 0x2222);
         CHECK(fake_mpo.queried_adapter == fake_mpo.opened_adapter);
         CHECK(fake_mpo.queried_source == 1);
         CHECK(fake_mpo.open_calls == 1);
         CHECK(fake_mpo.close_calls == 1);
         CHECK(fake_mpo.closed_adapter == fake_mpo.opened_adapter);

         snprintf(expected, sizeof(expected),
                  "kernel max_planes=%u max_rgb=%u max_yuv=0 overlay_caps=0x54 "
                  "stretch=8 shrink=1 -> MaxPlanes=%u NumCapabilityGroups=%u "
                  "adapter sources=2 VidPnSourceId=1",
                  (unsigned)values[i], (unsigned)values[j], (unsigned)planes,
                  planes > 0 ? 1u : 0u);
         CHECK(sink_contains(expected));
      }
   }

   /* 取不到导出：get_caps 留空，报 0 个平面，写出缺的导出名与"没有调用内核"；
    * 不去找显示适配器。 */
   fake_mpo_reset();
   fake_mpo_kmt.get_caps = NULL;
   CHECK(mpo_caps_call(0) == S_OK);
   CHECK(mpo_args.MultiplaneOverlayCaps.MaxPlanes == 0);
   CHECK(mpo_args.MultiplaneOverlayCaps.NumCapabilityGroups == 0);
   CHECK(sink_contains("gdi32 export D3DKMTGetMultiPlaneOverlayCaps is "
                       "missing"));
   CHECK(sink_contains("nt=0x00000000, no kernel call"));
   CHECK(fake_mpo.display_calls == 0);

   /* 调用失败：内核返回 STATUS_INVALID_PARAMETER，报 0 个平面并写出 NTSTATUS。 */
   fake_mpo_reset();
   fake_mpo_kmt_full();
   fake_mpo.get_caps_nt = (NTSTATUS)0xC000000DL;
   CHECK(mpo_caps_call(0) == S_OK);
   CHECK(mpo_args.MultiplaneOverlayCaps.MaxPlanes == 0);
   CHECK(mpo_args.MultiplaneOverlayCaps.NumCapabilityGroups == 0);
   CHECK(sink_contains("D3DKMTGetMultiPlaneOverlayCaps failed (nt=0xc000000d"));
   CHECK(fake_mpo.close_calls == 1);
   CHECK(fake_mpo.closed_adapter == fake_mpo.opened_adapter);

   /* 打开适配器失败：报 0 个平面，写出 NTSTATUS 与 LUID，不查询。 */
   fake_mpo_reset();
   fake_mpo.open_nt = (NTSTATUS)0xC0000001L;
   CHECK(mpo_caps_call(0) == S_OK);
   CHECK(mpo_args.MultiplaneOverlayCaps.MaxPlanes == 0);
   CHECK(sink_contains("D3DKMTOpenAdapterFromLuid failed (nt=0xc0000001 "
                       "luid=00000000:00002222"));
   CHECK(fake_mpo.get_caps_calls == 0);

   /* 源号越界：适配器报 2 个源，源 2 与未初始化的源号各一次，都不打开适配器。 */
   fake_mpo_reset();
   CHECK(mpo_caps_call(2) == S_OK);
   CHECK(mpo_args.MultiplaneOverlayCaps.MaxPlanes == 0);
   CHECK(mpo_args.MultiplaneOverlayCaps.NumCapabilityGroups == 0);
   CHECK(sink_contains("VidPnSourceId=2 (field VidPnSourceId) is outside 0 to 1, "
                       "the adapter has 2 display source(s)"));
   CHECK(fake_mpo.open_calls == 0);
   CHECK(fake_mpo.get_caps_calls == 0);

   CHECK(mpo_caps_call(D3DDDI_ID_UNINITIALIZED) == S_OK);
   CHECK(mpo_args.MultiplaneOverlayCaps.MaxPlanes == 0);
   snprintf(expected, sizeof(expected), "VidPnSourceId=%u (field VidPnSourceId) "
            "is outside 0 to 1", (unsigned)D3DDDI_ID_UNINITIALIZED);
   CHECK(sink_contains(expected));
   /* 这一次调用只写一行越界原因（计数在 sink_reset 里清零过）。 */
   CHECK(sink_count("is outside 0 to 1") == 1);
   CHECK(fake_mpo.get_caps_calls == 0);

   /* 找不到本驱动带显示源的适配器：后端返回 E_FAIL，报 0 个平面并写原因。 */
   fake_mpo_reset();
   fake_mpo.display_hr = E_FAIL;
   CHECK(mpo_caps_call(0) == S_OK);
   CHECK(mpo_args.MultiplaneOverlayCaps.MaxPlanes == 0);
   CHECK(sink_contains("no display adapter of this driver (display_adapter "
                       "returned 0x80004005"));
   CHECK(fake_mpo.open_calls == 0);

   /* 设备的后端表没有这一项：报 0 个平面并写出设备句柄。 */
   fake_mpo_reset();
   d3d12_dxgi_set_mpo_kmt_for_test(&fake_mpo_kmt);
   memset(&mpo_args, 0xdd, sizeof(mpo_args));
   mpo_args.hDevice = mpo_device(&mpo_backend_without_item);
   mpo_args.VidPnSourceId = 0;
   sink_reset();
   CHECK(d3d12_dxgi_get_multiplane_overlay_caps(&mpo_args) == S_OK);
   CHECK(mpo_args.MultiplaneOverlayCaps.MaxPlanes == 0);
   CHECK(mpo_args.MultiplaneOverlayCaps.NumCapabilityGroups == 0);
   CHECK(sink_contains("has no device backend with a display_adapter item"));
   CHECK(fake_mpo.display_calls == 0);

   /* 入参为空：写原因返回 E_INVALIDARG，出参一项也不写。 */
   d3d12_dxgi_set_mpo_kmt_for_test(&fake_mpo_kmt);
   CHECK(d3d12_dxgi_get_multiplane_overlay_caps(NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnGetMultiplaneOverlayCaps: invalid argument: pArgs is "
                       "NULL"));
   d3d12_dxgi_set_mpo_kmt_for_test(NULL);
}

/* 装一次假表并调用一次组能力查询。 */
static HRESULT
mpo_group_call(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS *group,
               D3DDDI_VIDEO_PRESENT_SOURCE_ID source, UINT group_index)
{
   d3d12_dxgi_set_mpo_kmt_for_test(&fake_mpo_kmt);
   memset(group, 0xdd, sizeof(*group));
   group->hDevice = mpo_device(&mpo_backend);
   group->VidPnSourceId = source;
   group->GroupIndex = group_index;
   sink_reset();
   return d3d12_dxgi_get_multiplane_overlay_group_caps(group);
}

static void
case_multiplane_group_and_color_space(void)
{
   DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS group;
   DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT cs;
   unsigned v;

   /* 组 0：与能力查询同一次内核查询。内核按缺省档报 3 个平面、能力位 0x54、
    * 两个倍率 8.0 与 1.0；组 0 报 3 个平面、倍率原值，能力位换成垂直翻转 0x2、
    * 双线性滤波 0x80 与 RGB 0x20，即 0xA2；立体能力 0。 */
   fake_mpo_reset();
   fake_mpo_kmt_full();
   CHECK(mpo_group_call(&group, 1, 0) == S_OK);
   CHECK(group.MultiplaneOverlayGroupCaps.NumPlanes == 3);
   CHECK(group.MultiplaneOverlayGroupCaps.MaxStretchFactor == 8.0f);
   CHECK(group.MultiplaneOverlayGroupCaps.MaxShrinkFactor == 1.0f);
   CHECK(group.MultiplaneOverlayGroupCaps.OverlayCaps == 0xA2u);
   CHECK(group.MultiplaneOverlayGroupCaps.StereoCaps == 0);
   CHECK(fake_mpo.get_caps_calls == 1);
   CHECK(fake_mpo.queried_source == 1);
   CHECK(fake_mpo.close_calls == 1);
   CHECK(sink_contains("pfnGetMultiplaneOverlayGroupCaps: kernel "
                       "overlay_caps=0x54 stretch=8 shrink=1 -> GroupIndex=0 "
                       "NumPlanes=3 OverlayCaps=0xa2 StereoCaps=0x0 "
                       "VidPnSourceId=1"));

   /* 平面数的折算与能力查询相同：MaxRGBPlanes 1 时组 0 报 1 个平面。 */
   fake_mpo_reset();
   fake_mpo.max_rgb_planes = 1;
   CHECK(mpo_group_call(&group, 0, 0) == S_OK);
   CHECK(group.MultiplaneOverlayGroupCaps.NumPlanes == 1);

   /* 组号越界：只有组 0，组 1 与表外的 0xFFFFFFFF 五项写 0 并写原因。 */
   fake_mpo_reset();
   CHECK(mpo_group_call(&group, 1, 1) == S_OK);
   CHECK(group.MultiplaneOverlayGroupCaps.NumPlanes == 0);
   CHECK(group.MultiplaneOverlayGroupCaps.MaxStretchFactor == 0.0f);
   CHECK(group.MultiplaneOverlayGroupCaps.MaxShrinkFactor == 0.0f);
   CHECK(group.MultiplaneOverlayGroupCaps.OverlayCaps == 0);
   CHECK(group.MultiplaneOverlayGroupCaps.StereoCaps == 0);
   CHECK(sink_contains("GroupIndex=1 (field GroupIndex) is not below "
                       "NumCapabilityGroups=1"));
   CHECK(mpo_group_call(&group, 1, 0xFFFFFFFFu) == S_OK);
   CHECK(group.MultiplaneOverlayGroupCaps.NumPlanes == 0);

   /* 内核报 0 个平面（档位表的池不可用）：没有能力组，五项写 0 并写原因。 */
   fake_mpo_reset();
   fake_mpo.max_planes = 0;
   fake_mpo.max_rgb_planes = 0;
   CHECK(mpo_group_call(&group, 0, 0) == S_OK);
   CHECK(group.MultiplaneOverlayGroupCaps.NumPlanes == 0);
   CHECK(group.MultiplaneOverlayGroupCaps.OverlayCaps == 0);
   CHECK(sink_contains("the kernel reports max_planes=0 max_rgb=0, so there is "
                       "no capability group"));

   /* 内核查询失败：五项写 0，原因由内核查询那一行写出。 */
   fake_mpo_reset();
   fake_mpo.get_caps_nt = (NTSTATUS)0xC000000DL;
   CHECK(mpo_group_call(&group, 0, 0) == S_OK);
   CHECK(group.MultiplaneOverlayGroupCaps.NumPlanes == 0);
   CHECK(sink_contains("pfnGetMultiplaneOverlayGroupCaps: reporting 0 planes: "
                       "D3DKMTGetMultiPlaneOverlayCaps failed (nt=0xc000000d"));
   d3d12_dxgi_set_mpo_kmt_for_test(NULL);

   CHECK(d3d12_dxgi_get_multiplane_overlay_group_caps(NULL) == E_INVALIDARG);

   /* 颜色空间核对：DXGI_COLOR_SPACE_TYPE 的每个取值（0～24 与 CUSTOM）都返回
    * Supported=FALSE，原因只写第一次。 */
   sink_reset();
   for (v = 0; v <= 24; v++) {
      memset(&cs, 0xdd, sizeof(cs));
      cs.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)0x7100;
      cs.VidPnSourceId = 1;
      cs.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      cs.ColorSpace = (D3DDDI_COLOR_SPACE_TYPE)v;
      CHECK(d3d12_dxgi_check_multiplane_overlay_color_space_support(&cs) == S_OK);
      CHECK(cs.Supported == FALSE);
   }
   memset(&cs, 0xdd, sizeof(cs));
   cs.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)0x7100;
   cs.VidPnSourceId = 1;
   cs.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
   cs.ColorSpace = (D3DDDI_COLOR_SPACE_TYPE)DXGI_COLOR_SPACE_CUSTOM;
   CHECK(d3d12_dxgi_check_multiplane_overlay_color_space_support(&cs) == S_OK);
   CHECK(cs.Supported == FALSE);
   CHECK(sink_count("pfnCheckMultiplaneOverlayColorSpaceSupport: unsupported:") ==
         1);
   CHECK(sink_contains("has no color space query and this driver has no color "
                       "space conversion"));
   CHECK(d3d12_dxgi_check_multiplane_overlay_color_space_support(NULL) ==
         E_INVALIDARG);
   /* 头文件里未定与表外取值各一个：保留值 4 与 CUSTOM。 */
   CHECK((unsigned)DXGI_COLOR_SPACE_RESERVED == 4);
   CHECK((unsigned)DXGI_COLOR_SPACE_CUSTOM == 0xFFFFFFFFu);
}

/* 本组的入口在文件末尾：建设备与堆之后运行几组用例。 */
static void
case_display_mode_priority_residency(void);
static void
case_offer_reclaim(void);
static void
case_unsupported(void);

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);

   case_tables();
   case_null_outputs();
   case_present_duration();
   case_trim_flags();
   case_multiplane_caps();
   case_multiplane_group_and_color_space();
   case_display_mode_priority_residency();
   case_offer_reclaim();
   case_unsupported();

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_dxgi_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}

/* ---- 显示模式、优先级与驻留 ---------------------------------------------- */

/* 这三个入口要解引用设备对象取内核回调表，并读资源所在堆的核心层分配句柄。本
 * 目标只链前端库（meson.build 的 D12-PRES-DXGI），假运行时与假后端不在里面，因此
 * 设备对象、核心层回调与后端表都由本文件自备：
 *   - 设备对象是一只清零的 struct d3d12_device，只填三项用到的字段：运行时设备
 *     句柄、两张回调表与后端表；
 *   - 三项内核回调记录交下去的参数并写预设的回答；
 *   - 核心层只给建拆分配两项，够建一只普通堆；
 *   - 后端只给导入与释放内存两项，够建出带核心层分配句柄的堆。
 *
 * 资源对象按真实取值手工填好：可显示计划由纯函数 d3d12_displayable_plan 按开发板
 * 实测的交换链缓冲描述算出（堆 Flags=0x36 含 PRIMARY、资源 64×64 的 B8G8R8A8、
 * Layout=ROW_MAJOR、Flags=0x11），分配句柄取自真建出的堆。三项读到的判定、计划
 * 与句柄都是驱动里同一批函数算出来的值。 */

/* 假运行时交回的分配句柄，与 D3D 用户态驱动在开发板上打出的值相同。 */
#define TEST_HALLOCATION 0x40000740u

struct recorded_display_mode {
   int called;
   HANDLE runtime_device;
   D3DKMT_HANDLE allocation;
   UINT private_format_attribute;
};

struct recorded_priority {
   int called;
   HANDLE runtime_device;
   HANDLE resource;
   UINT num_allocations;
   D3DKMT_HANDLE allocation;
   UINT priority;
};

struct recorded_residency {
   int called; /* 累计调用次数 */
   HANDLE runtime_device;
   HANDLE resource;
   UINT num_allocations;
   D3DKMT_HANDLE allocation;
};

/* 让出与收回交到核心层的参数：分配数组按交下去的次序记，最多的用例是 3 个对象
 * 去重成 2 个分配。 */
#define TEST_MAX_ALLOCATIONS 8

struct recorded_offer {
   int called;
   HANDLE runtime_device;
   UINT num_allocations;
   D3DKMT_HANDLE allocations[TEST_MAX_ALLOCATIONS];
   UINT priority;
};

struct recorded_reclaim {
   int called;
   HANDLE runtime_device;
   int resources_present;
   UINT num_allocations;
   D3DKMT_HANDLE allocations[TEST_MAX_ALLOCATIONS];
   int discarded_present;
};

static struct recorded_display_mode rec_mode;
static struct recorded_priority rec_priority;
static struct recorded_residency rec_residency;
static struct recorded_offer rec_offer;
static struct recorded_reclaim rec_reclaim;
static HRESULT mode_hr;         /* pfnSetDisplayModeCb 的预设返回值 */
static HRESULT priority_hr;     /* pfnSetPriorityCb 的预设返回值 */
static HRESULT residency_hr;    /* pfnQueryResidencyCb 的预设返回值 */
static HRESULT offer_hr;        /* pfnOfferAllocationsCb 的预设返回值 */
static HRESULT reclaim_hr;      /* pfnReclaimAllocationsCb 的预设返回值 */
static D3DDDI_RESIDENCYSTATUS residency_answer; /* 预设的驻留回答 */
static BOOL reclaim_answers[TEST_MAX_ALLOCATIONS]; /* 预设的逐分配丢弃结果 */
static int reclaim2_calls;  /* 核心层 pfnReclaimAllocations2Cb 的调用次数 */
static int memory_offer_calls;                     /* 后端让出入口的调用次数 */
static int memory_reclaim_calls;                   /* 后端收回入口的调用次数 */
static HRESULT memory_offer_hr;
static HRESULT memory_reclaim_hr;

static HRESULT APIENTRY CALLBACK
record_set_display_mode_cb(HANDLE hDevice, D3DDDICB_SETDISPLAYMODE *args)
{
   memset(&rec_mode, 0, sizeof(rec_mode));
   rec_mode.called = 1;
   rec_mode.runtime_device = hDevice;
   if (args != NULL) {
      rec_mode.allocation = args->hPrimaryAllocation;
      rec_mode.private_format_attribute = args->PrivateDriverFormatAttribute;
      /* 回调按出参写回一个可分辨的值：驱动必须在调用之前清零这一项。 */
      args->PrivateDriverFormatAttribute = 0x5a5a;
   }
   return mode_hr;
}

static HRESULT APIENTRY CALLBACK
record_set_priority_cb(HANDLE hDevice, D3DDDICB_SETPRIORITY *args)
{
   memset(&rec_priority, 0, sizeof(rec_priority));
   rec_priority.called = 1;
   rec_priority.runtime_device = hDevice;
   if (args != NULL) {
      rec_priority.resource = args->hResource;
      rec_priority.num_allocations = args->NumAllocations;
      if (args->NumAllocations > 0 && args->HandleList != NULL)
         rec_priority.allocation = args->HandleList[0];
      if (args->NumAllocations > 0 && args->pPriorities != NULL)
         rec_priority.priority = args->pPriorities[0];
   }
   return priority_hr;
}

static HRESULT APIENTRY CALLBACK
record_query_residency_cb(HANDLE hDevice, CONST D3DDDICB_QUERYRESIDENCY *args)
{
   int calls = rec_residency.called;

   memset(&rec_residency, 0, sizeof(rec_residency));
   rec_residency.called = calls + 1;
   rec_residency.runtime_device = hDevice;
   if (args != NULL) {
      rec_residency.resource = args->hResource;
      rec_residency.num_allocations = args->NumAllocations;
      if (args->NumAllocations > 0 && args->HandleList != NULL)
         rec_residency.allocation = args->HandleList[0];
      if (args->NumAllocations > 0 && args->pResidencyStatus != NULL)
         args->pResidencyStatus[0] = residency_answer;
   }
   return residency_hr;
}

/* 核心层 pfnOfferAllocationsCb：返回预设值，记录分配数组与优先级。让出没有分页
 * 队列与输出。 */
static HRESULT APIENTRY CALLBACK
record_offer_allocations_cb(D3D12DDI_HRTDEVICE hRTDevice,
                            const D3D12DDICB_OFFERALLOCATIONS *args)
{
   UINT i;

   memset(&rec_offer, 0, sizeof(rec_offer));
   rec_offer.called = 1;
   rec_offer.runtime_device = hRTDevice.handle;
   if (args == NULL)
      return offer_hr;
   rec_offer.num_allocations = args->NumAllocations;
   for (i = 0; i < args->NumAllocations &&
               i < TEST_MAX_ALLOCATIONS; i++) {
      if (args->HandleList != NULL)
         rec_offer.allocations[i] = args->HandleList[i];
   }
   rec_offer.priority = (UINT)args->Priority;
   return offer_hr;
}

/* 内核回调表的 pfnReclaimAllocationsCb（同步、没有分页队列）：返回预设值，记录
 * 分配数组、资源数组与结果数组是否为空；成功时按预设数组写每个分配的丢弃结果，
 * 失败（含 E_PENDING）时不写。 */
static HRESULT APIENTRY CALLBACK
record_reclaim_allocations_cb(HANDLE hDevice,
                              CONST D3DDDICB_RECLAIMALLOCATIONS *args)
{
   UINT i;

   memset(&rec_reclaim, 0, sizeof(rec_reclaim));
   rec_reclaim.called = 1;
   rec_reclaim.runtime_device = hDevice;
   if (args == NULL)
      return reclaim_hr;
   rec_reclaim.num_allocations = args->NumAllocations;
   rec_reclaim.resources_present = args->pResources != NULL;
   rec_reclaim.discarded_present = args->pDiscarded != NULL;
   for (i = 0; i < args->NumAllocations &&
               i < TEST_MAX_ALLOCATIONS; i++) {
      if (args->HandleList != NULL)
         rec_reclaim.allocations[i] = args->HandleList[i];
   }
   if (SUCCEEDED(reclaim_hr)) {
      for (i = 0; i < args->NumAllocations &&
                  i < TEST_MAX_ALLOCATIONS; i++) {
         if (args->pDiscarded != NULL)
            args->pDiscarded[i] = reclaim_answers[i];
      }
   }
   return reclaim_hr;
}

/* 核心层 pfnReclaimAllocations2Cb：DXGI 的收回不应经过它（它要分页队列，DXGI
 * 没有），只计数，用例核对次数为 0。 */
static HRESULT APIENTRY CALLBACK
record_reclaim_allocations2_cb(D3D12DDI_HRTDEVICE hRTDevice,
                               D3D12DDI_HRTPAGINGQUEUE hRTQueue,
                               D3D12DDICB_RECLAIMALLOCATIONS2 *args)
{
   (void)hRTDevice;
   (void)hRTQueue;
   (void)args;
   reclaim2_calls++;
   return S_OK;
}

/* 核心层建拆分配：建时按调用序号写回可分辨的分配句柄（第一只 0x40000740，其后
 * 每只加 0x10），拆时只计数。序号不随 create_heap 的计数复位，几只堆的分配句柄
 * 因此互不相同，去重与顺序在用例里看得出来。 */
static int allocate_calls;
static int deallocate_calls;
static unsigned allocation_serial;

static HRESULT APIENTRY CALLBACK
test_allocate_cb(D3D12DDI_HRTDEVICE hRTDevice,
                 D3D12DDICB_ALLOCATE_0022 *args)
{
   (void)hRTDevice;
   allocate_calls++;
   if (args == NULL || args->NumAllocations != 1 || args->pAllocationInfo == NULL)
      return E_INVALIDARG;
   allocation_serial++;
   args->pAllocationInfo[0].hAllocation =
      TEST_HALLOCATION + 0x10u * (allocation_serial - 1);
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
test_deallocate_cb(D3D12DDI_HRTDEVICE hRTDevice,
                   CONST D3D12DDICB_DEALLOCATE_0022 *args)
{
   (void)hRTDevice;
   (void)args;
   deallocate_calls++;
   return S_OK;
}

/* 后端的导入与释放：交回一块可分辨的内存对象，分配仍归本模块（owned 为假），
 * 拆除堆时经 pfnDeallocateCb 收回。 */
static int memory_free_calls;

static HRESULT
test_memory_import(struct d3d12_device *dev, uint32_t h_allocation,
                   void *h_rt_resource, uint64_t size, uint64_t va_alignment,
                   uint32_t vk_memory_properties, bool runtime_residency,
                   void **out_memory, uint64_t *out_address,
                   bool *out_allocation_owned)
{
   (void)dev;
   (void)h_allocation;
   (void)h_rt_resource;
   (void)size;
   (void)va_alignment;
   (void)vk_memory_properties;
   (void)runtime_residency;
   *out_memory = (void *)(UINT_PTR)0x70000000;
   *out_address = 0x70000000;
   *out_allocation_owned = false;
   return S_OK;
}

static void
test_memory_free(struct d3d12_device *dev, void *memory)
{
   (void)dev;
   (void)memory;
   memory_free_calls++;
}

/* 后端的让出与收回：只计数并返回预设值。让出回答"这次不是刚让出的"，收回时堆的
 * 已让出位由 d3d12_residency.c 清。 */
static HRESULT
test_memory_offer(struct d3d12_device *dev, void *memory,
                  bool *out_newly_offered)
{
   (void)dev;
   (void)memory;
   memory_offer_calls++;
   *out_newly_offered = false;
   return memory_offer_hr;
}

static HRESULT
test_memory_reclaim(struct d3d12_device *dev, void *memory)
{
   (void)dev;
   (void)memory;
   memory_reclaim_calls++;
   return memory_reclaim_hr;
}

static const struct d3d12_device_backend test_backend = {
   .memory_import = test_memory_import,
   .memory_free = test_memory_free,
   .memory_offer = test_memory_offer,
   .memory_reclaim = test_memory_reclaim,
   .cmd = &empty_cmd,
   .shader = &empty_shader,
   .rt = &empty_rt,
   .sparse = &empty_sparse,
   .present = &empty_present,
};

/* 设备对象与堆的私有内存：堆对象就构造在 heap_mem(_b、_c) 里。让出与收回那组
 * 另建两只堆，两只的分配句柄互不相同。 */
static struct d3d12_device dev_mem;
static unsigned char heap_mem[1024];
static unsigned char heap_mem_b[1024];
static unsigned char heap_mem_c[1024];
static D3D12DDI_HHEAP test_hHeap;
static D3D12DDI_HHEAP test_hHeapB;
static D3D12DDI_HHEAP test_hHeapC;

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static void
setup_device(void)
{
   memset(&dev_mem, 0, sizeof(dev_mem));
   dev_mem.hRTDevice.handle = (HANDLE)(UINT_PTR)0x20202020;
   dev_mem.kt_callbacks.pfnSetDisplayModeCb = record_set_display_mode_cb;
   dev_mem.kt_callbacks.pfnSetPriorityCb = record_set_priority_cb;
   dev_mem.kt_callbacks.pfnQueryResidencyCb = record_query_residency_cb;
   dev_mem.um_callbacks.pfnAllocateCb = test_allocate_cb;
   dev_mem.um_callbacks.pfnDeallocateCb = test_deallocate_cb;
   dev_mem.um_callbacks.pfnOfferAllocationsCb = record_offer_allocations_cb;
   dev_mem.kt_callbacks.pfnReclaimAllocationsCb = record_reclaim_allocations_cb;
   dev_mem.um_callbacks.pfnReclaimAllocations2Cb =
      record_reclaim_allocations2_cb;
   dev_mem.backend = &test_backend;

   /* 让出与收回的预设值：回调与后端都成功，收回的丢弃结果按用例改。 */
   offer_hr = S_OK;
   reclaim_hr = S_OK;
   reclaim2_calls = 0;
   memory_offer_hr = S_OK;
   memory_reclaim_hr = S_OK;
   memory_offer_calls = 0;
   memory_reclaim_calls = 0;
}

/* 开发板实测的交换链缓冲堆描述：Flags=0x36 含 PRIMARY（0x10）。 */
static void
board_heap_desc(D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->ByteSize = 65536;
   desc->Alignment = 65536;
   desc->MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc->CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc->Flags = (D3D12DDI_HEAP_FLAGS)0x36;
   desc->CreationNodeMask = 1;
   desc->VisibleNodeMask = 1;
}

/* 普通堆：不带 PRIMARY，建出的那一条分配照样有核心层句柄。 */
static void
plain_heap_desc(D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   board_heap_desc(desc);
   desc->Flags = (D3D12DDI_HEAP_FLAGS)0x26;
}

/* 开发板实测的交换链缓冲资源描述：二维、单 mip、单层、单采样、Layout=ROW_MAJOR、
 * Flags=0x11。宽高取 64：计划的两种布局行距都是 256。 */
static void
board_resource_desc(D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc->Width = 64;
   desc->Height = 64;
   desc->DepthOrArraySize = 1;
   desc->MipLevels = 1;
   desc->Format = (DXGI_FORMAT)D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM;
   desc->SampleDesc.Count = 1;
   desc->Layout = D3D12DDI_TL_ROW_MAJOR;
   desc->Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x11;
}

/* 建一只普通堆：core layer 与后端各两步，建成之后分配句柄取自它。mem 是堆对象的
 * 私有内存，rt_handle 是运行时交下来的堆资源句柄（与开发板上交下来的同一形状：
 * 非零）。 */
static D3D12DDI_HHEAP
create_plain_heap(unsigned char *mem, void *rt_handle)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HHEAP hHeap;

   CHECK(d3d12_heap_private_size() <= 1024);
   memset(mem, 0, 1024);
   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   hHeap.pDrvPrivate = mem;
   hRTHeap.handle = rt_handle;

   plain_heap_desc(&desc);
   allocate_calls = 0;
   deallocate_calls = 0;
   memory_free_calls = 0;
   CHECK(d3d12_heap_create(make_device(), hHeap, hRTHeap, &desc) == S_OK);
   CHECK(allocate_calls == 1);
   return hHeap;
}

/* 显示模式、优先级与驻留那组用的堆，分配句柄取开发板实测的 0x40000740。 */
static void
create_heap(void)
{
   test_hHeap = create_plain_heap(heap_mem, (void *)0x40000741);
   CHECK(d3d12_heap_allocation((const struct d3d12_heap *)heap_mem) ==
         TEST_HALLOCATION);
}

static void
destroy_heap(void)
{
   d3d12_heap_destroy(make_device(), test_hHeap);
   CHECK(deallocate_calls == 1);
   CHECK(memory_free_calls == 1);
}

/* 拆一只不是第一只的堆：同样是核心层与后端各一步。 */
static void
destroy_plain_heap(D3D12DDI_HHEAP hHeap)
{
   deallocate_calls = 0;
   memory_free_calls = 0;
   d3d12_heap_destroy(make_device(), hHeap);
   CHECK(deallocate_calls == 1);
   CHECK(memory_free_calls == 1);
}

/* 一只手工填好的资源对象：建出的二维纹理，所在堆由调用方给（heap 为 NULL 时没有
 * 堆，即没有分配句柄）。displayable 为真时按同一份开发板实测描述算可显示计划填
 * 进去。 */
static void
fill_resource_in_heap(struct d3d12_resource *resource, void *heap,
                      int displayable)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;

   memset(resource, 0, sizeof(*resource));
   resource->type = D3D12DDI_RT_TEXTURE2D;
   resource->size = 65536;
   resource->heap = (struct d3d12_heap *)heap;
   resource->texture.image = (void *)(UINT_PTR)0x71000000;
   resource->texture.format = DXGI_FORMAT_B8G8R8A8_UNORM;
   if (displayable) {
      board_heap_desc(&heap_desc);
      board_resource_desc(&resource_desc);
      resource->texture.displayable =
         d3d12_displayable_plan(&heap_desc, &resource_desc,
                                D3D12_DISPLAYABLE_MODE_SEG2);
   }
}

/* 上面那只堆上的资源；with_heap 为假时没有堆。 */
static void
fill_resource(struct d3d12_resource *resource, int displayable, int with_heap)
{
   fill_resource_in_heap(resource, with_heap ? heap_mem : NULL, displayable);
}

/* ---- 显示模式 ------------------------------------------------------------ */

/* 判定表的每个取值各一次：拒绝的码与通过的分配句柄。 */
static void
case_display_mode_check_table(void)
{
   struct d3d12_present_display_mode_check check;

   check = d3d12_present_display_mode_check(0, false, false, false, 0);
   CHECK(check.reason == D3D12_PRESENT_DISPLAY_MODE_REJECT_NULL_RESOURCE);
   CHECK(check.hr == E_INVALIDARG);
   CHECK(check.allocation == 0);
   check = d3d12_present_display_mode_check(0, true, false, false, 0);
   CHECK(check.reason == D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_CREATED);
   CHECK(check.hr == E_INVALIDARG);
   check = d3d12_present_display_mode_check(0, true, true, false, TEST_HALLOCATION);
   CHECK(check.reason == D3D12_PRESENT_DISPLAY_MODE_REJECT_NOT_DISPLAYABLE);
   CHECK(check.hr == DXGI_DDI_ERR_UNSUPPORTED);
   check = d3d12_present_display_mode_check(0, true, true, true, 0);
   CHECK(check.reason == D3D12_PRESENT_DISPLAY_MODE_REJECT_NO_ALLOCATION);
   CHECK(check.hr == DXGI_DDI_ERR_UNSUPPORTED);
   check = d3d12_present_display_mode_check(1, true, true, true,
                                            TEST_HALLOCATION);
   CHECK(check.reason == D3D12_PRESENT_DISPLAY_MODE_REJECT_SUBRESOURCE);
   CHECK(check.hr == DXGI_DDI_ERR_UNSUPPORTED);
   /* 子资源越界的取值：头文件的数组层最大 0xFFFF 一类值不改变判定。 */
   check = d3d12_present_display_mode_check(0xFFFFFFFFu, true, true, true,
                                            TEST_HALLOCATION);
   CHECK(check.reason == D3D12_PRESENT_DISPLAY_MODE_REJECT_SUBRESOURCE);
   check = d3d12_present_display_mode_check(0, true, true, true,
                                            TEST_HALLOCATION);
   CHECK(check.reason == D3D12_PRESENT_DISPLAY_MODE_OK);
   CHECK(check.hr == S_OK);
   CHECK(check.allocation == TEST_HALLOCATION);

   CHECK(strcmp(d3d12_present_display_mode_reason_name(
                   D3D12_PRESENT_DISPLAY_MODE_REJECT_SUBRESOURCE),
                "sub-resource index is not 0") == 0);
}

/* 可显示资源的子资源 0 与 1、不能显示资源的纹理、资源为空、资源没有建出、
 * 可显示资源没有分配、回调为空与回调失败的两个取值。 */
static void
case_display_mode(void)
{
   static struct d3d12_resource zeroed;
   static struct d3d12_resource sw;
   static struct d3d12_resource plain;
   static struct d3d12_resource orphan;
   PFND3DDDI_SETDISPLAYMODECB saved_cb;
   DXGI_DDI_ARG_SETDISPLAYMODE args;

   case_display_mode_check_table();

   fill_resource(&sw, 1, 1);
   fill_resource(&plain, 0, 1);
   fill_resource(&orphan, 1, 0);
   memset(&zeroed, 0, sizeof(zeroed));

   /* 可显示资源：分配句柄取自所在堆。 */
   CHECK(d3d12_texture_displayable_plan(&sw) != NULL);
   CHECK(d3d12_resource_allocation(&sw) == TEST_HALLOCATION);
   CHECK(d3d12_texture_displayable_plan(&plain) == NULL);

   memset(&args, 0, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   args.hResource = (DXGI_DDI_HRESOURCE)(UINT_PTR)&sw;
   args.SubResourceIndex = 0;

   memset(&rec_mode, 0, sizeof(rec_mode));
   mode_hr = S_OK;
   sink_reset();
   CHECK(d3d12_dxgi_set_display_mode(&args) == S_OK);
   CHECK(rec_mode.called == 1);
   CHECK(rec_mode.runtime_device == dev_mem.hRTDevice.handle);
   CHECK(rec_mode.allocation == TEST_HALLOCATION);
   /* 出参先清零：回调看到的 PrivateDriverFormatAttribute 是 0。 */
   CHECK(rec_mode.private_format_attribute == 0);
   CHECK(sink_contains("pfnSetDisplayMode: resource"));
   CHECK(sink_contains("is set for scanning"));
   CHECK(sink_contains("hPrimaryAllocation=0x40000740"));

   /* 子资源 1：一个资源只有一条分配，拒绝且不调回调。 */
   rec_mode.called = 0;
   args.SubResourceIndex = 1;
   sink_reset();
   CHECK(d3d12_dxgi_set_display_mode(&args) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(rec_mode.called == 0);
   CHECK(sink_contains("SubResourceIndex=1 (field SubResourceIndex)"));
   CHECK(sink_contains("only 0 can be scanned"));
   args.SubResourceIndex = 0;

   /* 不能显示资源的纹理：建出了，但没有可扫描的分配。 */
   rec_mode.called = 0;
   args.hResource = (DXGI_DDI_HRESOURCE)(UINT_PTR)&plain;
   sink_reset();
   CHECK(d3d12_dxgi_set_display_mode(&args) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(rec_mode.called == 0);
   CHECK(sink_contains("is not a displayable resource"));
   CHECK(sink_contains("heap Flags=0x26"));

   /* 资源为空。 */
   args.hResource = 0;
   sink_reset();
   CHECK(d3d12_dxgi_set_display_mode(&args) == E_INVALIDARG);
   CHECK(sink_contains("hResource is NULL (field hResource)"));

   /* 资源没有建出（私有内存全零）。 */
   args.hResource = (DXGI_DDI_HRESOURCE)(UINT_PTR)&zeroed;
   sink_reset();
   CHECK(d3d12_dxgi_set_display_mode(&args) == E_INVALIDARG);
   CHECK(sink_contains("is not a created resource (field ResourceType=0)"));

   /* 可显示资源但所在堆没有分配。 */
   args.hResource = (DXGI_DDI_HRESOURCE)(UINT_PTR)&orphan;
   sink_reset();
   CHECK(d3d12_dxgi_set_display_mode(&args) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_contains("has no allocation handle (field hAllocation=0)"));

   /* 入参为空与设备句柄为空。 */
   CHECK(d3d12_dxgi_set_display_mode(NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnSetDisplayMode: invalid argument: pArgs is NULL"));
   args.hDevice = 0;
   CHECK(d3d12_dxgi_set_display_mode(&args) == E_INVALIDARG);
   CHECK(sink_contains("pfnSetDisplayMode: invalid argument: hDevice is NULL"));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   args.hResource = (DXGI_DDI_HRESOURCE)(UINT_PTR)&sw;

   /* 运行时没有给回调：写原因、不崩，回"不支持"。 */
   saved_cb = dev_mem.kt_callbacks.pfnSetDisplayModeCb;
   dev_mem.kt_callbacks.pfnSetDisplayModeCb = NULL;
   sink_reset();
   CHECK(d3d12_dxgi_set_display_mode(&args) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_contains("provides no pfnSetDisplayModeCb"));
   dev_mem.kt_callbacks.pfnSetDisplayModeCb = saved_cb;

   /* 回调失败：原样返回它的 HRESULT，并写一行。 */
   sink_reset();
   mode_hr = E_INVALIDARG;
   CHECK(d3d12_dxgi_set_display_mode(&args) == E_INVALIDARG);
   CHECK(sink_contains("callback HRESULT 0x80070057 is returned as is"));
   /* STATUS_GRAPHICS_INVALID_DRIVER_MODEL：内核一侧可能交回的非 HRESULT 码。 */
   mode_hr = (HRESULT)0xC01E0004;
   CHECK(d3d12_dxgi_set_display_mode(&args) == (HRESULT)0xC01E0004);
   CHECK(sink_contains("callback HRESULT 0xc01e0004 is returned as is"));
   mode_hr = S_OK;
}

/* ---- 资源优先级 ---------------------------------------------------------- */

/* DXGI_RESOURCE_PRIORITY_* 的五档（与 D3DDDI_ALLOCATIONPRIORITY_* 同值）、0 与
 * 0xFFFFFFFF 都原样交给回调，另核资源为空、没有分配、回调为空与回调失败。 */
static void
case_priority(void)
{
   static const UINT values[] = {
      DXGI_RESOURCE_PRIORITY_MINIMUM, DXGI_RESOURCE_PRIORITY_LOW,
      DXGI_RESOURCE_PRIORITY_NORMAL, DXGI_RESOURCE_PRIORITY_HIGH,
      DXGI_RESOURCE_PRIORITY_MAXIMUM, 0, 0xFFFFFFFFu,
   };
   static struct d3d12_resource sw;
   static struct d3d12_resource plain;
   static struct d3d12_resource orphan;
   PFND3DDDI_SETPRIORITYCB saved_cb;
   DXGI_DDI_ARG_SETRESOURCEPRIORITY args;
   unsigned i;

   fill_resource(&sw, 1, 1);
   fill_resource(&plain, 0, 1);
   fill_resource(&orphan, 1, 0);

   memset(&args, 0, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   args.hResource = (DXGI_DDI_HRESOURCE)(UINT_PTR)&sw;

   /* 两组常量逐值相同，原样转交的依据。 */
   CHECK(DXGI_RESOURCE_PRIORITY_MINIMUM == D3DDDI_ALLOCATIONPRIORITY_MINIMUM);
   CHECK(DXGI_RESOURCE_PRIORITY_LOW == D3DDDI_ALLOCATIONPRIORITY_LOW);
   CHECK(DXGI_RESOURCE_PRIORITY_NORMAL == D3DDDI_ALLOCATIONPRIORITY_NORMAL);
   CHECK(DXGI_RESOURCE_PRIORITY_HIGH == D3DDDI_ALLOCATIONPRIORITY_HIGH);
   CHECK(DXGI_RESOURCE_PRIORITY_MAXIMUM == D3DDDI_ALLOCATIONPRIORITY_MAXIMUM);

   for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
      memset(&rec_priority, 0, sizeof(rec_priority));
      priority_hr = S_OK;
      args.Priority = values[i];
      sink_reset();
      CHECK(d3d12_dxgi_set_resource_priority(&args) == S_OK);
      CHECK(rec_priority.called == 1);
      CHECK(rec_priority.runtime_device == dev_mem.hRTDevice.handle);
      /* hResource 为空时回调才看句柄表，表里只有一个分配。 */
      CHECK(rec_priority.resource == NULL);
      CHECK(rec_priority.num_allocations == 1);
      CHECK(rec_priority.allocation == TEST_HALLOCATION);
      CHECK(rec_priority.priority == values[i]);
      CHECK(sink_contains("pfnSetResourcePriority: resource"));
   }
   /* 0xFFFFFFFF 照样写出，原值可见。 */
   CHECK(sink_contains("Priority=4294967295"));

   /* 资源为空与入参为空。 */
   args.Priority = 2;
   args.hResource = 0;
   sink_reset();
   CHECK(d3d12_dxgi_set_resource_priority(&args) == E_INVALIDARG);
   CHECK(sink_contains("hResource is NULL (field hResource)"));
   CHECK(d3d12_dxgi_set_resource_priority(NULL) == E_INVALIDARG);

   /* 所在堆没有分配。 */
   args.hResource = (DXGI_DDI_HRESOURCE)(UINT_PTR)&orphan;
   sink_reset();
   CHECK(d3d12_dxgi_set_resource_priority(&args) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_contains("has no allocation handle (field hAllocation=0)"));

   /* 不能显示资源的纹理也有分配，优先级照样设得下去。 */
   rec_priority.called = 0;
   args.hResource = (DXGI_DDI_HRESOURCE)(UINT_PTR)&plain;
   CHECK(d3d12_dxgi_set_resource_priority(&args) == S_OK);
   CHECK(rec_priority.called == 1);
   CHECK(rec_priority.allocation == TEST_HALLOCATION);
   args.hResource = (DXGI_DDI_HRESOURCE)(UINT_PTR)&sw;

   /* 运行时没有给回调。 */
   saved_cb = dev_mem.kt_callbacks.pfnSetPriorityCb;
   dev_mem.kt_callbacks.pfnSetPriorityCb = NULL;
   sink_reset();
   CHECK(d3d12_dxgi_set_resource_priority(&args) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_contains("provides no pfnSetPriorityCb"));
   dev_mem.kt_callbacks.pfnSetPriorityCb = saved_cb;

   /* 回调失败：原样返回。 */
   sink_reset();
   priority_hr = E_OUTOFMEMORY;
   CHECK(d3d12_dxgi_set_resource_priority(&args) == E_OUTOFMEMORY);
   CHECK(sink_contains("callback HRESULT 0x8007000e is returned as is"));
   priority_hr = S_OK;
}

/* ---- 资源驻留 ------------------------------------------------------------ */

static void
case_residency(void)
{
   static const struct {
      D3DDDI_RESIDENCYSTATUS answer;
      DXGI_DDI_RESIDENCY expected;
      int known;
   } answers[] = {
      {D3DDDI_RESIDENCYSTATUS_RESIDENTINGPUMEMORY,
       DXGI_DDI_RESIDENCY_FULLY_RESIDENT, 1},
      {D3DDDI_RESIDENCYSTATUS_RESIDENTINSHAREDMEMORY,
       DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY, 1},
      {D3DDDI_RESIDENCYSTATUS_NOTRESIDENT, DXGI_DDI_RESIDENCY_EVICTED_TO_DISK,
       1},
      /* 表外取值：0（未指定）、4 与 0xFFFFFFFF，按"不在"回答并写一行原因。 */
      {(D3DDDI_RESIDENCYSTATUS)0, DXGI_DDI_RESIDENCY_EVICTED_TO_DISK, 0},
      {(D3DDDI_RESIDENCYSTATUS)4, DXGI_DDI_RESIDENCY_EVICTED_TO_DISK, 0},
      {(D3DDDI_RESIDENCYSTATUS)0xFFFFFFFF, DXGI_DDI_RESIDENCY_EVICTED_TO_DISK,
       0},
   };
   static struct d3d12_resource sw;
   static struct d3d12_resource orphan;
   PFND3DDDI_QUERYRESIDENCYCB saved_cb;
   DXGI_DDI_HRESOURCE resources[8];
   DXGI_DDI_RESIDENCY status[8];
   DXGI_DDI_ARG_QUERYRESOURCERESIDENCY args;
   struct d3d12_present_residency_answer pure;
   unsigned i;
   int unknown_logged = 0;

   fill_resource(&sw, 1, 1);
   fill_resource(&orphan, 1, 0);

   /* 换算的纯函数逐取值核对。 */
   for (i = 0; i < sizeof(answers) / sizeof(answers[0]); i++) {
      pure = d3d12_present_residency_answer(answers[i].answer);
      CHECK(pure.status == answers[i].expected);
      CHECK(pure.known == (answers[i].known != 0));
   }

   memset(&args, 0, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   args.pResources = resources;
   args.pStatus = status;
   args.Resources = 1;

   /* 每个回答各一次：出参先清零，再按回答写 pStatus。表外取值的原因行每台进程
    * 只写第一次，三次表外取值都按"不在"回答。 */
   for (i = 0; i < sizeof(answers) / sizeof(answers[0]); i++) {
      resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&sw;
      status[0] = (DXGI_DDI_RESIDENCY)0xdd;
      memset(&rec_residency, 0, sizeof(rec_residency));
      residency_answer = answers[i].answer;
      residency_hr = S_OK;
      sink_reset();
      CHECK(d3d12_dxgi_query_resource_residency(&args) == S_OK);
      CHECK(rec_residency.called == 1);
      CHECK(rec_residency.runtime_device == dev_mem.hRTDevice.handle);
      CHECK(rec_residency.resource == NULL);
      CHECK(rec_residency.num_allocations == 1);
      CHECK(rec_residency.allocation == TEST_HALLOCATION);
      CHECK(status[0] == answers[i].expected);
      if (answers[i].known) {
         CHECK(!sink_contains("is not one of the three values"));
      } else if (!unknown_logged) {
         CHECK(sink_contains("is not one of the three values"));
         CHECK(sink_contains("answered D3DDDI_RESIDENCYSTATUS"));
         unknown_logged = 1;
      }
      CHECK(sink_contains("pfnQueryResourceResidency: 1 resource(s) queried"));
   }

   /* 资源数 0：不调查询，返回 S_OK。 */
   rec_residency.called = 0;
   args.pResources = NULL;
   args.pStatus = NULL;
   args.Resources = 0;
   sink_reset();
   CHECK(d3d12_dxgi_query_resource_residency(&args) == S_OK);
   CHECK(rec_residency.called == 0);
   CHECK(sink_contains("Resources=0, no allocation is queried"));

   /* 资源数 8：6 个可查的加 1 个空指针与 1 个没有分配的资源。 */
   for (i = 0; i < 6; i++)
      resources[i] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&sw;
   resources[6] = 0;
   resources[7] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&orphan;
   for (i = 0; i < 8; i++)
      status[i] = (DXGI_DDI_RESIDENCY)0xdd;
   rec_residency.called = 0;
   residency_answer = D3DDDI_RESIDENCYSTATUS_RESIDENTINGPUMEMORY;
   args.pResources = resources;
   args.pStatus = status;
   args.Resources = 8;
   sink_reset();
   CHECK(d3d12_dxgi_query_resource_residency(&args) == S_OK);
   CHECK(rec_residency.called == 6);
   for (i = 0; i < 6; i++)
      CHECK(status[i] == DXGI_DDI_RESIDENCY_FULLY_RESIDENT);
   CHECK(status[6] == DXGI_DDI_RESIDENCY_EVICTED_TO_DISK);
   CHECK(status[7] == DXGI_DDI_RESIDENCY_EVICTED_TO_DISK);
   CHECK(sink_contains("resource 6 ("));
   CHECK(sink_contains("has no allocation handle (ResourceType=0, heap "
                       "Flags=0x0)"));
   CHECK(sink_contains("pfnQueryResourceResidency: 8 resource(s) queried"));

   /* 数组为空：Resources 非 0 而两个指针有一个为空，返回 E_INVALIDARG。 */
   args.Resources = 1;
   args.pResources = NULL;
   args.pStatus = status;
   sink_reset();
   CHECK(d3d12_dxgi_query_resource_residency(&args) == E_INVALIDARG);
   CHECK(sink_contains("pResources is NULL (field pResources)"));
   args.pResources = resources;
   args.pStatus = NULL;
   CHECK(d3d12_dxgi_query_resource_residency(&args) == E_INVALIDARG);
   CHECK(sink_contains("pStatus is NULL (field pStatus)"));
   CHECK(d3d12_dxgi_query_resource_residency(NULL) == E_INVALIDARG);

   /* 运行时没有给回调。 */
   args.pStatus = status;
   args.Resources = 1;
   saved_cb = dev_mem.kt_callbacks.pfnQueryResidencyCb;
   dev_mem.kt_callbacks.pfnQueryResidencyCb = NULL;
   sink_reset();
   CHECK(d3d12_dxgi_query_resource_residency(&args) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_contains("provides no pfnQueryResidencyCb"));
   dev_mem.kt_callbacks.pfnQueryResidencyCb = saved_cb;

   /* 回调失败：原样返回，其后的项保持 0。 */
   args.Resources = 2;
   resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&sw;
   resources[1] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&sw;
   status[0] = (DXGI_DDI_RESIDENCY)0xdd;
   status[1] = (DXGI_DDI_RESIDENCY)0xdd;
   sink_reset();
   residency_hr = E_FAIL;
   CHECK(d3d12_dxgi_query_resource_residency(&args) == E_FAIL);
   CHECK(status[0] == (DXGI_DDI_RESIDENCY)0);
   CHECK(status[1] == (DXGI_DDI_RESIDENCY)0);
   CHECK(sink_contains("callback HRESULT 0x80004005 is returned as is"));
   CHECK(sink_contains("the remaining 1 resource(s) are not queried"));
   residency_hr = S_OK;
}

/* 本组：搭设备与堆，运行三组用例，再拆堆。 */
static void
case_display_mode_priority_residency(void)
{
   setup_device();
   create_heap();
   sink_reset();

   case_display_mode();
   case_priority();
   case_residency();

   destroy_heap();
}

/* ---- 让出与收回 ---------------------------------------------------------- */

/* 本组的对象：两只堆上的两只纹理，一只没有建出的，一只建出但没有堆的。资源换成
 * 所在的堆之后，前两只是两个不同的分配，后两只在入口处就被拒绝。 */
static struct d3d12_resource offer_resource_b;
static struct d3d12_resource offer_resource_c;
static struct d3d12_resource offer_resource_zeroed;
static struct d3d12_resource offer_resource_orphan;

/* 两只堆与落在它们上的资源；用完由 case_offer_reclaim 拆掉。 */
static void
offer_reclaim_setup(void)
{
   test_hHeapB = create_plain_heap(heap_mem_b, (void *)0x40000742);
   test_hHeapC = create_plain_heap(heap_mem_c, (void *)0x40000743);
   fill_resource_in_heap(&offer_resource_b, heap_mem_b, 0);
   fill_resource_in_heap(&offer_resource_c, heap_mem_c, 0);
   memset(&offer_resource_zeroed, 0, sizeof(offer_resource_zeroed));
   fill_resource(&offer_resource_orphan, 0, 0);
}

static void
offer_reclaim_teardown(void)
{
   destroy_plain_heap(test_hHeapC);
   destroy_plain_heap(test_hHeapB);
}

static void
case_offer(void)
{
   static const UINT priorities[] = {0, 1, 2, 3, 4, 5};
   static const UINT32 flag_values[] = {0x0, 0x1, 0x2, 0x80000000u,
                                        0xFFFFFFFFu};
   D3DKMT_HANDLE alloc_b =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_b);
   D3DKMT_HANDLE alloc_c =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_c);
   DXGI_DDI_ARG_OFFERRESOURCES args;
   DXGI_DDI_ARG_OFFERRESOURCES1 args1;
   DXGI_DDI_HRESOURCE resources[3];
   char expected[160];
   unsigned i;

   CHECK(alloc_b != 0 && alloc_c != 0 && alloc_b != alloc_c);

   /* 经 1.4 表调用：两个资源加一个重复的资源，核心层收到两个分配（次序按资源
    * 数组）、优先级原样。 */
   resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_b;
   resources[1] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_c;
   resources[2] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_b;
   memset(&args, 0, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   args.pResources = resources;
   args.Resources = 3;
   args.Priority = D3DDDI_OFFER_PRIORITY_NORMAL;
   memset(&rec_offer, 0, sizeof(rec_offer));
   memory_offer_calls = 0;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == S_OK);
   CHECK(rec_offer.called == 1);
   CHECK(rec_offer.runtime_device == dev_mem.hRTDevice.handle);
   CHECK(rec_offer.num_allocations == 2);
   CHECK(rec_offer.allocations[0] == alloc_b);
   CHECK(rec_offer.allocations[1] == alloc_c);
   CHECK(rec_offer.priority == (UINT)D3DDDI_OFFER_PRIORITY_NORMAL);
   CHECK(memory_offer_calls == 2);
   CHECK(sink_contains("pfnOfferResources: 3 objects map to 2 allocations"));

   /* Priority 0～5 逐个：0（NONE）与 5 由设备核心表的让出实现挡下，一个分配都
    * 不交，原因行署名 DXGI 的入口名；1～4 原样交给核心层。 */
   for (i = 0; i < sizeof(priorities) / sizeof(priorities[0]); i++) {
      memset(&rec_offer, 0, sizeof(rec_offer));
      args.Resources = 1;
      args.Priority = (D3DDDI_OFFER_PRIORITY)priorities[i];
      sink_reset();
      if (priorities[i] >= 1 && priorities[i] <= 4) {
         CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == S_OK);
         CHECK(rec_offer.called == 1);
         CHECK(rec_offer.num_allocations == 1);
         CHECK(rec_offer.allocations[0] == alloc_b);
         CHECK(rec_offer.priority == priorities[i]);
      } else {
         CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == E_INVALIDARG);
         CHECK(rec_offer.called == 0);
         snprintf(expected, sizeof(expected),
                  "pfnOfferResources: invalid argument: Priority=%u, the "
                  "accepted range is", priorities[i]);
         CHECK(sink_contains(expected));
         CHECK(sink_count("the accepted range is D3DDDI_OFFER_PRIORITY_LOW") ==
               1);
      }
   }
   args.Resources = 1;
   args.Priority = D3DDDI_OFFER_PRIORITY_LOW;

   /* pfnOfferResources1 的 Flags：位 0 AllowDecommit 与保留位只进日志，让出照样
    * 交给核心层，优先级不受影响。 */
   memset(&args1, 0, sizeof(args1));
   args1.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   args1.pResources = resources;
   args1.Resources = 1;
   args1.Priority = D3DDDI_OFFER_PRIORITY_LOW;
   for (i = 0; i < sizeof(flag_values) / sizeof(flag_values[0]); i++) {
      struct d3d12_present_offer_flags flags =
         d3d12_present_offer_flags(flag_values[i]);

      args1.Flags.Value = flag_values[i];
      memset(&rec_offer, 0, sizeof(rec_offer));
      sink_reset();
      CHECK(filled_1_6_1.dxgi_1_6_1.pfnOfferResources1(&args1) == S_OK);
      CHECK(rec_offer.called == 1);
      CHECK(rec_offer.allocations[0] == alloc_b);
      CHECK(rec_offer.priority == (UINT)D3DDDI_OFFER_PRIORITY_LOW);
      CHECK(flags.allow_decommit == ((flag_values[i] & 0x1u) != 0));
      snprintf(expected, sizeof(expected),
               "Flags=0x%x (field Flags) AllowDecommit=%u Reserved=0x%x",
               (unsigned)flag_values[i], flags.allow_decommit ? 1u : 0u,
               flags.reserved_bits);
      CHECK(sink_contains(expected));
      CHECK(sink_contains("the flags do not change it"));
   }

   /* 经 1.6.1 表交一个越界的优先级：设备核心表的实现写原因，行首是
    * pfnOfferResources1，看得出这次调用来自 DXGI 表的哪个入口。 */
   memset(&rec_offer, 0, sizeof(rec_offer));
   args1.Flags.Value = 0;
   args1.Priority = (D3DDDI_OFFER_PRIORITY)0;
   sink_reset();
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnOfferResources1(&args1) == E_INVALIDARG);
   CHECK(rec_offer.called == 0);
   CHECK(sink_contains("pfnOfferResources1: invalid argument: Priority=0, the "
                       "accepted range is"));
   args1.Priority = D3DDDI_OFFER_PRIORITY_LOW;

   /* 资源数 0：不交核心层，返回 S_OK。 */
   memset(&rec_offer, 0, sizeof(rec_offer));
   args.Resources = 0;
   args.pResources = NULL;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == S_OK);
   CHECK(rec_offer.called == 0);
   /* 设备核心表的让出入口把 0 个对象与只有跳过对象的一批写成同一行 */
   CHECK(sink_contains("pfnOfferResources: NumObjects=0 map to 0 allocations"));
   CHECK(sink_contains("nothing is passed to the core layer"));

   /* 资源数非 0 而数组为空。 */
   args.Resources = 1;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == E_INVALIDARG);
   CHECK(rec_offer.called == 0);
   CHECK(sink_contains("pResources is NULL (field pResources)"));

   /* 资源句柄为空、资源没有建出、资源没有堆：资源按资源对象原样交下，由设备
    * 核心表的换算各写一行原因（对象序号即资源序号），不交核心层回调。 */
   args.pResources = resources;
   resources[0] = 0;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == E_INVALIDARG);
   CHECK(rec_offer.called == 0);
   CHECK(sink_contains("pfnOfferResources: invalid argument: object 0"));
   CHECK(sink_contains("(resource) handle="));
   CHECK(sink_contains("is a NULL handle"));

   resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_zeroed;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == E_INVALIDARG);
   CHECK(rec_offer.called == 0);
   CHECK(sink_contains("has not been created"));

   resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_orphan;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == E_INVALIDARG);
   CHECK(rec_offer.called == 0);
   CHECK(sink_contains("has no allocation"));
   resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_b;

   /* 核层回调失败：原样返回它的 HRESULT。 */
   offer_hr = E_OUTOFMEMORY;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == E_OUTOFMEMORY);
   CHECK(sink_contains("pfnOfferAllocationsCb failed"));
   offer_hr = S_OK;

   /* 设备句柄为空与入参为空。 */
   args.hDevice = 0;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(&args) == E_INVALIDARG);
   CHECK(sink_contains("pfnOfferResources: invalid argument: hDevice is NULL"));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnOfferResources(NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnOfferResources: invalid argument: pArgs is NULL"));
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnOfferResources1(NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnOfferResources1: invalid argument: pArgs is NULL"));
}

static void
case_reclaim(void)
{
   D3DKMT_HANDLE alloc_b =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_b);
   D3DKMT_HANDLE alloc_c =
      d3d12_heap_allocation((const struct d3d12_heap *)heap_mem_c);
   DXGI_DDI_ARG_RECLAIMRESOURCES args;
   DXGI_DDI_ARG_RECLAIMRESOURCES1 args1;
   DXGI_DDI_HRESOURCE resources[3];
   BOOL discarded[3];
   D3DDDI_RECLAIM_RESULT results[3];
   unsigned i;

   /* 结果换算的纯函数：两个取值各一次，另核两个数值与 1.5 表一致。 */
   CHECK(d3d12_present_reclaim_result(TRUE) ==
         D3DDDI_RECLAIM_RESULT_DISCARDED);
   CHECK(d3d12_present_reclaim_result(FALSE) == D3DDDI_RECLAIM_RESULT_OK);
   CHECK(D3DDDI_RECLAIM_RESULT_OK == 0);
   CHECK(D3DDDI_RECLAIM_RESULT_DISCARDED == 1);

   /* 经 1.4 表调用：三个资源（含一个重复）→ 两个分配，结果按去重对应关系
    * 回填（重复的资源得到同一个结果）。 */
   resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_b;
   resources[1] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_c;
   resources[2] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_b;
   reclaim_answers[0] = TRUE;
   reclaim_answers[1] = FALSE;
   memset(&args, 0, sizeof(args));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   args.pResources = resources;
   args.Resources = 3;
   args.pDiscarded = discarded;
   for (i = 0; i < 3; i++)
      discarded[i] = 0x7f;
   memset(&rec_reclaim, 0, sizeof(rec_reclaim));
   memory_reclaim_calls = 0;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == S_OK);
   CHECK(rec_reclaim.called == 1);
   CHECK(rec_reclaim.runtime_device == dev_mem.hRTDevice.handle);
   /* DXGI 表没有分页队列：走内核回调表的同步收回，按分配句柄交（pResources
    * 为空），核心层带分页队列的回调一次也不调。 */
   CHECK(rec_reclaim.resources_present == 0);
   CHECK(reclaim2_calls == 0);
   CHECK(rec_reclaim.num_allocations == 2);
   CHECK(rec_reclaim.allocations[0] == alloc_b);
   CHECK(rec_reclaim.allocations[1] == alloc_c);
   CHECK(rec_reclaim.discarded_present == 1);
   CHECK(discarded[0] == TRUE);
   CHECK(discarded[1] == FALSE);
   CHECK(discarded[2] == TRUE);
   CHECK(memory_reclaim_calls == 2);
   CHECK(sink_contains("pfnReclaimResources: 3 resource(s) reclaimed as their "
                       "heaps through pfnReclaimAllocationsCb (synchronous, no "
                       "paging fence), discarded=2"));
   CHECK(sink_contains("reclaimed synchronously through "
                       "pfnReclaimAllocationsCb"));

   /* 1.6.1 表的 pfnReclaimResources1：结果数组按 D3DDDI_RECLAIM_RESULT 写。 */
   memset(&args1, 0, sizeof(args1));
   args1.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   args1.pResources = resources;
   args1.Resources = 3;
   args1.pResults = results;
   for (i = 0; i < 3; i++)
      results[i] = (D3DDDI_RECLAIM_RESULT)0x7f;
   reclaim_answers[0] = FALSE;
   reclaim_answers[1] = TRUE;
   memset(&rec_reclaim, 0, sizeof(rec_reclaim));
   sink_reset();
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnReclaimResources1(&args1) == S_OK);
   CHECK(rec_reclaim.num_allocations == 2);
   CHECK(reclaim2_calls == 0);
   CHECK(results[0] == D3DDDI_RECLAIM_RESULT_OK);
   CHECK(results[1] == D3DDDI_RECLAIM_RESULT_DISCARDED);
   CHECK(results[2] == D3DDDI_RECLAIM_RESULT_OK);
   CHECK(sink_contains("pfnReclaimResources1: 3 resource(s) reclaimed"));

   /* 结果数组为空：收回照样做，结果丢在入口里。 */
   reclaim_answers[0] = TRUE;
   reclaim_answers[1] = TRUE;
   args.pDiscarded = NULL;
   memset(&rec_reclaim, 0, sizeof(rec_reclaim));
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == S_OK);
   CHECK(rec_reclaim.called == 1);
   /* 核心层要求结果数组非空，入口用临时数组接住。 */
   CHECK(rec_reclaim.discarded_present == 1);
   CHECK(sink_contains("discarded=3"));
   args1.pResults = NULL;
   memset(&rec_reclaim, 0, sizeof(rec_reclaim));
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnReclaimResources1(&args1) == S_OK);
   CHECK(rec_reclaim.called == 1);

   /* 资源数 0：不交核心层，返回 S_OK。 */
   memset(&rec_reclaim, 0, sizeof(rec_reclaim));
   args.Resources = 0;
   args.pResources = NULL;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == S_OK);
   CHECK(rec_reclaim.called == 0);
   /* 同步收回没有分页栅栏值与等待位，行里不写这两项 */
   CHECK(sink_contains("pfnReclaimResources: NumObjects=0 map to 0 "
                       "allocations"));
   CHECK(!sink_contains("WaitMask"));

   /* 资源数非 0 而数组为空。 */
   args.Resources = 1;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == E_INVALIDARG);
   CHECK(rec_reclaim.called == 0);
   CHECK(sink_contains("pResources is NULL (field pResources)"));

   /* 资源句柄为空、资源没有建出、资源没有堆：由设备核心表的换算写原因，行首是
    * DXGI 的入口名，不交核心层回调。 */
   args.pResources = resources;
   args.pDiscarded = discarded;
   resources[0] = 0;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == E_INVALIDARG);
   CHECK(rec_reclaim.called == 0);
   CHECK(sink_contains("pfnReclaimResources: invalid argument: object 0"));
   CHECK(sink_contains("is a NULL handle"));

   resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_zeroed;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == E_INVALIDARG);
   CHECK(sink_contains("has not been created"));

   resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_orphan;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == E_INVALIDARG);
   CHECK(sink_contains("has no allocation"));
   /* 同一个资源经 1.6.1 表的 pfnReclaimResources1：原因行署名该入口。 */
   sink_reset();
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnReclaimResources1(&args1) == E_INVALIDARG);
   CHECK(sink_contains("pfnReclaimResources1: invalid argument: object 0"));
   resources[0] = (DXGI_DDI_HRESOURCE)(UINT_PTR)&offer_resource_b;

   /* 核心层回调失败：原样返回，结果数组不动。 */
   for (i = 0; i < 3; i++)
      discarded[i] = 0x7f;
   d3d12_device_clear_removed_for_test(&dev_mem);
   reclaim_hr = E_OUTOFMEMORY;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == E_OUTOFMEMORY);
   for (i = 0; i < 3; i++)
      CHECK(discarded[i] == 0x7f);
   CHECK(sink_contains("pfnReclaimResources: pfnReclaimAllocationsCb failed"));
   CHECK(!d3d12_device_is_removed(&dev_mem));

   /* 回调返回 E_PENDING：同步回调没有分页栅栏值，调用方无从等待，按失败处理——
    * 原样返回，结果数组不动，BO 与堆的已让出位不清。E_PENDING 不是移除码，设备
    * 不算已移除。 */
   for (i = 0; i < 3; i++)
      discarded[i] = 0x7f;
   memory_reclaim_calls = 0;
   d3d12_device_clear_removed_for_test(&dev_mem);
   reclaim_hr = E_PENDING;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == E_PENDING);
   for (i = 0; i < 3; i++)
      CHECK(discarded[i] == 0x7f);
   CHECK(memory_reclaim_calls == 0);
   CHECK(sink_contains("pfnReclaimAllocationsCb failed for 1 allocations "
                       "(HRESULT 0x8000000a), the BOs stay offered"));
   CHECK(!sink_contains("reclaimed as their heaps"));
   CHECK(!d3d12_device_is_removed(&dev_mem));

   /* 回调回移除码：返回值与原因行照旧，设备置位并记下同步收回的回调名。 */
   d3d12_device_clear_removed_for_test(&dev_mem);
   reclaim_hr = DXGI_ERROR_DEVICE_REMOVED;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) ==
         DXGI_ERROR_DEVICE_REMOVED);
   CHECK(d3d12_device_is_removed(&dev_mem));
   CHECK(dev_mem.removed_where != NULL &&
         strcmp(dev_mem.removed_where, "pfnReclaimAllocationsCb") == 0);
   CHECK(sink_contains("pfnReclaimAllocationsCb failed for 1 allocations "
                       "(HRESULT 0x887a0005), the BOs stay offered"));
   reclaim_hr = S_OK;
   d3d12_device_clear_removed_for_test(&dev_mem);

   /* 运行时没有给同步回调：写原因返回 E_FAIL，不退到带分页队列的回调。 */
   dev_mem.kt_callbacks.pfnReclaimAllocationsCb = NULL;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == E_FAIL);
   CHECK(sink_contains("the runtime device callbacks (pKTCallbacks) have no "
                       "pfnReclaimAllocationsCb"));
   CHECK(reclaim2_calls == 0);
   dev_mem.kt_callbacks.pfnReclaimAllocationsCb = record_reclaim_allocations_cb;

   /* 设备句柄为空与入参为空。 */
   args.hDevice = 0;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(&args) == E_INVALIDARG);
   CHECK(sink_contains("pfnReclaimResources: invalid argument: hDevice is "
                       "NULL"));
   args.hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;
   sink_reset();
   CHECK(filled_1_4.dxgi_1_4.pfnReclaimResources(NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnReclaimResources: invalid argument: pArgs is NULL"));
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnReclaimResources1(NULL) == E_INVALIDARG);
   CHECK(sink_contains("pfnReclaimResources1: invalid argument: pArgs is NULL"));
}

/* ---- 八个 D3D12 不经过的入口 ---------------------------------------------- */

/* 经 1.4 表各调用两次：各返回 DXGI_DDI_ERR_UNSUPPORTED，原因只写第一次。入口名与
 * hDevice 写进原因行，另核去向那一句。 */
static void
case_unsupported(void)
{
   DXGI_DDI_ARG_PRESENT present;
   DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES rotate;
   DXGI_DDI_ARG_BLT blt;
   DXGI_DDI_ARG_RESOLVESHAREDRESOURCE resolve;
   DXGI_DDI_ARG_BLT1 blt1;
   DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY present_mpo;
   DXGI_DDI_ARG_PRESENT1 present1;
   DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 present_mpo1;
   const DXGI_DDI_HDEVICE hDevice = (DXGI_DDI_HDEVICE)(UINT_PTR)&dev_mem;

   sink_reset();

   memset(&present, 0, sizeof(present));
   present.hDevice = hDevice;
   CHECK(filled_1_4.dxgi_1_4.pfnPresent(&present) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_4.dxgi_1_4.pfnPresent(&present) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_count("pfnPresent: unsupported:") == 1);
   CHECK(sink_contains("D3D12 presents through the command list pfnPresent"));
   CHECK(sink_contains("return DXGI_DDI_ERR_UNSUPPORTED (0x887b0002)"));
   CHECK(DXGI_DDI_ERR_UNSUPPORTED == (HRESULT)0x887B0002);

   memset(&rotate, 0, sizeof(rotate));
   rotate.hDevice = hDevice;
   CHECK(filled_1_4.dxgi_1_4.pfnRotateResourceIdentities(&rotate) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_4.dxgi_1_4.pfnRotateResourceIdentities(&rotate) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_count("pfnRotateResourceIdentities: unsupported:") == 1);

   memset(&blt, 0, sizeof(blt));
   blt.hDevice = hDevice;
   CHECK(filled_1_4.dxgi_1_4.pfnBlt(&blt) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_4.dxgi_1_4.pfnBlt(&blt) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_count("pfnBlt: unsupported:") == 1);

   memset(&resolve, 0, sizeof(resolve));
   resolve.hDevice = hDevice;
   CHECK(filled_1_4.dxgi_1_4.pfnResolveSharedResource(&resolve) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_4.dxgi_1_4.pfnResolveSharedResource(&resolve) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_count("pfnResolveSharedResource: unsupported:") == 1);

   memset(&blt1, 0, sizeof(blt1));
   blt1.hDevice = hDevice;
   CHECK(filled_1_4.dxgi_1_4.pfnBlt1(&blt1) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_4.dxgi_1_4.pfnBlt1(&blt1) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_count("pfnBlt1: unsupported:") == 1);

   memset(&present_mpo, 0, sizeof(present_mpo));
   present_mpo.hDevice = hDevice;
   CHECK(filled_1_4.dxgi_1_4.pfnPresentMultiplaneOverlay(&present_mpo) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_4.dxgi_1_4.pfnPresentMultiplaneOverlay(&present_mpo) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_count("pfnPresentMultiplaneOverlay: unsupported:") == 1);

   memset(&present1, 0, sizeof(present1));
   present1.hDevice = hDevice;
   CHECK(filled_1_4.dxgi_1_4.pfnPresent1(&present1) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_4.dxgi_1_4.pfnPresent1(&present1) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_count("pfnPresent1: unsupported:") == 1);

   memset(&present_mpo1, 0, sizeof(present_mpo1));
   present_mpo1.hDevice = hDevice;
   CHECK(filled_1_4.dxgi_1_4.pfnPresentMultiplaneOverlay1(&present_mpo1) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_4.dxgi_1_4.pfnPresentMultiplaneOverlay1(&present_mpo1) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_count("pfnPresentMultiplaneOverlay1: unsupported:") == 1);

   /* 入参为空时 hDevice 写空值，照样回"不支持"、不崩。1.6.1 表的同名项也走
    * 自己那一条原因行（1.6.1 的 pfnPresent1 与 pfnPresentMultiplaneOverlay 收的
    * 类型不同，装的是另一个实现）。 */
   CHECK(filled_1_4.dxgi_1_4.pfnPresent(NULL) == DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(sink_count("pfnPresent: unsupported:") == 1);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnPresent1(NULL) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnPresentMultiplaneOverlay(NULL) ==
         DXGI_DDI_ERR_UNSUPPORTED);
   CHECK(filled_1_6_1.dxgi_1_6_1.pfnPresentMultiplaneOverlay1(NULL) ==
         DXGI_DDI_ERR_UNSUPPORTED);
}

/* 本组：搭设备与两只堆，运行让出与收回两组，再拆堆。 */
static void
case_offer_reclaim(void)
{
   setup_device();
   offer_reclaim_setup();
   sink_reset();

   case_offer();
   case_reclaim();

   offer_reclaim_teardown();
}
