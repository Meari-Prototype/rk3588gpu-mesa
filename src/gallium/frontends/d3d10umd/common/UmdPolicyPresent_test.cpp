/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdPolicyPresent_test.cpp --
 *    UmdPolicy.h 呈现与 Present1 相关纯逻辑的 PC 单测（从 UmdPolicy_test.cpp
 *    拆出）：呈现路线、映射失败上报、flip 模型回退、GPU 拷贝与 10 位转换、
 *    直接翻转、窗口不明与 pDXGIContext、Present1 入参与交帧、呈现时长、
 *    子资源、多重采样 resolve 选路与 dwm 桌面复制中转。
 * 文档：D3D
 */

#include "UmdPolicy_test_priv.h"

/* GPU 交帧 10 位转换变体的参照函数（第 24 节）。拷贝程序的转换变体
 * （pan_present_kit_nir.h 的 PRESENT_KIT_VARIANT_CONV10）把一个 R10G10B10A2 像素缩成
 * 8 位、按参数块偏移 48 的目的字节序写出；这里把着色器的式子写成纯函数作参照：
 * 缩位用 Rgb10A2ChannelTo8 同一条 round(v × 255 ÷ 1023)，A2 乘 85；order=BGRA 时
 * 结果应与 CPU 读回的 Rgb10A2ToBgrx 逐值相同。字节序取值与 pan_present_kit_nir.h 的
 * PRESENT_KIT_DST_ORDER_* 同值（那个头要 NIR，单测不包含它）。 */
static const unsigned PRESENT_ORDER_BGRA = 0u;
static const unsigned PRESENT_ORDER_RGBA = 1u;

static unsigned
PresentConv10To8(unsigned pixel, unsigned order)
{
   const unsigned r = Rgb10A2ChannelTo8(pixel & 0x3ffu);
   const unsigned g = Rgb10A2ChannelTo8((pixel >> 10) & 0x3ffu);
   const unsigned b = Rgb10A2ChannelTo8((pixel >> 20) & 0x3ffu);
   const unsigned a = ((pixel >> 30) & 0x3u) * 85u;

   if (order == PRESENT_ORDER_BGRA)
      return b | (g << 8) | (r << 16) | (a << 24);
   return r | (g << 8) | (b << 16) | (a << 24);
}

/* 呈现路线单测的一组输入：选路的静态输入（PresentRouteInputs）与 probe 按需查询的
 * 各项写在一起，Decide 把它拆成两份交 DecidePresentRoute。 */
struct RouteCase {
   bool hw;
   bool has_dst;
   bool flip;
   bool flipmodel_src;
   bool nocomp_switch;
   bool blt_model_src;
   bool has_window;
   bool window_unknown;
   bool shared_src;
   bool client_size_match;
   bool format_ok;
   bool format_stageable;   /* 格式不在三族、但中转能换算（PresentStageFormatFor 非 0） */
   bool src_afbc;
   bool kit_ready;
   bool gpu_switch_on;
   unsigned src_samples;   /* 源后备缓冲的采样数（0 与 1 都按单采样） */
   bool src_has_allocation;   /* 源有 KMT 分配句柄 */
};

/* probe 的各项被查询时置的位：核对"前面的条件已定出路线时不再查询后面的" */
enum {
   ASK_NOCOMP = 1u << 0,
   ASK_WINDOW = 1u << 1,
   ASK_SIZE = 1u << 2,
   ASK_FORMAT = 1u << 3,
   ASK_AFBC = 1u << 4,
   ASK_SWITCH = 1u << 5,
   ASK_KIT = 1u << 6,
   ASK_STAGE = 1u << 7,
};

class CaseProbe : public PresentRouteProbe {
public:
   explicit CaseProbe(const RouteCase &c_) : c(c_), asked(0) {}
   bool NocompSwitchOn() override { asked |= ASK_NOCOMP; return c.nocomp_switch; }
   bool HasWindow() override { asked |= ASK_WINDOW; return c.has_window; }
   bool ClientSizeMatch() override { asked |= ASK_SIZE; return c.client_size_match; }
   bool FormatOk() override { asked |= ASK_FORMAT; return c.format_ok; }
   bool FormatStageable() override { asked |= ASK_STAGE; return c.format_stageable; }
   bool SourceLinear() override { asked |= ASK_AFBC; return PresentBltGpuSourceOk(c.src_afbc); }
   bool GpuSwitchOn() override { asked |= ASK_SWITCH; return c.gpu_switch_on; }
   bool KitReady() override { asked |= ASK_KIT; return c.kit_ready; }

   const RouteCase &c;
   unsigned asked;
};

static PresentRouteDecision
Decide(const RouteCase &c, unsigned *asked = NULL)
{
   PresentRouteInputs in = {};
   in.hw = c.hw;
   in.has_dst = c.has_dst;
   in.flip = c.flip;
   in.flipmodel_src = c.flipmodel_src;
   in.blt_model_src = c.blt_model_src;
   in.window_unknown = c.window_unknown;
   in.shared_src = c.shared_src;
   in.src_samples = c.src_samples;
   in.src_has_allocation = c.src_has_allocation;
   CaseProbe probe(c);
   const PresentRouteDecision d = DecidePresentRoute(in, probe);
   if (asked)
      *asked = probe.asked;
   return d;
}

static GdiMissAction
GdiMiss(bool no_window, bool src_shared, bool nocomp_switch, unsigned *asked = NULL)
{
   RouteCase c = {};
   c.nocomp_switch = nocomp_switch;
   CaseProbe probe(c);
   const GdiMissAction a = DecideGdiMiss(no_window, src_shared, probe);
   if (asked)
      *asked = probe.asked;
   return a;
}

/* 呈现路线单测的底稿——硬件档、非 BitBlt 模型、关闭开关缺省开。各节只改自己
 * 关心的字段。 */
static RouteCase
BaseInputs()
{
   RouteCase in = {};
   in.hw = true;
   in.gpu_switch_on = true;
   return in;
}

/* 七项全满足的 BitBlt 模型帧（第 22 节的底稿）。 */
static RouteCase
GpuInputs()
{
   RouteCase in = BaseInputs();
   in.blt_model_src = true;
   in.has_window = true;
   in.client_size_match = true;
   in.format_ok = true;
   in.kit_ready = true;
   /* 单采样的窗口后备缓冲走共享与呈现路线，有 KMT 分配句柄 */
   in.src_samples = 1;
   in.src_has_allocation = true;
   return in;
}

/* 直接翻转询问单测的底稿：开发板实测的应用可显示缓冲（翻页模型交换链）——
 * B8G8R8A8_UNORM 1920x1080、单级单层单采样、行距 7680、线性。dwm 的交换链
 * 缓冲取同样的描述（开发板实测：BGRA8 1920x1080、行距 7680）。各用例只改
 * 自己关心的字段。 */
static DirectFlipResource
BaseFlipApp()
{
   DirectFlipResource r;
   memset(&r, 0, sizeof r);
   r.present = true;
   r.has_allocation = true;
   r.format = DXGI_FMT_B8G8R8A8_UNORM;
   r.width = 1920;
   r.height = 1080;
   r.pitch = 7680;
   r.mip_levels = 1;
   r.array_size = 1;
   r.samples = 1;
   r.target = DFLIP_TARGET_2D;
   r.modifier = 0;
   return r;
}

/* 第 45 节的面数组：形状同 DXGI_DDI_ARG_PRESENTSURFACE（句柄是指针宽的整数，
 * 后跟子资源号）[SDK: um/dxgiddi.h]。 */
struct TestPresentSurface {
   uintptr_t hSurface;
   unsigned SubResourceIndex;
};

static bool
TestSurfaceIsNull(const void *surfaces, unsigned index)
{
   return ((const TestPresentSurface *)surfaces)[index].hSurface == 0;
}

/* 数出核对函数读了几个面：面数为 0 与数组为空时一个都不能读。 */
static unsigned g_surface_reads;

static bool
CountingSurfaceIsNull(const void *surfaces, unsigned index)
{
   ++g_surface_reads;
   return TestSurfaceIsNull(surfaces, index);
}

/* 第 46 节的替身运行时：记下交了哪几个面、记录了哪几个不交的面；第一次交帧
 * 回调返回 first_hr，之后每次返回 later_hr（开发板实测：同一次 pfnPresent1 里
 * 第一次回调 0x00000000，第二次 0x80070057）。 */
struct FakePresent1Runtime {
   uint32_t first_hr;
   uint32_t later_hr;
   unsigned submits;
   unsigned submitted[8];
   unsigned skips;
   unsigned skipped[8];
};

static uint32_t
FakePresent1Submit(void *context, unsigned index)
{
   FakePresent1Runtime *rt = (FakePresent1Runtime *)context;
   if (rt->submits < 8u)
      rt->submitted[rt->submits] = index;
   return rt->submits++ == 0 ? rt->first_hr : rt->later_hr;
}

static void
FakePresent1Skip(void *context, unsigned index)
{
   FakePresent1Runtime *rt = (FakePresent1Runtime *)context;
   if (rt->skips < 8u)
      rt->skipped[rt->skips] = index;
   rt->skips++;
}

static FakePresent1Runtime
BoardPresent1Runtime(void)
{
   FakePresent1Runtime rt;
   memset(&rt, 0, sizeof rt);
   rt.first_hr = 0x00000000u;
   rt.later_hr = 0x80070057u;
   return rt;
}

void
test_present_route_basic(void)
{
   /* 13. 呈现路线的基础判定：软件档不变；有目的走 GPU 拷贝；
    *     Flip 帧（dwm 的路）不受开关影响；其余非 BitBlt 模型帧走 GDI 读回。
    *     GPU 交帧的六项条件在第 22 节。 */
   {
      /* 软件档：任何组合都是 flush_frontbuffer，reason 不是候选 */
      for (int m = 0; m < 16; m++) {
         RouteCase in = BaseInputs();
         in.hw = false;
         in.has_dst = (m & 1) != 0;
         in.flip = (m & 2) != 0;
         in.flipmodel_src = (m & 4) != 0;
         in.blt_model_src = (m & 8) != 0;
         in.has_window = in.client_size_match = in.format_ok = in.kit_ready = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_SW_FLUSH);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
      }
      /* 有目的：GPU 拷到目的，Flip 与否都一样；不看 GPU 交帧条件 */
      for (int m = 0; m < 8; m++) {
         RouteCase in = BaseInputs();
         in.has_dst = true;
         in.flip = (m & 1) != 0;
         in.flipmodel_src = (m & 2) != 0;
         in.blt_model_src = (m & 4) != 0;
         in.has_window = in.client_size_match = in.format_ok = in.kit_ready = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_DST_COPY);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
      }
      /* Flip、无目的：dwm 的路线，与源标志、关闭开关无关 */
      for (int m = 0; m < 8; m++) {
         RouteCase in = BaseInputs();
         in.flip = true;
         in.flipmodel_src = (m & 1) != 0;
         in.blt_model_src = (m & 2) != 0;
         in.gpu_switch_on = (m & 4) != 0;
         in.has_window = in.client_size_match = in.format_ok = in.kit_ready = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_FLIP_CB);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
      }
      /* 硬件档、Blt、无目的、不是 flip 模型 / 合成交换链缓冲：GDI 读回；
       * 不是 BitBlt 模型后备缓冲时也不考虑 GPU 交帧，reason = not_blt_model */
      {
         RouteCase in = BaseInputs();
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
         in.nocomp_switch = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }
      /* path= 串：旧路线逐字不变，新路线 gpu_copy_present_cb */
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_FLIP_CB), "flip_present_cb") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_GDI_READBACK), "gdi_readback") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_SW_FLUSH), "sw_flush_frontbuffer") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_DST_COPY), "gpu_blt") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_COMPOSE_CB), "compose_present_cb") == 0);
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_GPU_COPY_CB), "gpu_copy_present_cb") == 0);
   }
}

