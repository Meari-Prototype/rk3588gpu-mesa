/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * DxgiFns.cpp --
 *    DXGI related functions.
 */

#include <stdio.h>

#include "DxgiFns.h"
#include "DxgiOffer.h"
#include "Format.h"
#include "GammaCaps.h"
#include "MpoKernel.h"
#include "MpoPresent.h"
#include "PresentHwq.h"
#include "Resource.h"
#include "ResourceModifier.h"
#include "State.h"
#include "Rotate.h"
#include "SharedSync.h"
#include "UmdPolicy.h"
#include "X3Smoke.h"
#include "StereoPrimary.h"
#include "Video.h"
#if defined(D3D10UMD_HAVE_PRESENT_KIT)
#include "PresentKit.h"
#endif
/* 资源级让出与收回的入口在 panfrost 里（pan_resource.c），只在
 * panfrost 档编，条件与 D3D10UMD_HAVE_PRESENT_KIT 相同（meson.build）。
 *
 * 不包含 panfrost 的头：那是 C 头，没有 extern "C" 包裹，本文件是 C++，声明会按
 * C++ 的名字修饰走，链接时对不上；整块包进 extern "C" 又会带进 C++ 头
 * （no_extern_c.h）编不过。像 Rotate.cpp 那样自己声明这几个入口。
 * resource 的类型只在这里当不透明指针用。 */
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
struct panfrost_resource;

extern "C" unsigned panfrost_resource_bo_count(struct panfrost_resource *rsrc);
extern "C" bool panfrost_resource_offer(struct pipe_context *pctx,
                                        struct panfrost_resource *rsrc,
                                        unsigned priority);
extern "C" bool panfrost_resource_reclaim(struct panfrost_resource *rsrc);
#endif

/* 驻留管理的两个入口在 panfrost 档（lib/kmod）里，软件屏的构建
 * 链不进它们：用 /alternatename 落到空实现（写法同 VideoFuncs.cpp 的
 * d3d10umd_no_video_kmod_dev）。panfrost_wddm_video_kmod_dev 取屏的 kmod 设备
 * （pan_wddm_video.c，D3D9/D3D11 视频也经它取）；trim 是 kmod 的
 * pfnTrimResidencySet 入口。 */
extern "C" struct pan_kmod_dev *
panfrost_wddm_video_kmod_dev(struct pipe_screen *screen);
extern "C" void
pan_wddm_kmod_resid_trim(struct pan_kmod_dev *dev, uint32_t flags,
                         uint64_t num_bytes_to_trim, uint32_t *out_evicted,
                         uint64_t *out_evicted_bytes, uint32_t *out_failed);

/* panfrost_wddm_video_kmod_dev 的软件档空实现在 VideoFuncs.cpp（同一个 DLL），
 * 这里不再写第二个 /alternatename（同一符号两个别名会让 lld 报 conflicts）。 */
extern "C" void
d3d10umd_no_resid_trim(struct pan_kmod_dev *dev, uint32_t flags,
                       uint64_t num_bytes_to_trim, uint32_t *out_evicted,
                       uint64_t *out_evicted_bytes, uint32_t *out_failed)
{
   (void)dev;
   (void)flags;
   (void)num_bytes_to_trim;
   if (out_evicted)
      *out_evicted = 0;
   if (out_evicted_bytes)
      *out_evicted_bytes = 0;
   if (out_failed)
      *out_failed = 0;
}
#pragma comment(linker, "/alternatename:pan_wddm_kmod_resid_trim=d3d10umd_no_resid_trim")

/* 呈现时长查询的 kmod 入口（同样在 panfrost 档，软件屏的构建链不进它）：声明照
 * pan_wddm_kmod.h 写（不引 kmod 的 C 头，理由同上），软件档落到空实现、回"发不
 * 出去"。D3D9 一侧的入口（D3D9Mpo.cpp）与这里共用同一个符号与同一个空实现。 */
extern "C" int
pan_wddm_present_duration_query(struct pan_kmod_dev *dev,
                                uint32_t vidpn_source_id,
                                uint32_t desired_present_duration,
                                uint32_t *out_closest_smaller,
                                uint32_t *out_closest_larger,
                                uint32_t *out_reason, uint32_t *out_status,
                                uint32_t *out_nt);
extern "C" int
d3d10umd_no_present_duration(struct pan_kmod_dev *dev, uint32_t vidpn_source_id,
                             uint32_t desired_present_duration,
                             uint32_t *out_closest_smaller,
                             uint32_t *out_closest_larger, uint32_t *out_reason,
                             uint32_t *out_status, uint32_t *out_nt)
{
   (void)dev;
   (void)vidpn_source_id;
   (void)desired_present_duration;
   if (out_closest_smaller)
      *out_closest_smaller = 0;
   if (out_closest_larger)
      *out_closest_larger = 0;
   if (out_reason)
      *out_reason = 0;
   if (out_status)
      *out_status = 0;
   if (out_nt)
      *out_nt = 0;
   return -1;
}
#pragma comment(linker, "/alternatename:pan_wddm_present_duration_query=d3d10umd_no_present_duration")

#include "Debug.h"

#include "util/format/u_format.h"
#include "util/u_inlines.h"
#include "util/u_rect.h"

#include <d3dkmthk.h>

/* UmdPolicy.h 写死的 DDI 位值与 WDK 头对齐 */
static_assert(d3d10umd_policy::DDI_MISC_SHARED == (unsigned)D3D10_DDI_RESOURCE_MISC_SHARED,
              "MISC_SHARED");
static_assert(d3d10umd_policy::DDI_MISC_DISPLAYABLE_SURFACE ==
                 (unsigned)D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE,
              "MISC_DISPLAYABLE_SURFACE");
static_assert(d3d10umd_policy::DDI_BIND_PRESENT == (unsigned)D3D10_DDI_BIND_PRESENT, "BIND_PRESENT");

/* DXGI 表版本的纯函数判法在本头文件配置下
 * 与 WDK 的 IS_DXGI1_x_BASE_FUNCTIONS 宏同判（判错 = 运行时按没填的槽调用，dwm
 * 起不来）。表版本 = 判真的最高一版，逐点核代表性组合：10.1 的
 * 开发板 Version 低 16 位 0x177a 与退化值、11.0 / 11.1 接口、WDDM 1.3 与更高 major。
 * 开发板实测 dwm 的 Version 低 16 位为 0x177a。 */
#define DXGI_TABLE_MATCH(Interface, Version)                                                  \
   static_assert((IS_DXGI1_6_1_BASE_FUNCTIONS(Interface, Version)                             \
                     ? d3d10umd_policy::DXGI_TABLE_1_6_1                                      \
                     : IS_DXGI1_5_BASE_FUNCTIONS(Interface, Version)                          \
                     ? d3d10umd_policy::DXGI_TABLE_1_5                                        \
                     : IS_DXGI1_4_BASE_FUNCTIONS(Interface, Version)                          \
                          ? d3d10umd_policy::DXGI_TABLE_1_4                                   \
                          : IS_DXGI1_3_BASE_FUNCTIONS(Interface, Version)                     \
                     ? d3d10umd_policy::DXGI_TABLE_1_3                                        \
                     : IS_DXGI1_2_BASE_FUNCTIONS(Interface, Version)                          \
                          ? d3d10umd_policy::DXGI_TABLE_1_2                                   \
                          : IS_DXGI1_1_BASE_FUNCTIONS(Interface, Version)                     \
                               ? d3d10umd_policy::DXGI_TABLE_1_1                              \
                               : d3d10umd_policy::DXGI_TABLE_1_0) ==                          \
                    d3d10umd_policy::DxgiTableFor(Interface, Version),                        \
                  "DXGI table version differs from the WDK macros")

DXGI_TABLE_MATCH(0x000a0002, 0x00010000);   /* 10.1，Version 低 16 位 0：1.0 */
DXGI_TABLE_MATCH(0x000a0002, 0x0001177a);   /* 10.1，开发板 dwm 的产品版本：1.1 */
DXGI_TABLE_MATCH(0x000b000a, 0x00020000);   /* 11.0，Version 低 16 位 0：1.0 */
DXGI_TABLE_MATCH(0x000b000a, 0x0001177a);   /* 11.0 + 产品版本：1.1（不到 1.2） */
DXGI_TABLE_MATCH(0x000b000b, 0x00020009);   /* 11.0_7 + Version 低 16 位 9：1.1 */
DXGI_TABLE_MATCH(0x000b000e, 0x0001177a);   /* 11.1 RC（minor 14）：1.2 起 */
DXGI_TABLE_MATCH(0x000b000f, 0x00000000);   /* 本驱动报的 11.1，退化 Version：1.2 */
DXGI_TABLE_MATCH(0x000b000f, 0x0001177a);   /* 11.1 + 产品版本：1.2（不到 1.3） */
DXGI_TABLE_MATCH(0x000b0010, 0x00010000);   /* WDDM 1.3 接口（RK_UMD_DDI≥13 收）：1.3 */
DXGI_TABLE_MATCH(0x000b001f, 0x0001177a);   /* 2.0 之前最后一档：仍 1.3 */
DXGI_TABLE_MATCH(0x000b0020, 0x00000009);   /* WDDM 2.0 接口（minor 32）：1.4 */
DXGI_TABLE_MATCH(0x000b0021, 0x00010000);   /* 2.1 之前：仍 1.4 */
DXGI_TABLE_MATCH(0x000b0022, 0x00020002);   /* WDDM 2.1 接口（minor 34）：1.5 */
DXGI_TABLE_MATCH(0x000b0023, 0x00020005);   /* WDDM 2.2 接口，Version 高 16 位 2：1.5 */
DXGI_TABLE_MATCH(0x000b0023, 0x00050000);   /* WDDM 2.2 接口，Version 高 16 位 5：1.6.1 */
DXGI_TABLE_MATCH(0x000b0024, 0x00000000);   /* 2.2 之后的接口：1.6.1 */
DXGI_TABLE_MATCH(0x000b0027, 0x00020004);   /* WDDM 2.6 接口（minor 39）：1.6.1 */
DXGI_TABLE_MATCH(0x000b0027, 0x00040000);   /* 2.6 接口 + 开发板实测的 Version：1.6.1 */
DXGI_TABLE_MATCH(0x000c0000, 0x00000000);   /* major > 11：1.6.1 */

#undef DXGI_TABLE_MATCH

/* 六张表的项数对照 dxgiddi.h 的 DXGI_DDI_BASE_FUNCTIONS 与 DXGI1_1～1_6_1 各结构
 * 逐项核（成员全是函数指针，项数 = 指针数）：1.0 七项、1.1 八项、1.2 十五项、
 * 1.3 十八项、1.4 二十一项、1.5 二十二项、1.6.1 二十二项 [SDK: um/dxgiddi.h]。
 * 头文件配置变了（宏守卫翻掉成员）这里立刻编不过。 */
static_assert(sizeof(DXGI_DDI_BASE_FUNCTIONS) / sizeof(void *) ==
                 d3d10umd_policy::DXGI_TABLE_ITEMS_1_0, "DXGI 1.0 table has 7 entries");
static_assert(sizeof(DXGI1_1_DDI_BASE_FUNCTIONS) / sizeof(void *) ==
                 d3d10umd_policy::DXGI_TABLE_ITEMS_1_1, "DXGI 1.1 table has 8 entries");
static_assert(sizeof(DXGI1_2_DDI_BASE_FUNCTIONS) / sizeof(void *) ==
                 d3d10umd_policy::DXGI_TABLE_ITEMS_1_2, "DXGI 1.2 table has 15 entries");
static_assert(sizeof(DXGI1_3_DDI_BASE_FUNCTIONS) / sizeof(void *) ==
                 d3d10umd_policy::DXGI_TABLE_ITEMS_1_3, "DXGI 1.3 table has 18 entries");
static_assert(sizeof(DXGI1_4_DDI_BASE_FUNCTIONS) / sizeof(void *) ==
                 d3d10umd_policy::DXGI_TABLE_ITEMS_1_4, "DXGI 1.4 table has 21 entries");
static_assert(sizeof(DXGI1_5_DDI_BASE_FUNCTIONS) / sizeof(void *) ==
                 d3d10umd_policy::DXGI_TABLE_ITEMS_1_5, "DXGI 1.5 table has 22 entries");

static_assert(sizeof(DXGI1_6_1_DDI_BASE_FUNCTIONS) / sizeof(void *) ==
                 d3d10umd_policy::DXGI_TABLE_ITEMS_1_6_1, "DXGI 1.6.1 table has 22 entries");

/* 呈现的七条路线（UmdPolicy.h 的 PresentRoute，选路只在 DecidePresentRoute）：
 *   SW_FLUSH       软件档：flush_frontbuffer，经 sw winsys 的 GDI 显示目标出图；
 *                  CreateDevice 返回 DXGI_STATUS_NO_REDIRECTION。
 *   DST_COPY       hDst 非零：GPU 拷到目的子资源，不交 pfnPresentCb。内核在普通
 *                  上下文上不完成 Blt 类呈现（DxgkDdiPresent 对 Blt 回
 *                  STATUS_NOT_SUPPORTED），这一路与 GDI 读回在内核补齐之前保留。
 *   FLIP_CB        Flip 帧（dwm 交给 IDD 交换链的帧）：交 pfnPresentCb，回调的结果
 *                  原样返回；条件不具备（没有分配句柄等）时退 GDI 读回。
 *   GPU_COPY_CB    BitBlt 模型后备缓冲、条件全满足：交 pfnPresentCb（hDst = 0），
 *                  内核按上下文里登记的拷贝程序在应用自己的队列上拷贝；交不出去时
 *                  退 GDI 读回。
 *   COMPOSE_CB     flip 模型 / 合成交换链的后备缓冲：交 pfnPresentCb，运行时据
 *                  pDXGIContext 交给 DWM 合成；交不出去时有窗口退 GDI 读回，没窗口
 *                  回错。
 *   SHARED_CB      pDXGIContext 不透明时的共享面：交 pfnPresentCb，回调回错即回那个错。
 *   RESOLVE_CB     BitBlt 模型后备缓冲里拷贝程序不能直接读的（多采样、AFBC、FP16）：
 *                  先 blit 进驱动的线性中转分配，再交那份分配（PresentResolve）。
 *                  dwm 的桌面复制交换链在 AFBC 或 HDR 时走这一条。
 *   GDI_READBACK   其余 Blt 帧：读回后备缓冲、按窗口客户区拉伸 blt 到窗口。
 * 三种交 pfnPresentCb 的路线共用 PresentCbSubmit，差别只在目的分配与日志前缀。
 * 设备移除的错不退 GDI 读回，直接回给运行时。 */

extern "C" IMAGE_DOS_HEADER __ImageBase;   /* 本 DLL 自己的 HMODULE（X3Smoke.cpp 同用法） */

/* 每进程读一次的开关（UmdPolicy.h 的 ProcessSwitchSpec）：环境变量 → 固定路径 →
 * DLL 同目录。state 初值 -1 = 未读；读到的结果与命中处写进 state 与 why（why 给
 * 之后的日志引用）。on_effect / off_effect 写进第一次读的那一行，说明开与关时的行为。 */
struct ProcessSwitchState {
   int source;            /* -1 = 未读，否则是 d3d10umd_policy::SwitchSource */
   char why[MAX_PATH + 64];
};

static d3d10umd_policy::SwitchSource
ReadProcessSwitch(const d3d10umd_policy::ProcessSwitchSpec &spec, ProcessSwitchState *st,
                  const char *where, const char *on_effect, const char *off_effect)
{
   if (st->source < 0) {
      char v[8];
      char path[MAX_PATH + 32];
      char *s;
      DWORD n = GetEnvironmentVariableA(spec.env, v, sizeof v);
      const char *env_read = (n > 0 && n < sizeof v) ? v : NULL;
      const bool fixed_exists =
         d3d10umd_policy::SwitchAttrsEnabled(GetFileAttributesA(spec.fixed_path));
      bool dll_exists = false;
      bool dll_path_ok = false;

      if (GetModuleFileNameA((HMODULE)&__ImageBase, path, MAX_PATH) &&
          (s = strrchr(path, '\\')) != NULL && strlen(spec.dll_name) < 32) {
         memcpy(s + 1, spec.dll_name, strlen(spec.dll_name) + 1);
         dll_path_ok = true;
         dll_exists = d3d10umd_policy::SwitchAttrsEnabled(GetFileAttributesA(path));
      }

      const bool adapter_on = d3d10umd_adapter_key_on(spec.reg_name);
      const d3d10umd_policy::SwitchSource source =
         d3d10umd_policy::EvaluateProcessSwitch(spec, env_read, fixed_exists,
                                                dll_exists, adapter_on);
      switch (source) {
      case d3d10umd_policy::SWITCH_SOURCE_ENV:
         snprintf(st->why, sizeof st->why, "env %s=%c", spec.env, spec.env_value);
         break;
      case d3d10umd_policy::SWITCH_SOURCE_ADAPTER_KEY:
         snprintf(st->why, sizeof st->why, "adapter key %ls=1", spec.reg_name);
         break;
      case d3d10umd_policy::SWITCH_SOURCE_FIXED_FILE:
         snprintf(st->why, sizeof st->why, "file %s", spec.fixed_path);
         break;
      case d3d10umd_policy::SWITCH_SOURCE_DLL_FILE:
         snprintf(st->why, sizeof st->why, "file %s", dll_path_ok ? path : spec.dll_name);
         break;
      default:
         snprintf(st->why, sizeof st->why, "default (no %s=%c, %s or %s next to the dll)",
                  spec.env, spec.env_value, spec.fixed_path, spec.dll_name);
         break;
      }
      const bool on = d3d10umd_policy::ProcessSwitchOn(spec, source);
      DebugPrintf("%s switch: %s (%s, read once per process at %s): %s\n", spec.name,
                  on ? "ON" : "off", st->why, where ? where : "?",
                  on ? on_effect : off_effect);
      st->source = (int)source;
   }
   return (d3d10umd_policy::SwitchSource)st->source;
}

static ProcessSwitchState s_nocomp_switch = { -1, "" };
static ProcessSwitchState s_bltgpu_switch = { -1, "" };

/* 合成交换链的回退开关开着 */
static bool
NoCompSwitchOn(void)
{
   return d3d10umd_policy::ProcessSwitchOn(
      d3d10umd_policy::NOCOMP_SWITCH,
      ReadProcessSwitch(d3d10umd_policy::NOCOMP_SWITCH, &s_nocomp_switch, "_Present",
                        "flip-model / composition swapchain frames take the gdi readback "
                        "route (no window -> skip + S_OK)",
                        "flip-model / composition swapchain frames go to pfnPresentCb; "
                        "undeliverable Blt frames return DXGI_DDI_ERR_UNSUPPORTED"));
}

/* BitBlt 模型交换链 GPU 交帧的关闭开关没关。关着就不建也不
 * 登记拷贝程序。 */
static bool
BltGpuSwitchOn(void)
{
   return d3d10umd_policy::ProcessSwitchOn(
      d3d10umd_policy::BLTGPU_SWITCH,
      ReadProcessSwitch(d3d10umd_policy::BLTGPU_SWITCH, &s_bltgpu_switch, "_Present",
                        "qualified bitblt-model frames take the GPU copy route (context "
                        "registration)",
                        "every present keeps the gdi readback route; the copy program is not "
                        "built or registered"));
}

/* 观测日志限频：前 3 条全打，之后详细口径每 60 条一条、缺省口径每 1024 条一条
 * （Present 每秒可达 60+，dwm 两分钟建毁 5.1 万次，不限频时日志被重复行占满；
 * 采样口径统一走 d3d10umd_log_slot，想要每 60 条一条的口径就打开详细开关，
 * 见 Debug.cpp 头注）。counter 是调用点的静态计数器。 */
static bool
obs_log_slot(unsigned *counter)
{
   return d3d10umd_log_slot(counter) != 0;
}

/* 入口从参数结构取到的 hDevice 没有对应的设备：写一行原因（入口名、字段与取值），
 * 回参数无效。运行时给的设备句柄只在本进程 OpenAdapter / CreateDevice 之后有效，
 * 空句柄或已拆掉的设备都会落到这里；不判就往下走会解引用空指针，故每个从参数取
 * hDevice 的入口都先过它。每个入口一个计数器，同一原因只在第一次写全。 */
static HRESULT
RejectNullDevice(const char *entry, DXGI_DDI_HDEVICE hDevice, unsigned *counter)
{
   if (obs_log_slot(counter)) {
      DebugPrintf("%s: hDevice=0x%llx has no device on this process "
                  "(OpenAdapter / CreateDevice did not hand it out, or the device "
                  "was already destroyed), hr=0x%08lx\n", entry,
                  (unsigned long long)(uintptr_t)hDevice, (unsigned long)E_INVALIDARG);
   }
   return E_INVALIDARG;
}

/* 读回前的有界等待上限（毫秒）。到点没画完：设备已判移除就回
 * D3DDDIERR_DEVICEREMOVED；否则照做读回——读回内部的等待最迟到 VidSch
 * TDR（挂死时 CopyResource->staging 约 2.3 s 是 CPU 拷贝本来就要等的），
 * 不会无限挂。等待只发生在 _Present 里。 */
#define PRESENT_READBACK_WAIT_MS 1000

/* pDXGIContext 里的窗口句柄。只有 ClassifyPresentContext 判为 D3DKMT_PRESENT 的地址
 * （DXGI 1.0～1.3 表）时才读 hWindow；DXGI 1.4 / 1.5 表的运行时给的是序号，按地址读即
 * 访问冲突，不解引用（形态与依据见 UmdPolicy.h 的 ClassifyPresentContext）。读出来的
 * 不是窗口句柄就当没有，别拿野句柄去 GetDC。window_unknown 非空时写回"值不透明、驱动
 * 无从知道窗口"。不透明值按采样口径记一行取值与表版本。 */
static HWND
PresentContextWindow(const Device *device, const DXGI_DDI_ARG_PRESENT *pPresentData,
                     bool *window_unknown)
{
   const d3d10umd_policy::PresentContextForm form = d3d10umd_policy::ClassifyPresentContext(
      device->dxgi_table, (uint64_t)(uintptr_t)pPresentData->pDXGIContext);

   if (window_unknown) {
      *window_unknown = form == d3d10umd_policy::PRESENT_CONTEXT_OPAQUE;
   }
   if (form == d3d10umd_policy::PRESENT_CONTEXT_OPAQUE) {
      static unsigned opaque_log = 0;
      if (obs_log_slot(&opaque_log)) {
         DebugPrintf("PresentContext #%u: pDXGIContext=%p is an %s with DXGI table %s, not "
                     "read as D3DKMT_PRESENT: the window is unknown (gdi readback has no "
                     "target; bitblt-model frames skip the window and client size checks "
                     "of the gpu copy route)\n",
                     opaque_log, pPresentData->pDXGIContext,
                     d3d10umd_policy::PresentContextFormName(form),
                     d3d10umd_policy::DxgiTableName(device->dxgi_table));
      }
   }
   if (form != d3d10umd_policy::PRESENT_CONTEXT_KMT_PRESENT) {
      return NULL;
   }

   const D3DKMT_PRESENT *pi = (const D3DKMT_PRESENT *)pPresentData->pDXGIContext;
   HWND hwnd = pi->hWindow;
   if (hwnd && !IsWindow(hwnd)) {
      hwnd = NULL;
   }
   return hwnd;
}

/* PresentGdiBlt 的结果。NO_WINDOW / UNSUPPORTED 是"这一帧这条路交不出去"（调用方按
 * 路线决定回不回错，UmdPolicy.h DecideGdiMiss），FAILED 是读回 / GDI 的一次性失败（照旧只记日志）。 */
enum GdiBltResult {
   GDIBLT_OK,
   GDIBLT_NO_WINDOW,
   GDIBLT_UNSUPPORTED,
   GDIBLT_FAILED,
};

/* 读回 + GDI blt。map 出来的行距（row_stride_B，64/256 B 对齐）不是 DIB 的
 * 紧凑行距（((w*32+31)/32)*4），R8G8B8A8 族还要交换 R/B（32bpp BI_RGB 的
 * 内存序是 B,G,R,X，只有 B8G8R8A8 族直接用），R10G10B10A2 要缩到 8 位再重排
 * ——三种情况都重打包。 */
static GdiBltResult
PresentGdiBlt(Device *device, Resource *pSrcResource,
              DXGI_DDI_ARG_PRESENT *pPresentData, double *elapsed_ms)
{
   /* 源像素怎么变成 DIB 的 32bpp BI_RGB：直接拷、换 R/B，或 10 位缩到 8 位。 */
   enum GdiPackMode {
      GDIPACK_DIRECT,
      GDIPACK_SWAP_RB,
      GDIPACK_RGB10A2,
   };
   struct pipe_context *pipe = device->pipe;
   struct pipe_screen *screen = device->pipe->screen;
   struct pipe_resource *res = pSrcResource->resource;
   HWND hwnd = PresentContextWindow(device, pPresentData, NULL);
   GdiPackMode pack;
   unsigned char *packed = NULL;
   struct pipe_transfer *transfer = NULL;
   LARGE_INTEGER t0, t1, freq;
   bool ok = false;
   /* 本函数的失败行也限频（出不了图时每帧一行会写到 60 行/秒；
    * 外层 "Present #n: gdi readback+blt FAILED" 是限频的，这里补齐）。 */
   static unsigned fail_log = 0;

   if (!hwnd) {
      /* 行尾不写 skip——这一帧怎么交代由调用方按路线定，下一行 "Present #n:" 写结果 */
      if (obs_log_slot(&fail_log)) {
         DebugPrintf("PresentGdiBlt #%u: no hWindow in pDXGIContext\n", fail_log);
      }
      return GDIBLT_NO_WINDOW;
   }

   switch (res->format) {
   case PIPE_FORMAT_B8G8R8A8_UNORM:
   case PIPE_FORMAT_B8G8R8A8_SRGB:
      pack = GDIPACK_DIRECT;
      break;
   case PIPE_FORMAT_R8G8B8A8_UNORM:
   case PIPE_FORMAT_R8G8B8A8_SRGB:
      pack = GDIPACK_SWAP_RB;
      break;
   case PIPE_FORMAT_R10G10B10A2_UNORM:
      /* ANGLE 建的窗口交换链是 DXGI_FORMAT_R10G10B10A2_UNORM。
       * XR_BIAS 在 FormatTranslate 里也映到这个格式，一并接上。 */
      pack = GDIPACK_RGB10A2;
      break;
   default:
      /* 不支持的格式记一行，不崩，日志限频；回不回错由调用方定 */
      if (obs_log_slot(&fail_log)) {
         DebugPrintf("PresentGdiBlt #%u: unsupported format %s\n",
                     fail_log, util_format_name(res->format));
      }
      return GDIBLT_UNSUPPORTED;
   }

   unsigned last_level = res->last_level;
   unsigned level = pPresentData->SrcSubResourceIndex % (last_level + 1);
   unsigned layer = pPresentData->SrcSubResourceIndex / (last_level + 1);
   struct pipe_box box;
   box.x = 0;
   box.y = 0;
   box.z = layer;
   box.width = u_minify(res->width0, level);
   box.height = u_minify(res->height0, level);
   box.depth = 1;

   /* 有界等待：flush 出 fence 后限时 fence_finish，超时不是丢失就继续
    *（读回里的等待由 TDR 作为最后的处理）。 */
   struct pipe_fence_handle *fence = NULL;
   pipe->flush(pipe, &fence, PIPE_FLUSH_ASYNC);
   if (fence) {
      bool done = screen->fence_finish(
         screen, pipe, fence, (int64_t)PRESENT_READBACK_WAIT_MS * 1000000);
      screen->fence_reference(screen, &fence, NULL);
      if (!done) {
         CheckDeviceLost(device, "Present readback wait", false);
         if (device->DeviceLost) {
            return GDIBLT_FAILED;
         }
         if (obs_log_slot(&fail_log)) {
            DebugPrintf("PresentGdiBlt #%u: fence not signaled in %d ms, "
                        "proceeding (TDR bounds the readback wait)\n",
                        fail_log, PRESENT_READBACK_WAIT_MS);
         }
      }
   }

   QueryPerformanceFrequency(&freq);
   QueryPerformanceCounter(&t0);

   void *map = pipe->texture_map(pipe, res, level, PIPE_MAP_READ, &box,
                                 &transfer);
   if (!map || !transfer) {
      if (obs_log_slot(&fail_log)) {
         DebugPrintf("PresentGdiBlt #%u: texture_map failed\n", fail_log);
      }
      return GDIBLT_FAILED;
   }

   unsigned w = box.width, h = box.height;
   unsigned src_stride = transfer->stride;
   const void *dib = map;

   packed = (unsigned char *)malloc((size_t)w * h * 4);
   if (packed) {
      for (unsigned y = 0; y < h; y++) {
         const unsigned char *srow =
            (const unsigned char *)map + (size_t)y * src_stride;
         unsigned char *drow = packed + (size_t)y * w * 4;
         if (pack == GDIPACK_SWAP_RB) {
            for (unsigned x = 0; x < w; x++) {
               drow[4 * x + 0] = srow[4 * x + 2];
               drow[4 * x + 1] = srow[4 * x + 1];
               drow[4 * x + 2] = srow[4 * x + 0];
               drow[4 * x + 3] = srow[4 * x + 3];
            }
         } else if (pack == GDIPACK_RGB10A2) {
            /* 一个像素一个 32 位字，转成 GDI 的 B,G,R,A 字节序（UmdPolicy.h）。 */
            for (unsigned x = 0; x < w; x++) {
               unsigned px;
               unsigned bgrx;

               memcpy(&px, srow + 4 * x, sizeof px);
               bgrx = d3d10umd_policy::Rgb10A2ToBgrx(px);
               memcpy(drow + 4 * x, &bgrx, sizeof bgrx);
            }
         } else {
            memcpy(drow, srow, (size_t)w * 4);
         }
      }
      dib = packed;
   }

   BITMAPINFO bmi;
   memset(&bmi, 0, sizeof bmi);
   bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
   bmi.bmiHeader.biWidth = (LONG)w;
   bmi.bmiHeader.biHeight = -(LONG)h;   /* 负高 = top-down，纹理行序自上而下 */
   bmi.bmiHeader.biPlanes = 1;
   bmi.bmiHeader.biBitCount = 32;
   bmi.bmiHeader.biCompression = BI_RGB;
   bmi.bmiHeader.biSizeImage = (DWORD)(w * h * 4);

   /* 目的取窗口客户区：BitBlt 模型交换链的缺省缩放是拉伸（DXGI_SCALING_STRETCH = 0
    * [SDK: shared/dxgi1_2.h 的 DXGI_SCALING_STRETCH]），窗口改了尺寸而应用没调 ResizeBuffers 时
    * 后备缓冲按客户区拉伸。取不到客户区或客户区为空时按 1:1 画。 */
   RECT client;
   int dst_w = (int)w, dst_h = (int)h;
   if (GetClientRect(hwnd, &client) && client.right > client.left &&
       client.bottom > client.top) {
      dst_w = client.right - client.left;
      dst_h = client.bottom - client.top;
   }

   HDC hdc = GetDC(hwnd);
   if (hdc) {
      if (dst_w != (int)w || dst_h != (int)h)
         SetStretchBltMode(hdc, COLORONCOLOR);
      int lines = StretchDIBits(hdc, 0, 0, dst_w, dst_h, 0, 0, w, h, dib, &bmi,
                                DIB_RGB_COLORS, SRCCOPY);
      /* learn StretchDIBits：失败或一行都没拷返回 0（镜像内容可为负、GDI_ERROR 只给
       * JPEG/PNG 源），所以按"非 0 = 成功"判（验收勘误：原注释写 0 = GDI_ERROR） */
      ok = lines != 0;
      if (!ok && obs_log_slot(&fail_log)) {
         DebugPrintf("PresentGdiBlt #%u: StretchDIBits failed (gle=%lu)\n",
                     fail_log, (unsigned long)GetLastError());
      }
      ReleaseDC(hwnd, hdc);
   } else if (obs_log_slot(&fail_log)) {
      DebugPrintf("PresentGdiBlt #%u: GetDC failed\n", fail_log);
   }

   QueryPerformanceCounter(&t1);
   *elapsed_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 /
                 (double)freq.QuadPart;

   pipe->texture_unmap(pipe, transfer);
   free(packed);
   return ok ? GDIBLT_OK : GDIBLT_FAILED;
}

/* 渲染所用的运行时上下文 HANDLE（panfrost 的组）。交帧回调的 hContext 填它，呈现包
 * 才排在此前已提交的渲染之后。该函数只在 panfrost 构建里有；纯软件构建（panfrost
 * 没编入，本前端静态库照样链进 DLL）靠 /alternatename 落到下面的空实现——软件构建
 * 里 screen_cookie 恒 NULL，交 pfnPresentCb 的路线根本不会走到。 */
extern "C" void *panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx);
extern "C" void *
d3d10umd_no_runtime_hcontext(struct pipe_context *pctx)
{
   (void)pctx;
   return NULL;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_context_runtime_hcontext=d3d10umd_no_runtime_hcontext")

/* 交 pfnPresentCb 的三条路线（PresentHwq.h 的 Path）。下标也用于日志前缀与每路的
 * 首行记录。 */
typedef d3d10umd_present_hwq::Path PresentCbPath;

enum PresentCbResult {
   PRESENTCB_SKIPPED,   /* 条件不具备，没有调回调；原因已写日志 */
   PRESENTCB_OK,
   PRESENTCB_FAILED,    /* 回调回了错，HRESULT 由出参带回 */
};

static_assert(d3d10umd_present_hwq::DDI_INTERFACE_WDDM2_4 == D3DWDDM2_4_DDI_INTERFACE_VERSION &&
                 d3d10umd_present_hwq::DDI_INTERFACE_WDDM2_5 ==
                    D3DWDDM2_5_DDI_INTERFACE_VERSION,
              "PresentHwq.h interface thresholds must match d3d10umddi.h");

/* 两个入口的约定见 kmod 的 pan_wddm_xport.h：前者只取队列句柄（系统没有为适配器
 * 打开硬件调度时组没有记录，返回 false）；后者在 kmod 取号的临界区里调 present，
 * present 返回 0（系统接受）之后才把进度值存回计数器 */
typedef int32_t (*PresentHwqSubmitFn)(void *arg, uint64_t hhwqueue,
                                      uint64_t progress);
extern "C" bool pan_wddm_xport_d3dddi_group_hw_queue(void *h_rt_context,
                                                     uint64_t *out_hwqueue);
extern "C" bool pan_wddm_xport_d3dddi_group_hw_queue_present(
   void *h_rt_context, PresentHwqSubmitFn present, void *arg);

/* 纯软件构建里没有 kmod 库：调用方在 hctx 为空时不会走到这里，符号仍要落地 */
extern "C" bool
d3d10umd_no_hw_queue_lookup(void *h_rt_context, uint64_t *out_hwqueue)
{
   (void)h_rt_context;
   (void)out_hwqueue;
   return false;
}
#pragma comment(linker, "/alternatename:pan_wddm_xport_d3dddi_group_hw_queue=d3d10umd_no_hw_queue_lookup")

extern "C" bool
d3d10umd_no_hw_queue_present(void *h_rt_context, PresentHwqSubmitFn present,
                             void *arg)
{
   (void)h_rt_context;
   (void)present;
   (void)arg;
   return false;
}
#pragma comment(linker, "/alternatename:pan_wddm_xport_d3dddi_group_hw_queue_present=d3d10umd_no_hw_queue_present")

/* 2.4.2 的单队列呈现回调（DXGI 表的那一份）。kmod 在取号的临界区里调用它：返回
 * 0（回调成功）表示系统接受了这一帧，kmod 才把进度值存回队列的计数器；失败时
 * 返回 HRESULT 原值，计数器保持原值。HRESULT 与进度值经 call 带回给
 * PresentHwqCb 写日志。 */
struct PresentBltHwqCall {
   Device *device;
   D3DKMT_HANDLE hSrc;
   D3DKMT_HANDLE hDst;
   void *pDXGIContext;
   uint64_t progress;
   HRESULT hr;
};

static int32_t
PresentBltHwqSubmit(void *arg, uint64_t hhwqueue, uint64_t progress)
{
   PresentBltHwqCall *call = (PresentBltHwqCall *)arg;
   DXGIDDICB_SUBMITPRESENTBLTTOHWQUEUE cb;

   call->progress = progress;
   memset(&cb, 0, sizeof cb);
   cb.hSrcAllocation = call->hSrc;
   cb.hDstAllocation = call->hDst;
   cb.pDXGIContext = call->pDXGIContext;
   cb.hHwQueue = (HANDLE)(uintptr_t)hhwqueue;
   cb.HwQueueProgressFenceId = progress;
   call->hr = call->device->pDXGIBaseCallbacks->pfnSubmitPresentBltToHwQueueCb(
      call->device->hDevice, &cb);
   return SUCCEEDED(call->hr) ? 0 : (int32_t)call->hr;
}

/* 硬件队列上的呈现（PresentHwq.h 的 SelectPresentHwqCallback）。返回 SKIPPED = 未打开
 * 或两项回调都不可用，调用方用 pfnPresentCb；OK = 已交；FAILED = 回调回错，调用方
 * 本帧改用 pfnPresentCb。队列句柄取自渲染所用 pipe 上下文对应的组记录（回调传输按
 * 运行时上下文 HANDLE 反查）。每台设备每条路第一次写一行 "Present path"（选中的
 * 回调、原因、上下文、队列、接口值与两项回调的状态），之后只在失败时按原因第一次写。 */
static PresentCbResult
PresentHwqCb(Device *device, HANDLE hctx, D3DKMT_HANDLE hSrc, D3DKMT_HANDLE hDst,
             void *pDXGIContext, PresentCbPath path)
{
   namespace hwq = d3d10umd_present_hwq;
   static unsigned ok_log[hwq::PATH_COUNT];
   static unsigned fail_log[hwq::PATH_COUNT];
   const DXGI_DDI_BASE_CALLBACKS *cbs = device->pDXGIBaseCallbacks;
   const char *name = hwq::PathName(path);
   const uint32_t iface = device->ddi_interface;
   /* 接口低于门槛时不读那一项：运行时给的表可能没有它 */
   const bool bcast_readable = cbs && hwq::DxgiHwqCallbackReadable(iface, true);
   const bool blt_readable = cbs && hwq::DxgiHwqCallbackReadable(iface, false);
   uint64_t queue = 0, progress = 0;
   HRESULT hr;
   hwq::Inputs in;

   memset(&in, 0, sizeof in);
   in.has_hw_queue = pan_wddm_xport_d3dddi_group_hw_queue((void *)hctx, &queue);
   in.dxgi_submit_present = bcast_readable && cbs->pfnSubmitPresentToHwQueueCb != NULL;
   in.dxgi_submit_present_blt = blt_readable && cbs->pfnSubmitPresentBltToHwQueueCb != NULL;
   const hwq::Decision d = hwq::SelectPresentHwqCallback(in);
   const HANDLE hqueue = (HANDLE)(uintptr_t)queue;

   if (hwq::PathLogDue(&device->present_path_logged, path))
      DebugPrintf("Present path %s: hRTDevice=%p cb=%s (%s) hContext=%p queue=%p table=dxgi "
                  "interface=0x%08x dxgi.SubmitPresentToHwQueue=%u "
                  "dxgi.SubmitPresentBltToHwQueue=%u\n", name, (void *)device->hDevice,
                  hwq::CallbackName(d.callback), hwq::ReasonName(d.reason), (void *)hctx,
                  (void *)hqueue, (unsigned)iface,
                  hwq::CallbackState(bcast_readable, in.dxgi_submit_present),
                  hwq::CallbackState(blt_readable, in.dxgi_submit_present_blt));
   if (d.callback == hwq::CB_PRESENT_CB)
      return PRESENTCB_SKIPPED;

   if (!hwq::CallbackTakesProgress(d.callback)) {
      /* 2.5.2 的广播入口，广播数恒为 1 */
      D3DKMT_HANDLE src[1] = { hSrc };
      D3DKMT_HANDLE dst[1] = { hDst };
      HANDLE queues[1] = { hqueue };
      DXGIDDICB_SUBMITPRESENTTOHWQUEUE cb;

      memset(&cb, 0, sizeof cb);
      cb.pDXGIContext = pDXGIContext;
      cb.BroadcastSrcAllocations = src;
      cb.BroadcastDstAllocations = hDst ? dst : NULL;
      cb.hHwQueues = queues;
      cb.BroadcastHwQueueCount = 1;
      hr = cbs->pfnSubmitPresentToHwQueueCb(device->hDevice, &cb);
   } else {
      /* 2.4.2 的入口带进度值：单独取一个号，不与下一次提交共用。取号、呈现与
       * 存回计数器在 kmod 的同一个临界区里，系统拒绝时计数器不前移 */
      PresentBltHwqCall call = { device, hSrc, hDst, pDXGIContext, 0, E_FAIL };

      if (!pan_wddm_xport_d3dddi_group_hw_queue_present((void *)hctx,
                                                        PresentBltHwqSubmit, &call))
         return PRESENTCB_SKIPPED;
      hr = call.hr;
      progress = call.progress;
   }

   const char *cb_name = hwq::CallbackName(d.callback);
   if (SUCCEEDED(hr)) {
      if (++ok_log[path] == 1)
         DebugPrintf("Present(hwq) %s #%u: cb=%s hr=0x%08lx hRTDevice=%p hContext=%p "
                     "queue=%p src=0x%x dst=0x%x pDXGIContext=%p progress=%llu\n", name,
                     ok_log[path], cb_name, (unsigned long)hr, (void *)device->hDevice,
                     (void *)hctx, (void *)hqueue, (unsigned)hSrc, (unsigned)hDst,
                     pDXGIContext, (unsigned long long)progress);
      return PRESENTCB_OK;
   }

   if (++fail_log[path] == 1)
      DebugPrintf("Present(hwq) %s FAILED #%u: cb=%s hr=0x%08lx hRTDevice=%p hContext=%p "
                  "queue=%p src=0x%x dst=0x%x progress=%llu; falling back to pfnPresentCb\n",
                  name, fail_log[path], cb_name, (unsigned long)hr, (void *)device->hDevice,
                  (void *)hctx, (void *)hqueue, (unsigned)hSrc, (unsigned)hDst,
                  (unsigned long long)progress);
   return PRESENTCB_FAILED;
}

/* 把一个面交给运行时（Flip、BitBlt GPU 交帧与合成三条路线共用）。DXGIDDICB_PRESENT
 * 的字段按 [SDK: um/dxgiddi.h] 与参考 [参考: ext-src/graphics-driver-samples/
 * render-only-sample/rosumd/RosUmdDevice.cpp:690-744] 填：
 *   hSrcAllocation = 源资源的 KMT 分配句柄（Resource::hAllocation）；
 *   hDstAllocation = pDst 的分配句柄，pDst 为 NULL 时 0（目的由内核定）；
 *   pDXGIContext   = DXGI_DDI_ARG_PRESENT.pDXGIContext 原样（不透明，运行时据它
 *                    认出交换链与呈现模型 [SDK: um/dxgiddi.h 的 pDXGIContext]）；
 *   hContext       = 渲染所用的运行时上下文；
 *   BroadcastContextCount = 0（单上下文，不广播）；其余成员全 0。
 * DXGIDDICB_PRESENT 没有子资源字段：子资源号不是 0 的面一般不交。两种例外：立体
 * 主表面的两个视图（StereoPrimary.h），以及合成路线上视频格式的纹理数组（解码交换链
 * 的缓冲，交整份分配，层号由运行时带着；判定在 UmdPolicy.h 的
 * PresentSubresourceOkFor）。打开硬件调度时先走硬件队列（PresentHwqCb），失败或不可用时交
 * pfnPresentCb。交之前记一行同步诊断（SharedSync.h，限频）。
 * 返回 SKIPPED（条件不具备，原因写日志）/ OK / FAILED；*phr = 回调的 HRESULT
 * （没调到时 S_OK）。
 * src_allocation 非 0 时用它当 hSrcAllocation，不看 pSrc->hAllocation：多采样的
 * 帧交的是驱动自己那份解析后的线性中转分配（DxgiFns.cpp 的 PresentResolve），源
 * 资源本身没有分配句柄。 */
static bool ResourceIsStereoPrimaryImpl(const Resource *res);

static PresentCbResult
PresentCbSubmit(Device *device, Resource *pSrc, Resource *pDst,
                const DXGI_DDI_ARG_PRESENT *pPresentData, PresentCbPath path,
                HRESULT *phr, D3DKMT_HANDLE src_allocation = 0)
{
   static unsigned skip_log[d3d10umd_present_hwq::PATH_COUNT];
   static unsigned ok_log[d3d10umd_present_hwq::PATH_COUNT];
   static unsigned fail_log[d3d10umd_present_hwq::PATH_COUNT];
   static const char *const log_tags[d3d10umd_present_hwq::PATH_COUNT] = { "", "(blt)", "(comp)" };
   const char *why = NULL;
   HANDLE hctx = NULL;

   *phr = S_OK;
   const bool src_stereo = ResourceIsStereoPrimaryImpl(pSrc);
   const bool flip_present = pPresentData->Flags.Flip != 0;
   /* 视频格式的纹理数组（解码交换链的缓冲）：整个数组是一份分配，层号由运行时带着。 */
   const unsigned src_layers = pSrc->video ? (unsigned)pSrc->video->array_size : 1u;
   const bool src_video_array = pSrc->video != NULL && src_layers > 1u;
   const char *sub_why = d3d10umd_policy::PresentSubresourceOkFor(
      path == d3d10umd_present_hwq::PATH_COMPOSE, pPresentData->SrcSubResourceIndex,
      pPresentData->DstSubResourceIndex, pDst != NULL, src_video_array, src_layers,
      pSrc->MipLevels ? (unsigned)pSrc->MipLevels : 1u);
   if (sub_why && src_stereo) {
      bool stereo_ok;
      if (flip_present) {
         stereo_ok = d3d10umd_stereo_primary::FlipPresentCanExpressAllocation(
            pPresentData->SrcSubResourceIndex, pPresentData->DstSubResourceIndex,
            pDst != NULL);
      } else {
         /* Blt 的子资源 0/1 是左/右视图；回调没有子资源字段，但
          * BltStereoUseRight 能表达这一选择。 */
         stereo_ok = pPresentData->SrcSubResourceIndex < 2u &&
                     (!pDst || pPresentData->DstSubResourceIndex == 0);
      }
      if (stereo_ok)
         sub_why = NULL;
      else
         sub_why = flip_present
            ? "stereo flip input cannot express the whole two-view allocation"
            : d3d10umd_policy::PRESENT_SUBRESOURCE_WHY_NO_FIELD;
   }
   /* 交出去的源分配：多采样的帧用驱动自己那份解析后的中转分配（src_allocation），
    * 其余帧用源资源的分配句柄 */
   const D3DKMT_HANDLE src_alloc = src_allocation ? src_allocation : pSrc->hAllocation;
   if (!src_alloc) {
      why = "source resource has no KMT allocation handle (not a shared/primary-path resource)";
   } else if (pDst && !pDst->hAllocation) {
      why = "destination resource has no KMT allocation handle";
   } else if (sub_why) {
      why = sub_why;
   } else if (!(hctx = panfrost_wddm_context_runtime_hcontext(device->pipe))) {
      why = "no runtime hContext for the pipe context";
   }

   /* 层号不为 0 的帧在交出之前另记一行（限频）：回调里没有层号，合成一侧取到哪一层
    * 要靠这一行与合成进程里视频处理器输入视图的起始层对照。 */
   if (!why && src_video_array && pPresentData->SrcSubResourceIndex != 0) {
      static unsigned slice_log;
      if (obs_log_slot(&slice_log)) {
         DebugPrintf("PresentCb%s: decode swap chain slice %u of %u presented as the whole "
                     "allocation; the runtime carries the slice index (#%u hSurface=%p "
                     "hAllocation=0x%x slice-offset=%llu slice-size=%llu total=%llu fmt=%u)\n",
                     log_tags[path], pPresentData->SrcSubResourceIndex, src_layers, slice_log,
                     (void *)(uintptr_t)pPresentData->hSurfaceToPresent,
                     (unsigned)src_alloc,
                     (unsigned long long)(pSrc->video->layout.array_stride *
                                          pPresentData->SrcSubResourceIndex),
                     (unsigned long long)pSrc->video->layout.slice_size,
                     (unsigned long long)pSrc->video->layout.total_size,
                     (unsigned)pSrc->video->dxgi_format);
      }
   }

   if (!why) {
      PresentSyncBeforePresentCb(device, hctx);
      const PresentCbResult hwq =
         PresentHwqCb(device, hctx, src_alloc, pDst ? pDst->hAllocation : 0,
                      pPresentData->pDXGIContext, path);
      if (hwq == PRESENTCB_OK)
         return PRESENTCB_OK;
      if (!device->pDXGIBaseCallbacks || !device->pDXGIBaseCallbacks->pfnPresentCb)
         why = "no pDXGIBaseCallbacks->pfnPresentCb";
   }
   if (why) {
      if (obs_log_slot(&skip_log[path])) {
         DebugPrintf("PresentCb%s skipped #%u: %s (hSurface=%p hAllocation=0x%x hDst=%p "
                     "dstAllocation=0x%x srcSub=%u dstSub=%u Flags=0x%x stereo=%u/%u "
                     "MiscFlags=0x%x)\n", log_tags[path], skip_log[path],
                     why, (void *)(uintptr_t)pPresentData->hSurfaceToPresent,
                     (unsigned)src_alloc, (void *)(uintptr_t)pPresentData->hDstResource,
                     pDst ? (unsigned)pDst->hAllocation : 0u,
                     pPresentData->SrcSubResourceIndex, pPresentData->DstSubResourceIndex,
                     (unsigned)pPresentData->Flags.Value,
                     src_stereo ? 1u : 0u,
                     pDst && pDst->stereo_primary ? 1u : 0u,
                     (unsigned)pSrc->MiscFlags);
      }
      return PRESENTCB_SKIPPED;
   }

   DXGIDDICB_PRESENT cb;
   memset(&cb, 0, sizeof cb);
   cb.hSrcAllocation = src_alloc;
   cb.hDstAllocation = pDst ? pDst->hAllocation : 0;
   cb.pDXGIContext = pPresentData->pDXGIContext;
   cb.hContext = hctx;
   cb.BroadcastContextCount = 0;

   const HRESULT hr = device->pDXGIBaseCallbacks->pfnPresentCb(device->hDevice, &cb);
   *phr = hr;

   unsigned *counter = SUCCEEDED(hr) ? &ok_log[path] : &fail_log[path];
   if (obs_log_slot(counter)) {
      DebugPrintf("PresentCb%s %s #%u: hr=0x%08lx hRTDevice=%p hSrcAllocation=0x%x "
                  "hDstAllocation=0x%x pDXGIContext=%p hContext=%p srcSub=%u dstSub=%u "
                  "Flags=0x%x FlipInterval=%u MiscFlags=0x%x BindFlags=0x%x\n",
                  log_tags[path], SUCCEEDED(hr) ? "ok" : "FAILED", *counter,
                  (unsigned long)hr, (void *)device->hDevice, (unsigned)cb.hSrcAllocation,
                  (unsigned)cb.hDstAllocation, cb.pDXGIContext, (void *)cb.hContext,
                  pPresentData->SrcSubResourceIndex, pPresentData->DstSubResourceIndex,
                  (unsigned)pPresentData->Flags.Value, (unsigned)pPresentData->FlipInterval,
                  (unsigned)pSrc->MiscFlags, (unsigned)pSrc->BindFlags);
   }
   return SUCCEEDED(hr) ? PRESENTCB_OK : PRESENTCB_FAILED;
}

/* 多采样的 BitBlt 模型后备缓冲的呈现（UmdPolicy.h 的
 * PRESENT_ROUTE_RESOLVE_CB）：先把源解析进驱动自己的一份线性中转分配，
 * 再把那份分配的句柄交 pfnPresentCb。
 * 
 * 为什么要有这一份：内核的 Blt 类呈现由登记过的拷贝程序按线性内存读源，
 * 宽高、行距与格式取自分配的表面记录（RKG_SURF_PRIV）；多采样分配的
 * 样本交错，直接交出只会得到错的画面。这类资源也拿不到分配句柄（共享
 * 路线只收单采样，UmdPolicy.h 的 SharedAllocShapeOk），交帧回调同样交不出去。
 * 中转分配是设备分配、单级单层单采样的线性纹理，建法见 Resource.cpp 的
 * ResourceCreatePresentResolve；解析是 GPU blit（源多采样、目的单采样，
 * u_blitter 取平均）。同一张伪分辨率与格式重复使用；尺寸或格式变了
 * 先 flush 再换一份（解析与内核的拷贝流都排在应用队列上，按序执行）。
 * 同一份中转也收另外两种单采样的源（UmdPolicy.h 的 PresentStageCause）：AFBC 的源
 * （blit 采样 AFBC、写线性）与格式要换算的源（落点格式按 PresentStageFormatFor，
 * FP16 写进 R10G10B10A2_UNORM）。stage 只用于日志。
 * 成功时 *out_allocation 回中转分配的句柄；失败时写 *why（原因字串）。 */
static bool
PresentResolve(Device *device, Resource *src, unsigned sub_resource,
               d3d10umd_policy::PresentStageCause stage,
               D3DKMT_HANDLE *out_allocation, const char **why)
{
   struct pipe_resource *src_res = src->resource;
   const unsigned levels = src_res ? src_res->last_level + 1u : 1u;
   const unsigned level = levels ? sub_resource % levels : 0u;
   const unsigned layer = levels ? sub_resource / levels : 0u;
   const unsigned width = src_res ? u_minify(src_res->width0, level) : 0u;
   const unsigned height = src_res ? u_minify(src_res->height0, level) : 0u;
   const enum pipe_format format = src_res ? src_res->format : PIPE_FORMAT_NONE;
   /* 落点格式：解析与解压不换格式；FP16 换成 R10G10B10A2_UNORM（内核只收 32 位一像素） */
   const enum pipe_format stage_format =
      (enum pipe_format)d3d10umd_policy::PresentStageFormatFor((unsigned)format);
   const unsigned stage_dxgi =
      d3d10umd_policy::PresentStageDxgiFormatFor((unsigned)format, (unsigned)src->Format);

   *out_allocation = 0;
   *why = NULL;

   if (src_res == NULL || src_res->target == PIPE_BUFFER) {
      *why = "the source is not a texture";
      return false;
   }
   if (layer != 0u) {
      *why = "the source subresource is not the first layer";
      return false;
   }
   if (stage_format == PIPE_FORMAT_NONE) {
      *why = "the source format has no staging format the copy program takes";
      return false;
   }

   if (device->present_resolve == NULL ||
       device->present_resolve_width != width ||
       device->present_resolve_height != height ||
       device->present_resolve_format != (unsigned)stage_format) {
      if (device->present_resolve != NULL) {
         device->pipe->flush(device->pipe, NULL, 0);
         pipe_resource_reference(&device->present_resolve, NULL);
         device->present_resolve_allocation = 0;
      }
      uint32_t allocation = 0;
      const char *create_why = NULL;
      struct pipe_resource *res = ResourceCreatePresentResolve(
         device, width, height, stage_format, stage_dxgi, &allocation, &create_why);
      if (res == NULL) {
         *why = create_why ? create_why : "the staging allocation could not be created";
         return false;
      }
      device->present_resolve = res;
      device->present_resolve_allocation = allocation;
      device->present_resolve_width = width;
      device->present_resolve_height = height;
      device->present_resolve_format = (unsigned)stage_format;
      static unsigned create_log = 0;
      if (obs_log_slot(&create_log)) {
         DebugPrintf("PresentResolve #%u: staging allocation (%s): %ux%u source format=%s "
                     "dxgi=%u samples=%u MiscFlags=0x%x BindFlags=0x%x -> staging format=%s "
                     "dxgi=%u hAllocation=0x%x (linear, pitch 256-byte aligned; the kernel "
                     "copy program reads it as linear memory)\n",
                     create_log, d3d10umd_policy::PresentStageCauseName(stage), width, height,
                     util_format_name(format), (unsigned)src->Format,
                     (unsigned)src_res->nr_samples, (unsigned)src->MiscFlags,
                     (unsigned)src->BindFlags, util_format_name(stage_format), stage_dxgi,
                     allocation);
      }
   }

   /* 解析、解压或换算：落点单采样、线性，字节与座标对齐的等大 blit。 */
   struct pipe_blit_info blit;
   memset(&blit, 0, sizeof blit);
   blit.src.resource = src_res;
   blit.src.level = level;
   blit.src.format = format;
   u_box_2d_zslice(0, 0, (int)layer, (int)width, (int)height, &blit.src.box);
   blit.dst.resource = device->present_resolve;
   blit.dst.level = 0;
   blit.dst.format = stage_format;
   u_box_2d_zslice(0, 0, 0, (int)width, (int)height, &blit.dst.box);
   blit.mask = PIPE_MASK_RGBA;
   blit.filter = PIPE_TEX_FILTER_NEAREST;
   device->pipe->blit(device->pipe, &blit);
   /* 内核在应用自己的队列上跑拷贝流：先把解析提交出去，交帧
    * 回调里的同步再把它排在这一次之后 */
   device->pipe->flush(device->pipe, NULL, 0);

   *out_allocation = device->present_resolve_allocation;
   return true;
}

/* GPU 交帧接的源格式，判定在 UmdPolicy.h 的纯函数 PresentBltGpuFormatOk
 * （PC 单测覆盖）。SRGB 变体与 UNORM 的字节布局相同，拷贝流按字节搬，两个
 * 都收。R10G10B10A2_UNORM 也收：拷贝程序的第三个变体把 10 位缩成 8 位，
 * 按参数块偏移 48 的目的字节序写 BGRA 或 RGBA。写死的格式号在这里与 gallium 的
 * 枚举对齐，一改就编不过。 */
static_assert(d3d10umd_policy::PRESENT_GPU_FMT_B8G8R8A8_UNORM == PIPE_FORMAT_B8G8R8A8_UNORM &&
              d3d10umd_policy::PRESENT_GPU_FMT_B8G8R8A8_SRGB == PIPE_FORMAT_B8G8R8A8_SRGB &&
              d3d10umd_policy::PRESENT_GPU_FMT_R8G8B8A8_UNORM == PIPE_FORMAT_R8G8B8A8_UNORM &&
              d3d10umd_policy::PRESENT_GPU_FMT_R8G8B8A8_SRGB == PIPE_FORMAT_R8G8B8A8_SRGB &&
              d3d10umd_policy::PRESENT_GPU_FMT_R10G10B10A2_UNORM == PIPE_FORMAT_R10G10B10A2_UNORM &&
              d3d10umd_policy::PRESENT_GPU_FMT_R16G16B16A16_FLOAT == PIPE_FORMAT_R16G16B16A16_FLOAT,
              "PRESENT_GPU_FMT_* must match enum pipe_format");
static_assert(d3d10umd_policy::PRESENT_STAGE_DXGI_R10G10B10A2_UNORM ==
                 (unsigned)DXGI_FORMAT_R10G10B10A2_UNORM,
              "PRESENT_STAGE_DXGI_R10G10B10A2_UNORM must match DXGI_FORMAT");

/* 选路结果的计数。每种原因第一次写一行带取值的日志，之后只计数；
 * 设备销毁时 d3d10umd_present_gpu_report_totals 打一行总数（同拷贝路线的口径）。 */
static unsigned s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_REASON_COUNT];