void
test_map_fail_report(void)
{
   /* 14. 映射失败的上报（dwm 在 UpdateSubresourceUP 的 assert(map) 上 abort）：
    *     参数 = (调用方, DONOTWAIT, 查之前已丢, 查之后已丢) */
   {
      /* 本次刚判出丢失：CheckDeviceLost 已报 DEVICEREMOVED，谁都不再报（只报一次） */
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, false, false, true) == MAPFAIL_REPORT_NOTHING);
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, true, false, true) == MAPFAIL_REPORT_NOTHING);
      CHECK(DecideMapFailReport(MAPCALL_UPDATE_UP, false, false, true) == MAPFAIL_REPORT_NOTHING);
      CHECK(DecideMapFailReport(MAPCALL_INITIAL_DATA, false, false, true) == MAPFAIL_REPORT_NOTHING);
      /* 此前已丢：Map 必须回 DEVICEREMOVED（不能让运行时拿未填的 pData，也不能报"还在画"
       * 让轮询方转不出来）；void 入口不再报 */
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, false, true, true) == MAPFAIL_REPORT_DEVICE_REMOVED);
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, true, true, true) == MAPFAIL_REPORT_DEVICE_REMOVED);
      CHECK(DecideMapFailReport(MAPCALL_UPDATE_UP, false, true, true) == MAPFAIL_REPORT_NOTHING);
      /* 初始数据写不进去即建资源失败：设备早已丢失报 DEVICEREMOVED */
      CHECK(DecideMapFailReport(MAPCALL_INITIAL_DATA, false, true, true) == MAPFAIL_REPORT_DEVICE_REMOVED);
      /* 没丢：Map 照旧（DONOTWAIT 报"还在画"，否则 E_FAIL）；void 入口只记日志 */
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, true, false, false) == MAPFAIL_REPORT_STILL_DRAWING);
      CHECK(DecideMapFailReport(MAPCALL_RESOURCE_MAP, false, false, false) == MAPFAIL_REPORT_E_FAIL);
      CHECK(DecideMapFailReport(MAPCALL_UPDATE_UP, false, false, false) == MAPFAIL_REPORT_NOTHING);
      /* 设备没丢：建资源报 E_OUTOFMEMORY 并回滚（不再把没写进初始数据的资源交出去） */
      CHECK(DecideMapFailReport(MAPCALL_INITIAL_DATA, false, false, false) == MAPFAIL_REPORT_OUT_OF_MEMORY);
      CHECK(DecideMapFailReport(MAPCALL_INITIAL_DATA, true, false, false) == MAPFAIL_REPORT_OUT_OF_MEMORY);
   }
}

void
test_flip_model_present_fallback(void)
{
   /* 15. flip 模型 / 合成交换链的帧：按后备缓冲认（开发板实测的三种 MiscFlags / BindFlags），
    *     缺省走 COMPOSE_CB，回退开关开 = GDI 读回；Flip 帧与有目的的帧不受影响、不读开关 */
   {
      /* 开发板：Edge 合成交换链 / probe hwnd flip = 0x20002/0xa8；BitBlt 模型 0x8/0xa0；
       * dwm 与开始菜单 Blt 帧的源 0x2/0xa8；dwm 交 IDD 的 Flip 缓冲 0x0/0xa8 */
      CHECK(IsFlipModelBuffer(0x20002u, 0xa8u));
      CHECK(!IsFlipModelBuffer(0x8u, 0xa0u));
      CHECK(!IsFlipModelBuffer(0x2u, 0xa8u));
      CHECK(!IsFlipModelBuffer(0x0u, 0xa8u));
      CHECK(!IsFlipModelBuffer(0x20000u, 0xa8u));   /* 不共享：DWM 拿不到，不算 */
      CHECK(!IsFlipModelBuffer(0x20002u, 0x28u));   /* 没有 BIND_PRESENT：不是交换链缓冲 */
      CHECK(DDI_MISC_SHARED == 0x2u && DDI_MISC_DISPLAYABLE_SURFACE == 0x20000u && DDI_BIND_PRESENT == 0x80u);

      /* WrittenPrimaries 的判据：带 MISC_DISPLAYABLE_SURFACE，且分配置了 Primary。
       * 开发板实测应用的翻页模型 / 合成交换链缓冲 0x20002（vkswap 经 D3D11 呈现的那条链）
       * 进表；dwm 自己的交换链缓冲 0x0/0xa8、Blt 帧的源 0x2 不进；只带可显示位、
       * 不共享的主表面也进（不要求 SHARED）；其余位不影响。 */
      CHECK(IsWrittenPrimaryResource(0x20002u, true));
      CHECK(IsWrittenPrimaryResource(0x20000u, true));
      CHECK(IsWrittenPrimaryResource(0x20000u | 0x800u, true));
      CHECK(!IsWrittenPrimaryResource(0x0u, true));
      CHECK(!IsWrittenPrimaryResource(0x2u, true));
      CHECK(!IsWrittenPrimaryResource(0x8u, true));
      CHECK(!IsWrittenPrimaryResource(~0x20000u, true));
      /* 分配没置 Primary 时一律不进：dxgmms2 对这种句柄拒收整次提交
       * （STATUS_INVALID_PARAMETER，开发板上投屏因此全黑） */
      CHECK(!IsWrittenPrimaryResource(0x20002u, false));
      CHECK(!IsWrittenPrimaryResource(0x20000u, false));
      /* 与分配分类连起来核：输入取开发板 dwm 与应用的实测值，Primary 位取
       * SharedAllocPlanFor 的结论，与 CreateSharedResource 写进 ai.Flags.Primary 的同源。
       *   应用的翻页交换链缓冲：0x20002，描述 Flags 0x1 → Primary，进表；
       *   dwm 的主表面：0x20000，描述 Flags 0 → Primary，进表；
       *   dwm 为投屏显示器建的间接呈现缓冲：0x20002，描述 Flags 0x8 与 0x9
       *   （DXGI_DDI_PRIMARY_INDIRECT | OPTIONAL）→ 不置 Primary，不进表。 */
      {
         const SharedAllocInput app_flip = { true, 0x1u, 0u, 0x20002u, DXGI_FMT_B8G8R8A8_UNORM, true };
         const SharedAllocInput dwm_primary = { true, 0x0u, 0u, 0x20000u, DXGI_FMT_B8G8R8A8_UNORM, true };
         const SharedAllocInput indirect_first = { true, 0x8u, 0u, 0x20002u, DXGI_FMT_B8G8R8A8_UNORM, true };
         const SharedAllocInput indirect_rest = { true, 0x9u, 0u, 0x20002u, DXGI_FMT_B8G8R8A8_UNORM, true };
         CHECK(IsWrittenPrimaryResource(app_flip.misc_flags, SharedAllocPlanFor(app_flip).primary));
         CHECK(IsWrittenPrimaryResource(dwm_primary.misc_flags, SharedAllocPlanFor(dwm_primary).primary));
         CHECK(!IsWrittenPrimaryResource(indirect_first.misc_flags,
                                         SharedAllocPlanFor(indirect_first).primary));
         CHECK(!IsWrittenPrimaryResource(indirect_rest.misc_flags,
                                         SharedAllocPlanFor(indirect_rest).primary));
      }

      /* 缺省：Blt、无目的、flip 模型源 → COMPOSE_CB；GPU 交帧的条件不参与 */
      {
         RouteCase in = BaseInputs();
         in.flipmodel_src = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_COMPOSE_CB);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
         /* 回退开关开：走 GDI 读回 */
         in.nocomp_switch = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }
      /* 非 flip 模型源、非 BitBlt 模型源：照旧 GDI 读回 */
      {
         RouteCase in = BaseInputs();
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
         in.nocomp_switch = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }
      /* Flip 帧（dwm 交 IDD）、有目的的帧、软件档：flip 模型源也不改路线 */
      {
         RouteCase in = BaseInputs();
         in.flip = true;
         in.flipmodel_src = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_FLIP_CB);
         in = BaseInputs();
         in.has_dst = true;
         in.flipmodel_src = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_DST_COPY);
         in = BaseInputs();
         in.hw = false;
         in.flipmodel_src = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_SW_FLUSH);
      }
      /* 开关只在会走 COMPOSE_CB 的帧上读 */
      {
         unsigned asked = 0;
         RouteCase in = BaseInputs();
         in.flipmodel_src = true;
         Decide(in, &asked);
         CHECK((asked & ASK_NOCOMP) != 0);
         in.flip = true;                        /* Flip 帧（dwm）不读 */
         Decide(in, &asked);
         CHECK((asked & ASK_NOCOMP) == 0);
         in = BaseInputs();
         in.has_dst = true;
         in.flipmodel_src = true;
         Decide(in, &asked);
         CHECK((asked & ASK_NOCOMP) == 0);
         in = BaseInputs();
         Decide(in, &asked);
         CHECK(asked == 0);
         in = BaseInputs();
         in.hw = false;
         in.flipmodel_src = true;
         Decide(in, &asked);
         CHECK(asked == 0);
         /* 不透明上下文的共享面不看回退开关 */
         in = BaseInputs();
         in.shared_src = true;
         in.window_unknown = true;
         in.nocomp_switch = true;
         CHECK(Decide(in, &asked).route == PRESENT_ROUTE_SHARED_CB);
         CHECK(asked == 0);
      }
      CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_COMPOSE_CB), "compose_present_cb") == 0);

      /* GDI 读回交不出去：没窗口的共享面照旧 S_OK、不读开关；其余回错，开关开 = 改前的跳过 */
      CHECK(GdiMiss(true, true, false) == GDIMISS_OK_SHARED);
      CHECK(GdiMiss(true, true, true) == GDIMISS_OK_SHARED);
      {
         unsigned asked = 0;
         GdiMiss(true, true, true, &asked);
         CHECK(asked == 0);                     /* 没窗口的共享面不读开关 */
         GdiMiss(true, false, false, &asked);
         CHECK(asked == ASK_NOCOMP);
         GdiMiss(false, true, false, &asked);
         CHECK(asked == ASK_NOCOMP);
         GdiMiss(false, false, false, &asked);
         CHECK(asked == ASK_NOCOMP);
      }
      CHECK(GdiMiss(true, false, false) == GDIMISS_ERROR);
      CHECK(GdiMiss(true, false, true) == GDIMISS_OK_LEGACY);
      CHECK(GdiMiss(false, true, false) == GDIMISS_ERROR);      /* 有窗口但格式不支持 */
      CHECK(GdiMiss(false, false, false) == GDIMISS_ERROR);
      CHECK(GdiMiss(false, false, true) == GDIMISS_OK_LEGACY);

      /* 回退开关：缺省关；环境变量恰好 "1" 或两处文件任一在即开 */
      CHECK(!ProcessSwitchOn(NOCOMP_SWITCH, EvaluateProcessSwitch(NOCOMP_SWITCH, NULL, false, false)));
      CHECK(!ProcessSwitchOn(NOCOMP_SWITCH, EvaluateProcessSwitch(NOCOMP_SWITCH, "0", false, false)));
      CHECK(!ProcessSwitchOn(NOCOMP_SWITCH, EvaluateProcessSwitch(NOCOMP_SWITCH, "11", false, false)));
      CHECK(EvaluateProcessSwitch(NOCOMP_SWITCH, "1", false, false) == SWITCH_SOURCE_ENV);
      CHECK(ProcessSwitchOn(NOCOMP_SWITCH, SWITCH_SOURCE_ENV));
      CHECK(EvaluateProcessSwitch(NOCOMP_SWITCH, NULL, true, true) == SWITCH_SOURCE_FIXED_FILE);
      CHECK(EvaluateProcessSwitch(NOCOMP_SWITCH, NULL, false, true) == SWITCH_SOURCE_DLL_FILE);
      CHECK(ProcessSwitchOn(NOCOMP_SWITCH, SWITCH_SOURCE_DLL_FILE));

      CHECK(strcmp(D3D10UMD_NOCOMP_SWITCH_PATH, "C:\\rock5t\\rk_umd_nocomp.txt") == 0);
      CHECK(strcmp(D3D10UMD_NOCOMP_SWITCH_NAME, "rk_umd_nocomp.txt") == 0);
      CHECK(strcmp(D3D10UMD_NOCOMP_SWITCH_ENV, "RK_UMD_NOCOMP") == 0);
   }
}