void
d3d10umd_present_gpu_report_totals(const char *where)
{
   DebugPrintf("PresentGpu totals at %s (this process): gpu_copy=%u not_candidate=%u "
               "not_blt_model=%u no_window=%u size=%u format=%u afbc=%u switch=%u kit=%u\n",
               where,
               s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_OK],
               s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_REASON_NOT_CANDIDATE],
               s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_REASON_NOT_BLT_MODEL],
               s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_REASON_NO_WINDOW],
               s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_REASON_CLIENT_SIZE],
               s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_REASON_FORMAT],
               s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_REASON_AFBC_SOURCE],
               s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_REASON_SWITCH],
               s_present_gpu_counts[d3d10umd_policy::PRESENT_GPU_REASON_KIT]);
}

/* DXGI 的 Blt / Blt1、拷贝式轮换与 hDst 呈现共用的子资源拷贝（UmdPolicy.h 文件头
 * 第十四节）。矩形按 UmdPolicy.h 的 CopyClipRect 截到各自的子资源（全零 = 整个子
 * 资源），任一边截后为空时什么也不做、返回 S_OK。stretch 为真且两边矩形尺寸不同时
 * 按目的矩形缩放（线性滤波）；否则拷两边的交集。拷法由 SubresourceCopyRouteFor 定：
 *   resource_copy_region：同格式、同采样数、不拉伸。驱动原样拷贝，CPU 映射不了的
 *                         分配（PIPE_RESOURCE_FLAG_UNMAPPABLE）、AFBC 与平铺资源由
 *                         驱动自己处理，拷贝排在上下文时间线上；
 *   pipe->blit：          格式不同、拉伸，或源多采样、目的单采样（解析）。DXGI 的 Blt
 *                         允许格式转换与拉伸；blit 要源能采样、目的能当渲染目标，
 *                         深度模板与块压缩格式不收。
 * 返回 S_OK，或 E_INVALIDARG（子资源号越界）/ DXGI_DDI_ERR_UNSUPPORTED（缓冲、采样数
 * 不配、格式对 blit 不收）；*why 写拒绝原因，*path 写走的路（两者给日志用）。 */
struct PresentCopyRect {
   unsigned left, top, right, bottom;
};

static HRESULT
CopySubresourceForPresent(struct pipe_context *pipe,
                          struct pipe_resource *dst, unsigned dst_sub,
                          const PresentCopyRect &dst_rect,
                          struct pipe_resource *src, unsigned src_sub,
                          const PresentCopyRect &src_rect, bool stretch,
                          const char **path, const char **why)
{
   struct pipe_screen *screen = pipe->screen;
   unsigned src_level, src_layer, dst_level, dst_layer;

   *path = "none";
   *why = NULL;
   if (src->target == PIPE_BUFFER || dst->target == PIPE_BUFFER) {
      *why = "buffer source or destination";
      return DXGI_DDI_ERR_UNSUPPORTED;
   }
   d3d10umd_policy::CopySplitSubresource(src_sub, src->last_level + 1, &src_level, &src_layer);
   d3d10umd_policy::CopySplitSubresource(dst_sub, dst->last_level + 1, &dst_level, &dst_layer);
   if (src_layer >= util_num_layers(src, src_level) ||
       dst_layer >= util_num_layers(dst, dst_level)) {
      *why = "subresource index out of range";
      return E_INVALIDARG;
   }

   const d3d10umd_policy::CopySpan sr = d3d10umd_policy::CopyClipRect(
      src_rect.left, src_rect.top, src_rect.right, src_rect.bottom,
      u_minify(src->width0, src_level), u_minify(src->height0, src_level));
   const d3d10umd_policy::CopySpan dr = d3d10umd_policy::CopyClipRect(
      dst_rect.left, dst_rect.top, dst_rect.right, dst_rect.bottom,
      u_minify(dst->width0, dst_level), u_minify(dst->height0, dst_level));
   if (sr.empty || dr.empty) {
      *path = "empty";
      return S_OK;
   }
   const unsigned sw = sr.x1 - sr.x0, sh = sr.y1 - sr.y0;
   const unsigned dw = dr.x1 - dr.x0, dh = dr.y1 - dr.y0;
   const bool scale = stretch && (sw != dw || sh != dh);
   const d3d10umd_policy::SubresourceCopyRoute route = d3d10umd_policy::SubresourceCopyRouteFor(
      src->format == dst->format, src->nr_samples, dst->nr_samples, scale);
   *path = d3d10umd_policy::SubresourceCopyRouteName(route);

   struct pipe_box sbox;
   u_box_2d_zslice((int)sr.x0, (int)sr.y0, (int)src_layer, (int)(scale ? sw : MIN2(sw, dw)),
                   (int)(scale ? sh : MIN2(sh, dh)), &sbox);

   switch (route) {
   case d3d10umd_policy::SUBCOPY_COPY_REGION:
      pipe->resource_copy_region(pipe, dst, dst_level, dr.x0, dr.y0, dst_layer, src,
                                 src_level, &sbox);
      return S_OK;
   case d3d10umd_policy::SUBCOPY_REFUSE_SAMPLES:
      *why = "sample counts do not allow a copy, resolve or blit";
      return DXGI_DDI_ERR_UNSUPPORTED;
   case d3d10umd_policy::SUBCOPY_BLIT:
   case d3d10umd_policy::SUBCOPY_RESOLVE:
      break;
   }

   const struct util_format_description *sd = util_format_description(src->format);
   const struct util_format_description *dd = util_format_description(dst->format);
   if (sd->colorspace == UTIL_FORMAT_COLORSPACE_ZS ||
       dd->colorspace == UTIL_FORMAT_COLORSPACE_ZS ||
       sd->block.width != 1 || dd->block.width != 1 ||
       !screen->is_format_supported(screen, src->format, src->target, src->nr_samples,
                                    src->nr_storage_samples, PIPE_BIND_SAMPLER_VIEW) ||
       !screen->is_format_supported(screen, dst->format, dst->target, dst->nr_samples,
                                    dst->nr_storage_samples, PIPE_BIND_RENDER_TARGET)) {
      *why = "format pair not supported by blit (depth/stencil, compressed, or not "
             "sampler/render-target capable)";
      return DXGI_DDI_ERR_UNSUPPORTED;
   }

   struct pipe_blit_info blit;
   memset(&blit, 0, sizeof blit);
   blit.src.resource = src;
   blit.src.level = src_level;
   blit.src.format = src->format;
   blit.src.box = sbox;
   blit.dst.resource = dst;
   blit.dst.level = dst_level;
   blit.dst.format = dst->format;
   u_box_2d_zslice((int)dr.x0, (int)dr.y0, (int)dst_layer, scale ? (int)dw : sbox.width,
                   scale ? (int)dh : sbox.height, &blit.dst.box);
   blit.mask = PIPE_MASK_RGBA;
   blit.filter = scale ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
   pipe->blit(pipe, &blit);
   return S_OK;
}

static const PresentCopyRect present_copy_whole = { 0, 0, 0, 0 };

/* 选路时按需取的输入（UmdPolicy.h 的 PresentRouteProbe）。取过的值留在对象里，
 * 没选 GPU 交帧时的原因行照它写；没问到的项写 "not read" / "not checked"。 */
class SurfacePresentProbe : public d3d10umd_policy::PresentRouteProbe {
public:
   SurfacePresentProbe(Device *device_, Resource *src_, DXGI_DDI_ARG_PRESENT *present_)
      : device(device_), src(src_), present(present_)
   {
   }

   bool NocompSwitchOn() override { return NoCompSwitchOn(); }

   bool HasWindow() override
   {
      hwnd = PresentContextWindow(device, present, NULL);
      return hwnd != NULL;
   }

   bool ClientSizeMatch() override
   {
      RECT rc;
      if (!hwnd || !GetClientRect(hwnd, &rc))
         return false;
      client_w = rc.right - rc.left;
      client_h = rc.bottom - rc.top;
      return src->resource && client_w == (LONG)src->resource->width0 &&
             client_h == (LONG)src->resource->height0;
   }

   bool FormatOk() override
   {
      return src->resource && d3d10umd_policy::PresentBltGpuFormatOk(src->resource->format);
   }

   bool FormatStageable() override
   {
      return src->resource &&
             d3d10umd_policy::PresentStageFormatFor(src->resource->format) != 0u;
   }

   bool SourceLinear() override
   {
      modifier = ResourceModifierOf(device->pipe->screen, src->resource);
      return d3d10umd_policy::PresentBltGpuSourceOk(
         d3d10umd_afbc_primary::ModifierIsAfbcFamily(modifier));
   }

   bool GpuSwitchOn() override
   {
      switch_state = BltGpuSwitchOn() ? 1 : 0;
      return switch_state == 1;
   }

   bool KitReady() override
   {
#if defined(D3D10UMD_HAVE_PRESENT_KIT)
      kit_state = d3d10umd_present_kit(device) != NULL ? 1 : 0;
#else
      kit_state = 0;
#endif
      return kit_state == 1;
   }

   Device *device;
   Resource *src;
   DXGI_DDI_ARG_PRESENT *present;
   HWND hwnd = NULL;
   LONG client_w = 0;
   LONG client_h = 0;
   uint64_t modifier = 0;
   int switch_state = -1;   /* -1 = 没读 */
   int kit_state = -1;      /* -1 = 没查 */
};

/* GDI 读回交不出去时这一帧怎么交代（UmdPolicy.h 的 DecideGdiMiss），回这一帧的
 * HRESULT 并写一行原因。Flip 帧的作为最后的处理不在这里：没交成回调又没有 GDI 落点时照旧 S_OK。 */
static HRESULT
PresentGdiMissOutcome(d3d10umd_policy::PresentRoute route, GdiBltResult g, Resource *pSrc,
                      HRESULT cb_hr, d3d10umd_policy::PresentRouteProbe &probe)
{
   HRESULT hr = S_OK;
   const char *outcome = NULL;

   if (route == d3d10umd_policy::PRESENT_ROUTE_COMPOSE_CB && g != GDIBLT_OK) {
      hr = FAILED(cb_hr) ? cb_hr : DXGI_DDI_ERR_UNSUPPORTED;
      outcome = FAILED(cb_hr) ? "flip-model/composition frame: PresentCb failed and no "
                                "gdi fallback -> return the PresentCb hr"
                              : "flip-model/composition frame: PresentCb not possible and no "
                                "gdi fallback -> DXGI_DDI_ERR_UNSUPPORTED";
   } else if ((route == d3d10umd_policy::PRESENT_ROUTE_GDI_READBACK ||
               route == d3d10umd_policy::PRESENT_ROUTE_GPU_COPY_CB) &&
              (g == GDIBLT_NO_WINDOW || g == GDIBLT_UNSUPPORTED)) {
      const bool no_window = g == GDIBLT_NO_WINDOW;
      const bool src_shared = (pSrc->MiscFlags & d3d10umd_policy::DDI_MISC_SHARED) != 0;
      switch (d3d10umd_policy::DecideGdiMiss(no_window, src_shared, probe)) {
      case d3d10umd_policy::GDIMISS_OK_SHARED:
         outcome = "no window, shared surface (dwm / DComp surface; DWM reads it through "
                   "the shared handle) -> S_OK";
         break;
      case d3d10umd_policy::GDIMISS_OK_LEGACY:
         outcome = "not delivered, nocomp switch on -> skip + S_OK";
         break;
      case d3d10umd_policy::GDIMISS_ERROR:
         hr = DXGI_DDI_ERR_UNSUPPORTED;
         outcome = no_window ? "no window, not a shared surface -> DXGI_DDI_ERR_UNSUPPORTED"
                             : "format not blittable by gdi -> DXGI_DDI_ERR_UNSUPPORTED";
         break;
      }
   }
   if (outcome) {
      static unsigned miss_log = 0;
      if (obs_log_slot(&miss_log)) {
         DebugPrintf("PresentMiss #%u: %s (hr=0x%08lx MiscFlags=0x%x BindFlags=0x%x)\n",
                     miss_log, outcome, (unsigned long)hr, (unsigned)pSrc->MiscFlags,
                     (unsigned)pSrc->BindFlags);
      }
   }
   return hr;
}

/* 交一个面：_Present 与 _Present1 共用的主体。_Present 交它收到的那一个面，
 * _Present1 只交第 0 个面（原因见 UmdPolicy.h 的 SubmitPresent1Surfaces）。
 * 资源轮换由运行时另调 pfnRotateResourceIdentities，本函数不做。
 * route_out 非空时写回这个面选的路线（任何返回之前都已写），只给日志用。 */
static bool
ResourceIsStereoPrimaryImpl(const Resource *res)
{
   return res && res->resource && res->stereo_primary;
}

/* pDXGIContext 是旧版 D3DKMT_PRESENT 时，把 DXGI 的立体位换成
 * D3DKMT_PRESENTFLAGS 的对应位：Flip 帧置 FlipStereo，PreferRight 与
 * TemporaryMono 只在 Flip 时置对应 flip-only 位；Blt 帧不带这三位，从立体
 * 分配到单目分配时按 PreferRight 或源子资源 1 置 BltStereoUseRight。现代表
 * 的 opaque 指针不能解引用，运行时按同一字段自己转换。只重写本驱动管理的
 * 四个立体位，非立体路径不动。 */
static void
ApplyStereoPresentFlags(Device *device, Resource *src, Resource *dst,
                        DXGI_DDI_ARG_PRESENT *pPresentData)
{
   if (!ResourceIsStereoPrimaryImpl(src) || !pPresentData->pDXGIContext)
      return;
   if (d3d10umd_policy::ClassifyPresentContext(
          device->dxgi_table, (uint64_t)(uintptr_t)pPresentData->pDXGIContext) !=
       d3d10umd_policy::PRESENT_CONTEXT_KMT_PRESENT)
      return;

   D3DKMT_PRESENT *pi = (D3DKMT_PRESENT *)pPresentData->pDXGIContext;
   const uint32_t managed =
      d3d10umd_stereo_primary::KMT_FLIP_ONLY_STEREO_MASK |
      d3d10umd_stereo_primary::KMT_BLT_STEREO_USE_RIGHT;
   const uint32_t add = d3d10umd_stereo_primary::PresentKmtFlagsFor(
      true, pPresentData->Flags.Flip != 0, pPresentData->Flags.Value,
      pPresentData->SrcSubResourceIndex, ResourceIsStereoPrimaryImpl(dst));
   pi->Flags.Value = (pi->Flags.Value & ~managed) | add;
}

static HRESULT
PresentSurface(DXGI_DDI_ARG_PRESENT *pPresentData,
               d3d10umd_policy::PresentRoute *route_out)
{
   static unsigned null_device_log = 0;
   struct Device *device;

   if (!pPresentData)
      return E_INVALIDARG;

   device = CastDevice(pPresentData->hDevice);
   if (!device)
      return RejectNullDevice("PresentSurface", pPresentData->hDevice,
                              &null_device_log);

   Resource *pSrcResource = CastResource(pPresentData->hSurfaceToPresent);
   Resource *pDstResource = pPresentData->hDstResource
                               ? CastResource(pPresentData->hDstResource)
                               : NULL;
   struct pipe_resource *src_res = pSrcResource->resource;

   d3d10umd_policy::PresentRouteInputs route_in = {};
   route_in.hw = device->screen_cookie != NULL;
   route_in.has_dst = pDstResource != NULL;
   route_in.flip = pPresentData->Flags.Flip != 0;
   route_in.flipmodel_src =
      d3d10umd_policy::IsFlipModelBuffer(pSrcResource->MiscFlags, pSrcResource->BindFlags);
   route_in.blt_model_src =
      d3d10umd_policy::IsBltModelBuffer(pSrcResource->MiscFlags, pSrcResource->BindFlags);
   route_in.shared_src = (pSrcResource->MiscFlags & d3d10umd_policy::DDI_MISC_SHARED) != 0;
   /* 采样数与分配句柄两项定多采样源要不要先解析（UmdPolicy.h 的
    * PRESENT_ROUTE_RESOLVE_CB）。开发板 4 倍多重采样的窗口后备缓冲：samples=4、
    * hAllocation=0（设备分配）。 */
   route_in.src_samples = (src_res && src_res->nr_samples > 1) ? src_res->nr_samples : 1u;
   route_in.src_has_allocation = pSrcResource->hAllocation != 0;
   /* 只按表版本与取值分类，不解引用（ClassifyPresentContext） */
   route_in.window_unknown =
      d3d10umd_policy::ClassifyPresentContext(
         device->dxgi_table, (uint64_t)(uintptr_t)pPresentData->pDXGIContext) ==
      d3d10umd_policy::PRESENT_CONTEXT_OPAQUE;

   SurfacePresentProbe probe(device, pSrcResource, pPresentData);
   const d3d10umd_policy::PresentRouteDecision route_decision =
      d3d10umd_policy::DecidePresentRoute(route_in, probe);
   const d3d10umd_policy::PresentRoute route = route_decision.route;
   if (route_out) {
      *route_out = route;
   }
   const unsigned gpu_count = ++s_present_gpu_counts[route_decision.reason];

   {
      static unsigned counter = 0;
      if (obs_log_slot(&counter)) {
         DebugPrintf("Present #%u: hSurface=%p srcSub=%u hDst=%p dstSub=%u "
                     "Flags=0x%x FlipInterval=%u pDXGIContext=%s path=%s src=0x%x/0x%x\n",
                     counter, (void *)(uintptr_t)pPresentData->hSurfaceToPresent,
                     pPresentData->SrcSubResourceIndex,
                     (void *)(uintptr_t)pPresentData->hDstResource,
                     pPresentData->DstSubResourceIndex,
                     (unsigned)pPresentData->Flags.Value,
                     (unsigned)pPresentData->FlipInterval,
                     pPresentData->pDXGIContext ? "yes" : "NULL",
                     d3d10umd_policy::PresentRouteName(route),
                     (unsigned)pSrcResource->MiscFlags, (unsigned)pSrcResource->BindFlags);
      }
   }

   /* 落 GDI 读回的 Blt 帧：每种原因第一次写全（窗口、客户区与后备缓冲尺寸、
    * 格式、修饰符、开关、拷贝程序），之后只计数；总数在设备销毁时打。 */
   if (route == d3d10umd_policy::PRESENT_ROUTE_GDI_READBACK && gpu_count == 1) {
      DebugPrintf("PresentGpu #%u: not selected: %s (hSurface=%p srcSub=%u Flags=0x%x "
                  "hwnd=%p client=%ldx%ld backbuffer=%ux%u format=%s modifier=0x%llx "
                  "switch=%s kit=%s src=0x%x/0x%x%s)\n",
                  gpu_count, d3d10umd_policy::PresentGpuReasonName(route_decision.reason),
                  (void *)(uintptr_t)pPresentData->hSurfaceToPresent,
                  pPresentData->SrcSubResourceIndex, (unsigned)pPresentData->Flags.Value,
                  probe.hwnd, probe.client_w, probe.client_h,
                  src_res ? (unsigned)src_res->width0 : 0u,
                  src_res ? (unsigned)src_res->height0 : 0u,
                  src_res ? util_format_name(src_res->format) : "?",
                  (unsigned long long)probe.modifier,
                  probe.switch_state < 0 ? "not read" : (probe.switch_state ? "on" : "off"),
                  probe.kit_state < 0 ? "not checked" : (probe.kit_state ? "ready" : "not ready"),
                  (unsigned)pSrcResource->MiscFlags, (unsigned)pSrcResource->BindFlags,
                  route_in.window_unknown ? " window=unknown (opaque pDXGIContext)" : "");
   }

   /* 丢失后直接返回 D3DDDIERR_DEVICEREMOVED、不再提交。DXGI_DDI_ERR 族没有
    * DEVICE_REMOVED [SDK: shared/winerror.h 只有 WASSTILLDRAWING / UNSUPPORTED /
    * NONEXCLUSIVE]，DXGI DDI 里明列该码的先例是 DXGI1_3 的
    * pfnGetMultiplaneOverlayGroupCaps。 */
   if (device->DeviceLost) {
      return D3DDDIERR_DEVICEREMOVED;
   }

   ApplyStereoPresentFlags(device, pSrcResource, pDstResource, pPresentData);
   device->pipe->flush(device->pipe, NULL, 0);

   HRESULT present_hr = S_OK;
   HRESULT cb_hr = S_OK;
   PresentCbResult cb = PRESENTCB_SKIPPED;
   bool gdi = false;

   switch (route) {
   case d3d10umd_policy::PRESENT_ROUTE_SW_FLUSH:
      device->pipe->screen->flush_frontbuffer(device->pipe->screen, device->pipe,
         pSrcResource->resource, 0, 0, pPresentData->pDXGIContext, 0, NULL);
      break;
   case d3d10umd_policy::PRESENT_ROUTE_DST_COPY: {
      /* 重定向 / blt 模型：拷到目的子资源再 flush。不拉伸，拷两边的交集；源多采样时
       * 解析（CopySubresourceForPresent）。 */
      const char *path = NULL;
      const char *why = NULL;
      const HRESULT copy_hr = CopySubresourceForPresent(
         device->pipe, pDstResource->resource, pPresentData->DstSubResourceIndex,
         present_copy_whole, pSrcResource->resource, pPresentData->SrcSubResourceIndex,
         present_copy_whole, false, &path, &why);
      if (FAILED(copy_hr)) {
         static unsigned copy_fail_log = 0;
         present_hr = copy_hr;
         if (obs_log_slot(&copy_fail_log)) {
            DebugPrintf("PresentMiss(dst) #%u: copy to hDst=%p dstSub=%u from hSurface=%p "
                        "srcSub=%u not done (%s): %s, hr=0x%08lx\n", copy_fail_log,
                        (void *)(uintptr_t)pPresentData->hDstResource,
                        pPresentData->DstSubResourceIndex,
                        (void *)(uintptr_t)pPresentData->hSurfaceToPresent,
                        pPresentData->SrcSubResourceIndex, path, why ? why : "?",
                        (unsigned long)copy_hr);
         }
      }
      device->pipe->flush(device->pipe, NULL, 0);
      break;
   }
   case d3d10umd_policy::PRESENT_ROUTE_FLIP_CB:
      cb = PresentCbSubmit(device, pSrcResource, NULL, pPresentData, d3d10umd_present_hwq::PATH_FLIP,
                           &cb_hr);
      if (cb == PRESENTCB_FAILED)
         present_hr = cb_hr;
      gdi = cb == PRESENTCB_SKIPPED;
      break;
   case d3d10umd_policy::PRESENT_ROUTE_GPU_COPY_CB:
      cb = PresentCbSubmit(device, pSrcResource, NULL, pPresentData, d3d10umd_present_hwq::PATH_BLT,
                           &cb_hr);
      gdi = cb != PRESENTCB_OK;
      break;
   case d3d10umd_policy::PRESENT_ROUTE_RESOLVE_CB: {
      /* 拷贝程序不能直接读的源（多采样、AFBC、FP16）：先 blit 进驱动自己的线性中转
       * 分配，再交那份分配的句柄（PresentResolve）。解析或建中转分配失败时照旧落 GDI
       * 读回。每种中转原因第一次写一行（dwm 桌面复制交换链的帧在这里能认出来）。 */
      static unsigned stage_log[d3d10umd_policy::PRESENT_STAGE_AFBC + 1];
      if (obs_log_slot(&stage_log[route_decision.stage])) {
         DebugPrintf("PresentStage #%u: %s (hSurface=%p srcSub=%u Flags=0x%x %ux%u "
                     "format=%s samples=%u src=0x%x/0x%x%s)\n",
                     stage_log[route_decision.stage],
                     d3d10umd_policy::PresentStageCauseName(route_decision.stage),
                     (void *)(uintptr_t)pPresentData->hSurfaceToPresent,
                     pPresentData->SrcSubResourceIndex, (unsigned)pPresentData->Flags.Value,
                     src_res ? (unsigned)src_res->width0 : 0u,
                     src_res ? (unsigned)src_res->height0 : 0u,
                     src_res ? util_format_name(src_res->format) : "?",
                     src_res ? (unsigned)src_res->nr_samples : 0u,
                     (unsigned)pSrcResource->MiscFlags, (unsigned)pSrcResource->BindFlags,
                     route_in.window_unknown ? " window=unknown (opaque pDXGIContext)" : "");
      }
      D3DKMT_HANDLE resolve_allocation = 0;
      const char *resolve_why = NULL;
      if (PresentResolve(device, pSrcResource, pPresentData->SrcSubResourceIndex,
                         route_decision.stage, &resolve_allocation, &resolve_why)) {
         cb = PresentCbSubmit(device, pSrcResource, NULL, pPresentData,
                              d3d10umd_present_hwq::PATH_BLT, &cb_hr, resolve_allocation);
      } else {
         static unsigned resolve_fail_log = 0;
         if (obs_log_slot(&resolve_fail_log)) {
            DebugPrintf("PresentResolve #%u: not staged (%s): %s (hSurface=%p srcSub=%u "
                        "samples=%u format=%u\n", resolve_fail_log,
                        d3d10umd_policy::PresentStageCauseName(route_decision.stage),
                        resolve_why ? resolve_why : "?",
                        (void *)(uintptr_t)pPresentData->hSurfaceToPresent,
                        pPresentData->SrcSubResourceIndex,
                        src_res ? (unsigned)src_res->nr_samples : 0u,
                        (unsigned)pSrcResource->Format);
         }
      }
      gdi = cb != PRESENTCB_OK;
      break;
   }
   case d3d10umd_policy::PRESENT_ROUTE_COMPOSE_CB:
      cb = PresentCbSubmit(device, pSrcResource, NULL, pPresentData,
                           d3d10umd_present_hwq::PATH_COMPOSE, &cb_hr);
      gdi = cb != PRESENTCB_OK;
      break;
   case d3d10umd_policy::PRESENT_ROUTE_SHARED_CB:
      /* 驱动没有窗口可画，按 DDI 约定把源分配与 pDXGIContext 原样交 pfnPresentCb，
       * 窗口与合成由运行时与 DWM 负责。回调回错就回那个错；条件不具备时按共享面
       * 返回 S_OK（运行时这一帧拿不到内容，与不交回调时相同）。 */
      cb = PresentCbSubmit(device, pSrcResource, NULL, pPresentData,
                           d3d10umd_present_hwq::PATH_COMPOSE, &cb_hr);
      if (cb != PRESENTCB_OK) {
         static unsigned shared_miss_log = 0;
         if (cb == PRESENTCB_FAILED)
            present_hr = cb_hr;
         if (obs_log_slot(&shared_miss_log)) {
            DebugPrintf("PresentMiss(shared) #%u: shared surface with an opaque pDXGIContext=%p "
                        "(DXGI table %s): %s (hr=0x%08lx MiscFlags=0x%x BindFlags=0x%x)\n",
                        shared_miss_log, pPresentData->pDXGIContext,
                        d3d10umd_policy::DxgiTableName(device->dxgi_table),
                        cb == PRESENTCB_FAILED
                           ? "PresentCb failed -> return the PresentCb hr"
                           : "PresentCb not possible, the runtime gets no frame -> S_OK",
                        (unsigned long)present_hr, (unsigned)pSrcResource->MiscFlags,
                        (unsigned)pSrcResource->BindFlags);
         }
      }
      break;
   case d3d10umd_policy::PRESENT_ROUTE_GDI_READBACK:
      gdi = true;
      break;
   }

   /* 设备移除的错不退 GDI 读回：原样回给运行时 */
   if (cb == PRESENTCB_FAILED && cb_hr == D3DDDIERR_DEVICEREMOVED) {
      CheckDeviceLost(device, "PresentCb", true);
      return cb_hr;
   }

   if (gdi) {
      double ms = -1.0;
      const GdiBltResult g = PresentGdiBlt(device, pSrcResource, pPresentData, &ms);
      static unsigned counter = 0;
      if (obs_log_slot(&counter)) {
         DebugPrintf("Present #%u: gdi readback+blt %s (%.3f ms)\n", counter,
                     g == GDIBLT_OK ? "ok"
                     : g == GDIBLT_NO_WINDOW ? "FAILED (no window)"
                     : g == GDIBLT_UNSUPPORTED ? "FAILED (unsupported format)"
                                               : "FAILED",
                     ms);
      }
      const HRESULT miss_hr = PresentGdiMissOutcome(route, g, pSrcResource, cb_hr, probe);
      if (FAILED(miss_hr))
         present_hr = miss_hr;
   }

   /* 检查点：flush 的提交失败会置 reset_status；再查最后提交点的 fence */
   CheckDeviceLost(device, "Present", true);
   if (device->DeviceLost) {
      return D3DDDIERR_DEVICEREMOVED;
   }

   return present_hr;
}

/*
 * ----------------------------------------------------------------------
 *
 * _Present --
 *
 *    This is turned into kernel callbacks rather than directly emitted
 *    as fifo packets.
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_Present(DXGI_DDI_ARG_PRESENT *pPresentData)
{
   LOG_ENTRYPOINT();

   return PresentSurface(pPresentData, NULL);
}


/*
 * ----------------------------------------------------------------------
 *
 * _GetGammaCaps --
 *
 *    Return gamma capabilities.
 *
 *    按 `DXGI_1` 斜坡报：支持缩放与偏移、换算范围 0.0～1.0、
 *    1025 个控制点、位置 i/1024。数值与位置公式在 `GammaCaps.h`，单测是同目录的
 *    `GammaCaps_test.cpp`。
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_GetGammaCaps( DXGI_DDI_ARG_GET_GAMMA_CONTROL_CAPS *GetCaps )
{
   LOG_ENTRYPOINT();

   DXGI_GAMMA_CONTROL_CAPABILITIES *pCaps;

   pCaps = GetCaps->pGammaCapabilities;

   const d3d10umd_gamma::Caps caps = d3d10umd_gamma::GetCaps();

   pCaps->ScaleAndOffsetSupported = caps.scale_and_offset_supported;
   pCaps->MinConvertedValue = caps.min_converted_value;
   pCaps->MaxConvertedValue = caps.max_converted_value;
   pCaps->NumGammaControlPoints = caps.num_control_points;

   /* 容量按系统数组的原样给，GammaCaps.h 里核对够不够 1025 项。 */
   d3d10umd_gamma::FillControlPointPositions(
      pCaps->ControlPointPositions,
      (unsigned)(sizeof(pCaps->ControlPointPositions) /
                 sizeof(pCaps->ControlPointPositions[0])));

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _SetDisplayMode --
 *
 *    Set the resource that is used to scan out to the display.
 *
 *    运行时要靠 pfnSetDisplayModeCb 把主表面的 KMT 分配句柄交给 dxgkrnl，KMD 的
 *    SetVidPnSourceAddress 才有地址可记。分配句柄取自 Resource::hAllocation，与
 *    _Present 用的是同一个。本驱动走分配路径的资源恒单 mip 单 array（Resource.cpp
 *    的 CreateSharedResource 只收这一种），一个 KMT 分配覆盖整个资源，子资源 0 就是
 *    它；其它子资源没有独立的分配句柄。取不到句柄或回调失败都回错并记日志。
 *
 * ----------------------------------------------------------------------
 */

/* 失败出口，记一行（限频）并返回 hr */
static HRESULT
SetDisplayModeFail(HRESULT hr, const char *why,
                   DXGI_DDI_ARG_SETDISPLAYMODE *SetDisplayMode)
{
   static unsigned fail_log = 0;

   if (obs_log_slot(&fail_log)) {
      DebugPrintf("SetDisplayMode FAILED #%u: %s -> hr=0x%08lx (hResource=%p sub=%u)\n",
                  fail_log, why, (unsigned long)hr,
                  (void *)(uintptr_t)SetDisplayMode->hResource,
                  SetDisplayMode->SubResourceIndex);
   }
   return hr;
}

HRESULT APIENTRY
_SetDisplayMode( DXGI_DDI_ARG_SETDISPLAYMODE *SetDisplayMode )
{
   static unsigned null_device_log = 0;
   Device *device;
   Resource *pResource;

   LOG_ENTRYPOINT();

   if (!SetDisplayMode)
      return E_INVALIDARG;

   device = CastDevice(SetDisplayMode->hDevice);
   if (!device)
      return RejectNullDevice("SetDisplayMode", SetDisplayMode->hDevice,
                              &null_device_log);

   pResource = SetDisplayMode->hResource
                  ? CastResource(SetDisplayMode->hResource)
                  : NULL;

   if (device->DeviceLost) {
      return D3DDDIERR_DEVICEREMOVED;
   }
   if (!pResource || !pResource->resource) {
      return SetDisplayModeFail(E_INVALIDARG, "null resource", SetDisplayMode);
   }
   if (SetDisplayMode->SubResourceIndex != 0 || !pResource->hAllocation) {
      return SetDisplayModeFail(
         DXGI_DDI_ERR_UNSUPPORTED,
         SetDisplayMode->SubResourceIndex != 0
            ? "sub-resource index != 0 (one allocation per resource)"
            : "resource has no KMT allocation (not on the shared/primary path)",
         SetDisplayMode);
   }
   if (!device->KTCallbacks.pfnSetDisplayModeCb) {
      return SetDisplayModeFail(DXGI_DDI_ERR_UNSUPPORTED, "no pfnSetDisplayModeCb",
                                SetDisplayMode);
   }

   D3DDDICB_SETDISPLAYMODE cb;
   memset(&cb, 0, sizeof cb);
   cb.hPrimaryAllocation = pResource->hAllocation;

   HRESULT hr = device->KTCallbacks.pfnSetDisplayModeCb(device->hDevice, &cb);

   if (SUCCEEDED(hr)) {
      static unsigned ok_log = 0;
      if (obs_log_slot(&ok_log)) {
         DebugPrintf("SetDisplayMode ok #%u: hAllocation=0x%x hRTDevice=%p sub=%u\n",
                     ok_log, (unsigned)cb.hPrimaryAllocation, (void *)device->hDevice,
                     SetDisplayMode->SubResourceIndex);
      }
   } else {
      static unsigned fail_log = 0;
      if (obs_log_slot(&fail_log)) {
         DebugPrintf("SetDisplayMode FAILED #%u: pfnSetDisplayModeCb hr=0x%08lx "
                     "hAllocation=0x%x hRTDevice=%p sub=%u\n",
                     fail_log, (unsigned long)hr, (unsigned)cb.hPrimaryAllocation,
                     (void *)device->hDevice, SetDisplayMode->SubResourceIndex);
      }
   }
   return hr;
}


/*
 * ----------------------------------------------------------------------
 *
 * _SetResourcePriority --
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_SetResourcePriority( DXGI_DDI_ARG_SETRESOURCEPRIORITY *SetResourcePriority )
{
   LOG_ENTRYPOINT();

   /* ignore */

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * _QueryResourceResidency --
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_QueryResourceResidency( DXGI_DDI_ARG_QUERYRESOURCERESIDENCY *QueryResourceResidency )
{
   LOG_ENTRYPOINT();

   for (UINT i = 0; i < QueryResourceResidency->Resources; ++i) {
      QueryResourceResidency->pStatus[i] = DXGI_DDI_RESIDENCY_FULLY_RESIDENT;
   }

   return S_OK;
}


/*
 * ----------------------------------------------------------------------
 *
 * RotateByCopy --
 *
 *    拷贝式轮换（mesa 遗产）：每个资源的内容拷到前一个
 *    里，第 0 个的内容经临时资源绕到最后一个。内容挪了、身份没挪，所以视图和
 *    已绑定状态都不用动；代价是 Resources + 1 次整屏拷贝加一块临时资源，且
 *    交给 IDD 的分配每帧被下一轮拷贝改写。只作身份轮换的回退。每一步经
 *    CopySubresourceForPresent 整个子资源原样拷贝。
 *
 * ----------------------------------------------------------------------
 */

static HRESULT
RotateByCopy(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *RotateResourceIdentities)
{
   static unsigned null_device_log = 0;
   struct pipe_context *pipe;
   struct pipe_screen *screen;
   UINT n;
   static unsigned fail_log = 0;

   if (!RotateResourceIdentities)
      return E_INVALIDARG;

   pipe = CastPipeDevice(RotateResourceIdentities->hDevice);
   if (!pipe)
      return RejectNullDevice("RotateByCopy", RotateResourceIdentities->hDevice,
                              &null_device_log);

   screen = pipe->screen;
   n = RotateResourceIdentities->Resources;

   /* 任一槽没有资源时拷不了：写下标与句柄，回参数无效，不碰其余的槽 */
   for (UINT i = 0; i < n; ++i) {
      if (!CastPipeResource(RotateResourceIdentities->pResources[i])) {
         if (obs_log_slot(&fail_log)) {
            DebugPrintf("RotateByCopy FAILED #%u: pResources[%u]=%p has no resource "
                        "(Resources=%u), nothing was copied, hr=0x%08lx\n", fail_log, i,
                        (void *)(uintptr_t)RotateResourceIdentities->pResources[i],
                        n, (unsigned long)E_INVALIDARG);
         }
         return E_INVALIDARG;
      }
   }

   struct pipe_resource *resource0 = CastPipeResource(RotateResourceIdentities->pResources[0]);
   const Resource *slot0 = CastResource(RotateResourceIdentities->pResources[0]);
   const bool two_planes = slot0 && slot0->video && !slot0->video->is_buffer &&
                           slot0->video->info.num_planes == 2;
   LOG_UNSUPPORTED(resource0->last_level);

   if (two_planes) {
      for (UINT i = 0; i < n; ++i) {
         const Resource *slot = CastResource(RotateResourceIdentities->pResources[i]);
         if (!slot || !slot->video || slot->video->is_buffer ||
             slot->video->info.num_planes != 2 || !slot->video->alias[1]) {
            if (obs_log_slot(&fail_log)) {
               DebugPrintf("RotateByCopy FAILED #%u: pResources[%u]=%p has no chroma plane "
                           "(Resources=%u), nothing was copied, hr=0x%08lx\n", fail_log, i,
                           (void *)(uintptr_t)RotateResourceIdentities->pResources[i],
                           n, (unsigned long)E_INVALIDARG);
            }
            return E_INVALIDARG;
         }
      }
   }

   /*
    * XXX: Copying is not very efficient, but it is much simpler than the
    * alternative of recreating all views.
    */

   struct pipe_resource *temp_resource = screen->resource_create(screen, resource0);
   if (!temp_resource) {
      if (obs_log_slot(&fail_log)) {
         DebugPrintf("RotateByCopy FAILED #%u: temporary %ux%u %s: resource_create failed, "
                     "hr=0x%08lx\n", fail_log, (unsigned)resource0->width0,
                     (unsigned)resource0->height0, util_format_name(resource0->format),
                     (unsigned long)E_OUTOFMEMORY);
      }
      return E_OUTOFMEMORY;
   }

   struct pipe_resource *temp_chroma = NULL;
   if (two_planes) {
      struct pipe_resource *chroma0 = slot0->video->alias[1];
      temp_chroma = screen->resource_create(screen, chroma0);
      if (!temp_chroma) {
         if (obs_log_slot(&fail_log)) {
            DebugPrintf("RotateByCopy FAILED #%u: temporary chroma %ux%u %s: resource_create "
                        "failed, hr=0x%08lx\n", fail_log, (unsigned)chroma0->width0,
                        (unsigned)chroma0->height0, util_format_name(chroma0->format),
                        (unsigned long)E_OUTOFMEMORY);
         }
         pipe_resource_reference(&temp_resource, NULL);
         return E_OUTOFMEMORY;
      }
   }

   HRESULT hr = S_OK;
   for (UINT i = 0; i < n + 1 && SUCCEEDED(hr); ++i) {
      struct pipe_resource *src_resource =
         i < n ? CastPipeResource(RotateResourceIdentities->pResources[i]) : temp_resource;
      struct pipe_resource *dst_resource =
         i > 0 ? CastPipeResource(RotateResourceIdentities->pResources[i - 1]) : temp_resource;
      const char *path = NULL;
      const char *why = NULL;
      const unsigned sub_count =
         ResourceIsStereoPrimaryImpl(slot0)
            ? d3d10umd_stereo_primary::RotateSubresourceCount(
                 resource0->array_size, resource0->last_level + 1)
            : 1u;

      /* 立体主表面的两个视图都要轮换：子资源 0 是左视图、1 是右视图。非立体
       * 单层仍是子资源 0 一次，原路径不变。 */
      hr = S_OK;
      for (unsigned sub = 0; sub < sub_count && SUCCEEDED(hr); ++sub) {
         hr = CopySubresourceForPresent(pipe, dst_resource, sub, present_copy_whole,
                                        src_resource, sub, present_copy_whole,
                                        false, &path, &why);
      }
      if (SUCCEEDED(hr) && two_planes) {
         struct pipe_resource *src_chroma =
            i < n ? CastResource(RotateResourceIdentities->pResources[i])->video->alias[1]
                  : temp_chroma;
         struct pipe_resource *dst_chroma =
            i > 0 ? CastResource(RotateResourceIdentities->pResources[i - 1])->video->alias[1]
                  : temp_chroma;
         hr = CopySubresourceForPresent(pipe, dst_chroma, 0, present_copy_whole, src_chroma,
                                        0, present_copy_whole, false, &path, &why);
      }
      if (FAILED(hr) && obs_log_slot(&fail_log)) {
         DebugPrintf("RotateByCopy FAILED #%u: step %u of %u (%s): %s, hr=0x%08lx\n",
                     fail_log, i, n + 1, path, why ? why : "?", (unsigned long)hr);
      }
   }

   pipe_resource_reference(&temp_chroma, NULL);
   pipe_resource_reference(&temp_resource, NULL);
   return hr;
}