void
test_present_gpu_copy_route(void)
{
   /* 22. BitBlt 模型交换链的 GPU 交帧（文件头第十二节）：六项条件逐项传入、
    *     第一个不满足的原因、关闭开关三处的次序、拷贝程序没建好时不选；另传入开发板
    *     应用 BitBlt 窗口（0x8/0xa0）、dwm 的无窗口 Blt 帧（Flags=0x1、src=0x2/0xa8）
    *     与 Flip 帧（不读开关）。 */
   {
      /* 源标志的认法：开发板应用 BitBlt 窗口 0x8/0xa0；dwm 的共享面 0x2/0xa8、
       * flip 模型 / 合成交换链 0x20002/0xa8、不带 BIND_PRESENT 的都不是 */
      CHECK(IsBltModelBuffer(0x8u, 0xa0u));
      CHECK(!IsBltModelBuffer(0x2u, 0xa8u));
      CHECK(!IsBltModelBuffer(0x20002u, 0xa8u));
      CHECK(!IsBltModelBuffer(0x8u, 0x20u));

      /* 六项全满足：选 GPU 交帧（path 串与预期 `gpu_copy_present_cb` 逐字相同） */
      {
         PresentRouteDecision d = Decide(GpuInputs());
         CHECK(d.route == PRESENT_ROUTE_GPU_COPY_CB);
         CHECK(d.reason == PRESENT_GPU_OK);
         CHECK(strcmp(PresentRouteName(d.route), "gpu_copy_present_cb") == 0);
      }

      /* 逐项不满足：落 GDI 读回，reason 是第一个不满足的条件 */
      {
         RouteCase in = GpuInputs();
         in.blt_model_src = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
      }
      {
         RouteCase in = GpuInputs();
         in.has_window = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NO_WINDOW);
      }
      {
         RouteCase in = GpuInputs();
         in.client_size_match = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_CLIENT_SIZE);
      }
      {
         RouteCase in = GpuInputs();
         in.format_ok = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_FORMAT);
      }
      {
         RouteCase in = GpuInputs();
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);
      }
      /* 拷贝程序没建成或登记失败（d3d10umd_present_kit 回 NULL）：不选新路线 */
      {
         RouteCase in = GpuInputs();
         in.kit_ready = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }

      /* 次序：后面的条件为真或为假都不越过前面的；全部满足才选 */
      {
         RouteCase in = GpuInputs();
         in.has_window = false;
         in.client_size_match = false;
         in.format_ok = false;
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_NO_WINDOW);
         in = GpuInputs();
         in.client_size_match = false;
         in.format_ok = false;
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_CLIENT_SIZE);
         in = GpuInputs();
         in.format_ok = false;
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_FORMAT);
         in = GpuInputs();
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_SWITCH);
      }
   }
}

void
test_present_gpu_switch_and_reasons(void)
{
   {
      /* 关闭开关的判定：环境变量 → 固定路径 → DLL 同目录，前面的赢；只有恰好 "0"
       * 算关，写错的值按缺省开 */
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, NULL, false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "1", false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "", false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "00", false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "0 ", false, false) == SWITCH_SOURCE_DEFAULT);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "0", false, false) == SWITCH_SOURCE_ENV);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "0", true, true) == SWITCH_SOURCE_ENV);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, NULL, true, false) == SWITCH_SOURCE_FIXED_FILE);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, "1", true, true) == SWITCH_SOURCE_FIXED_FILE);
      CHECK(EvaluateProcessSwitch(BLTGPU_SWITCH, NULL, false, true) == SWITCH_SOURCE_DLL_FILE);
      CHECK(ProcessSwitchOn(BLTGPU_SWITCH, SWITCH_SOURCE_DEFAULT));
      CHECK(!ProcessSwitchOn(BLTGPU_SWITCH, SWITCH_SOURCE_ENV));
      CHECK(!ProcessSwitchOn(BLTGPU_SWITCH, SWITCH_SOURCE_FIXED_FILE));
      CHECK(!ProcessSwitchOn(BLTGPU_SWITCH, SWITCH_SOURCE_DLL_FILE));
      CHECK(strcmp(D3D10UMD_BLTGPU_SWITCH_ENV, "RK_UMD_BLTGPU") == 0);
      CHECK(strcmp(D3D10UMD_BLTGPU_OFF_SWITCH_PATH,
                   "C:\\rock5t\\rk_umd_bltgpu_off.txt") == 0);
      CHECK(strcmp(D3D10UMD_BLTGPU_OFF_SWITCH_NAME, "rk_umd_bltgpu_off.txt") == 0);

      /* 开关只在可能走 GPU 交帧的帧上读：BitBlt 模型、无目的、非 Flip、硬件档 */
      {
         unsigned asked = 0;
         RouteCase in = GpuInputs();
         Decide(in, &asked);
         CHECK(asked == (ASK_WINDOW | ASK_SIZE | ASK_FORMAT | ASK_AFBC | ASK_SWITCH | ASK_KIT));
         in.flip = true;                        /* Flip 帧不读 */
         Decide(in, &asked);
         CHECK(asked == 0);
         in = GpuInputs();
         in.has_dst = true;
         Decide(in, &asked);
         CHECK(asked == 0);
         in = GpuInputs();
         in.blt_model_src = false;
         Decide(in, &asked);
         CHECK(asked == 0);
         in = GpuInputs();
         in.hw = false;
         Decide(in, &asked);
         CHECK(asked == 0);
         /* 窗口、尺寸、格式任一不满足就不读开关、不建拷贝程序 */
         in = GpuInputs();
         in.client_size_match = false;
         Decide(in, &asked);
         CHECK((asked & (ASK_SWITCH | ASK_KIT)) == 0);
         /* 开关关着时不建拷贝程序 */
         in = GpuInputs();
         in.gpu_switch_on = false;
         Decide(in, &asked);
         CHECK((asked & ASK_SWITCH) != 0 && (asked & ASK_KIT) == 0);
      }

      /* 源是 AFBC（格式在接的族里）：改走中转（第 56 节），不再落 GDI 读回；格式不符
       * （又换算不了）先于它；中转同样要开关开着、拷贝程序就绪，原因照写那两项 */
      {
         RouteCase in = GpuInputs();
         in.src_afbc = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_RESOLVE_CB);
         CHECK(d.reason == PRESENT_GPU_OK);
         CHECK(d.stage == PRESENT_STAGE_AFBC);
         in.format_ok = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_FORMAT);
         in = GpuInputs();
         in.src_afbc = true;
         in.gpu_switch_on = false;
         in.kit_ready = false;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_SWITCH);
         in.gpu_switch_on = true;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_KIT);
         /* 直接交帧的帧不走中转 */
         CHECK(Decide(GpuInputs()).stage == PRESENT_STAGE_NONE);
      }

      /* 开发板原值：dwm 的无窗口 Blt 帧（Flags=0x1、src=0x2/0xa8）路线不变（GDI
       * 读回）；源是共享面，所以先按"不是 BitBlt 模型后备缓冲"落回。
 */
      {
         RouteCase in = BaseInputs();
         in.has_window = false;
         in.flip = false;
         in.flipmodel_src = IsFlipModelBuffer(0x2u, 0xa8u);
         in.blt_model_src = IsBltModelBuffer(0x2u, 0xa8u);
         in.client_size_match = false;
         in.format_ok = false;
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
      }
      /* dwm 的 Flip 帧（开发板 Flags=0x2、src=0x20000/0xa8）：关闭开关怎么设都是
       * FLIP_CB（根本不读开关） */
      {
         RouteCase in = BaseInputs();
         in.flip = true;
         in.has_window = false;
         in.flipmodel_src = IsFlipModelBuffer(0x20000u, 0xa8u);
         in.gpu_switch_on = false;
         CHECK(Decide(in).route == PRESENT_ROUTE_FLIP_CB);
         in.gpu_switch_on = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_FLIP_CB);
      }

      /* 每种原因都有日志串；OK 不是"原因"，总数枚举以 COUNT 收尾 */
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_OK), "gpu copy") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_NOT_CANDIDATE),
                   "not a candidate for the gpu copy route") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_NOT_BLT_MODEL),
                   "not a bitblt-model back buffer") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_NO_WINDOW), "no window") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_CLIENT_SIZE),
                   "back buffer size != client size") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_FORMAT),
                   "format is not a B8G8R8A8/R8G8B8A8/R10G10B10A2 family") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_SWITCH),
                   "RK_UMD_BLTGPU switch off") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_AFBC_SOURCE),
                   "source is AFBC, the copy program reads linear memory") == 0);
      CHECK(strcmp(PresentGpuReasonName(PRESENT_GPU_REASON_KIT), "present kit not ready") == 0);
      CHECK((unsigned)PRESENT_GPU_REASON_COUNT == 9u);
   }
}

void
test_gdi_readback_10bit(void)
{
   /* 23. GDI 读回的 10 位像素与 FormatTranslate 的格式号
    *    R10G10B10A2_UNORM 的后备缓冲走 GDI 读回时逐像素转成 32bpp BI_RGB。
    *    边界值：全 0、全 1、各通道单独最大、A 的四档。 */
   {
      /* 全 0：四个通道都是 0 */
      CHECK(Rgb10A2ToBgrx(0x00000000u) == 0x00000000u);
      /* 全 1：R=G=B=1023、A=3，转出来四个字节都是 0xFF */
      CHECK(Rgb10A2ToBgrx(0xFFFFFFFFu) == 0xFFFFFFFFu);
      /* 各通道单独最大：返回值低字节到高字节是 B,G,R,A */
      CHECK(Rgb10A2ToBgrx(0x000003FFu) == 0x00FF0000u);   /* 只有 R=1023 */
      CHECK(Rgb10A2ToBgrx(0x000FFC00u) == 0x0000FF00u);   /* 只有 G=1023 */
      CHECK(Rgb10A2ToBgrx(0x3FF00000u) == 0x000000FFu);   /* 只有 B=1023 */
      CHECK(Rgb10A2ToBgrx(0xC0000000u) == 0xFF000000u);   /* 只有 A=3 */
      /* RGB 全 1、A=0：DIB 的 X 字节是 0（A2=0 不写成不透明） */
      CHECK(Rgb10A2ToBgrx(0x3FFFFFFFu) == 0x00FFFFFFu);
      /* A 的另外两档：1 -> 0x55、2 -> 0xAA（乘 85） */
      CHECK(Rgb10A2ToBgrx(0x40000000u) == 0x55000000u);
      CHECK(Rgb10A2ToBgrx(0x80000000u) == 0xAA000000u);
      /* 四舍五入：R=1、2 缩到 0，R=3 缩到 1，R=512 缩到 128 */
      CHECK(Rgb10A2ToBgrx(0x00000001u) == 0x00000000u);
      CHECK(Rgb10A2ToBgrx(0x00000002u) == 0x00000000u);
      CHECK(Rgb10A2ToBgrx(0x00000003u) == 0x00010000u);
      CHECK(Rgb10A2ToBgrx(0x00000200u) == 0x00800000u);

      /* 格式号：名字表里没有的格式（200 不在 DXGI_FORMAT 与 FormatToName 的表里）
       * 在日志里写格式号。 */
      {
         char text[96];

         UnsupportedDxgiFormatText(text, sizeof text, 200u, "???");
         CHECK(strcmp(text, "unsupported DXGI format 200 (unknown)") == 0);
         /* 名字已知的格式：数字与名字都写。87 是开发板交换链的 B8G8R8A8_UNORM */
         UnsupportedDxgiFormatText(text, sizeof text, 87u, "DXGI_FORMAT_B8G8R8A8_UNORM");
         CHECK(strcmp(text, "unsupported DXGI format 87 (DXGI_FORMAT_B8G8R8A8_UNORM)") == 0);
         /* 名字指针为空也写 unknown；缓冲区很小也不越界 */
         UnsupportedDxgiFormatText(text, sizeof text, 90u, NULL);
         CHECK(strcmp(text, "unsupported DXGI format 90 (unknown)") == 0);
         UnsupportedDxgiFormatText(text, 8, 200u, "???");
         CHECK(text[7] == '\0');
      }
   }
}