/*
 * ----------------------------------------------------------------------
 *
 * _RotateResourceIdentities --
 *
 *    真轮换。换的是槽（Resource）里的身份（pipe_resource 指针
 *    和 KMT 分配句柄），不拷内容；引用这些槽的视图和设备已绑定的状态跟着重指
 *    （Rotate.cpp）。方向见 dxgiddi.h 的 DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES 的 pResources 注释
 *    「0 <= 1, 1 <= 2, etc.」，即 pResources[i] 拿走原 pResources[i+1] 的身份，
 *    最后一个拿原 [0] 的。
 *    条件不满足（软件档、描述不一致、有映射、借来的共享资源、SRV 重建失败
 *    ……）退返回 RotateByCopy；空槽（句柄为空或资源还没建好）两条路都做不了，写下标
 *    与句柄后返回 E_INVALIDARG（RotateIdentity.h 的 RotateRefusalAllowsCopy）。路径与
 *    原因记日志（限频，行里带两条路的总次数）。
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_RotateResourceIdentities( DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *RotateResourceIdentities )
{
   static unsigned null_device_log = 0;
   Device *device = NULL;

   LOG_ENTRYPOINT();

   if (!RotateResourceIdentities)
      return E_INVALIDARG;

   device = CastDevice(RotateResourceIdentities->hDevice);
   if (!device)
      return RejectNullDevice("RotateResourceIdentities",
                              RotateResourceIdentities->hDevice, &null_device_log);

   /* 观测日志，限频（obs_log_slot）。 */
   {
      static unsigned counter = 0;
      if (obs_log_slot(&counter)) {
         DebugPrintf("RotateResourceIdentities #%u: Resources=%u\n", counter,
                     RotateResourceIdentities->Resources);
      }
   }

   const UINT n = RotateResourceIdentities->Resources;

   if (n <= 1) {
      return S_OK;
   }

   /* 路径统计（不限频的真计数；日志行限频，行里带总数，好核回退次数）。 */
   static unsigned identity_total = 0;
   static unsigned copy_total = 0;
   static unsigned identity_log = 0;
   static unsigned copy_log = 0;
   static unsigned alloc_log = 0;

   Resource *slots[ROTATE_MAX_SLOTS];
   unsigned before[ROTATE_MAX_SLOTS];
   d3d10umd_rot::RotateRefusal why = d3d10umd_rot::ROT_TOO_MANY;

   if (n <= ROTATE_MAX_SLOTS) {
      for (UINT i = 0; i < n; ++i) {
         slots[i] = CastResource(RotateResourceIdentities->pResources[i]);
         before[i] = slots[i] ? slots[i]->hAllocation : 0;
      }
      why = RotateIdentitiesTry(device, slots, n);
   }

   if (why == d3d10umd_rot::ROT_OK) {
      ++identity_total;
      if (obs_log_slot(&identity_log)) {
         DebugPrintf("Rotate #%u: path=identity Resources=%u "
                     "(identity=%u copy-fallback=%u)\n", identity_log, n,
                     identity_total, copy_total);
      }
      /* 前几次打出轮换前后各槽的 hAllocation：该在几块分配之间轮转。 */
      if (++alloc_log <= 4) {
         char b[ROTATE_MAX_SLOTS * 12 + 1], a[ROTATE_MAX_SLOTS * 12 + 1];
         int bl = 0, al = 0;
         b[0] = a[0] = '\0';
         for (UINT i = 0; i < n; ++i) {
            bl += snprintf(b + bl, sizeof b - bl, " 0x%x", before[i]);
            al += snprintf(a + al, sizeof a - al, " 0x%x",
                           (unsigned)slots[i]->hAllocation);
         }
         DebugPrintf("Rotate hAllocation #%u: before[%s ] after[%s ]\n",
                     alloc_log, b, a);
      }
      return S_OK;
   }

   if (!d3d10umd_rot::RotateRefusalAllowsCopy(why)) {
      static unsigned null_log = 0;
      UINT bad = 0;
      while (bad < n && slots[bad] && slots[bad]->resource)
         ++bad;
      if (obs_log_slot(&null_log)) {
         DebugPrintf("Rotate FAILED #%u: pResources[%u]=%p %s (Resources=%u), neither "
                     "identity nor copy rotation is possible, hr=0x%08lx\n", null_log, bad,
                     bad < n ? (void *)(uintptr_t)RotateResourceIdentities->pResources[bad]
                             : NULL,
                     bad < n && slots[bad] ? "has no pipe resource yet" : "is a null handle",
                     n, (unsigned long)E_INVALIDARG);
      }
      return E_INVALIDARG;
   }

   ++copy_total;
   if (obs_log_slot(&copy_log)) {
      DebugPrintf("Rotate #%u: path=copy-fallback Resources=%u reason=\"%s\" "
                  "(identity=%u copy-fallback=%u)\n", copy_log, n,
                  d3d10umd_rot::RotateRefusalName(why), identity_total, copy_total);
   }
   const HRESULT copy_hr = RotateByCopy(RotateResourceIdentities);
   /* 运行时不知道驱动没换身份，照样把各槽句柄关联的分配前移；销毁句柄跟着前移改
    * （RotateIdentity.h 的"销毁句柄跟着运行时的轮换走"）。超过 ROTATE_MAX_SLOTS 个槽
    * 时 slots 没填，RotateFollowRuntime 按槽数不做。 */
   if (SUCCEEDED(copy_hr) && n <= ROTATE_MAX_SLOTS) {
      RotateFollowRuntime(slots, n, true);
   } else if (SUCCEEDED(copy_hr)) {
      /* 槽数超过 ROTATE_MAX_SLOTS（DXGI 交换链最多 16 块缓冲，见 Rotate.h）：销毁
       * 句柄没跟着改。各槽销毁时运行时可能销毁别的槽持有的分配；写出槽数与第一
       * 个句柄供上板核对 */
      static unsigned many_log = 0;
      if (obs_log_slot(&many_log)) {
         DebugPrintf("RotateDestroyHandle FAILED #%u: copy rotation of %u slots "
                     "(more than %u, pResources[0]=%p): the destroy handles do not "
                     "follow the runtime rotation\n", many_log, n,
                     (unsigned)ROTATE_MAX_SLOTS,
                     (void *)(uintptr_t)RotateResourceIdentities->pResources[0]);
      }
   }
   return copy_hr;
}



/*
 * ----------------------------------------------------------------------
 *
 * _Blt --
 *
 *    Do a blt between two subresources. Apply MSAA resolve, format
 *    conversion and stretching.
 *
 *    源是整个源子资源（DXGI_DDI_ARG_BLT 没有源矩形），目的是 [DstLeft, DstTop,
 *    DstRight, DstBottom) 这块（截到目的范围内；全零矩形当作整个目的子资源）。
 *    拷贝由 CopySubresourceForPresent 做：同格式、不拉伸用 resource_copy_region；
 *    异格式、拉伸（Flags.Stretch，线性滤波）或源多采样、目的单采样（解析）用
 *    pipe->blit。不支持的如实回错：非恒等旋转、缓冲、采样数不配、深度 / 模板 /
 *    压缩格式与驱动不收的 blit 格式返回 DXGI_DDI_ERR_UNSUPPORTED；资源为空回
 *    E_INVALIDARG；设备已丢失返回 D3DDDIERR_DEVICEREMOVED（口径同 _Present）。
 *
 * ----------------------------------------------------------------------
 */

/* _Blt 与 _Blt1 的公共参数：DXGI_DDI_ARG_BL 的字段，_Blt 的源矩形全零（整个源）。 */
struct BltRequest {
   const char *entry;
   DXGI_DDI_HDEVICE hDevice;
   DXGI_DDI_HRESOURCE hDstResource;
   UINT DstSubresource;
   PresentCopyRect dst;
   DXGI_DDI_HRESOURCE hSrcResource;
   UINT SrcSubresource;
   PresentCopyRect src;
   DXGI_DDI_ARG_BLT_FLAGS Flags;
   DXGI_DDI_MODE_ROTATION Rotate;
};

/* 一边在日志里的分配、维度、尺寸、采样数与格式。资源还没建好时写 0 / none，使入口
 * 行在参数不合法时也能写出两边的取值。 */
static void
BltSideText(char *buf, size_t len, const Resource *r)
{
   if (!r || !r->resource) {
      snprintf(buf, len, "alloc=0x0 dim=0 0x0x0 none");
      return;
   }
   snprintf(buf, len, "alloc=0x%x dim=%u %ux%ux%u samples=%u %s", r->hAllocation,
            (unsigned)r->resource->target, (unsigned)r->resource->width0,
            (unsigned)r->resource->height0, (unsigned)r->resource->depth0,
            (unsigned)r->resource->nr_samples, util_format_name(r->resource->format));
}

/* 结果行：成功按采样口径写，失败每次按失败的采样口径写（行里带原因、两边的分配、
 * 矩形与标志）。 */
static HRESULT
BltReport(HRESULT hr, const char *path, const char *why, const BltRequest &b,
          const Resource *pDst, const Resource *pSrc)
{
   static unsigned ok_log = 0;
   static unsigned fail_log = 0;
   unsigned *counter = FAILED(hr) ? &fail_log : &ok_log;

   if (obs_log_slot(counter)) {
      char dt[112], st[112];
      BltSideText(dt, sizeof dt, pDst);
      BltSideText(st, sizeof st, pSrc);
      DebugPrintf("%s %s#%u: %s%s%s hr=0x%08lx hDst=%p DstSub=%u dst=[%u,%u,%u,%u] "
                  "dst[%s] hSrc=%p SrcSub=%u src=[%u,%u,%u,%u] src[%s] Flags=0x%x "
                  "Rotate=%u\n", b.entry, FAILED(hr) ? "FAILED " : "", *counter,
                  path ? path : "", why ? ": " : "", why ? why : "", (unsigned long)hr,
                  (void *)(uintptr_t)b.hDstResource, b.DstSubresource, b.dst.left,
                  b.dst.top, b.dst.right, b.dst.bottom, dt,
                  (void *)(uintptr_t)b.hSrcResource, b.SrcSubresource, b.src.left,
                  b.src.top, b.src.right, b.src.bottom, st, (unsigned)b.Flags.Value,
                  (unsigned)b.Rotate);
   }
   return hr;
}

static HRESULT
BltCommon(const BltRequest &b)
{
   Device *device = CastDevice(b.hDevice);
   Resource *pDst = b.hDstResource ? CastResource(b.hDstResource) : NULL;
   Resource *pSrc = b.hSrcResource ? CastResource(b.hSrcResource) : NULL;
   const char *path = NULL;
   const char *why = NULL;

   if (!device) {
      /* 原因行照 _Blt / _Blt1 的失败行写：入口名在 b.entry，字段与取值在 why 里 */
      char why_null_device[96];

      snprintf(why_null_device, sizeof why_null_device,
               "hDevice=0x%llx has no device", (unsigned long long)(uintptr_t)b.hDevice);
      return BltReport(E_INVALIDARG, NULL, why_null_device, b, NULL, NULL);
   }
   if (device->DeviceLost) {
      return D3DDDIERR_DEVICEREMOVED;
   }
   if (!pDst || !pSrc || !pDst->resource || !pSrc->resource) {
      return BltReport(E_INVALIDARG, NULL, "null resource", b, pDst, pSrc);
   }
   if (b.Rotate != DXGI_DDI_MODE_ROTATION_IDENTITY &&
       b.Rotate != DXGI_DDI_MODE_ROTATION_UNSPECIFIED) {
      return BltReport(DXGI_DDI_ERR_UNSUPPORTED, NULL, "rotation not supported", b, pDst,
                       pSrc);
   }

   /* 立体主表面是单 mip 两层数组，DXGI 的源子资源 0/1 就是 gallium 的层 0/1
    * （左/右视图）；转换单列在纯逻辑里，便于核对这条编号约定。非立体路径
    * 传原号，行为不变。 */
   const UINT src_subresource = ResourceIsStereoPrimaryImpl(pSrc)
      ? d3d10umd_stereo_primary::BltSourceSubresourceFor(b.SrcSubresource)
      : b.SrcSubresource;
   const HRESULT hr = CopySubresourceForPresent(
      device->pipe, pDst->resource, b.DstSubresource, b.dst, pSrc->resource,
      src_subresource, b.src, b.Flags.Stretch != 0, &path, &why);
   return BltReport(hr, path, why, b, pDst, pSrc);
}

HRESULT APIENTRY
_Blt(DXGI_DDI_ARG_BLT *Blt)
{
   LOG_ENTRYPOINT();

   if (!Blt)
      return E_INVALIDARG;

   BltRequest b;
   b.entry = "Blt";
   b.hDevice = Blt->hDevice;
   b.hDstResource = Blt->hDstResource;
   b.DstSubresource = Blt->DstSubresource;
   b.dst.left = Blt->DstLeft;
   b.dst.top = Blt->DstTop;
   b.dst.right = Blt->DstRight;
   b.dst.bottom = Blt->DstBottom;
   b.hSrcResource = Blt->hSrcResource;
   b.SrcSubresource = Blt->SrcSubresource;
   b.src = present_copy_whole;
   b.Flags = Blt->Flags;
   b.Rotate = Blt->Rotate;
   return BltCommon(b);
}


/*
 * ----------------------------------------------------------------------
 *
 * _ResolveSharedResource --
 *
 *    DXGI1_1_DDI_BASE_FUNCTIONS.pfnResolveSharedResource（运行时
 *    在共享表面换主 / GDI 互操作时调；Windows 7 起，按 IS_DXGI1_1_BASE_FUNCTIONS
 *    门控，见 CreateDevice）。learn 要求驱动 flush 可能改写该资源的未提交命令
 *    缓冲；多 GPU 合并那部分我们是单 GPU，不适用。设备已丢失就不再提交，
 *    丢失已经由 SetErrorCb 报过，这里照返回 S_OK。
 *
 * ----------------------------------------------------------------------
 */

HRESULT APIENTRY
_ResolveSharedResource(DXGI_DDI_ARG_RESOLVESHAREDRESOURCE *pResolveData)
{
   static unsigned null_device_log = 0;
   struct Device *device;

   LOG_ENTRYPOINT_RATELIMITED();

   if (!pResolveData)
      return E_INVALIDARG;

   device = CastDevice(pResolveData->hDevice);
   if (!device)
      return RejectNullDevice("ResolveSharedResource", pResolveData->hDevice,
                              &null_device_log);

   if (!device->DeviceLost) {
      device->pipe->flush(device->pipe, NULL, 0);
   }

   return S_OK;
}

/*
 * ----------------------------------------------------------------------
 * DXGI 1.2 / 1.3 表新增的入口（填表在 Device.cpp，按
 * 的 DxgiTableFor 判版）。骨架对照过
 * ref/virtio-win-mesa/src/gallium/frontends/d3d10umd/DxgiFns.cpp 的同名入口
 * （MIT）：Present1 只交第一个面的转换照用（本项目另把其余的面记日志，原因见
 * _Present1）；让出与收回已接资源级入口（panfrost 没编入的构建与软件屏除外，见
 * rk3588gpu-win/docs/d3d-umd/resources/offer-reclaim/README.md），拒绝时按"拒绝要写原因"记日志；
 * 多平面叠加它 1.2 表留 NULL（IS_DXGI_MULTIPLANE_OVERLAY_FUNCTIONS 对 0x000b000f
 * + build>0 为真，运行时可能调到，留空会崩），本项目四槽都填"不支持"。
 * ----------------------------------------------------------------------
 */

/* DXGI 1.2 的 pfnBlt1：与 _Blt 同一套处理，另带源矩形 DXGI_DDI_ARG_BL 的
 * SrcLeft / SrcTop / SrcRight / SrcBottom 四个字段 [SDK: um/dxgiddi.h]
 * （全零 = 整个源子资源）。 */
HRESULT APIENTRY
_Blt1(DXGI_DDI_ARG_BLT1 *Blt)
{
   if (!Blt) {
      return E_INVALIDARG;
   }
   BltRequest b;
   b.entry = "Blt1";
   b.hDevice = Blt->hDevice;
   b.hDstResource = Blt->hDstResource;
   b.DstSubresource = Blt->DstSubresource;
   b.dst.left = Blt->DstLeft;
   b.dst.top = Blt->DstTop;
   b.dst.right = Blt->DstRight;
   b.dst.bottom = Blt->DstBottom;
   b.hSrcResource = Blt->hSrcResource;
   b.SrcSubresource = Blt->SrcSubresource;
   b.src.left = Blt->SrcLeft;
   b.src.top = Blt->SrcTop;
   b.src.right = Blt->SrcRight;
   b.src.bottom = Blt->SrcBottom;
   b.Flags = Blt->Flags;
   b.Rotate = Blt->Rotate;
   return BltCommon(b);
}

/* 让出与收回没有资源级路径时的回执值（panfrost 没编入的构建与软件屏；
 * UmdPolicy.h 写死避免单测要 WDK 头，_OfferResources / _ReclaimResources 照它回）
 * 与真实宏同判，做法同文件头的 DDI_MISC_* 与判版常量两处 static_assert。 */
static_assert(d3d10umd_policy::DXGI_REPLY_S_OK == S_OK, "offer/reclaim reply S_OK");
static_assert(d3d10umd_policy::DXGI_REPLY_E_INVALIDARG == E_INVALIDARG,
              "offer/reclaim reply E_INVALIDARG");

/* DXGI 1.2 表的资源级让出与收回。
 *
 * 按 hResource 当场解析资源（State.h 的 CastResource）：交换链缓冲经
 * RotateResourceIdentities 轮换过身份之后解析到的是当前那份 pipe_resource，让出
 * 与收回都打在它上面。逐个资源调 panfrost_resource_offer / _reclaim：一个资源没
 * 让出（共享 BO、BO 级被拒）不影响其余的资源，让出是尽力而为。
 *
 * 收回要写运行时给的 pDiscarded（BOOL 数组）。为 NULL 时不写，但照样逐个收回。
 * BOOL 与 int 同宽，纯逻辑 DxgiOffer.h 用 int* 收，避免为一个布尔数组把
 * windows.h 带进 PC 单测。
 *
 * 1.5 表的 pfnOfferResources1 / pfnReclaimResources1 见本文件末尾：让出与收回
 * 都落到这同一套资源级入口（让出槽在 2.x 上由 1.2 的同名入口承担，两个参数
 * 结构的公共前缀相同，新增的 Flags 只含 AllowDecommit，本驱动从不解提交）。
 * 做法与判据见 rk3588gpu-win/docs/d3d-umd/resources/offer-reclaim/README.md。
 */

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)

/* 按句柄找资源。资源还没建好（resource 为空）与句柄为空一样按找不到处理：
 * 没有 BO 可让出，调用方按参数无效回给运行时并写明是哪一个句柄。BO 块数只进
 * 日志，由 panfrost 数（前端不引它的资源布局）。 */
static bool
OfferResolve(void *opaque, const void *handle, d3d10umd_offer::Resolved *out)
{
   Resource *pResource = CastResource((DXGI_DDI_HRESOURCE)handle);

   (void)opaque;
   if (!pResource || !pResource->resource)
      return false;

   out->resource = pResource->resource;
   out->bos = panfrost_resource_bo_count(
      reinterpret_cast<struct panfrost_resource *>(pResource->resource));
   return true;
}

/* 让出一块资源。优先级原样传到 VidMm，BO 级让出按它执行。 */
static bool
OfferOne(void *opaque, const void *resource, unsigned priority)
{
   Device *device = static_cast<Device *>(opaque);

   return panfrost_resource_offer(
      device->pipe,
      reinterpret_cast<struct panfrost_resource *>(const_cast<void *>(resource)),
      priority);
}

/* 收回一块资源；返回 true = 内容已丢弃（资源级入口已清掉有效标记）。 */
static bool
ReclaimOne(void *opaque, const void *resource)
{
   (void)opaque;
   return panfrost_resource_reclaim(reinterpret_cast<struct panfrost_resource *>(
      const_cast<void *>(resource)));
}

static const d3d10umd_offer::Ops panfrost_offer_ops = {
   OfferResolve,
   OfferOne,
   ReclaimOne,
};

#endif /* D3D10UMD_HAVE_PANFROST_OFFER */

/* DXGI 1.2 的 pfnOfferResources（应用让出显存，IDXGIDevice2::
 * OfferResources 与 IDXGIDevice4::OfferResources1 都落到这里）。日志写明让出了
 * 几个资源、几块 BO 与优先级；拒绝写对象（设备、句柄、字段）与返回码。 */
HRESULT APIENTRY
_OfferResources(DXGI_DDI_ARG_OFFERRESOURCES *Offer)
{
   static unsigned counter = 0;
   static unsigned refused_priority = 0;
   static unsigned null_device_log = 0;
   Device *device;

   if (!Offer) {
      return d3d10umd_policy::DxgiOfferReclaimReplyFor(false);
   }

   device = CastDevice(Offer->hDevice);
   if (!device)
      return RejectNullDevice("OfferResources", Offer->hDevice, &null_device_log);
   if (device->DeviceLost) {
      return D3DDDIERR_DEVICEREMOVED;
   }

   /* 优先级只取 1～4：越界 VidMm 返回 0xC000000D，提前挡下，一个 BO 都不动 */
   if (!d3d10umd_offer::PriorityAccepted((unsigned)Offer->Priority)) {
      if (obs_log_slot(&refused_priority)) {
         DebugPrintf("OfferResources refused, Priority=%d out of %u..%u, no BO was "
                     "offered, hr=0x%08lx hDevice=%p Resources=%u\n",
                     (int)Offer->Priority, d3d10umd_offer::MIN_PRIORITY,
                     d3d10umd_offer::MAX_PRIORITY, (unsigned long)E_INVALIDARG,
                     (void *)(uintptr_t)Offer->hDevice, Offer->Resources);
      }
      return E_INVALIDARG;
   }

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   /* 软件屏（RK_D3D10_SW=1 / PC 的 -swdll）的资源是
    * softpipe_resource，不是 panfrost_resource——OfferResolve 数 BO 是类型
    * 混淆，第一个资源就 0xc0000005（PC 上 d3d11probe -swdll -offer 复现）。
    * 软件屏没有 KMT 分配可让出，按"没接资源级让出"应答，与 panfrost 没编入
    * 的构建同一行为。 */
   if (device->screen_cookie) {
      static unsigned unresolved = 0;
      static unsigned missing_array = 0;
      const void **filtered = nullptr;
      unsigned *filtered_index = nullptr;
      d3d10umd_offer::Resolved *resolved = nullptr;
      Resource **pools = nullptr;
      unsigned filtered_count = 0;
      unsigned pool_count = 0;
      unsigned pool_offered = 0;
      unsigned pool_refused = 0;
      unsigned pool_bos = 0;
      unsigned tiled_skipped = 0;

      /* Resources 非 0 而 pResources 为空：逐项读 pResources[i] 会解引用空
       * 指针，按参数无效回。 */
      if (Offer->Resources != 0 && Offer->pResources == nullptr) {
         if (obs_log_slot(&missing_array)) {
            DebugPrintf("OfferResources refused, pResources is NULL while "
                        "Resources=%u, nothing was offered, hr=0x%08lx "
                        "hDevice=%p\n", Offer->Resources,
                        (unsigned long)E_INVALIDARG,
                        (void *)(uintptr_t)Offer->hDevice);
         }
         return E_INVALIDARG;
      }

      if (Offer->Resources != 0) {
         filtered = (const void **)calloc(Offer->Resources, sizeof(*filtered));
         filtered_index = (unsigned *)calloc(Offer->Resources,
                                             sizeof(*filtered_index));
         resolved = (d3d10umd_offer::Resolved *)calloc(Offer->Resources,
                                                        sizeof(*resolved));
         pools = (Resource **)calloc(Offer->Resources, sizeof(*pools));
         if (filtered == nullptr || filtered_index == nullptr || resolved == nullptr ||
             pools == nullptr) {
            free(filtered);
            free(filtered_index);
            free(resolved);
            free(pools);
            return E_OUTOFMEMORY;
         }
      }

      /* 先分类，不让出：平铺池、平铺资源与普通资源。普通资源的句柄由 OfferAll
       * 先全部解析，有一个解析不到就整单不让出（平铺池也不让出）。 */
      for (UINT i = 0; i < Offer->Resources; ++i) {
         Resource *pResource =
            CastResource((DXGI_DDI_HRESOURCE)Offer->pResources[i]);
         if (pResource != nullptr && pResource->tile_pool) {
            pools[pool_count++] = pResource;
         } else if (pResource != nullptr && pResource->tiled) {
            /* 平铺资源本身不让出：身份分配只承载 GPU 地址。 */
            ++tiled_skipped;
         } else {
            filtered_index[filtered_count] = i;
            filtered[filtered_count++] =
               (const void *)(uintptr_t)Offer->pResources[i];
         }
      }

      const d3d10umd_offer::OfferOutcome out = d3d10umd_offer::OfferAll(
         filtered, filtered_count, (unsigned)Offer->Priority,
         &panfrost_offer_ops, device, resolved);

      for (unsigned p = 0; !out.unresolved && p < pool_count; ++p) {
         const unsigned total = TiledPoolAllocationCount(pools[p]);
         const unsigned offered =
            TiledPoolOffer(device->pipe, pools[p], (unsigned)Offer->Priority);
         pool_offered += offered;
         pool_refused += total > offered ? total - offered : 0;
         pool_bos += total;
      }

      if (obs_log_slot(&counter)) {
         DebugPrintf("OfferResources #%u: Priority=%d offered=%u refused=%u "
                     "unresolved=%u bos=%u Resources=%u pool_allocs=%u "
                     "tiled=%u hDevice=%p\n",
                     counter, (int)Offer->Priority,
                     out.offered + pool_offered, out.refused + pool_refused,
                     out.unresolved, out.bos + pool_bos, Offer->Resources,
                     pool_bos, tiled_skipped,
                     (void *)(uintptr_t)Offer->hDevice);
      }

      if (out.unresolved) {
         if (obs_log_slot(&unresolved)) {
            const unsigned index = filtered_index[out.first_unresolved];
            const void *h = Offer->pResources
                               ? (const void *)Offer->pResources[index]
                               : NULL;

            DebugPrintf("OfferResources refused, pResources[%u]=%p has no resource "
                        "(%u of %u handles unresolved), nothing was offered, hr=0x%08lx "
                        "hDevice=%p\n",
                        index, h, out.unresolved, Offer->Resources,
                        (unsigned long)E_INVALIDARG, (void *)(uintptr_t)Offer->hDevice);
         }
         free(filtered);
         free(filtered_index);
         free(resolved);
         free(pools);
         return E_INVALIDARG;
      }

      free(filtered);
      free(filtered_index);
      free(resolved);
      free(pools);
      return S_OK;
   }
   if (obs_log_slot(&counter)) {
      DebugPrintf("OfferResources #%u: Priority=%d Resources=%u accepted, this device "
                  "is on the software screen (no panfrost resource-level offer), "
                  "nothing was offered hDevice=%p\n",
                  counter, (int)Offer->Priority, Offer->Resources,
                  (void *)(uintptr_t)Offer->hDevice);
   }
   return d3d10umd_policy::DxgiOfferReclaimReplyFor(true);
#else
   /* 软件档：panfrost 没编入，没有资源级让出，收下不动内容 */
   if (obs_log_slot(&counter)) {
      DebugPrintf("OfferResources #%u: Priority=%d Resources=%u accepted, this build "
                  "has no panfrost resource-level offer, nothing was offered "
                  "hDevice=%p\n", counter, (int)Offer->Priority, Offer->Resources,
                  (void *)(uintptr_t)Offer->hDevice);
   }
   return d3d10umd_policy::DxgiOfferReclaimReplyFor(true);
#endif
}

/* 收回的共同路径——DXGI 1.2 的 pfnReclaimResources 与 1.5 的
 * pfnReclaimResources1 共用。两者只差结果的写法：1.2 逐项 BOOL（TRUE = 内容已
 * 丢弃），1.5 逐项 D3DDDI_RECLAIM_RESULT（OK / DISCARDED / NOT_COMMITTED）。
 * 两个数组都按 int 读写：BOOL 与 int 同宽，enum 也按 int 存，写 0 / 1 正好是
 * OK / DISCARDED（NOT_COMMITTED 本驱动不会回——资源总是建在 VidMm 上，没有
 * 未提交的状态）。out 为 NULL 时不写，收回本身每块资源都做。 */
static_assert(sizeof(BOOL) == sizeof(int), "pDiscarded is an int array");
static_assert(sizeof(D3DDDI_RECLAIM_RESULT) == sizeof(int), "pResults is an int array");
static_assert(D3DDDI_RECLAIM_RESULT_OK == 0 &&
              D3DDDI_RECLAIM_RESULT_DISCARDED == 1,
              "the int write of 0/1 must be OK / DISCARDED");

static HRESULT
ReclaimResourcesCommon(Device *device, DXGI_DDI_HDEVICE hDevice,
                       const DXGI_DDI_HRESOURCE *pResources, UINT Resources,
                       int *out, const char *out_name)
{
   static unsigned counter = 0;

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   /* 软件屏同 _OfferResources——收回路径的资源级入口也是
    * panfrost 侧的，softpipe 的资源不能进（ReclaimOne 类型混淆）。软件屏没
    * 让出过，没有内容被丢弃，结果逐个写"内容完好"。 */
   if (device->screen_cookie) {
      static unsigned unresolved = 0;
      static unsigned missing_array = 0;
      const void **filtered = nullptr;
      unsigned *filtered_index = nullptr;
      int *filtered_out = nullptr;
      unsigned filtered_count = 0;
      unsigned pool_discarded = 0;
      unsigned tiled_skipped = 0;

      /* Resources 非 0 而 pResources 为空：逐项读 pResources[i] 会解引用空
       * 指针，按参数无效回。 */
      if (Resources != 0 && pResources == nullptr) {
         if (obs_log_slot(&missing_array)) {
            DebugPrintf("ReclaimResources refused, pResources is NULL while "
                        "Resources=%u, nothing was reclaimed, hr=0x%08lx "
                        "hDevice=%p\n", Resources, (unsigned long)E_INVALIDARG,
                        (void *)(uintptr_t)hDevice);
         }
         return E_INVALIDARG;
      }

      if (Resources != 0) {
         filtered = (const void **)calloc(Resources, sizeof(*filtered));
         filtered_index = (unsigned *)calloc(Resources, sizeof(*filtered_index));
         filtered_out = (int *)calloc(Resources, sizeof(*filtered_out));
         if (filtered == nullptr || filtered_index == nullptr ||
             filtered_out == nullptr) {
            free(filtered);
            free(filtered_index);
            free(filtered_out);
            return E_OUTOFMEMORY;
         }
      }

      for (UINT i = 0; i < Resources; ++i) {
         Resource *pResource =
            CastResource((DXGI_DDI_HRESOURCE)pResources[i]);
         if (pResource != nullptr && pResource->tile_pool) {
            const unsigned discarded = TiledPoolReclaim(pResource);
            if (out)
               out[i] = discarded != 0 ? 1 : 0;
            if (discarded != 0)
               ++pool_discarded;
         } else if (pResource != nullptr && pResource->tiled) {
            /* 平铺资源本身没有让出，内容不会被丢。 */
            if (out)
               out[i] = 0;
            ++tiled_skipped;
         } else {
            filtered_index[filtered_count] = i;
            filtered[filtered_count++] = (const void *)(uintptr_t)pResources[i];
         }
      }

      const d3d10umd_offer::ReclaimOutcome out2 = d3d10umd_offer::ReclaimAll(
         filtered, filtered_out, filtered_count, &panfrost_offer_ops, device);

      for (unsigned j = 0; j < filtered_count; ++j) {
         if (out)
            out[filtered_index[j]] = filtered_out[j];
      }

      if (obs_log_slot(&counter)) {
         DebugPrintf("ReclaimResources #%u: discarded=%u unresolved=%u Resources=%u "
                     "%s=%s pool_discarded=%u tiled=%u hDevice=%p\n", counter,
                     out2.discarded + pool_discarded, out2.unresolved, Resources,
                     out_name, out ? "given" : "NULL", pool_discarded,
                     tiled_skipped, (void *)(uintptr_t)hDevice);
      }

      if (out2.unresolved) {
         if (obs_log_slot(&unresolved)) {
            const unsigned index = filtered_index[out2.first_unresolved];
            const void *h =
               pResources ? (const void *)pResources[index] : NULL;

            DebugPrintf("ReclaimResources refused, pResources[%u]=%p has no "
                        "resource (the rest of the request was reclaimed), "
                        "hr=0x%08lx hDevice=%p Resources=%u\n",
                        index, h, (unsigned long)E_INVALIDARG,
                        (void *)(uintptr_t)hDevice, Resources);
         }
         free(filtered);
         free(filtered_index);
         free(filtered_out);
         return E_INVALIDARG;
      }

      free(filtered);
      free(filtered_index);
      free(filtered_out);
      return S_OK;
   }
   if (obs_log_slot(&counter)) {
      DebugPrintf("ReclaimResources #%u: Resources=%u accepted, this device is on "
                  "the software screen (no panfrost resource-level offer), nothing "
                  "was discarded %s=%s hDevice=%p\n", counter, Resources,
                  out_name, out ? "given" : "NULL", (void *)(uintptr_t)hDevice);
   }
#else
   /* 软件档：没让出过就没有内容被丢弃，结果逐个写"内容完好" */
   if (obs_log_slot(&counter)) {
      DebugPrintf("ReclaimResources #%u: Resources=%u accepted, this build has no "
                  "panfrost resource-level offer, nothing was discarded "
                  "%s=%s hDevice=%p\n", counter, Resources, out_name,
                  out ? "given" : "NULL", (void *)(uintptr_t)hDevice);
   }
#endif

   for (UINT i = 0; i < Resources; ++i) {
      if (out)
         out[i] = d3d10umd_policy::DxgiReclaimDiscardedFor(i, Resources) ? 1 : 0;
   }
   return d3d10umd_policy::DxgiOfferReclaimReplyFor(true);
}

/* DXGI 1.2 的 pfnReclaimResources（应用收回）。逐项回填 pDiscarded：
 * 给了就写 0（内容完好）或 1（已丢弃），为 NULL 时不写；收回本身每块资源都做。 */
HRESULT APIENTRY
_ReclaimResources(DXGI_DDI_ARG_RECLAIMRESOURCES *Reclaim)
{
   static unsigned null_device_log = 0;
   Device *device;

   if (!Reclaim) {
      return d3d10umd_policy::DxgiOfferReclaimReplyFor(false);
   }

   device = CastDevice(Reclaim->hDevice);
   if (!device)
      return RejectNullDevice("ReclaimResources", Reclaim->hDevice, &null_device_log);
   if (device->DeviceLost) {
      return D3DDDIERR_DEVICEREMOVED;
   }

   return ReclaimResourcesCommon(
      device, Reclaim->hDevice, Reclaim->pResources, Reclaim->Resources,
      reinterpret_cast<int *>(Reclaim->pDiscarded), "pDiscarded");
}

/* 多平面叠加（MPO）。三个入口（DXGI 1.2 表）按内核回答：
 *   GetCaps      → D3DKMTGetMultiPlaneOverlayCaps（问适配器的每源能力）
 *   CheckSupport → D3DKMTCheckMultiPlaneOverlaySupport3（逐平面的属性核对）
 *   Present      → pfnPresentMultiplaneOverlayCb（每平面一个分配句柄）
 * 纯逻辑（开关、能力折算、格式位、属性换算、呈现清单）在 MpoPresent.h，PC 单测
 * 是同目录的 MpoPresent_test.cpp。取不到内核的回答时：能力报 0 个平面、核对回
 * 不支持，原因写日志（拒绝要写原因）。
 *
 * 内核回答的取法（取导出、选适配器、建设备与核对的内核调用）在 MpoKernel.cpp，
 * D3D9 一侧的同类入口调同一组函数。
 * 核对用的 KMT 设备与平面交的分配句柄不同源（分属两次建）：内核按 hDevice 认分配
 * 的归属，收不收没验证过 [推断]，见模块文档的"没做与未验证"。
 * 资源句柄的来源没有文档 [推断]：UMD 手里只有分配句柄（hAllocation），没有运行时的
 * 资源句柄，核对时按分配句柄交给内核；内核不认就回不支持并写 NTSTATUS，开发板以
 * 日志为准。 */

/* 开关（文件头 ）：每进程第一次需要时读一次，开与关都记一行 */
static ProcessSwitchState s_mpo_switch = { -1, "" };

bool
d3d10umd_mpo_enabled(const char *where)
{
   return d3d10umd_policy::ProcessSwitchOn(
      d3d10umd_mpo::MPO_SWITCH,
      ReadProcessSwitch(d3d10umd_mpo::MPO_SWITCH, &s_mpo_switch, where,
                        "the dxgi 1.2 overlay entry points ask the kernel (D3DKMT) for caps "
                        "and checks",
                        "the dxgi 1.2 overlay entry points answer 0 planes and unsupported"));
}

/* DXGI 的平面属性 → 内核第 3 版核对的属性。第 3 版结构是
 * D3DKMT_MULTIPLANE_OVERLAY_ATTRIBUTES3 [SDK: shared/d3dkmthk.h]：帧格式与立体字段只在
 * 2.0 的 D3DKMT_MULTIPLANE_OVERLAY_ATTRIBUTES2 里，第 3 版只剩颜色空间、拉伸质量与
 * SDR 白电平；脏矩形不带。
 * dxgi_format 是平面资源的格式（取不到时 0）：RGB 平面按全范围 G22 P709 填，NV12
 * 与 YUY2 平面按 YCbCrFlags 换算，与呈现走同一处（ColorSpaceFromPlaneAttributes）。
 * 换不出来（xvYCC 或未定义的位）时回假、*dst 的颜色空间留在 0，调用方写原因。 */
static bool
MpoFillCheckAttributes(const DXGI_DDI_MULTIPLANE_OVERLAY_ATTRIBUTES *src,
                       unsigned dxgi_format,
                       D3DKMT_MULTIPLANE_OVERLAY_ATTRIBUTES3 *dst)
{
   unsigned color_space = 0;

   memset(dst, 0, sizeof *dst);
   if (!d3d10umd_mpo::ColorSpaceFromPlaneAttributes(dxgi_format, src->YCbCrFlags,
                                                   &color_space))
      return false;
   dst->Flags = d3d10umd_mpo::CheckFlagsFor(src->Flags);
   dst->SrcRect = src->SrcRect;
   dst->DstRect = src->DstRect;
   dst->ClipRect = src->ClipRect;
   dst->Rotation = (D3DDDI_ROTATION)d3d10umd_mpo::KernelRotation(src->Rotation);
   dst->Blend = (D3DKMT_MULTIPLANE_OVERLAY_BLEND)d3d10umd_mpo::KernelBlend(src->Blend);
   dst->ColorSpace = (D3DDDI_COLOR_SPACE_TYPE)color_space;
   dst->StretchQuality = (DXGKMT_MULTIPLANE_OVERLAY_STRETCH_QUALITY)
      d3d10umd_mpo::KernelStretchQuality(src->StretchQuality);
   dst->SDRWhiteLevel = d3d10umd_mpo::SdrWhiteLevelDefault();
   return true;
}

/* 这两个入口在 1.2 表里，按内核回答。开关关时返回 0 个平面、Supported=FALSE，
 * Present 返回 DXGI_DDI_ERR_UNSUPPORTED。 */
HRESULT APIENTRY
_GetMultiplaneOverlayCaps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYCAPS *Caps)
{
   static unsigned off_log = 0;
   static unsigned on_log = 0;
   static unsigned fail_log = 0;

   if (!Caps) {
      return E_INVALIDARG;
   }
   memset(&Caps->MultiplaneOverlayCaps, 0, sizeof Caps->MultiplaneOverlayCaps);
   if (!d3d10umd_mpo_enabled(__func__)) {
      if (obs_log_slot(&off_log)) {
         DebugPrintf("GetMultiplaneOverlayCaps #%u: reporting 0 planes, switch off (%s) "
                     "hDevice=%p VidPnSourceId=%d\n", off_log,
                     s_mpo_switch.why,
                     (void *)(uintptr_t)Caps->hDevice, (int)Caps->VidPnSourceId);
      }
      return S_OK;
   }

   {
      MpoKmtFns fns;
      d3d10umd_mpo::KernelCaps kernel;
      unsigned max_yuv_planes = 0;
      const char *why = NULL;
      const char *missing = NULL;
      char why_buf[80];
      NTSTATUS nt = 0;

      if (!MpoKmtFnsResolve(&fns, &missing)) {
         snprintf(why_buf, sizeof why_buf, "gdi32 export %s is not available",
                  missing ? missing : "(unknown)");
         why = why_buf;
      } else if (!MpoKernelCaps(fns, Caps->VidPnSourceId, &kernel, &max_yuv_planes,
                                &why, &nt)) {
         /* 原因由 MpoKernelCaps 写，这里带失败码 */
      } else {
         const d3d10umd_mpo::Caps caps =
            d3d10umd_mpo::CapsFor(true, kernel, max_yuv_planes);

         Caps->MultiplaneOverlayCaps.MaxPlanes = caps.max_planes;
         Caps->MultiplaneOverlayCaps.NumCapabilityGroups = caps.num_capability_groups;
         if (obs_log_slot(&on_log)) {
            DebugPrintf("GetMultiplaneOverlayCaps #%u: kernel max_planes=%u max_rgb=%u "
                        "overlay_caps=0x%x max_yuv=%u stretch=%g shrink=%g -> "
                        "MaxPlanes=%u NumCapabilityGroups=%u hDevice=%p "
                        "VidPnSourceId=%d (nt=0x%08lx)\n",
                        on_log, kernel.max_planes, kernel.max_rgb_planes,
                        kernel.overlay_caps, max_yuv_planes,
                        (double)kernel.max_stretch_factor,
                        (double)kernel.max_shrink_factor,
                        Caps->MultiplaneOverlayCaps.MaxPlanes,
                        Caps->MultiplaneOverlayCaps.NumCapabilityGroups,
                        (void *)(uintptr_t)Caps->hDevice, (int)Caps->VidPnSourceId,
                        (unsigned long)nt);
         }
         return S_OK;
      }

      if (obs_log_slot(&fail_log)) {
         DebugPrintf("GetMultiplaneOverlayCaps #%u: reporting 0 planes: %s "
                     "(nt=0x%08lx hDevice=%p VidPnSourceId=%d)\n", fail_log, why,
                     (unsigned long)nt, (void *)(uintptr_t)Caps->hDevice,
                     (int)Caps->VidPnSourceId);
      }
   }
   return S_OK;
}

HRESULT APIENTRY
_GetMultiplaneOverlayGroupCaps(DXGI_DDI_ARG_GETMULTIPLANEOVERLAYGROUPCAPS *Caps)
{
   static unsigned counter = 0;

   if (!Caps) {
      return E_INVALIDARG;
   }
   memset(&Caps->MultiplaneOverlayGroupCaps, 0, sizeof Caps->MultiplaneOverlayGroupCaps);

   /* 组能力槽从 DXGI 1.3 表（DXGI1_3_DDI_BASE_FUNCTIONS，dxgiddi.h）起才有。缺省
    * 2.6 接口取得 1.5 表（UmdPolicy.h 的 DxgiTableFor），表里有这一槽，Device.cpp
    * 按表版本填上。开发板实测：D3D 运行时未调用本函数。与能力查询用同一次内核
    * 查询（MpoKernelCaps）与同一份折算：组 0 答出 RGB
    * 平面的平面数、两个倍率与能力位，内核报了 YUV 平面时组 1 答出 YUV 平面的同一
    * 组字段；组号越界或没有能力组时五项为 0。 */
   const bool on = d3d10umd_mpo_enabled(__func__);
   d3d10umd_mpo::KernelCaps kernel = d3d10umd_mpo::KernelCaps();
   unsigned max_yuv_planes = 0;
   const char *why = NULL;
   NTSTATUS nt = 0;

   if (on) {
      MpoKmtFns fns;
      const char *missing = NULL;

      if (!MpoKmtFnsResolve(&fns, &missing))
         why = "a gdi32 export is not available";
      else
         (void)MpoKernelCaps(fns, Caps->VidPnSourceId, &kernel, &max_yuv_planes,
                             &why, &nt);
   } else {
      why = "the overlay switch is off";
   }

   d3d10umd_mpo::GroupCaps group;
   const enum pan_wddm_mpo_group_result result =
      d3d10umd_mpo::GroupCapsFor(on, kernel, max_yuv_planes, Caps->GroupIndex,
                                 &group);
   if (result == PAN_WDDM_MPO_GROUP_OK) {
      Caps->MultiplaneOverlayGroupCaps.NumPlanes = group.num_planes;
      Caps->MultiplaneOverlayGroupCaps.MaxStretchFactor = group.max_stretch_factor;
      Caps->MultiplaneOverlayGroupCaps.MaxShrinkFactor = group.max_shrink_factor;
      Caps->MultiplaneOverlayGroupCaps.OverlayCaps = group.overlay_caps;
      Caps->MultiplaneOverlayGroupCaps.StereoCaps = group.stereo_caps;
   }
   if (obs_log_slot(&counter)) {
      if (result == PAN_WDDM_MPO_GROUP_OK) {
         DebugPrintf("GetMultiplaneOverlayGroupCaps #%u: kernel overlay_caps=0x%x "
                     "stretch=%g shrink=%g max_yuv=%u -> GroupIndex=%u NumPlanes=%u "
                     "OverlayCaps=0x%x StereoCaps=0x%x hDevice=%p VidPnSourceId=%d\n",
                     counter, kernel.overlay_caps, (double)kernel.max_stretch_factor,
                     (double)kernel.max_shrink_factor, max_yuv_planes,
                     Caps->GroupIndex, group.num_planes, group.overlay_caps,
                     group.stereo_caps, (void *)(uintptr_t)Caps->hDevice,
                     (int)Caps->VidPnSourceId);
      } else {
         /* 组号越界时写出实际的组数：内核报了 YUV 平面时是 2 组 */
         const unsigned groups =
            d3d10umd_mpo::CapsFor(on, kernel, max_yuv_planes).num_capability_groups;

         DebugPrintf("GetMultiplaneOverlayGroupCaps #%u: 0 planes: %s (kernel %s, "
                     "max_planes=%u max_rgb=%u max_yuv=%u nt=0x%08lx) "
                     "NumCapabilityGroups=%u hDevice=%p VidPnSourceId=%d "
                     "GroupIndex=%u\n", counter,
                     result == PAN_WDDM_MPO_GROUP_INDEX
                        ? "GroupIndex (field GroupIndex) is not below the capability "
                          "group count"
                        : "there is no capability group",
                     why ? why : (kernel.call_ok ? "answered" : "not asked"),
                     kernel.max_planes, kernel.max_rgb_planes, max_yuv_planes,
                     (unsigned long)nt, groups, (void *)(uintptr_t)Caps->hDevice,
                     (int)Caps->VidPnSourceId, Caps->GroupIndex);
      }
   }
   return S_OK;
}

HRESULT APIENTRY
_CheckMultiplaneOverlaySupport(DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYSUPPORT *Support)
{
   static unsigned count_log = 0;
   static unsigned off_log = 0;
   static unsigned reject_log = 0;
   static unsigned answer_log = 0;
   static unsigned null_device_log = 0;
   Device *device;

   if (!Support) {
      return E_INVALIDARG;
   }
   Support->Supported = FALSE;

   device = CastDevice(Support->hDevice);
   if (!device)
      return RejectNullDevice("CheckMultiplaneOverlaySupport", Support->hDevice,
                              &null_device_log);

   if (!d3d10umd_mpo_enabled(__func__)) {
      if (obs_log_slot(&off_log)) {
         DebugPrintf("CheckMultiplaneOverlaySupport #%u: Supported=FALSE, switch off (%s) "
                     "hDevice=%p VidPnSourceId=%d NumPlaneInfo=%u\n", off_log,
                     s_mpo_switch.why,
                     (void *)(uintptr_t)Support->hDevice, (int)Support->VidPnSourceId,
                     Support->NumPlaneInfo);
      }
      return S_OK;
   }

   if (device->DeviceLost) {
      return D3DDDIERR_DEVICEREMOVED;
   }

   if (Support->NumPlaneInfo == 0 || Support->NumPlaneInfo > d3d10umd_mpo::MAX_PLANES ||
       !Support->pPlaneInfo) {
      if (obs_log_slot(&count_log)) {
         DebugPrintf("CheckMultiplaneOverlaySupport #%u: Supported=FALSE, plane count %u "
                     "out of range 1..%u or pPlaneInfo=%p hDevice=%p VidPnSourceId=%d\n",
                     count_log, Support->NumPlaneInfo, (unsigned)d3d10umd_mpo::MAX_PLANES,
                     (void *)Support->pPlaneInfo, (void *)(uintptr_t)Support->hDevice,
                     (int)Support->VidPnSourceId);
      }
      return S_OK;
   }

   {
      D3DKMT_MULTIPLANE_OVERLAY_ATTRIBUTES3 attr[d3d10umd_mpo::MAX_PLANES];
      D3DKMT_CHECK_MULTIPLANE_OVERLAY_PLANE3 plane[d3d10umd_mpo::MAX_PLANES];
      D3DKMT_CHECK_MULTIPLANE_OVERLAY_PLANE3 *pplane[d3d10umd_mpo::MAX_PLANES];
      MpoKmtFns fns;
      const char *why = NULL;
      const char *missing = NULL;
      char why_buf[80];
      bool kernel_supported = false;
      unsigned failing_plane = 0;
      unsigned try_again = 0;
      NTSTATUS nt = 0;

      for (UINT i = 0; i < Support->NumPlaneInfo; i++) {
         const DXGI_DDI_CHECK_MULTIPLANE_OVERLAY_SUPPORT_PLANE_INFO *info =
            &Support->pPlaneInfo[i];
         Resource *pResource = info->hResource ? CastResource(info->hResource) : NULL;

         if (!pResource || !pResource->hAllocation) {
            if (obs_log_slot(&reject_log)) {
               DebugPrintf("CheckMultiplaneOverlaySupport #%u: Supported=FALSE, plane %u "
                           "(layer %u) hResource=%p has no KMT allocation "
                           "(hDevice=%p VidPnSourceId=%d NumPlaneInfo=%u)\n",
                           reject_log, i, i, (void *)(uintptr_t)info->hResource,
                           (void *)(uintptr_t)Support->hDevice,
                           (int)Support->VidPnSourceId, Support->NumPlaneInfo);
            }
            return S_OK;
         }

         /* 与呈现同一口径：一个资源只有一个分配，子资源号不是 0 就整次拒绝，避免
          * 核对放行的写法到呈现又被打回 */
         if (info->SubResourceIndex != 0) {
            if (obs_log_slot(&reject_log)) {
               DebugPrintf("CheckMultiplaneOverlaySupport #%u: Supported=FALSE, plane %u "
                           "(layer %u) SubResourceIndex=%u (presentation rejects non-zero; "
                           "one allocation per resource) hDevice=%p VidPnSourceId=%d "
                           "NumPlaneInfo=%u\n",
                           reject_log, i, i, info->SubResourceIndex,
                           (void *)(uintptr_t)Support->hDevice,
                           (int)Support->VidPnSourceId, Support->NumPlaneInfo);
            }
            return S_OK;
         }

         if (!MpoFillCheckAttributes(&info->PlaneAttributes,
                                     (unsigned)pResource->Format, &attr[i])) {
            if (obs_log_slot(&reject_log)) {
               DebugPrintf("CheckMultiplaneOverlaySupport #%u: Supported=FALSE, plane %u "
                           "(layer %u) YCbCrFlags=0x%x format=%u names no color space "
                           "(xvYCC or an undefined bit; presentation rejects the same "
                           "way) hDevice=%p VidPnSourceId=%d NumPlaneInfo=%u\n",
                           reject_log, i, i, info->PlaneAttributes.YCbCrFlags,
                           (unsigned)pResource->Format,
                           (void *)(uintptr_t)Support->hDevice,
                           (int)Support->VidPnSourceId, Support->NumPlaneInfo);
            }
            return S_OK;
         }
         memset(&plane[i], 0, sizeof plane[i]);
         plane[i].LayerIndex = i;   /* 平面表按层号从小到大给 */
         /* 内核要资源句柄；UMD 手里只有分配句柄，按它交 [推断]（见本块头注） */
         plane[i].hResource = pResource->hAllocation;
         plane[i].pPlaneAttributes = &attr[i];
         pplane[i] = &plane[i];
      }

      if (!MpoKmtFnsResolve(&fns, &missing)) {
         snprintf(why_buf, sizeof why_buf, "gdi32 export %s is not available",
                  missing ? missing : "(unknown)");
         why = why_buf;
      } else if (!MpoKernelCheck3(fns, Support->VidPnSourceId, pplane,
                                  Support->NumPlaneInfo, &kernel_supported,
                                  &failing_plane, &try_again, &why, &nt)) {
         /* 原因由 MpoKernelCheck3 写 */
      } else {
         Support->Supported = d3d10umd_mpo::CheckSupportedFor(true, nt == 0,
                                                             kernel_supported)
                                 ? TRUE : FALSE;
         if (obs_log_slot(&answer_log)) {
            DebugPrintf("CheckMultiplaneOverlaySupport #%u: Supported=%s kernel Supported=%d "
                        "FailingPlane=%u TryAgain=%u nt=0x%08lx planes=%u "
                        "hDevice=%p VidPnSourceId=%d\n",
                        answer_log, Support->Supported ? "TRUE" : "FALSE",
                        kernel_supported, failing_plane,
                        try_again, (unsigned long)nt,
                        Support->NumPlaneInfo, (void *)(uintptr_t)Support->hDevice,
                        (int)Support->VidPnSourceId);
         }
         return S_OK;
      }

      if (obs_log_slot(&reject_log)) {
         DebugPrintf("CheckMultiplaneOverlaySupport #%u: Supported=FALSE: %s "
                     "(nt=0x%08lx hDevice=%p VidPnSourceId=%d NumPlaneInfo=%u)\n",
                     reject_log, why, (unsigned long)nt,
                     (void *)(uintptr_t)Support->hDevice, (int)Support->VidPnSourceId,
                     Support->NumPlaneInfo);
      }
   }
   return S_OK;
}

/* 呈现的公共实现（文件头第五节、第七节）：1.2 的 _PresentMultiplaneOverlay 与 1.4 的
 * _PresentMultiplaneOverlay1 都走这里。given_color_space 为 NULL 时按 1.2 平面属性的
 * YCbCrFlags 换算每个平面的颜色空间；非 NULL 时是 1.4 平面逐个给的颜色空间，给了就
 * 原样用。 */