void
test_present_convert_10bit(void)
{
   /* 24. GPU 交帧接 10 位格式与转换变体的参照函数
    *    格式族判定（PresentBltGpuFormatOk）传入接的五种与不接的几种，并原样传入开发板
    *    Godot 兼容模式交换链的 R10G10B10A2_UNORM；选路对这一格式传入"变体就绪 /
    *    没就绪 / 关闭开关"三种情况；转换参照函数（PresentConv10To8）对第 23 节的
    *    全部边界值与 10 位通道全扫一遍，BGRA 序与 CPU 读回的 Rgb10A2ToBgrx 逐值
    *    相同，RGBA 序只有第 0、2 字节对调。 */
   {
      /* 格式族：接的五种（写死的号与 gallium 枚举同值，DxgiFns.cpp 有 static_assert） */
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_B8G8R8A8_UNORM));
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_B8G8R8A8_SRGB));
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_R8G8B8A8_UNORM));
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_R8G8B8A8_SRGB));
      CHECK(PresentBltGpuFormatOk(PRESENT_GPU_FMT_R10G10B10A2_UNORM));
      /* 开发板 Godot 兼容模式的后备缓冲就是这个格式（写死值原样传入）
 */
      CHECK(PRESENT_GPU_FMT_R10G10B10A2_UNORM == 114u);
      /* 不接的：NONE、R16G16B16A16_UNORM（60）、R8_UINT（73）、R10G10B10A2_UINT
       * （112，整数版不是 UNORM）、R11G11B10_FLOAT（124）、B5G6R5_UNORM（309） */
      CHECK(!PresentBltGpuFormatOk(0u));
      CHECK(!PresentBltGpuFormatOk(60u));
      CHECK(!PresentBltGpuFormatOk(73u));
      CHECK(!PresentBltGpuFormatOk(112u));
      CHECK(!PresentBltGpuFormatOk(124u));
      CHECK(!PresentBltGpuFormatOk(309u));

      /* 选路三情况：10 位帧、其余五项全满足 */
      {
         /* 变体就绪（拷贝程序三段都建好、第 2 版登记被收）：选 GPU 交帧 */
         RouteCase in = GpuInputs();
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_R10G10B10A2_UNORM);
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GPU_COPY_CB);
         CHECK(d.reason == PRESENT_GPU_OK);
      }
      {
         /* 没就绪（第三个变体建不成或登记被拒，d3d10umd_present_kit 回 NULL）：
          * GDI 读回，原因落在拷贝程序那一项 */
         RouteCase in = GpuInputs();
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_R10G10B10A2_UNORM);
         in.kit_ready = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }
      {
         /* 关闭开关：GDI 读回，原因落在开关那一项（10 位帧不读格式以外的优待） */
         RouteCase in = GpuInputs();
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_R10G10B10A2_UNORM);
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);
      }

      /* 转换参照函数：第 23 节的边界值，BGRA 序与 CPU 读回逐值相同 */
      {
         const unsigned pixels[] = {
            0x00000000u, 0xFFFFFFFFu, 0x000003FFu, 0x000FFC00u, 0x3FF00000u,
            0xC0000000u, 0x3FFFFFFFu, 0x40000000u, 0x80000000u,
            0x00000001u, 0x00000002u, 0x00000003u, 0x00000200u,
         };
         for (unsigned i = 0; i < sizeof(pixels) / sizeof(pixels[0]); i++) {
            const unsigned cpu = Rgb10A2ToBgrx(pixels[i]);
            const unsigned bgra = PresentConv10To8(pixels[i], PRESENT_ORDER_BGRA);
            const unsigned rgba = PresentConv10To8(pixels[i], PRESENT_ORDER_RGBA);
            CHECK(bgra == cpu);
            /* RGBA 序 = BGRA 序对调第 0、2 字节（G、A 两字节不动） */
            CHECK(rgba == ((bgra & 0xff00ff00u) |
                           ((bgra & 0x000000ffu) << 16) |
                           ((bgra >> 16) & 0x000000ffu)));
         }
      }
      /* 10 位通道逐值：R 走 0～1023 全扫（G、B、A 固定），BGRA 序与 CPU 同算。
       * RGBA 序 = 对调 R、B 通道后再按 BGRA 序打包（新像素的 R 位放旧 B 的 100、
       * G 位的 512 不动、B 位放旧 R 的 r）。 */
      for (unsigned r = 0; r <= 1023u; r++) {
         const unsigned pixel = r | (512u << 10) | (100u << 20) | (2u << 30);
         CHECK(PresentConv10To8(pixel, PRESENT_ORDER_BGRA) == Rgb10A2ToBgrx(pixel));
         CHECK(PresentConv10To8(pixel, PRESENT_ORDER_RGBA) ==
               Rgb10A2ToBgrx((100u) | (512u << 10) | (r << 20) | (2u << 30)));
      }
      /* 字节序的取值与内核契约头同值（0 = BGRA、1 = RGBA），别的值按 RGBA 不用 */
      CHECK(PRESENT_ORDER_BGRA == 0u && PRESENT_ORDER_RGBA == 1u);
   }
}

void
test_direct_flip(void)
{
   /* 24. 直接翻转的用户态询问（文件头第十三节）：CheckDirectFlipSupportFor 的
    *     条件逐项传入——两份都在、都有 KMT 分配、2D、单级单层单采样、同宽高、
    *     同格式、同修饰符、同行距（且非 0）、格式能扫描、不带 IMMEDIATE。 */
   {
      const DirectFlipResource app = BaseFlipApp();
      const DirectFlipResource dwm = BaseFlipApp();

      CHECK(DDI_CHECK_DIRECT_FLIP_IMMEDIATE == 0x1u);
      CHECK(DFLIP_TARGET_2D == 2u);

      /* 开发板实测的一对：回 TRUE */
      {
         DirectFlipDecision d = CheckDirectFlipSupportFor(app, dwm, 0);
         CHECK(d.supported && d.reason == DFLIP_OK);
      }
      /* 句柄与分配 */
      {
         DirectFlipResource a = app;
         a.present = false;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_NO_RESOURCE);
         CHECK(CheckDirectFlipSupportFor(dwm, a, 0).reason == DFLIP_NO_RESOURCE);
         a = app;
         a.has_allocation = false;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_NO_ALLOCATION);
         CHECK(CheckDirectFlipSupportFor(dwm, a, 0).reason == DFLIP_NO_ALLOCATION);
      }
      /* 维度：gallium target 0～8 只有 2D 过 */
      for (unsigned t = 0; t <= 8; t++) {
         DirectFlipResource a = app;
         a.target = t;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).supported == (t == DFLIP_TARGET_2D));
         if (t != DFLIP_TARGET_2D)
            CHECK(CheckDirectFlipSupportFor(dwm, a, 0).reason == DFLIP_NOT_2D);
      }
      /* mip、层、采样（采样数 0 是 gallium 的"没有标记"，按单采样） */
      {
         DirectFlipResource a = app;
         a.mip_levels = 2;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_MIP);
         a = app;
         a.array_size = 2;
         CHECK(CheckDirectFlipSupportFor(dwm, a, 0).reason == DFLIP_ARRAY);
         a = app;
         a.samples = 4;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_SAMPLES);
         a.samples = 0;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).supported);
      }
      /* 尺寸、格式、修饰符、行距：两份不同即拒，按 rosumd */
      {
         DirectFlipResource a = app;
         a.width = 1919;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_SIZE);
         a = app;
         a.height = 1081;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_SIZE);
         a = app;
         a.format = DXGI_FMT_B8G8R8A8_UNORM_SRGB;   /* 同族也算不同格式 */
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_FORMAT);
         a = app;
         a.modifier = d3d10umd_afbc_primary::MODIFIER_AFBC;   /* 1920 宽两种布局行距都是 7680 */
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_MODIFIER);
         a = app;
         a.pitch = 5632;
         CHECK(CheckDirectFlipSupportFor(a, dwm, 0).reason == DFLIP_PITCH);
         /* 两份都取不到行距（0）也不放行 */
         a = app;
         DirectFlipResource d = dwm;
         a.pitch = 0;
         d.pitch = 0;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_PITCH);
      }
      /* 能否扫描：10 位线性不能扫描（与共享分配分类同一判定），按 AFBC 建能扫描；
       * R16G16B16A16_FLOAT 不能扫描；R8G8B8A8_UNORM 线性能扫描 */
      {
         DirectFlipResource a = app, d = dwm;
         a.format = d.format = DXGI_FMT_R10G10B10A2_UNORM;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_NOT_SCANNABLE);
         a.modifier = d.modifier = d3d10umd_afbc_primary::MODIFIER_AFBC;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).supported);
         a = app;
         d = dwm;
         a.format = d.format = DXGI_FMT_R16G16B16A16_FLOAT;
         a.pitch = d.pitch = 15360;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_NOT_SCANNABLE);
         a.format = d.format = DXGI_FMT_R8G8B8A8_UNORM;
         a.pitch = d.pitch = 7680;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).supported);
         a.format = d.format = 0u;   /* DXGI_FORMAT_UNKNOWN */
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_NOT_SCANNABLE);
      }
      /* AFBC 的一对（1366 宽：线性 256 字节对齐的行距 5632，AFBC 的 WSI 行距 5504） */
      {
         DirectFlipResource a = app, d = dwm;
         a.width = d.width = 1366;
         a.height = d.height = 768;
         a.modifier = d.modifier = d3d10umd_afbc_primary::MODIFIER_AFBC;
         a.pitch = d.pitch = 5504;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).supported);
         d.modifier = 0;
         d.pitch = 5632;
         CHECK(CheckDirectFlipSupportFor(a, d, 0).reason == DFLIP_MODIFIER);
      }
      /* 查问标志：IMMEDIATE 拒，其余位不影响；未定取值全 1 含 IMMEDIATE */
      CHECK(CheckDirectFlipSupportFor(app, dwm, DDI_CHECK_DIRECT_FLIP_IMMEDIATE).reason ==
            DFLIP_IMMEDIATE);
      CHECK(CheckDirectFlipSupportFor(app, dwm, 0x2u).supported);
      CHECK(CheckDirectFlipSupportFor(app, dwm, 0xffffffffu).reason == DFLIP_IMMEDIATE);
      /* 原因串：每个取值都有、两两不同 */
      for (int r = 0; r < (int)DFLIP_REASON_COUNT; r++) {
         const char *name = DirectFlipReasonName((DirectFlipReason)r);
         CHECK(name != NULL && name[0] != '?');
         for (int j = 0; j < r; j++)
            CHECK(strcmp(name, DirectFlipReasonName((DirectFlipReason)j)) != 0);
      }
      CHECK(strcmp(DirectFlipReasonName(DFLIP_OK), "compatible") == 0);
      CHECK(strcmp(DirectFlipReasonName(DFLIP_REASON_COUNT), "?") == 0);
   }
}