static HRESULT
PresentMultiplaneOverlayCommon(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *Present,
                               const unsigned *given_color_space)
{
   static unsigned off_log = 0;
   static unsigned reject_log = 0;
   static unsigned ok_log = 0;
   static unsigned fail_log = 0;
   static unsigned layer_log = 0;
   static unsigned cs_log = 0;
   static unsigned null_device_log = 0;
   Device *device = NULL;

   if (!Present) {
      return E_INVALIDARG;
   }

   device = CastDevice(Present->hDevice);
   if (!device)
      return RejectNullDevice("PresentMultiplaneOverlay", Present->hDevice,
                              &null_device_log);

   if (!d3d10umd_mpo_enabled(__func__)) {
      if (obs_log_slot(&off_log)) {
         DebugPrintf("PresentMultiplaneOverlay #%u: DXGI_DDI_ERR_UNSUPPORTED, switch off "
                     "(%s) hDevice=%p VidPnSourceId=%d PresentPlaneCount=%u\n", off_log,
                     s_mpo_switch.why,
                     (void *)(uintptr_t)Present->hDevice, (int)Present->VidPnSourceId,
                     Present->PresentPlaneCount);
      }
      return DXGI_DDI_ERR_UNSUPPORTED;
   }

   if (device->DeviceLost) {
      return D3DDDIERR_DEVICEREMOVED;
   }

   {
      /* 先把整张表清零：平面表为空时拒绝日志的扫描循环也读它（未初始化读） */
      d3d10umd_mpo::PresentPlane planes[d3d10umd_mpo::MAX_PLANES] = {};
      d3d10umd_mpo::PresentList list;
      DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY cb;
      HANDLE hctx;
      HRESULT hr;
      const UINT count = Present->PresentPlaneCount;

      /* 平面表为空时不能读它：把空表交给纯函数判，原因写 pPresentPlanes is NULL */
      if (Present->pPresentPlanes) {
         for (UINT i = 0; i < count && i < d3d10umd_mpo::MAX_PLANES; i++) {
            const DXGI_DDI_PRESENT_MULTIPLANE_OVERLAY &src = Present->pPresentPlanes[i];
            Resource *pResource = src.hResource ? CastResource(src.hResource) : NULL;

            planes[i].enabled = src.Enabled != FALSE;
            planes[i].has_allocation = pResource && pResource->hAllocation != 0;
            planes[i].allocation = planes[i].has_allocation ? pResource->hAllocation : 0;
            planes[i].sub_resource = src.SubResourceIndex;
            planes[i].layer = src.LayerIndex;
            planes[i].format = pResource ? (unsigned)pResource->Format : 0;
            planes[i].ycbcr_flags = (unsigned)src.PlaneAttributes.YCbCrFlags;
            /* 1.4 的入口给颜色空间：原样用，不按 YCbCrFlags 换算 */
            if (given_color_space) {
               planes[i].color_space_given = true;
               planes[i].color_space = given_color_space[i];
            }
         }
      }

      list = d3d10umd_mpo::BuildPresentList(true, Present->pPresentPlanes ? planes : NULL,
                                            count);
      if (list.reject != d3d10umd_mpo::PRESENT_OK) {
         if (obs_log_slot(&reject_log)) {
            /* 找到第一个不合格的平面，把对象与取值一起写出来；平面表为空时
             * 没有对象可写，只写原因 */
            const UINT scanned = count < d3d10umd_mpo::MAX_PLANES ? count
                                                                  : (UINT)d3d10umd_mpo::MAX_PLANES;
            UINT bad = 0;
            for (UINT i = 0; i < scanned; i++) {
               /* 颜色空间换算不出也是一条拒绝：这个平面是原因所在 */
               const bool bad_color_space =
                  list.reject == d3d10umd_mpo::PRESENT_YCBCR_FLAGS &&
                  planes[i].enabled && !planes[i].color_space_given &&
                  pan_wddm_mpo_overlay_format_yuv(planes[i].format) &&
                  !d3d10umd_mpo::ColorSpaceFromYcbcrFlags(planes[i].ycbcr_flags, NULL);

               if (planes[i].enabled &&
                   (!planes[i].has_allocation || planes[i].sub_resource != 0 ||
                    bad_color_space)) {
                  bad = i;
                  break;
               }
            }
            DebugPrintf("PresentMultiplaneOverlay #%u: DXGI_DDI_ERR_UNSUPPORTED, %s: "
                        "plane %u (layer %u) hResource=%p Enabled=%d hAllocation=0x%x "
                        "SubResourceIndex=%u format=%u YCbCrFlags=0x%x; "
                        "PresentPlaneCount=%u hDevice=%p VidPnSourceId=%d\n",
                        reject_log, d3d10umd_mpo::PresentRejectName(list.reject), bad,
                        Present->pPresentPlanes && bad < count
                           ? Present->pPresentPlanes[bad].LayerIndex : bad,
                        (void *)(uintptr_t)(Present->pPresentPlanes && bad < count
                           ? Present->pPresentPlanes[bad].hResource : 0),
                        Present->pPresentPlanes && bad < count ? (int)planes[bad].enabled : -1,
                        Present->pPresentPlanes && bad < count ? planes[bad].allocation : 0u,
                        Present->pPresentPlanes && bad < count ? planes[bad].sub_resource : 0u,
                        Present->pPresentPlanes && bad < count ? planes[bad].format : 0u,
                        Present->pPresentPlanes && bad < count ? planes[bad].ycbcr_flags : 0u,
                        count, (void *)(uintptr_t)Present->hDevice,
                        (int)Present->VidPnSourceId);
         }
         return DXGI_DDI_ERR_UNSUPPORTED;
      }

      if (!device->pDXGIBaseCallbacks ||
          !device->pDXGIBaseCallbacks->pfnPresentMultiplaneOverlayCb) {
         if (obs_log_slot(&reject_log)) {
            DebugPrintf("PresentMultiplaneOverlay #%u: DXGI_DDI_ERR_UNSUPPORTED, no "
                        "pfnPresentMultiplaneOverlayCb (cb=%p) hDevice=%p "
                        "VidPnSourceId=%d PresentPlaneCount=%u\n", reject_log,
                        (void *)device->pDXGIBaseCallbacks,
                        (void *)(uintptr_t)Present->hDevice,
                        (int)Present->VidPnSourceId, count);
         }
         return DXGI_DDI_ERR_UNSUPPORTED;
      }

      hctx = panfrost_wddm_context_runtime_hcontext(device->pipe);
      if (!hctx) {
         if (obs_log_slot(&reject_log)) {
            DebugPrintf("PresentMultiplaneOverlay #%u: DXGI_DDI_ERR_UNSUPPORTED, no "
                        "runtime hContext for the pipe context hDevice=%p "
                        "VidPnSourceId=%d PresentPlaneCount=%u\n", reject_log,
                        (void *)(uintptr_t)Present->hDevice,
                        (int)Present->VidPnSourceId, count);
         }
         return DXGI_DDI_ERR_UNSUPPORTED;
      }

      /* 冲刷：各平面的资源都在同一个 pipe 上，一次 flush 把这一帧的渲染一起
       * 交出去（与 _Present 交 pfnPresentCb 之前的那次同一口径） */
      device->pipe->flush(device->pipe, NULL, 0);
      PresentSyncBeforePresentCb(device, hctx);

      memset(&cb, 0, sizeof cb);
      cb.pDXGIContext = Present->pDXGIContext;
      cb.hContext = hctx;
      cb.BroadcastContextCount = 0;
      cb.AllocationInfoCount = list.count;
      for (unsigned i = 0; i < list.count; i++) {
         cb.AllocationInfo[i].PresentAllocation = list.allocation[i];
         cb.AllocationInfo[i].SubResourceIndex = list.sub_resource[i];
      }

      hr = device->pDXGIBaseCallbacks->pfnPresentMultiplaneOverlayCb(device->hDevice, &cb);

      {
         unsigned *counter = SUCCEEDED(hr) ? &ok_log : &fail_log;
         if (obs_log_slot(counter)) {
            DebugPrintf("PresentMultiplaneOverlayCb %s #%u: hr=0x%08lx hRTDevice=%p "
                        "pDXGIContext=%p hContext=%p AllocationInfoCount=%u "
                        "PresentPlaneCount=%u VidPnSourceId=%d\n",
                        SUCCEEDED(hr) ? "ok" : "FAILED", *counter, (unsigned long)hr,
                        (void *)device->hDevice, cb.pDXGIContext, (void *)cb.hContext,
                        cb.AllocationInfoCount, count, (int)Present->VidPnSourceId);
         }
      }

      /* 层号与下标不同的平面表（dwm 只换叠加层时只有一项、层号 1）单独计数，写出每个
       * 平面的层号与分配句柄：分配数组照平面表的次序交，层号由运行时配对（MpoPresent.h
       * 文件头第五节），上板时与内核翻页行的层号、地址对照 */
      if (list.layer_order_differs && obs_log_slot(&layer_log)) {
         /* 每个平面一段，最长约 55 字符；超出时 snprintf 截断，循环随之结束 */
         char text[d3d10umd_mpo::MAX_PLANES * 64 + 1];
         size_t used = 0;

         text[0] = '\0';
         for (UINT i = 0; i < list.count && used < sizeof text; i++) {
            const int n = snprintf(text + used, sizeof text - used,
                                   " [%u] layer %u enabled %d hAllocation=0x%x", i,
                                   planes[i].layer, (int)planes[i].enabled,
                                   list.allocation[i]);
            if (n < 0)
               break;
            used += (size_t)n;
         }
         DebugPrintf("PresentMultiplaneOverlay #%u: plane order differs from layer order, "
                     "allocations handed over in plane-table order, hr=0x%08lx "
                     "PresentPlaneCount=%u VidPnSourceId=%d:%s\n",
                     layer_log, (unsigned long)hr, count, (int)Present->VidPnSourceId, text);
      }

      /* YUV 平面的颜色空间：内核的多平面翻页只收
       * 分配句柄、不带颜色空间，换算结果随这一行记下，供与系统送来的 YCbCrFlags
       * 对照。只有表里有开着的 YUV 平面才写。 */
      {
         bool any_yuv = false;

         for (UINT i = 0; i < list.count; i++) {
            if (planes[i].enabled &&
                pan_wddm_mpo_overlay_format_yuv(planes[i].format)) {
               any_yuv = true;
            }
         }
         if (any_yuv && obs_log_slot(&cs_log)) {
            char text[d3d10umd_mpo::MAX_PLANES * 64 + 1];
            size_t used = 0;

            text[0] = '\0';
            for (UINT i = 0; i < list.count && used < sizeof text; i++) {
               int n;

               if (!planes[i].enabled ||
                   !pan_wddm_mpo_overlay_format_yuv(planes[i].format)) {
                  continue;
               }
               n = snprintf(text + used, sizeof text - used,
                            " [%u] layer %u format %u ycbcr 0x%x color space %u", i,
                            planes[i].layer, planes[i].format,
                            planes[i].ycbcr_flags, list.color_space[i]);
               if (n < 0)
                  break;
               used += (size_t)n;
            }
            DebugPrintf("PresentMultiplaneOverlay #%u: yuv planes, hr=0x%08lx "
                        "PresentPlaneCount=%u VidPnSourceId=%d:%s\n",
                        cs_log, (unsigned long)hr, count,
                        (int)Present->VidPnSourceId, text);
         }
      }

      CheckDeviceLost(device, "PresentMultiplaneOverlay", true);
      if (device->DeviceLost) {
         return D3DDDIERR_DEVICEREMOVED;
      }
      return hr;
   }
}

HRESULT APIENTRY
_PresentMultiplaneOverlay(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY *Present)
{
   return PresentMultiplaneOverlayCommon(Present, NULL);
}

/* 占位槽（1.2 的 FilterRange、1.3 的 Reserved1/2）：没有文档，运行时不该调 */
HRESULT APIENTRY
_DxgiReserved(void *Data)
{
   static unsigned counter = 0;

   (void)Data;
   if (obs_log_slot(&counter)) {
      DebugPrintf("DxgiReserved #%u: reserved slot called -> E_NOTIMPL\n", counter);
   }
   return E_NOTIMPL;
}

/* DXGI_DDI_ARG_PRESENTSURFACE 数组第 index 项的句柄是否为空，给 UmdPolicy.h 的
 * CheckPresent1Args 用。 */
static bool
Present1SurfaceIsNull(const void *surfaces, unsigned index)
{
   return !((const DXGI_DDI_ARG_PRESENTSURFACE *)surfaces)[index].hSurface;
}

/* _Present1 交面与记录不交的面时共用的上下文：入参与这一次调用的日志状态。 */
struct Present1Call {
   const DXGI_DDI_ARG_PRESENT1 *args;
   d3d10umd_policy::Present1LogState *log_state;
   bool verbose;
   bool log;   /* 这一次调用写不写每面的行与汇总行；第 0 个面失败时可能改为写 */
};

/* SubmitPresent1Surfaces 的 submit：第 index 个面转成 DXGI_DDI_ARG_PRESENT，经
 * PresentSurface（与 _Present 同一份实现）交出；目的、pDXGIContext、标志与翻页
 * 间隔取整个调用的那一份。 */
static uint32_t
Present1SubmitSurface(void *context, unsigned index)
{
   Present1Call *call = (Present1Call *)context;
   const DXGI_DDI_ARG_PRESENT1 *p = call->args;
   d3d10umd_policy::PresentRoute route = d3d10umd_policy::PRESENT_ROUTE_SW_FLUSH;
   DXGI_DDI_ARG_PRESENT present;

   present.hDevice = p->hDevice;
   present.hSurfaceToPresent = p->phSurfacesToPresent[index].hSurface;
   present.SrcSubResourceIndex = p->phSurfacesToPresent[index].SubResourceIndex;
   present.hDstResource = p->hDstResource;
   present.DstSubResourceIndex = p->DstSubResourceIndex;
   present.pDXGIContext = p->pDXGIContext;
   present.Flags = p->Flags;
   present.FlipInterval = p->FlipInterval;
   const HRESULT hr = PresentSurface(&present, &route);

   if (FAILED(hr) && !call->log) {
      call->log = d3d10umd_policy::Present1LogFailureDue(call->log_state, call->verbose);
   }
   if (call->log) {
      DebugPrintf("Present1 #%u: surface %u/%u hSurface=%p srcSub=%u path=%s "
                  "hr=0x%08lx\n",
                  call->log_state->calls, index, p->SurfacesToPresent,
                  (void *)(uintptr_t)present.hSurfaceToPresent,
                  present.SrcSubResourceIndex,
                  d3d10umd_policy::PresentRouteName(route), (unsigned long)hr);
   }
   return (uint32_t)hr;
}

/* SubmitPresent1Surfaces 的 skip：第 index 个面不交给交帧回调，原因见 UmdPolicy.h
 * 的 SubmitPresent1Surfaces。随每面的行写（前 3 次调用、面数变化与按采样口径），
 * 进程内第一次不在这些时机时也写一次；计数一直累加。 */
static void
Present1SkipSurface(void *context, unsigned index)
{
   static unsigned skipped = 0;
   const Present1Call *call = (const Present1Call *)context;
   const DXGI_DDI_ARG_PRESENT1 *p = call->args;

   ++skipped;
   if (call->log || skipped == 1) {
      DebugPrintf("Present1 #%u: surface %u/%u not presented: hSurface=%p srcSub=%u "
                  "pDXGIContext=%p reason=only surface 0 goes to pfnPresentCb, the "
                  "runtime rejects a second PresentCb with the same pDXGIContext "
                  "(E_INVALIDARG) (not presented #%u)\n",
                  call->log_state->calls, index, p->SurfacesToPresent,
                  (void *)(uintptr_t)p->phSurfacesToPresent[index].hSurface,
                  p->phSurfacesToPresent[index].SubResourceIndex, p->pDXGIContext,
                  skipped);
   }
}

/* DXGI 1.3 的 pfnPresent1（PresentDXGI1）。入参是面数组 DXGI_DDI_ARG_PRESEN
 * 的 phSurfacesToPresent 与 SurfacesToPresent [SDK: um/dxgiddi.h]；只交第 0 个面：
 * 经 PresentSurface 交出，返回它的结果；第 1 个面起只
 * 记录、不交（UmdPolicy.h 的 SubmitPresent1Surfaces，依据写在那里：开发板每面
 * 交一次时，运行时对第 1 个面的交帧回调返回 E_INVALIDARG，LogonUI 停在登录界面）。
 * 面数为 1 时交这个面的过程与 _Present 相同。
 * 开发板实测：2.6 接口下 dwm 每次带 1 个面，LogonUI 一次带 2 个或 3 个面。
 *
 * 入参先由 CheckPresent1Args 核对（面数组为空、面数为 0、某面句柄为空、脏矩形
 * 个数非零而数组为空），无效时一个面都不交，返回 E_INVALIDARG；同一原因只写
 * 第一次，之后只计数。
 *
 * 脏矩形只核对、不交出：DXGIDDICB_PRESENT 没有脏矩形字段，回调带的私有数据到
 * 不了内核（开发板实测），内核的 Blt 路线已按 dxgkrnl 给的子矩形拷贝。
 * BackBufferMultiplicity 是多适配器链接专用的输出（单适配器，不写）。
 *
 * 日志：前 3 次调用与面数变化时每面一行（第 0 个面写面号、句柄、子资源号、路线、
 * 结果；其余的面写 not presented 与原因）加一行汇总（实际交出的面数），其余按
 * 采样口径；第 0 个面失败时同样写。 */
HRESULT APIENTRY
_Present1(DXGI_DDI_ARG_PRESENT1 *Present)
{
   static d3d10umd_policy::Present1LogState log_state;
   static unsigned null_arg_count = 0;
   static unsigned reject_counts[d3d10umd_policy::PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY + 1];

   LOG_ENTRYPOINT();

   if (!Present) {
      if (++null_arg_count == 1) {
         DebugPrintf("Present1 rejected: reason=no-argument DXGI_DDI_ARG_PRESENT1=%p "
                     "-> E_INVALIDARG\n", (void *)Present);
      }
      return E_INVALIDARG;
   }

   const d3d10umd_policy::Present1ArgCheck check = d3d10umd_policy::CheckPresent1Args(
      Present->phSurfacesToPresent, Present->SurfacesToPresent, Present1SurfaceIsNull,
      Present->pDirtyRects != NULL, Present->DirtyRects);
   if (check.verdict != d3d10umd_policy::PRESENT1_ARGS_OK) {
      if (++reject_counts[check.verdict] == 1) {
         DebugPrintf("Present1 rejected: reason=%s phSurfacesToPresent=%p "
                     "SurfacesToPresent=%u surface=%u pDirtyRects=%p DirtyRects=%u "
                     "hDst=%p Flags=0x%x -> E_INVALIDARG, no surface presented\n",
                     d3d10umd_policy::Present1ArgVerdictName(check.verdict),
                     (const void *)Present->phSurfacesToPresent,
                     Present->SurfacesToPresent, check.surface,
                     (const void *)Present->pDirtyRects, Present->DirtyRects,
                     (void *)(uintptr_t)Present->hDstResource,
                     (unsigned)Present->Flags.Value);
      }
      return E_INVALIDARG;
   }

   const unsigned surfaces = Present->SurfacesToPresent;
   Present1Call call;
   call.args = Present;
   call.log_state = &log_state;
   call.verbose = d3d10umd_log_verbose() != 0;
   call.log = d3d10umd_policy::Present1LogDue(&log_state, surfaces, call.verbose);

   const d3d10umd_policy::Present1Outcome out = d3d10umd_policy::SubmitPresent1Surfaces(
      surfaces, Present1SubmitSurface, Present1SkipSurface, &call);
   const HRESULT hr = (HRESULT)out.hr;

   if (call.log) {
      DebugPrintf("Present1 #%u: SurfacesToPresent=%u presented=%u hDst=%p dstSub=%u "
                  "DirtyRects=%u Flags=0x%x FlipInterval=%d hr=0x%08lx\n",
                  log_state.calls, surfaces, out.presented,
                  (void *)(uintptr_t)Present->hDstResource,
                  Present->DstSubResourceIndex, Present->DirtyRects,
                  (unsigned)Present->Flags.Value, (int)Present->FlipInterval,
                  (unsigned long)hr);
   }
   return hr;
}

/* DXGI 1.3 的 pfnCheckPresentDurationSupport（自定义呈现持续时间，
 * LUID 交替刷新一类）。答案在 GPU 内核驱动：本入口把源号与请求的时长原样经
 * kmod 的 Escape 0xC42 转给内核，两个最接近值与原因码原样回给运行时；拿不到
 * 内核的回答时两个值都写 0（运行时按不支持处理、走常规 Present），返回 S_OK，并
 * 在日志行里写原因。判定与原因串在 UmdPolicy.h 的 PresentDurationAnswerFor
 * [SDK: um/dxgiddi.h]。 */
HRESULT APIENTRY
_CheckPresentDurationSupport(DXGI_DDI_ARG_CHECKPRESENTDURATIONSUPPORT *Support)
{
   static unsigned counter = 0;
   Device *device;
   struct pan_kmod_dev *kdev;
   d3d10umd_policy::PresentDurationReply reply = {};
   d3d10umd_policy::PresentDurationRequest request;
   d3d10umd_policy::PresentDurationAnswer answer;
   uint32_t smaller = 0, larger = 0, reason = 0, status = 0, nt = 0;

   if (!Support) {
      return E_INVALIDARG;
   }

   request.vidpn_source_id = (int)Support->VidPnSourceId;
   request.desired = Support->DesiredPresentDuration;

   device = CastDevice(Support->hDevice);
   kdev = device ? panfrost_wddm_video_kmod_dev(device->screen) : NULL;
   if (kdev == NULL) {
      reply.channel = d3d10umd_policy::PRESENT_DURATION_NO_DEVICE;
   } else if (pan_wddm_present_duration_query(
                 kdev, (uint32_t)Support->VidPnSourceId,
                 Support->DesiredPresentDuration, &smaller, &larger, &reason,
                 &status, &nt) == 0) {
      reply.channel = d3d10umd_policy::PRESENT_DURATION_OK;
      reply.closest_smaller = smaller;
      reply.closest_larger = larger;
      reply.reason = reason;
   } else {
      /* 通道失败与信封拒绝要分开写：前者是运行时回调的返回码，后者是内核在
       * 信封里回的状态（版本、源号越界、没有显示上下文） */
      reply.channel = (nt != 0) ? d3d10umd_policy::PRESENT_DURATION_SEND_FAILED
                                : d3d10umd_policy::PRESENT_DURATION_REFUSED;
   }
   reply.nt = nt;
   reply.status = status;

   answer = d3d10umd_policy::PresentDurationAnswerFor(request, reply);
   Support->ClosestSmallerDuration = answer.closest_smaller;
   Support->ClosestLargerDuration = answer.closest_larger;
   if (obs_log_slot(&counter)) {
      DebugPrintf("CheckPresentDurationSupport #%u: source=%d desired=%u -> "
                  "smaller=%u larger=%u reason=%s nt=0x%08x status=0x%08x "
                  "hDevice=%p\n",
                  counter, answer.source, answer.desired, answer.closest_smaller,
                  answer.closest_larger, answer.reason_name, answer.nt,
                  answer.status, (void *)(uintptr_t)Support->hDevice);
   }
   return S_OK;
}

/*
 * ----------------------------------------------------------------------
 * DXGI 1.4 / 1.5 表（WDDM 2.0 / 2.1 接口起）
 *
 * 1.4 在 1.3 的 18 项之后加 3 项：TrimResidencySet、叠加颜色空间核对、
 * PresentMultiplaneOverlay1 [SDK: um/dxgiddi.h 的 DXGI1_4_DDI_BASE_FUNCTIONS]。1.5 把第 9 项让出换成
 * 带 Flags 的 OfferResources1，尾部再加逐项结果的 ReclaimResources1
 * [SDK: um/dxgiddi.h 的 DXGI1_5_DDI_BASE_FUNCTIONS]。前缀由 Device.cpp 的 1.2 / 1.3 块填，这里只写
 * 新项（填表次序见 DxgiFns.h 的声明注释）。
 *
 * 取舍（依据与 [推断] 留给后续的 WDDM 2.x 文档）：
 *   - TrimResidencySet：本驱动没有驻留集跟踪，VidMm 自己按预算分页。收下
 *     不做事（返回 S_OK 并记一行取值）；回"不支持"会让运行时以为这条路径坏了。
 *   - 叠加颜色空间核对：内核侧没有对应的 KMT 查询（现有多平面叠加走
 *     D3DKMTCheckMultiPlaneOverlaySupport3），驱动也没有颜色空间转换，回
 *     Supported=FALSE 并写原因。
 *   - PresentMultiplaneOverlay1：与 1.2 / 1.3 的 PresentMultiplaneOverlay 同路，
 *     只多一个颜色空间字段（内核路径不用它）。把 1.4 的平面表转成 1.2 的结构
 *     后走同一个入口，转换掉的字段记日志。
 *   - ReclaimResources1：与 1.2 的 ReclaimResources 同一套资源级收回，结果写成
 *     D3DDDI_RECLAIM_RESULT（本驱动不会丢内容，逐项返回 OK）。
 * ----------------------------------------------------------------------
 */

/* 1.4 的 pfnTrimResidencySet：受管对象 = 导入的共享分配（另一进程建、本进程打开
 * 的分配）。逐出与重新驻留在 kmod（pan_wddm_kmod.c）：PeriodicTrim 逐出上一周期
 * 以来没有引用且 GPU 已完成的对象；RestartPeriodicTrim 只刷新周期序号；TrimToBudget
 * 从 LRU 最旧一端按 NumBytesToTrim 逐出 [SDK: shared/d3dukmdt.h 的 D3DDDI_TRIMRESIDENCYSET_FLAGS]。
 * 软件屏没有 kmod 设备：按"收下不做事"应答并写一次原因。 */
HRESULT APIENTRY
_TrimResidencySet(DXGI_DDI_ARG_TRIMRESIDENCYSET *Trim)
{
   static unsigned counter = 0;
   static unsigned no_kmod = 0;
   static unsigned null_device_log = 0;
   Device *device;
   struct pan_kmod_dev *kdev;
   uint32_t evicted = 0, failed = 0;
   uint64_t bytes = 0;

   if (!Trim) {
      return E_INVALIDARG;
   }

   device = CastDevice(Trim->hDevice);
   if (!device)
      return RejectNullDevice("TrimResidencySet", Trim->hDevice, &null_device_log);

   kdev = panfrost_wddm_video_kmod_dev(device->screen);
   if (!kdev) {
      if (no_kmod++ == 0) {
         DebugPrintf("TrimResidencySet: no WDDM kmod device on this screen "
                     "(device=%p screen=%p), nothing is evicted "
                     "(TrimFlags=0x%x NumBytesToTrim=%llu)\n",
                     (void *)device, (void *)device->screen,
                     (unsigned)Trim->TrimFlags.Value,
                     (unsigned long long)Trim->NumBytesToTrim);
      }
      return S_OK;
   }

   pan_wddm_kmod_resid_trim(kdev, (uint32_t)Trim->TrimFlags.Value,
                            Trim->NumBytesToTrim, &evicted, &bytes, &failed);

   if (obs_log_slot(&counter)) {
      DebugPrintf("TrimResidencySet #%u: TrimFlags=0x%x PeriodicTrim=%u "
                  "RestartPeriodicTrim=%u TrimToBudget=%u NumBytesToTrim=%llu "
                  "evicted=%u bytes=%llu failed=%u hDevice=%p\n",
                  counter, (unsigned)Trim->TrimFlags.Value,
                  (unsigned)(Trim->TrimFlags.Value & 0x1u),
                  (unsigned)((Trim->TrimFlags.Value >> 1) & 0x1u),
                  (unsigned)((Trim->TrimFlags.Value >> 2) & 0x1u),
                  (unsigned long long)Trim->NumBytesToTrim, evicted,
                  (unsigned long long)bytes, failed,
                  (void *)(uintptr_t)Trim->hDevice);
   }
   return S_OK;
}

/* 1.4 的 pfnCheckMultiplaneOverlayColorSpaceSupport：Supported 是输出。收下集合按
 * 的表与内核的逐平面判据同一组取值：RGB 三族收 0 与 12，NV12、
 * YUY2 收 5、6、7、8、13、16。这一入口只说平面能不能用这个颜色空间，本次输出是
 * SDR 还是 HDR 由内核按当前输出判。不收时写原因（格式、颜色空间与两类的收下集合）。 */
HRESULT APIENTRY
_CheckMultiplaneOverlayColorSpaceSupport(
   DXGI_DDI_ARG_CHECKMULTIPLANEOVERLAYCOLORSPACESUPPORT *Support)
{
   static unsigned counter = 0;

   if (!Support) {
      return E_INVALIDARG;
   }
   Support->Supported =
      d3d10umd_mpo::OverlayColorSpaceOk((unsigned)Support->Format,
                                        (unsigned)Support->ColorSpace)
         ? TRUE
         : FALSE;
   if (obs_log_slot(&counter)) {
      DebugPrintf("CheckMultiplaneOverlayColorSpaceSupport #%u: Supported=%s "
                  "Format=%u ColorSpace=%u%s hDevice=%p VidPnSourceId=%d\n",
                  counter, Support->Supported ? "TRUE" : "FALSE",
                  (unsigned)Support->Format, (unsigned)Support->ColorSpace,
                  Support->Supported
                     ? ""
                     : " (the format takes no such color space: rgb planes take 0 "
                       "and 12, nv12 and yuy2 take 5, 6, 7, 8, 13 and 16)",
                  (void *)(uintptr_t)Support->hDevice,
                  (int)Support->VidPnSourceId);
   }
   return S_OK;
}

/* 1.4 的 pfnPresentMultiplaneOverlay1：与 1.2 / 1.3 的 PresentMultiplaneOverlay
 * 同路（内核只按分配句柄交帧，不用平面属性），把 1.4 平面表的四个公共字段转成
 * 1.2 的结构后走同一个实现。颜色空间取属性 1 的 ColorSpace、原样交给呈现；其余
 * 属性 1 的字段（ColorKey、帧格式、立体）内核路径不用，转换时丢掉并记一行。 */
HRESULT APIENTRY
_PresentMultiplaneOverlay1(DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 *Present)
{
   static unsigned counter = 0;
   DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY present;
   DXGI_DDI_PRESENT_MULTIPLANE_OVERLAY planes[d3d10umd_mpo::MAX_PLANES] = {};
   unsigned color_space[d3d10umd_mpo::MAX_PLANES] = {};

   if (!Present) {
      return E_INVALIDARG;
   }
   if (obs_log_slot(&counter)) {
      DebugPrintf("PresentMultiplaneOverlay1 #%u: converted to the 1.2 entry "
                  "(ColorSpace is taken from plane attributes 1, the other "
                  "attributes 1 fields are not used by the kernel path) hDevice=%p "
                  "VidPnSourceId=%d PresentPlaneCount=%u\n",
                  counter, (void *)(uintptr_t)Present->hDevice,
                  (int)Present->VidPnSourceId, Present->PresentPlaneCount);
   }

   if (Present->pPresentPlanes) {
      const UINT count = Present->PresentPlaneCount;
      const UINT scanned =
         count < (UINT)d3d10umd_mpo::MAX_PLANES ? count : (UINT)d3d10umd_mpo::MAX_PLANES;

      for (UINT i = 0; i < scanned; i++) {
         planes[i].LayerIndex = Present->pPresentPlanes[i].LayerIndex;
         planes[i].Enabled = Present->pPresentPlanes[i].Enabled;
         planes[i].hResource = Present->pPresentPlanes[i].hResource;
         planes[i].SubResourceIndex = Present->pPresentPlanes[i].SubResourceIndex;
         color_space[i] =
            (unsigned)Present->pPresentPlanes[i].PlaneAttributes.ColorSpace;
      }
   }

   memset(&present, 0, sizeof present);
   present.hDevice = Present->hDevice;
   present.pDXGIContext = Present->pDXGIContext;
   present.VidPnSourceId = Present->VidPnSourceId;
   present.Flags = Present->Flags;
   present.FlipInterval = Present->FlipInterval;
   present.PresentPlaneCount = Present->PresentPlaneCount;
   present.pPresentPlanes = Present->pPresentPlanes ? planes : NULL;
   return PresentMultiplaneOverlayCommon(&present, color_space);
}

/* 1.5 的 pfnReclaimResources1：结果写成 D3DDDI_RECLAIM_RESULT（见
 * ReclaimResourcesCommon）。 */
HRESULT APIENTRY
_ReclaimResources1(DXGI_DDI_ARG_RECLAIMRESOURCES1 *Reclaim)
{
   static unsigned null_device_log = 0;
   Device *device;

   if (!Reclaim) {
      return d3d10umd_policy::DxgiOfferReclaimReplyFor(false);
   }

   device = CastDevice(Reclaim->hDevice);
   if (!device)
      return RejectNullDevice("ReclaimResources1", Reclaim->hDevice, &null_device_log);
   if (device->DeviceLost) {
      return D3DDDIERR_DEVICEREMOVED;
   }

   return ReclaimResourcesCommon(
      device, Reclaim->hDevice, Reclaim->pResources, Reclaim->Resources,
      reinterpret_cast<int *>(Reclaim->pResults), "pResults");
}

/* 1.5 表的 pfnOfferResources1：DXGI_DDI_ARG_OFFERRESOURCES1 比 1.2 的结构多一个
 * Flags（只有 AllowDecommit 一位：允许 VidMm 解提交，不是要求）[SDK: um/dxgiddi.h:
 * 596-603]。本驱动不解提交，Flags 只进日志，其余字段原样交 _OfferResources。 */
HRESULT APIENTRY
_OfferResources1(DXGI_DDI_ARG_OFFERRESOURCES1 *Offer)
{
   static unsigned flags_log = 0;

   if (!Offer) {
      return d3d10umd_policy::DxgiOfferReclaimReplyFor(false);
   }
   if (Offer->Flags.Value != 0 && obs_log_slot(&flags_log)) {
      DebugPrintf("OfferResources1 #%u: Flags=0x%x (AllowDecommit=%u) noted, this driver "
                  "never decommits; offered as with OfferResources hDevice=%p Resources=%u\n",
                  flags_log, (unsigned)Offer->Flags.Value, (unsigned)Offer->Flags.AllowDecommit,
                  (void *)(uintptr_t)Offer->hDevice, Offer->Resources);
   }
   DXGI_DDI_ARG_OFFERRESOURCES offer;
   offer.hDevice = Offer->hDevice;
   offer.pResources = Offer->pResources;
   offer.Resources = Offer->Resources;
   offer.Priority = Offer->Priority;
   return _OfferResources(&offer);
}

/* 1.6.1 表的 pfnPresent1：DXGI1_6_1_DDI_ARG_PRESENT 与 DXGI_DDI_ARG_PRESEN 字段次序
 * 相同，只是 Reserved 换成 RotationHint [SDK: um/dxgiddi.h 的 DXGI1_6_1_DDI_ARG_PRESENT]。旋转提示说明帧
 * 内容相对扫描方向转了多少，本驱动不按它旋转（呈现照原样交出），读出后写日志。 */
static HRESULT APIENTRY
_Present1_6_1(DXGI1_6_1_DDI_ARG_PRESENT *Present)
{
   static unsigned rotation_log = 0;

   if (!Present) {
      return E_INVALIDARG;
   }
   if (Present->RotationHint != DXGI_DDI_MODE_ROTATION_IDENTITY &&
       Present->RotationHint != DXGI_DDI_MODE_ROTATION_UNSPECIFIED &&
       obs_log_slot(&rotation_log)) {
      DebugPrintf("Present1(1.6.1) #%u: RotationHint=%u noted, the frame is presented "
                  "without rotation (hDevice=%p SurfacesToPresent=%u)\n", rotation_log,
                  (unsigned)Present->RotationHint, (void *)(uintptr_t)Present->hDevice,
                  Present->SurfacesToPresent);
   }
   DXGI_DDI_ARG_PRESENT1 present;
   memset(&present, 0, sizeof present);
   present.hDevice = Present->hDevice;
   present.phSurfacesToPresent = Present->phSurfacesToPresent;
   present.SurfacesToPresent = Present->SurfacesToPresent;
   present.hDstResource = Present->hDstResource;
   present.DstSubResourceIndex = Present->DstSubResourceIndex;
   present.pDXGIContext = Present->pDXGIContext;
   present.Flags = Present->Flags;
   present.FlipInterval = Present->FlipInterval;
   present.pDirtyRects = Present->pDirtyRects;
   present.DirtyRects = Present->DirtyRects;
   present.BackBufferMultiplicity = Present->BackBufferMultiplicity;
   const HRESULT hr = _Present1(&present);
   Present->BackBufferMultiplicity = present.BackBufferMultiplicity;
   return hr;
}

/* 1.6.1 表的 pfnPresentMultiplaneOverlay1：比 1.4 的结构只在尾部多 pRotationHints
 * [SDK: um/dxgiddi.h 的 DXGI1_6_1_DDI_ARG_PRESENTMULTIPLANEOVERLAY]，处理同旋转提示：写日志，其余原样交 1.4 的入口。 */
static HRESULT APIENTRY
_PresentMultiplaneOverlay1_6_1(DXGI1_6_1_DDI_ARG_PRESENTMULTIPLANEOVERLAY *Present)
{
   static unsigned rotation_log = 0;

   if (!Present) {
      return E_INVALIDARG;
   }
   if (Present->pRotationHints && obs_log_slot(&rotation_log)) {
      DebugPrintf("PresentMultiplaneOverlay1(1.6.1) #%u: plane 0 RotationHint=%u noted, "
                  "planes are presented without rotation (hDevice=%p PresentPlaneCount=%u)\n",
                  rotation_log,
                  Present->PresentPlaneCount ? (unsigned)Present->pRotationHints[0] : 0u,
                  (void *)(uintptr_t)Present->hDevice, Present->PresentPlaneCount);
   }
   DXGI_DDI_ARG_PRESENTMULTIPLANEOVERLAY1 present;
   memset(&present, 0, sizeof present);
   present.hDevice = Present->hDevice;
   present.pDXGIContext = Present->pDXGIContext;
   present.VidPnSourceId = Present->VidPnSourceId;
   present.Flags = Present->Flags;
   present.FlipInterval = Present->FlipInterval;
   present.PresentPlaneCount = Present->PresentPlaneCount;
   present.pPresentPlanes = Present->pPresentPlanes;
   return _PresentMultiplaneOverlay1(&present);
}

/* ---- DXGI 表的加锁转发 ------------------------------------------------ */

/* 本项目填的 DXGI 基础函数表成员；各版表都是这组名字的前缀。三个占位槽（1.2
 * 的 pfnGetMultiplaneOverlayFilterRange、1.3 起的 pfnReserved1/2）不列：它们收
 * void *，没有 hDevice，运行时不会调，保持 _DxgiReserved。 */
#define D3D10UMD_DXGI_TABLE(X)                                                 \
   X(pfnPresent)                                                              \
   X(pfnGetGammaCaps)                                                         \
   X(pfnSetDisplayMode)                                                       \
   X(pfnSetResourcePriority)                                                  \
   X(pfnQueryResourceResidency)                                               \
   X(pfnRotateResourceIdentities)                                             \
   X(pfnBlt)                                                                  \
   X(pfnResolveSharedResource)                                                \
   X(pfnBlt1)                                                                 \
   X(pfnOfferResources)                                                       \
   X(pfnReclaimResources)                                                     \
   X(pfnGetMultiplaneOverlayCaps)                                             \
   X(pfnCheckMultiplaneOverlaySupport)                                        \
   X(pfnGetMultiplaneOverlayGroupCaps)                                        \
   X(pfnPresentMultiplaneOverlay)                                             \
   X(pfnCheckPresentDurationSupport)                                          \
   X(pfnOfferResources1)                                                      \
   X(pfnPresent1)                                                             \
   X(pfnTrimResidencySet)                                                     \
   X(pfnCheckMultiplaneOverlayColorSpaceSupport)                              \
   X(pfnPresentMultiplaneOverlay1)                                            \
   X(pfnReclaimResources1)

namespace {

D3D10UMD_DXGI_TABLE(D3D10UMD_LOCK_MEMBER_HAS)

/* 原实现副本：DXGI 表由运行时给、每次建设备可能不同，转发要调的原实现留一份
 * 进程内副本。实现与设备无关，每版表一份，多个设备共用。副本只在第一次取这版
 * 表时填（同一个 fill 写同样的指针），之后只读，所以转发读它时不必取锁。 */
template <class Table>
Table *
DxgiInnerTable()
{
   static Table table;
   return &table;
}

template <class Table>
bool &
DxgiInnerFilled()
{
   static bool filled;
   return filled;
}

/* 设备一侧：DXGI 表项的第一个参数是结构指针，结构的首字段是 DXGI_DDI_HDEVICE
 * （UINT_PTR，取值就是设备指针）。结构指针为空时回空设备：转发按原实现走一遍
 * （不取锁），原实现自己拒绝；原实现副本是进程级的，取它不需要设备。 */
struct DxgiDeviceAccess
{
   typedef Device Dev;

   static Device *
   FromStructArg(const void *arg)
   {
      if (arg == NULL)
         return NULL;
      return CastDevice((DXGI_DDI_HDEVICE)*(const UINT_PTR *)arg);
   }

   static d3d10umd_lock::DeviceLock *
   LockOf(Device *pDevice)
   {
      return &pDevice->lock;
   }

   template <class Funcs>
   static Funcs *
   InnerOf(Device *)
   {
      return DxgiInnerTable<Funcs>();
   }

   static void
   CallAmortized(Device *pDevice)
   {
      d3d10umd_lock::CallAmortizedProcessing(pDevice);
   }
};

/* 逐项装转发；呈现入口换成“放锁后调一次分摊处理回调”的那一种。 */
template <class Access, class Funcs>
void
WrapDxgiTable(Funcs *table)
{
#define D3D10UMD_DXGI_WRAP_MEMBER(Name) D3D10UMD_LOCK_WRAP_STRUCT_MEMBER(Name)
   D3D10UMD_DXGI_TABLE(D3D10UMD_DXGI_WRAP_MEMBER)
#undef D3D10UMD_DXGI_WRAP_MEMBER
}

/* 填一版 DXGI 表并装转发：先填进程内的副本（只填一次），再整表拷到运行时给的
 * 表。装了设备锁的设备才装转发（开关关或带单线程标志时不装，表里直接是原实现，
 * 与现状逐项相同）。填与装在同一把进程锁内，并发建设备时不会看到填了一半的
 * 副本。 */
d3d10umd_lock::InitLock g_dxgi_inner_lock;

template <class Table, class Fill>
void
FillDxgiTable(Table *table, Device *pDevice, Fill fill)
{
   d3d10umd_lock::InitLockGuard guard(&g_dxgi_inner_lock);
   Table *inner = DxgiInnerTable<Table>();

   if (!DxgiInnerFilled<Table>()) {
      memset(inner, 0, sizeof *inner);
      fill(inner);
      DxgiInnerFilled<Table>() = true;
   }
   memcpy(table, inner, sizeof(Table));
   if (pDevice != NULL && pDevice->locks_installed)
      WrapDxgiTable<DxgiDeviceAccess>(table);
}

} /* namespace */

/* 各版表开头的 7 项（DXGI_DDI_BASE_FUNCTIONS）[SDK: um/dxgiddi.h] */
template <class Table>
static void
FillDxgiBase10(Table *t)
{
   t->pfnPresent = _Present;
   t->pfnGetGammaCaps = _GetGammaCaps;
   t->pfnSetDisplayMode = _SetDisplayMode;
   t->pfnSetResourcePriority = _SetResourcePriority;
   t->pfnQueryResourceResidency = _QueryResourceResidency;
   t->pfnRotateResourceIdentities = _RotateResourceIdentities;
   t->pfnBlt = _Blt;
}

/* 1.3 起各版共有的叠加、Present1 之前的项（1.3～1.6.1 的第 8～16 项与第 18 项，
 * 让出槽各版类型不同，由调用方填）[SDK: um/dxgiddi.h 的 DXGI1_3_DDI_BASE_FUNCTIONS] */
template <class Table>
static void
FillDxgiBase13Common(Table *t)
{
   FillDxgiBase10(t);
   t->pfnResolveSharedResource = _ResolveSharedResource;
   t->pfnBlt1 = _Blt1;
   t->pfnReclaimResources = _ReclaimResources;
   t->pfnGetMultiplaneOverlayCaps = _GetMultiplaneOverlayCaps;
   t->pfnGetMultiplaneOverlayGroupCaps = _GetMultiplaneOverlayGroupCaps;
   t->pfnReserved1 = _DxgiReserved;
   t->pfnPresentMultiplaneOverlay = _PresentMultiplaneOverlay;
   t->pfnReserved2 = _DxgiReserved;
   t->pfnCheckPresentDurationSupport = _CheckPresentDurationSupport;
}

/* 按运行时给的表版本（DxgiTableFor，与 WDK 的 IS_DXGI1_x_BASE_FUNCTIONS 同判）选
 * DXGI_DDI_BASE_ARGS 联合里对应的类型化指针，整张表填一次。参考
 * [参考: ref/virtio-win-mesa/src/gallium/frontends/d3d10umd/Device.cpp:1287-1340]。
 * 1.2 表的叠加四槽由 IS_DXGI_MULTIPLANE_OVERLAY_FUNCTIONS 决定运行时会不会调
 * [SDK: um/d3d10umddi.h]，运行时可能调到，都要填；1.3 起没有
 * GetMultiplaneOverlayFilterRange 与 CheckMultiplaneOverlaySupport 两项，换成
 * GetMultiplaneOverlayGroupCaps 与两个占位项。表指针为空（运行时的接口与表不匹配）
 * 时写一行原因，一项都不写。装了设备锁的设备整表再换成加锁的转发（DXGI 表与
 * 立即上下文同一把锁，dwm 也经过这张表）。返回判出的表版本。 */
d3d10umd_policy::DxgiTableVersion
FillDxgiBaseFunctions(D3D10DDIARG_CREATEDEVICE *pCreateData)
{
   const d3d10umd_policy::DxgiTableVersion table =
      d3d10umd_policy::DxgiTableFor(pCreateData->Interface, pCreateData->Version);
   DXGI_DDI_BASE_ARGS *args = &pCreateData->DXGIBaseDDI;
   Device *pDevice = CastDevice(pCreateData->hDrvDevice);
   void *ptr = NULL;

   switch (table) {
   case d3d10umd_policy::DXGI_TABLE_1_6_1: {
      DXGI1_6_1_DDI_BASE_FUNCTIONS *t = args->pDXGIDDIBaseFunctions6_1;
      ptr = t;
      if (t) {
         FillDxgiTable(t, pDevice, [](DXGI1_6_1_DDI_BASE_FUNCTIONS *inner) {
            FillDxgiBase13Common(inner);
            inner->pfnOfferResources1 = _OfferResources1;
            inner->pfnPresent1 = _Present1_6_1;
            inner->pfnTrimResidencySet = _TrimResidencySet;
            inner->pfnCheckMultiplaneOverlayColorSpaceSupport =
               _CheckMultiplaneOverlayColorSpaceSupport;
            inner->pfnPresentMultiplaneOverlay1 = _PresentMultiplaneOverlay1_6_1;
            inner->pfnReclaimResources1 = _ReclaimResources1;
         });
      }
      break;
   }
   case d3d10umd_policy::DXGI_TABLE_1_5: {
      DXGI1_5_DDI_BASE_FUNCTIONS *t = args->pDXGIDDIBaseFunctions6;
      ptr = t;
      if (t) {
         FillDxgiTable(t, pDevice, [](DXGI1_5_DDI_BASE_FUNCTIONS *inner) {
            FillDxgiBase13Common(inner);
            inner->pfnOfferResources1 = _OfferResources1;
            inner->pfnPresent1 = _Present1;
            inner->pfnTrimResidencySet = _TrimResidencySet;
            inner->pfnCheckMultiplaneOverlayColorSpaceSupport =
               _CheckMultiplaneOverlayColorSpaceSupport;
            inner->pfnPresentMultiplaneOverlay1 = _PresentMultiplaneOverlay1;
            inner->pfnReclaimResources1 = _ReclaimResources1;
         });
      }
      break;
   }
   case d3d10umd_policy::DXGI_TABLE_1_4: {
      DXGI1_4_DDI_BASE_FUNCTIONS *t = args->pDXGIDDIBaseFunctions5;
      ptr = t;
      if (t) {
         FillDxgiTable(t, pDevice, [](DXGI1_4_DDI_BASE_FUNCTIONS *inner) {
            FillDxgiBase13Common(inner);
            inner->pfnOfferResources = _OfferResources;
            inner->pfnPresent1 = _Present1;
            inner->pfnTrimResidencySet = _TrimResidencySet;
            inner->pfnCheckMultiplaneOverlayColorSpaceSupport =
               _CheckMultiplaneOverlayColorSpaceSupport;
            inner->pfnPresentMultiplaneOverlay1 = _PresentMultiplaneOverlay1;
         });
      }
      break;
   }
   case d3d10umd_policy::DXGI_TABLE_1_3: {
      DXGI1_3_DDI_BASE_FUNCTIONS *t = args->pDXGIDDIBaseFunctions4;
      ptr = t;
      if (t) {
         FillDxgiTable(t, pDevice, [](DXGI1_3_DDI_BASE_FUNCTIONS *inner) {
            FillDxgiBase13Common(inner);
            inner->pfnOfferResources = _OfferResources;
            inner->pfnPresent1 = _Present1;
         });
      }
      break;
   }
   case d3d10umd_policy::DXGI_TABLE_1_2: {
      DXGI1_2_DDI_BASE_FUNCTIONS *t = args->pDXGIDDIBaseFunctions3;
      ptr = t;
      if (t) {
         FillDxgiTable(t, pDevice, [](DXGI1_2_DDI_BASE_FUNCTIONS *inner) {
            FillDxgiBase10(inner);
            inner->pfnResolveSharedResource = _ResolveSharedResource;
            inner->pfnBlt1 = _Blt1;
            inner->pfnOfferResources = _OfferResources;
            inner->pfnReclaimResources = _ReclaimResources;
            inner->pfnGetMultiplaneOverlayCaps = _GetMultiplaneOverlayCaps;
            inner->pfnGetMultiplaneOverlayFilterRange = _DxgiReserved;
            inner->pfnCheckMultiplaneOverlaySupport = _CheckMultiplaneOverlaySupport;
            inner->pfnPresentMultiplaneOverlay = _PresentMultiplaneOverlay;
         });
      }
      break;
   }
   case d3d10umd_policy::DXGI_TABLE_1_1: {
      DXGI1_1_DDI_BASE_FUNCTIONS *t = args->pDXGIDDIBaseFunctions2;
      ptr = t;
      if (t) {
         FillDxgiTable(t, pDevice, [](DXGI1_1_DDI_BASE_FUNCTIONS *inner) {
            FillDxgiBase10(inner);
            inner->pfnResolveSharedResource = _ResolveSharedResource;
         });
      }
      break;
   }
   case d3d10umd_policy::DXGI_TABLE_1_0: {
      DXGI_DDI_BASE_FUNCTIONS *t = args->pDXGIDDIBaseFunctions;
      ptr = t;
      if (t) {
         FillDxgiTable(t, pDevice, [](DXGI_DDI_BASE_FUNCTIONS *inner) {
            FillDxgiBase10(inner);
         });
      }
      break;
   }
   }

   if (!ptr) {
      DebugPrintf("FillDxgiBaseFunctions: REJECT table=%s Interface=0x%08x Version=0x%08x: "
                  "the runtime gave no table pointer for this version, nothing was filled\n",
                  d3d10umd_policy::DxgiTableName(table), pCreateData->Interface,
                  pCreateData->Version);
   } else {
      DebugPrintf("FillDxgiBaseFunctions: DXGI base table %s (Interface=0x%08x "
                  "Version=0x%08x)\n", d3d10umd_policy::DxgiTableName(table),
                  pCreateData->Interface, pCreateData->Version);
   }
   return table;
}