void
test_present_context_and_window_unknown(void)
{
   /* 44. 呈现入参 pDXGIContext 的形态（UmdPolicy.h 的 ClassifyPresentContext）与
    *     窗口不明时的选路。开发板实测：旧档（11.1 接口，Interface=0x000b000f
    *     Version=0x0000000a，1.2 表）dwm 收到 0x000000FD70CFD0E8；2.6 档
    *     （Interface=0x000b0027 Version=0x00040000，1.5 表）dwm 的叠加呈现依次收到
    *     1、2、3，LogonUI 的 Present1（两个面、hDst=0、Flags=0x1、源 0x2/0xa8）把它
    *     当地址读 hWindow 即访问冲突。 */
   {
      const DxgiTableVersion old_table = DxgiTableFor(0x000b000fu, 0x0000000au);
      const DxgiTableVersion new_table = DxgiTableFor(0x000b0027u, 0x00040000u);
      CHECK(old_table == DXGI_TABLE_1_2);
      CHECK(new_table == DXGI_TABLE_1_6_1);

      /* 开发板实测的四个值 */
      CHECK(ClassifyPresentContext(old_table, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_KMT_PRESENT);
      CHECK(ClassifyPresentContext(new_table, 1u) == PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(new_table, 2u) == PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(new_table, 3u) == PRESENT_CONTEXT_OPAQUE);

      /* 1.4 / 1.5 表上任何非零值都不解引用，地址样的值也一样 */
      CHECK(ClassifyPresentContext(new_table, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(DXGI_TABLE_1_4, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(DxgiTableFor(0x000b0020u, 0x00000009u), 1u) ==
            PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(new_table, 0xFFFFFFFFFFFFFFFFull) ==
            PRESENT_CONTEXT_OPAQUE);

      /* 空值：每张表都是 NONE */
      for (unsigned t = DXGI_TABLE_1_0; t <= DXGI_TABLE_1_6_1; ++t) {
         CHECK(ClassifyPresentContext((DxgiTableVersion)t, 0u) == PRESENT_CONTEXT_NONE);
      }

      /* 1.0～1.3 表：用户态最低地址 0x10000 以下的非零值不是地址 */
      CHECK(ClassifyPresentContext(old_table, 1u) == PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(old_table, 0xFFFFu) == PRESENT_CONTEXT_OPAQUE);
      CHECK(ClassifyPresentContext(old_table, 0x10000u) == PRESENT_CONTEXT_KMT_PRESENT);
      CHECK(ClassifyPresentContext(DXGI_TABLE_1_0, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_KMT_PRESENT);
      CHECK(ClassifyPresentContext(DXGI_TABLE_1_3, 0x000000FD70CFD0E8ull) ==
            PRESENT_CONTEXT_KMT_PRESENT);
      CHECK(ClassifyPresentContext(DXGI_TABLE_1_3, 2u) == PRESENT_CONTEXT_OPAQUE);

      CHECK(strcmp(PresentContextFormName(PRESENT_CONTEXT_NONE), "NULL") == 0);
      CHECK(strcmp(PresentContextFormName(PRESENT_CONTEXT_KMT_PRESENT),
                   "D3DKMT_PRESENT address") == 0);
      CHECK(strcmp(PresentContextFormName(PRESENT_CONTEXT_OPAQUE),
                   "opaque runtime value") == 0);

      /* LogonUI 与 dwm 的共享面帧：源 0x2/0xa8、hDst=0、Flags=0x1，不是 BitBlt 模型。
       * 开发板实测：2.6 档 dwm 的 Present1 依次收到 pDXGIContext 1、2、3，驱动没交
       * pfnPresentCb 时任务栏不出、新窗口不上屏。不透明上下文下这一帧交 pfnPresentCb
       * （SHARED_CB），不进 GPU 交帧的考虑范围。依据：pDXGIContext 原样交给交帧回调，
       * 目的分配为 0 时目的由运行时定 [SDK: um/dxgiddi.h 的 DXGI_DDI_ARG_PRESENT]。 */
      {
         RouteCase in = BaseInputs();
         in.flipmodel_src = IsFlipModelBuffer(0x2u, 0xa8u);
         in.blt_model_src = IsBltModelBuffer(0x2u, 0xa8u);
         in.shared_src = (0x2u & DDI_MISC_SHARED) != 0;
         CHECK(!in.flipmodel_src && !in.blt_model_src && in.shared_src);
         for (uint64_t v = 1; v <= 3; ++v) {
            in.window_unknown =
               ClassifyPresentContext(new_table, v) == PRESENT_CONTEXT_OPAQUE;
            PresentRouteDecision d = Decide(in);
            CHECK(d.route == PRESENT_ROUTE_SHARED_CB);
            CHECK(d.reason == PRESENT_GPU_REASON_NOT_CANDIDATE);
         }
         CHECK(strcmp(PresentRouteName(PRESENT_ROUTE_SHARED_CB), "shared_present_cb") == 0);

         /* 1.4 表（2.0 接口，Interface=0x000b0020 Version=0x00000009）同样不透明 */
         in.window_unknown =
            ClassifyPresentContext(DxgiTableFor(0x000b0020u, 0x00000009u), 1u) ==
            PRESENT_CONTEXT_OPAQUE;
         CHECK(Decide(in).route == PRESENT_ROUTE_SHARED_CB);
      }

      /* 旧档不变：1.2 表的内核呈现结构地址（开发板实测 dwm 收到 0x000000FD70CFD0E8，
       * 叠加呈现收到 0x000000DDE7CFCFE8）下共享面照旧落 GDI 读回，读回没有落点时按
       * "没窗口的共享面"回 S_OK（开发板实测：旧档 dwm 的 1024×832 共享面帧这样处理，
       * 屏幕正常）。 */
      {
         RouteCase in = BaseInputs();
         in.shared_src = true;
         const uint64_t addrs[] = { 0x000000FD70CFD0E8ull, 0x000000DDE7CFCFE8ull };
         for (unsigned i = 0; i < sizeof addrs / sizeof addrs[0]; ++i) {
            in.window_unknown =
               ClassifyPresentContext(old_table, addrs[i]) == PRESENT_CONTEXT_OPAQUE;
            CHECK(!in.window_unknown);
            PresentRouteDecision d = Decide(in);
            CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
            CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
         }
         CHECK(GdiMiss(true, true, false) == GDIMISS_OK_SHARED);

         /* 运行时没给（空值）：任何表都不是不透明值，照旧落 GDI 读回 */
         for (unsigned t = DXGI_TABLE_1_0; t <= DXGI_TABLE_1_6_1; ++t) {
            in.window_unknown =
               ClassifyPresentContext((DxgiTableVersion)t, 0u) == PRESENT_CONTEXT_OPAQUE;
            CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
         }
      }

      /* 表版本逐个输入：地址样的值只在 1.4 / 1.5 表下改走 SHARED_CB；0x10000 以下的
       * 非零值在每张表上都不是地址，都走 SHARED_CB */
      {
         RouteCase in = BaseInputs();
         in.shared_src = true;
         for (unsigned t = DXGI_TABLE_1_0; t <= DXGI_TABLE_1_6_1; ++t) {
            const DxgiTableVersion table = (DxgiTableVersion)t;
            in.window_unknown = ClassifyPresentContext(table, 0x000000FD70CFD0E8ull) ==
                                PRESENT_CONTEXT_OPAQUE;
            CHECK(Decide(in).route ==
                  (t >= DXGI_TABLE_1_4 ? PRESENT_ROUTE_SHARED_CB : PRESENT_ROUTE_GDI_READBACK));
            in.window_unknown = ClassifyPresentContext(table, 3u) == PRESENT_CONTEXT_OPAQUE;
            CHECK(Decide(in).route == PRESENT_ROUTE_SHARED_CB);
         }
         /* WDDM 1.3 接口（Interface=0x000b0010 Version=0x00010000）是 1.3 表，地址照旧读 */
         in.window_unknown =
            ClassifyPresentContext(DxgiTableFor(0x000b0010u, 0x00010000u),
                                   0x000000FD70CFD0E8ull) == PRESENT_CONTEXT_OPAQUE;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }

      /* 呈现标志逐值输入（DXGI_DDI_PRESENT_FLAGS [SDK: um/dxgiddi.h]）：只有 Flip
       * 位改路线；0（既不是 Blt 也不是 Flip 的未指定值）、Blt、AllowTearing、
       * NoScanoutTransform 都按非 Flip 走 SHARED_CB；带 Flip 位的走 FLIP_CB（开发板实测
       * dwm 交 IDD 的帧是 Flags=0x2、源 0x2/0xa8） */
      {
         const unsigned flags[] = { 0x0u, 0x1u, 0x2u, 0x3u, 0x10u, 0x40u, 0x12u };
         for (unsigned i = 0; i < sizeof flags / sizeof flags[0]; ++i) {
            RouteCase in = BaseInputs();
            in.shared_src = true;
            in.window_unknown = true;
            in.flip = (flags[i] & 0x2u) != 0;
            CHECK(Decide(in).route ==
                  (in.flip ? PRESENT_ROUTE_FLIP_CB : PRESENT_ROUTE_SHARED_CB));
         }
      }
   }
}

void
test_present_route_window_unknown(void)
{
   {
      /* 有目的、软件档不改：共享面、不透明上下文、hDst 非零走 GPU 拷到目的；软件档
       * 照旧 flush_frontbuffer */
      {
         RouteCase in = BaseInputs();
         in.shared_src = true;
         in.window_unknown = true;
         in.has_dst = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_DST_COPY);
         in.has_dst = false;
         in.hw = false;
         CHECK(Decide(in).route == PRESENT_ROUTE_SW_FLUSH);
      }

      /* flip 模型 / 合成交换链（0x20002/0xa8）照旧走 COMPOSE_CB；回退开关开着时不改道
       * 到 SHARED_CB，按开关的约定落 GDI 读回 */
      {
         RouteCase in = BaseInputs();
         in.flipmodel_src = IsFlipModelBuffer(0x20002u, 0xa8u);
         in.shared_src = (0x20002u & DDI_MISC_SHARED) != 0;
         in.window_unknown = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_COMPOSE_CB);
         in.nocomp_switch = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_GDI_READBACK);
      }

      /* 共享面不看 BIND_PRESENT：0x2/0x28（渲染目标加着色器资源，不带 PRESENT）同样交
       * 回调；不共享又不是 BitBlt 模型（0x0/0x28）照旧落 GDI 读回，没窗口回
       * DXGI_DDI_ERR_UNSUPPORTED */
      {
         RouteCase in = BaseInputs();
         in.window_unknown = true;
         in.blt_model_src = IsBltModelBuffer(0x2u, 0x28u);
         in.shared_src = (0x2u & DDI_MISC_SHARED) != 0;
         CHECK(Decide(in).route == PRESENT_ROUTE_SHARED_CB);
         in.blt_model_src = IsBltModelBuffer(0x0u, 0x28u);
         in.shared_src = (0x0u & DDI_MISC_SHARED) != 0;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
         CHECK(GdiMiss(true, false, false) == GDIMISS_ERROR);
      }

      /* 窗口不明的 BitBlt 模型帧（开发板应用窗口的源 0x8/0xa0）：不判窗口与尺寸，
       * 其余三项照判 */
      {
         RouteCase in = GpuInputs();
         in.blt_model_src = IsBltModelBuffer(0x8u, 0xa0u);
         in.has_window = false;
         in.client_size_match = false;
         in.window_unknown = true;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GPU_COPY_CB);
         CHECK(d.reason == PRESENT_GPU_OK);

         in.format_ok = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_FORMAT);

         in.format_ok = true;
         in.gpu_switch_on = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);

         in.gpu_switch_on = true;
         in.kit_ready = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }

      /* 窗口已知（KMT_PRESENT）时两项照旧判：没窗口、尺寸不符各落 GDI 读回 */
      {
         RouteCase in = GpuInputs();
         in.has_window = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_NO_WINDOW);
         in = GpuInputs();
         in.client_size_match = false;
         CHECK(Decide(in).reason == PRESENT_GPU_REASON_CLIENT_SIZE);
      }

      /* Flip、有目的与合成交换链的帧不受 window_unknown 影响 */
      {
         RouteCase in = BaseInputs();
         in.window_unknown = true;
         in.flip = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_FLIP_CB);
         in = BaseInputs();
         in.window_unknown = true;
         in.has_dst = true;
         CHECK(Decide(in).route == PRESENT_ROUTE_DST_COPY);
         in = BaseInputs();
         in.window_unknown = true;
         in.flipmodel_src = IsFlipModelBuffer(0x20002u, 0xa8u);
         CHECK(Decide(in).route == PRESENT_ROUTE_COMPOSE_CB);
      }
   }
}

void
test_present1_args(void)
{
   /* 45. pfnPresent1 的入参核对（UmdPolicy.h 的 CheckPresent1Args）。开发板实测
    *     （2.6 接口，用户态驱动日志）：dwm 每次交 1 个面，LogonUI 一次交 2 个面，
    *     两者都是 hDst=0、dstSub=0、DirtyRects=0、Flags=0x1、FlipInterval=0。日志
    *     没有记面句柄与 pDirtyRects 的值，这里句柄取非零的代表值，脏矩形数组在
    *     个数为 0 时有与没有各输入一遍。 */
   {
      const TestPresentSurface dwm[1] = { { 0x1000u, 0u } };
      const TestPresentSurface logonui[2] = { { 0x1000u, 0u }, { 0x2000u, 0u } };

      /* 开发板实测：dwm，1 个面、DirtyRects=0 */
      for (unsigned has_array = 0; has_array <= 1; ++has_array) {
         const Present1ArgCheck c =
            CheckPresent1Args(dwm, 1u, TestSurfaceIsNull, has_array != 0, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         CHECK(c.surface == 0u);
      }

      /* 开发板实测：LogonUI，2 个面、DirtyRects=0。两个面都核对，核对通过。 */
      for (unsigned has_array = 0; has_array <= 1; ++has_array) {
         const Present1ArgCheck c =
            CheckPresent1Args(logonui, 2u, TestSurfaceIsNull, has_array != 0, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         CHECK(c.surface == 0u);
      }

      /* 核对把每个面都读一遍，次序是数组次序 */
      g_surface_reads = 0;
      CHECK(CheckPresent1Args(logonui, 2u, CountingSurfaceIsNull, false, 0u).verdict ==
            PRESENT1_ARGS_OK);
      CHECK(g_surface_reads == 2u);

      /* 面数为 0：有数组也无效，一个面都不读 */
      g_surface_reads = 0;
      {
         const Present1ArgCheck c =
            CheckPresent1Args(logonui, 0u, CountingSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NO_SURFACES);
         CHECK(c.surface == 0u);
         CHECK(g_surface_reads == 0u);
      }

      /* 数组为空：面数写 0、1、2 与全 1 都无效，不按面数去读 */
      {
         const unsigned counts[] = { 0u, 1u, 2u, 0xFFFFFFFFu };
         g_surface_reads = 0;
         for (unsigned i = 0; i < sizeof counts / sizeof counts[0]; ++i) {
            const Present1ArgCheck c =
               CheckPresent1Args(NULL, counts[i], CountingSurfaceIsNull, false, 0u);
            CHECK(c.verdict == PRESENT1_ARGS_NO_SURFACE_ARRAY);
            CHECK(c.surface == 0u);
         }
         CHECK(g_surface_reads == 0u);
      }

      /* 第二个面句柄为空（LogonUI 的形态改一处）：整个调用无效，写回下标 1；
       * 第一个面为空写回 0；两个都空写回第一个 */
      {
         const TestPresentSurface second_null[2] = { { 0x1000u, 0u }, { 0u, 0u } };
         const TestPresentSurface first_null[2] = { { 0u, 0u }, { 0x2000u, 0u } };
         const TestPresentSurface both_null[2] = { { 0u, 0u }, { 0u, 0u } };
         const TestPresentSurface third_null[3] = {
            { 0x1000u, 0u }, { 0x2000u, 0u }, { 0u, 1u },
         };
         Present1ArgCheck c =
            CheckPresent1Args(second_null, 2u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 1u);
         c = CheckPresent1Args(first_null, 2u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 0u);
         c = CheckPresent1Args(both_null, 2u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 0u);
         c = CheckPresent1Args(third_null, 3u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 2u);
         /* 只交前一个面时第二个面的空句柄不在范围内 */
         c = CheckPresent1Args(second_null, 1u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         /* 单个面句柄为空（dwm 的形态改一处） */
         c = CheckPresent1Args(both_null, 1u, TestSurfaceIsNull, false, 0u);
         CHECK(c.verdict == PRESENT1_ARGS_NULL_SURFACE);
         CHECK(c.surface == 0u);
      }

      /* 脏矩形：个数 1 与 4 带数组有效（只核对，不交出）；个数 3 不带数组无效 */
      {
         Present1ArgCheck c =
            CheckPresent1Args(dwm, 1u, TestSurfaceIsNull, true, 1u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         c = CheckPresent1Args(logonui, 2u, TestSurfaceIsNull, true, 4u);
         CHECK(c.verdict == PRESENT1_ARGS_OK);
         c = CheckPresent1Args(dwm, 1u, TestSurfaceIsNull, false, 3u);
         CHECK(c.verdict == PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
         CHECK(c.surface == 0u);
         c = CheckPresent1Args(logonui, 2u, TestSurfaceIsNull, false, 3u);
         CHECK(c.verdict == PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
         c = CheckPresent1Args(dwm, 1u, TestSurfaceIsNull, false, 0xFFFFFFFFu);
         CHECK(c.verdict == PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
      }

      /* 不给读句柄的函数（D3D9 前端的用法：源句柄为 0 表示当前渲染目标 0）：
       * 句柄一项不核对，其余三项正常 */
      {
         const TestPresentSurface second_null[2] = { { 0x1000u, 0u }, { 0u, 0u } };
         CHECK(CheckPresent1Args(second_null, 2u, NULL, false, 0u).verdict ==
               PRESENT1_ARGS_OK);
         CHECK(CheckPresent1Args(NULL, 2u, NULL, false, 0u).verdict ==
               PRESENT1_ARGS_NO_SURFACE_ARRAY);
         CHECK(CheckPresent1Args(second_null, 0u, NULL, false, 0u).verdict ==
               PRESENT1_ARGS_NO_SURFACES);
         CHECK(CheckPresent1Args(second_null, 2u, NULL, false, 3u).verdict ==
               PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY);
      }

      /* 核对次序：面的问题先于脏矩形的问题报 */
      {
         const TestPresentSurface second_null[2] = { { 0x1000u, 0u }, { 0u, 0u } };
         CHECK(CheckPresent1Args(NULL, 0u, TestSurfaceIsNull, false, 3u).verdict ==
               PRESENT1_ARGS_NO_SURFACE_ARRAY);
         CHECK(CheckPresent1Args(dwm, 0u, TestSurfaceIsNull, false, 3u).verdict ==
               PRESENT1_ARGS_NO_SURFACES);
         CHECK(CheckPresent1Args(second_null, 2u, TestSurfaceIsNull, false, 3u).verdict ==
               PRESENT1_ARGS_NULL_SURFACE);
      }

      /* 拒绝行里 reason= 的取值 */
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_OK), "ok") == 0);
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_NO_SURFACE_ARRAY),
                   "no-surface-array") == 0);
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_NO_SURFACES), "zero-surfaces") == 0);
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_NULL_SURFACE), "null-surface") == 0);
      CHECK(strcmp(Present1ArgVerdictName(PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY),
                   "dirty-rects-without-array") == 0);

      /* 每面日志的节奏（Present1LogDue）。dwm 的形态：面数恒为 1，只有前 3 次
       * 与每 1024 次（缺省口径）写；第一次调用不算面数变化。 */
      {
         Present1LogState s = {};
         unsigned written = 0;
         for (unsigned n = 1; n <= 2048u; ++n) {
            const bool due = Present1LogDue(&s, 1u, false);
            CHECK(due == (n <= 3u || n % 1024u == 0));
            written += due ? 1u : 0u;
         }
         CHECK(written == 5u);
         CHECK(s.calls == 2048u);
         CHECK(s.changes == 0u);
         CHECK(s.last_surfaces == 1u);
      }

      /* LogonUI 的形态：若干次 1 个面之后变成 2 个面，变的那一次要写，接着
       * 面数不变的调用回到采样口径 */
      {
         Present1LogState s = {};
         for (unsigned n = 1; n <= 10u; ++n) {
            CHECK(Present1LogDue(&s, 1u, false) == (n <= 3u));
         }
         CHECK(Present1LogDue(&s, 2u, false) == true);
         CHECK(s.changes == 1u);
         CHECK(Present1LogDue(&s, 2u, false) == false);
         CHECK(Present1LogDue(&s, 1u, false) == true);
         CHECK(s.changes == 2u);
         CHECK(s.calls == 13u);
      }

      /* 每次调用面数都在 1 与 2 之间交替：变化只有前 3 次写，之后按采样口径 */
      {
         Present1LogState s = {};
         unsigned written = 0;
         for (unsigned n = 1; n <= 200u; ++n) {
            written += Present1LogDue(&s, 1u + (n & 1u), false) ? 1u : 0u;
         }
         /* 调用序号 1～3 按采样写；第 2、3 次同时是第 1、2 次变化；第 4 次是
          * 第 3 次变化，写；其后的变化要到第 1024 次才再写 */
         CHECK(written == 4u);
         CHECK(s.changes == 199u);
      }

      /* 详细口径每 60 次一次；失败的名额与前两种分开计 */
      {
         Present1LogState s = {};
         unsigned written = 0;
         for (unsigned n = 1; n <= 120u; ++n) {
            written += Present1LogDue(&s, 2u, true) ? 1u : 0u;
         }
         CHECK(written == 5u);
         CHECK(Present1LogFailureDue(&s, false) == true);
         CHECK(Present1LogFailureDue(&s, false) == true);
         CHECK(Present1LogFailureDue(&s, false) == true);
         CHECK(Present1LogFailureDue(&s, false) == false);
         CHECK(s.failures == 4u);
         CHECK(s.calls == 120u);
      }
   }
}

void
test_present1_submit(void)
{
   /* 46. pfnPresent1 的面怎样交（UmdPolicy.h 的 SubmitPresent1Surfaces）。替身
    *     运行时照开发板实测：同一次调用里第一次交帧回调成功，第二次返回
    *     E_INVALIDARG（0x80070057）。只交第 0 个面，第 2 个面的失败不会发生。 */
   {
      /* 开发板实测：LogonUI，2 个面。第 2 个面若交会失败；只交第 0 个，
       * 第 1 个只记录，返回第 0 个面的 S_OK */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(2u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.hr == 0x00000000u);
         CHECK(o.presented == 1u);
         CHECK(o.not_presented == 1u);
         CHECK(rt.submits == 1u);
         CHECK(rt.submitted[0] == 0u);
         CHECK(rt.skips == 1u);
         CHECK(rt.skipped[0] == 1u);
      }

      /* 开发板实测：LogonUI 进程里第一次调用带 3 个面；第 1、2 个面按数组次序
       * 记录 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(3u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.hr == 0x00000000u);
         CHECK(o.presented == 1u);
         CHECK(o.not_presented == 2u);
         CHECK(rt.submits == 1u);
         CHECK(rt.submitted[0] == 0u);
         CHECK(rt.skips == 2u);
         CHECK(rt.skipped[0] == 1u);
         CHECK(rt.skipped[1] == 2u);
      }

      /* 开发板实测：dwm，1 个面。交这一个面，没有记录的面，结果原样返回 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(1u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.hr == 0x00000000u);
         CHECK(o.presented == 1u);
         CHECK(o.not_presented == 0u);
         CHECK(rt.submits == 1u);
         CHECK(rt.submitted[0] == 0u);
         CHECK(rt.skips == 0u);
      }

      /* 每帧一次的 dwm 形态连续 1000 次：每次只交一次回调，从不记录 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         unsigned ok = 0;
         for (unsigned n = 0; n < 1000u; ++n) {
            rt.submits = 0;
            const Present1Outcome o =
               SubmitPresent1Surfaces(1u, FakePresent1Submit, FakePresent1Skip, &rt);
            ok += (o.hr == 0u && o.presented == 1u && rt.submits == 1u) ? 1u : 0u;
         }
         CHECK(ok == 1000u);
         CHECK(rt.skips == 0u);
      }

      /* 第 0 个面失败：返回那个码，交出 0 个面，其余的面照样只记录。面数 1、2
       * 各输入 E_INVALIDARG、设备移除 D3DDDIERR_DEVICEREMOVED（0x88760870）与
       * DXGI_DDI_ERR_UNSUPPORTED（0x887b0002） */
      {
         const uint32_t codes[] = { 0x80070057u, 0x88760870u, 0x887b0002u };
         for (unsigned c = 0; c < sizeof codes / sizeof codes[0]; ++c) {
            for (unsigned count = 1; count <= 2u; ++count) {
               FakePresent1Runtime rt = BoardPresent1Runtime();
               rt.first_hr = codes[c];
               const Present1Outcome o =
                  SubmitPresent1Surfaces(count, FakePresent1Submit, FakePresent1Skip, &rt);
               CHECK(o.hr == codes[c]);
               CHECK(o.presented == 0u);
               CHECK(o.not_presented == count - 1u);
               CHECK(rt.submits == 1u);
               CHECK(rt.skips == count - 1u);
            }
         }
      }

      /* 第 0 个面返回非零的成功码（S_FALSE 1、DXGI_STATUS_OCCLUDED 0x087a0001）：
       * 算交出，码原样返回 */
      {
         const uint32_t codes[] = { 0x00000001u, 0x087a0001u };
         for (unsigned c = 0; c < sizeof codes / sizeof codes[0]; ++c) {
            FakePresent1Runtime rt = BoardPresent1Runtime();
            rt.first_hr = codes[c];
            const Present1Outcome o =
               SubmitPresent1Surfaces(2u, FakePresent1Submit, FakePresent1Skip, &rt);
            CHECK(o.hr == codes[c]);
            CHECK(o.presented == 1u);
            CHECK(o.not_presented == 1u);
         }
      }

      /* 面数 0（入参核对已拒，不会到这里）：两个回调都不调 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(0u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.hr == 0u);
         CHECK(o.presented == 0u);
         CHECK(o.not_presented == 0u);
         CHECK(rt.submits == 0u);
         CHECK(rt.skips == 0u);
      }

      /* 不给记录函数：只计数 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         const Present1Outcome o =
            SubmitPresent1Surfaces(2u, FakePresent1Submit, NULL, &rt);
         CHECK(o.hr == 0u);
         CHECK(o.presented == 1u);
         CHECK(o.not_presented == 1u);
         CHECK(rt.submits == 1u);
         CHECK(rt.skips == 0u);
      }

      /* 面数取 8 与 100000 时也只交一次；记录的个数是面数减 1 */
      {
         FakePresent1Runtime rt = BoardPresent1Runtime();
         Present1Outcome o =
            SubmitPresent1Surfaces(8u, FakePresent1Submit, FakePresent1Skip, &rt);
         CHECK(o.not_presented == 7u);
         CHECK(rt.submits == 1u);
         CHECK(rt.skips == 7u);
         CHECK(rt.skipped[6] == 7u);
         rt = BoardPresent1Runtime();
         o = SubmitPresent1Surfaces(100000u, FakePresent1Submit, NULL, &rt);
         CHECK(o.hr == 0u);
         CHECK(o.not_presented == 99999u);
         CHECK(rt.submits == 1u);
      }
   }
}

void
test_present_duration(void)
{
   /* 51. 呈现时长查询的转发（UmdPolicy.h 的 PresentDurationAnswerFor）。D3D11 的
    *    _CheckPresentDurationSupport 与 D3D9 的 D3D9CheckPresentDurationSupport 用
    *    同一段判定：内核收下时两个最接近值原样写出，取不到时回答 0/0 并给原因串。
    *    应答按内核的三种情形各一格：支持（416593, 500000, 0）、本源目标不支持
    *    （0, 0, 原因码 2）、Escape 发不出去（返回码非 0）与信封被拒（status 非 0）。
    *    请求按开发板实测的源号 0 与三个时长 416667、417083、333333 原样输入，
    *    核对源号与时长没有被本层改动。 */
   {
      static const unsigned board_durations[] = { 416667u, 417083u, 333333u };
      PresentDurationRequest request;
      PresentDurationReply reply;
      PresentDurationAnswer answer;

      /* 51a. D3D11 一侧：请求源号 0 与三个开发板实测时长，应答为支持。 */
      for (unsigned i = 0; i < 3; ++i) {
         request.vidpn_source_id = 0;          /* 开发板实测 */
         request.desired = board_durations[i]; /* 开发板实测 */
         reply = {};
         reply.channel = PRESENT_DURATION_OK;
         reply.closest_smaller = 416593u;
         reply.closest_larger = 500000u;
         reply.reason = 0u;
         answer = PresentDurationAnswerFor(request, reply);
         CHECK(answer.source == 0);
         CHECK(answer.desired == board_durations[i]);
         CHECK(answer.closest_smaller == 416593u);
         CHECK(answer.closest_larger == 500000u);
         CHECK(strcmp(answer.reason_name, "ok") == 0);
      }

      /* 51b. D3D11 一侧：内核说本源的目标不支持可变刷新率（原因码 2）。 */
      request.vidpn_source_id = 0;
      request.desired = 416667u;
      reply = {};
      reply.channel = PRESENT_DURATION_OK;
      reply.reason = 2u;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "target not capable") == 0);

      /* 51c. D3D11 一侧：Escape 发不出去（通道返回码 0xC000000D）与信封被拒
       *    （status 0xC000000D）：回答 0/0，原因串分开，返回码原样带回。 */
      reply = {};
      reply.channel = PRESENT_DURATION_SEND_FAILED;
      reply.nt = 0xC000000Du;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "escape send failed") == 0);
      CHECK(answer.nt == 0xC000000Du);
      reply.channel = PRESENT_DURATION_REFUSED;
      reply.nt = 0u;
      reply.status = 0xC000000Du;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "escape refused") == 0);
      CHECK(answer.status == 0xC000000Du);
      /* 软件屏：没有 WDDM kmod 设备。 */
      reply = {};
      reply.channel = PRESENT_DURATION_NO_DEVICE;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "no wddm kmod device") == 0);

      /* 51d. D3D9 一侧用同一段判定，三个应答各一格；请求取开发板实测的源号 0，
       *    另带 DP 口的源号 2（本驱动有三个源）。 */
      request.vidpn_source_id = 0;
      request.desired = 417083u;
      reply = {};
      reply.channel = PRESENT_DURATION_OK;
      reply.closest_smaller = 416593u;
      reply.closest_larger = 500000u;
      reply.reason = 0u;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.source == 0);
      CHECK(answer.desired == 417083u);
      CHECK(answer.closest_smaller == 416593u);
      CHECK(answer.closest_larger == 500000u);
      CHECK(strcmp(answer.reason_name, "ok") == 0);

      request.vidpn_source_id = 2;
      request.desired = 333333u;
      reply = {};
      reply.channel = PRESENT_DURATION_OK;
      reply.reason = 2u;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.source == 2);
      CHECK(answer.desired == 333333u);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "target not capable") == 0);

      reply = {};
      reply.channel = PRESENT_DURATION_SEND_FAILED;
      reply.nt = 0xC000000Du;
      answer = PresentDurationAnswerFor(request, reply);
      CHECK(answer.closest_smaller == 0u);
      CHECK(answer.closest_larger == 0u);
      CHECK(strcmp(answer.reason_name, "escape send failed") == 0);

      /* 51e. 原因码的名字与内核的同值镜像：0～5 各一个，表外取值回 unknown。 */
      CHECK(strcmp(PresentDurationReasonName(0u), "ok") == 0);
      CHECK(strcmp(PresentDurationReasonName(1u), "duration max") == 0);
      CHECK(strcmp(PresentDurationReasonName(2u), "target not capable") == 0);
      CHECK(strcmp(PresentDurationReasonName(3u), "clone timings differ") == 0);
      CHECK(strcmp(PresentDurationReasonName(4u), "no nominal timing") == 0);
      CHECK(strcmp(PresentDurationReasonName(5u), "no reachable duration") == 0);
      CHECK(strcmp(PresentDurationReasonName(6u), "unknown") == 0);
   }
}

void
test_present_subresource(void)
{
   /* 52. 交帧回调的子资源判定（PresentSubresourceOkFor）。参数次序：合成路线、源子资源号、
    * 目的子资源号、有无目的、源是否视频格式的纹理数组、层数、mip 级数。 */
   {
      const char *const no_field = "sub-resource index cannot be expressed by DXGIDDICB_PRESENT";
      const char *const not_video =
         "sub-resource index != 0 and the source is not a video texture array";
      const char *const range = "sub-resource index out of range";

      /* 52a. 子资源 0：各类源在各条路线上都能交，与路线、源的种类无关（flip 模型、
       * 合成交换链缓冲、共享面、BitBlt 模型都是单层非视频资源；视频数组的第 0 层同样）。 */
      for (unsigned compose = 0; compose < 2u; compose++) {
         CHECK(PresentSubresourceOkFor(compose != 0, 0u, 0u, false, false, 1u, 1u) == NULL);
         CHECK(PresentSubresourceOkFor(compose != 0, 0u, 0u, true, false, 1u, 1u) == NULL);
         CHECK(PresentSubresourceOkFor(compose != 0, 0u, 0u, false, true, 4u, 1u) == NULL);
         /* 没有目的时目的子资源号不参与判定。 */
         CHECK(PresentSubresourceOkFor(compose != 0, 0u, 7u, false, false, 1u, 1u) == NULL);
      }

      /* 52b. 合成路线、视频格式 4 层数组：层 0～3 能交，4 越界。 */
      for (unsigned k = 0; k < 4u; k++)
         CHECK(PresentSubresourceOkFor(true, k, 0u, false, true, 4u, 1u) == NULL);
      CHECK(strcmp(PresentSubresourceOkFor(true, 4u, 0u, false, true, 4u, 1u), range) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(true, 0xffffffffu, 0u, false, true, 4u, 1u), range) == 0);
      /* 层数 × mip 级数是上界；乘积不按 32 位回绕。 */
      CHECK(PresentSubresourceOkFor(true, 7u, 0u, false, true, 4u, 2u) == NULL);
      CHECK(strcmp(PresentSubresourceOkFor(true, 8u, 0u, false, true, 4u, 2u), range) == 0);
      CHECK(PresentSubresourceOkFor(true, 5u, 0u, false, true, 0x10000u, 0x10000u) == NULL);

      /* 52c. 合成路线、普通 RGB 纹理的子资源 1：不交，原因写源的种类。 */
      CHECK(strcmp(PresentSubresourceOkFor(true, 1u, 0u, false, false, 1u, 1u), not_video) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(true, 1u, 0u, false, false, 2u, 1u), not_video) == 0);

      /* 52d. 不是合成路线（Flip、BitBlt）：视频数组的层 1 也不交，原因与改前相同。 */
      CHECK(strcmp(PresentSubresourceOkFor(false, 1u, 0u, false, true, 4u, 1u), no_field) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(false, 1u, 0u, false, false, 1u, 1u), no_field) == 0);

      /* 52e. 有目的且目的子资源号不为 0：不交，先于其余各条。 */
      CHECK(strcmp(PresentSubresourceOkFor(true, 0u, 1u, true, false, 1u, 1u), no_field) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(true, 1u, 1u, true, true, 4u, 1u), no_field) == 0);
      CHECK(strcmp(PresentSubresourceOkFor(false, 0u, 1u, true, false, 1u, 1u), no_field) == 0);
      /* 有目的、目的子资源号为 0、合成路线的视频数组层 2：能交。 */
      CHECK(PresentSubresourceOkFor(true, 2u, 0u, true, true, 4u, 1u) == NULL);

      /* 52f. 开发板实测：d3d11probe -dswap 的第二次 PresentBuffer，合成路线，
       * srcSub=1 dstSub=0，没有目的，源是 NV12 960x540 的 4 层数组（MiscFlags=0x20002
       * BindFlags=0x288），单 mip。第一次是 srcSub=0。 */
      CHECK(PresentSubresourceOkFor(true, 0u, 0u, false, true, 4u, 1u) == NULL);
      CHECK(PresentSubresourceOkFor(true, 1u, 0u, false, true, 4u, 1u) == NULL);
   }
}

void
test_present_resolve_route(void)
{
   /* 53. 多采样的 BitBlt 模型后备缓冲的选路（UmdPolicy.h 第十二节的
    *     PRESENT_ROUTE_RESOLVE_CB）。开发板实测（
    *     dt-umd-1440.log）：窗口后备缓冲 DXGI_FORMAT_R8G8B8A8_UNORM_SRGB、184x161、
    *     MiscFlags=0x8（DISCARD_ON_PRESENT）、BindFlags=0xa0（BIND_PRESENT |
    *     BIND_RENDER_TARGET）、samples=4，建成设备分配（hAllocation=0x0，没有 KMT
    *     分配句柄），且 pDXGIContext 不透明（DXGI 1.6.1 表，取不到窗口）。改前这一帧
    *     先选 gpu_copy_present_cb、交帧回调因没有分配句柄而跳过，最后回
    *     DXGI_DDI_ERR_UNSUPPORTED；改后选 resolve_present_cb：先解析进驱动自己的
    *     线性中转分配再交帧。 */
   {
      const char *resolve_name = "resolve_present_cb";
      const char *copy_name = "gpu_copy_present_cb";

      /* 53a. 开发板实测的那一帧：选解析路线，不再落 GDI 读回 */
      {
         RouteCase in = GpuInputs();
         in.window_unknown = true;   /* 1.6.1 表：pDXGIContext 不透明，没有窗口 */
         in.has_window = false;
         in.client_size_match = false;
         in.src_samples = 4;
         in.src_has_allocation = false;
         unsigned asked = 0;
         PresentRouteDecision d = Decide(in, &asked);
         CHECK(strcmp(PresentRouteName(d.route), resolve_name) == 0);
         CHECK(d.route != PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_OK);
         /* 不查源的修饰符：交给内核的是中转分配，解析走 GPU blit */
         CHECK((asked & ASK_AFBC) == 0);
         /* 格式、关闭开关与拷贝程序三项照查 */
         CHECK((asked & ASK_FORMAT) != 0);
         CHECK((asked & ASK_SWITCH) != 0);
         CHECK((asked & ASK_KIT) != 0);
      }

      /* 53b. 旧档（1.0～1.3 表）下窗口已知、尺寸也对得上：同样选解析路线 */
      {
         RouteCase in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = false;
         CHECK(strcmp(PresentRouteName(Decide(in).route), resolve_name) == 0);
      }

      /* 53c. 其余采样数：2、4、8、16 都选解析路线；0（未指定）与 1 按单采样，
       * 照旧选 gpu_copy_present_cb */
      {
         const unsigned multi[] = { 2u, 4u, 8u, 16u };
         for (unsigned k = 0; k < 4u; k++) {
            RouteCase in = GpuInputs();
            in.src_samples = multi[k];
            in.src_has_allocation = false;
            CHECK(strcmp(PresentRouteName(Decide(in).route), resolve_name) == 0);
         }
         RouteCase in = GpuInputs();
         in.src_samples = 0;
         in.src_has_allocation = false;
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
         in.src_samples = 1;
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
      }

      /* 53d. 单采样的现有呈现用例不变：有分配句柄时选 gpu_copy_present_cb；
       * 没有时也照旧选它（交帧回调在交的时候跳过，落 GDI 读回） */
      {
         RouteCase in = GpuInputs();
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
         in.src_has_allocation = false;
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
      }

      /* 53e. 格式不在接的族里：不管采样数都落 GDI 读回，原因是格式 */
      {
         RouteCase in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = false;
         in.format_ok = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_FORMAT);
      }

      /* 53f. 关闭开关关着、拷贝程序没建好：解析路线同样走不了 */
      {
         RouteCase in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = false;
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);

         in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = false;
         in.kit_ready = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }

      /* 53g. 本驱动里不存在的组合（多采样又带着分配句柄：共享路线只收单采样）：
       * 不选解析路线，照旧走 gpu_copy_present_cb，日志里能看到它拿到的分配句柄 */
      {
         RouteCase in = GpuInputs();
         in.src_samples = 4;
         in.src_has_allocation = true;
         CHECK(strcmp(PresentRouteName(Decide(in).route), copy_name) == 0);
      }

      /* 53h. 不是 BitBlt 模型后备缓冲的多采样帧：不进本节的判定 */
      {
         RouteCase in = GpuInputs();
         in.blt_model_src = false;
         in.src_samples = 4;
         in.src_has_allocation = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_NOT_BLT_MODEL);
      }
   }
}

void
test_present_stage_dda(void)
{
   /* 56. dwm 的桌面复制交换链的帧。开发板实测（第 30.0.1207.526
    *     包）：只建一次桌面复制，
    *     dwm 的桌面复制交换链交 Blt 帧，源 MiscFlags=0x0、BindFlags=0xa8，没有目的，
    *     1.6.1 表的不透明上下文。SDR 时它是 3840x2160 B8G8R8A8、按 AFBC 建（分配
    *     0x2023000 字节 = 线性的 0x1fa4000 加 AFBC 头 0x7f000；12-05 的包上同一块是
    *     1920x1080 线性 0x7e9000）；HDR 时是 FP16（DXGI 10）。改前两种都落 GDI 读回，
    *     没有窗口、不是共享面，回 DXGI_DDI_ERR_UNSUPPORTED（dwm 日志 "PresentMiss #1: no
    *     window, not a shared surface"），dwm 拆掉并重建设备，桌面复制 ACCESS_LOST。
    *     改后两种都走中转：AFBC 解压、FP16 换成 R10G10B10A2_UNORM，再交帧回调。 */
   {
      /* 56a. 源标志：不共享、带 BIND_PRESENT，按 BitBlt 模型后备缓冲认；不是 flip 模型 */
      CHECK(IsBltModelBuffer(0x0u, 0xa8u));
      CHECK(!IsFlipModelBuffer(0x0u, 0xa8u));

      RouteCase dda = BaseInputs();
      dda.blt_model_src = IsBltModelBuffer(0x0u, 0xa8u);
      dda.flipmodel_src = IsFlipModelBuffer(0x0u, 0xa8u);
      dda.shared_src = (0x0u & DDI_MISC_SHARED) != 0;
      dda.window_unknown = true;   /* 1.6.1 表：pDXGIContext 不透明 */
      dda.has_window = false;
      dda.client_size_match = false;
      dda.kit_ready = true;
      dda.src_samples = 1;
      dda.src_has_allocation = true;   /* 走自建共享分配建成，有 KMT 分配句柄 */
      const unsigned all_gpu = ASK_FORMAT | ASK_AFBC | ASK_SWITCH | ASK_KIT;

      /* 56b. SDR：B8G8R8A8 的 AFBC 源走中转，原因 AFBC；不问窗口、尺寸与换算 */
      {
         RouteCase in = dda;
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_B8G8R8A8_UNORM);
         in.src_afbc = true;
         unsigned asked = 0;
         PresentRouteDecision d = Decide(in, &asked);
         CHECK(d.route == PRESENT_ROUTE_RESOLVE_CB);
         CHECK(d.route != PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_OK);
         CHECK(d.stage == PRESENT_STAGE_AFBC);
         CHECK(strcmp(PresentRouteName(d.route), "resolve_present_cb") == 0);
         CHECK((asked & (ASK_WINDOW | ASK_SIZE | ASK_STAGE | ASK_NOCOMP)) == 0);
         CHECK((asked & all_gpu) == all_gpu);
         /* 内核没报 AFBC_OVL_SCANOUT 时它按线性建（12-05 的包）：照旧直接交帧 */
         in.src_afbc = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GPU_COPY_CB);
         CHECK(d.stage == PRESENT_STAGE_NONE);
      }

      /* 56c. HDR：FP16 源走中转，原因格式；换算的 blit 一并解压，不查修饰符 */
      {
         RouteCase in = dda;
         in.format_ok = PresentBltGpuFormatOk(PRESENT_GPU_FMT_R16G16B16A16_FLOAT);
         in.format_stageable =
            PresentStageFormatFor(PRESENT_GPU_FMT_R16G16B16A16_FLOAT) != 0u;
         CHECK(!in.format_ok);
         CHECK(in.format_stageable);
         unsigned asked = 0;
         PresentRouteDecision d = Decide(in, &asked);
         CHECK(d.route == PRESENT_ROUTE_RESOLVE_CB);
         CHECK(d.reason == PRESENT_GPU_OK);
         CHECK(d.stage == PRESENT_STAGE_FORMAT);
         CHECK((asked & ASK_STAGE) != 0);
         CHECK((asked & ASK_AFBC) == 0);
         /* FP16 又是 AFBC：仍记格式（一次 blit 做完两件事） */
         in.src_afbc = true;
         CHECK(Decide(in).stage == PRESENT_STAGE_FORMAT);
      }

      /* 56d. 改前这一帧的落点：没有窗口、不是共享面、回退开关关着 → 回错。规则本身
       * 不变，走中转之后桌面复制的帧不再落到这里 */
      CHECK(GdiMiss(true, (0x0u & DDI_MISC_SHARED) != 0, false) == GDIMISS_ERROR);

      /* 56e. 换算不了的格式照旧按格式落 GDI 读回，不读开关、不建拷贝程序 */
      {
         RouteCase in = dda;
         in.format_ok = false;
         in.format_stageable = false;
         unsigned asked = 0;
         PresentRouteDecision d = Decide(in, &asked);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_FORMAT);
         CHECK(d.stage == PRESENT_STAGE_NONE);
         CHECK((asked & (ASK_SWITCH | ASK_KIT | ASK_AFBC)) == 0);
      }

      /* 56f. 中转同样要关闭开关没关、拷贝程序就绪：不满足时落 GDI 读回，原因照写 */
      {
         RouteCase in = dda;
         in.format_ok = true;
         in.src_afbc = true;
         in.gpu_switch_on = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_SWITCH);
         CHECK(d.stage == PRESENT_STAGE_NONE);
         in.gpu_switch_on = true;
         in.kit_ready = false;
         d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_GDI_READBACK);
         CHECK(d.reason == PRESENT_GPU_REASON_KIT);
      }

      /* 56g. 多采样又要换算格式：原因记格式，同一次 blit 解析并换算 */
      {
         RouteCase in = dda;
         in.format_ok = false;
         in.format_stageable = true;
         in.src_samples = 4;
         in.src_has_allocation = false;
         PresentRouteDecision d = Decide(in);
         CHECK(d.route == PRESENT_ROUTE_RESOLVE_CB);
         CHECK(d.stage == PRESENT_STAGE_FORMAT);
         in.format_ok = true;
         CHECK(Decide(in).stage == PRESENT_STAGE_MULTISAMPLE);
      }

      /* 56h. 落点格式：三族原样（解析、解压不换格式）；FP16 换 R10G10B10A2_UNORM；
       * 别的格式没有落点。DXGI 号：不换格式时按原样写源（SRGB 写法保留），换了写 24 */
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_B8G8R8A8_UNORM) == PRESENT_GPU_FMT_B8G8R8A8_UNORM);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_B8G8R8A8_SRGB) == PRESENT_GPU_FMT_B8G8R8A8_SRGB);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_R8G8B8A8_UNORM) == PRESENT_GPU_FMT_R8G8B8A8_UNORM);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_R8G8B8A8_SRGB) == PRESENT_GPU_FMT_R8G8B8A8_SRGB);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_R10G10B10A2_UNORM) ==
            PRESENT_GPU_FMT_R10G10B10A2_UNORM);
      CHECK(PresentStageFormatFor(PRESENT_GPU_FMT_R16G16B16A16_FLOAT) ==
            PRESENT_GPU_FMT_R10G10B10A2_UNORM);
      CHECK(PresentStageFormatFor(0u) == 0u);        /* PIPE_FORMAT_NONE */
      CHECK(PresentStageFormatFor(9999u) == 0u);     /* 表外取值 */
      CHECK(PresentBltGpuFormatOk(PresentStageFormatFor(PRESENT_GPU_FMT_R16G16B16A16_FLOAT)));
      CHECK(PresentStageDxgiFormatFor(PRESENT_GPU_FMT_B8G8R8A8_UNORM, 87u) == 87u);
      CHECK(PresentStageDxgiFormatFor(PRESENT_GPU_FMT_B8G8R8A8_SRGB, 91u) == 91u);
      CHECK(PresentStageDxgiFormatFor(PRESENT_GPU_FMT_R16G16B16A16_FLOAT, 10u) == 24u);
      CHECK(PRESENT_STAGE_DXGI_R10G10B10A2_UNORM == 24u);

      /* 56i. 原因名（日志 "PresentStage #n:" 与 "PresentResolve #n:" 行引用） */
      CHECK(strcmp(PresentStageCauseName(PRESENT_STAGE_NONE), "none") == 0);
      CHECK(strcmp(PresentStageCauseName(PRESENT_STAGE_FORMAT),
                   "format converted for the copy program") == 0);
      CHECK(strcmp(PresentStageCauseName(PRESENT_STAGE_MULTISAMPLE),
                   "multisampled source resolved") == 0);
      CHECK(strcmp(PresentStageCauseName(PRESENT_STAGE_AFBC),
                   "AFBC source decompressed to linear") == 0);
   }
}
