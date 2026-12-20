/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * MpoKernel.cpp --
 *    多平面叠加的内核查询（D3D11 与 D3D9 两个前端共用）。
 *
 *    一、范围
 *    取 gdi32 的几个入口、选本驱动的显示适配器、按显示源取每源能力、按平面表做
 *    第 3 版核对。入口的判定次序、能力折算与呈现清单不在本文件：那些在
 *    MpoPresent.h（PC 单测 MpoPresent_test.cpp）与 pan_wddm_display.h。
 *
 *    二、调用约定
 *    MpoKernelCaps 与 MpoKernelCheck3 都收调用点取好的函数表（MpoKmtFnsResolve），
 *    各自开一次适配器、核对再建一个 KMT 设备，用完就拆。失败原因的写法见 MpoKernel.h。
 * 文档：D3D-PRES-MPO
 */

#include "MpoKernel.h"

/* 观测日志限频（与 DxgiFns.cpp 的同名局部函数同一口径）：本文件只有取适配器一处
 * 写采样行，计数器的初值在调用点。 */
static bool
obs_log_slot(unsigned *counter)
{
   return d3d10umd_log_slot(counter) != 0;
}

/* 六个导出与缺的那个名字。只由 MpoKmtFnsResolveOnce 写，写完才对其它线程可见
 * （InitOnceExecuteOnce 保证）。D3D11 与 D3D9 两个前端、同一进程里的几个设备都
 * 调本函数，各设备的锁互不相干，几个线程可能同时第一次进来；不能用普通的静态
 * 标志判"取过没有"：一个线程置了标志而函数表还没写完时，另一个线程会读到空表或
 * 半张表。 */
static MpoKmtFns mpo_kmt_fns;
static const char *mpo_kmt_missing;
static INIT_ONCE mpo_kmt_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK
MpoKmtFnsResolveOnce(PINIT_ONCE once, PVOID param, PVOID *context)
{
   HMODULE gdi = GetModuleHandleA("gdi32.dll");

   (void)once;
   (void)param;
   (void)context;
   if (!gdi)
      gdi = LoadLibraryA("gdi32.dll");
   memset(&mpo_kmt_fns, 0, sizeof mpo_kmt_fns);
   if (gdi) {
      mpo_kmt_fns.open_adapter = (PFND3DKMT_OPENADAPTERFROMLUID)(void *)
         GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid");
      mpo_kmt_fns.create_device = (PFND3DKMT_CREATEDEVICE)(void *)
         GetProcAddress(gdi, "D3DKMTCreateDevice");
      mpo_kmt_fns.destroy_device = (PFND3DKMT_DESTROYDEVICE)(void *)
         GetProcAddress(gdi, "D3DKMTDestroyDevice");
      mpo_kmt_fns.close_adapter = (PFND3DKMT_CLOSEADAPTER)(void *)
         GetProcAddress(gdi, "D3DKMTCloseAdapter");
      mpo_kmt_fns.get_caps = (PFND3DKMT_GETMULTIPLANEOVERLAYCAPS)(void *)
         GetProcAddress(gdi, "D3DKMTGetMultiPlaneOverlayCaps");
      mpo_kmt_fns.check3 = (PFND3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT3)(void *)
         GetProcAddress(gdi, "D3DKMTCheckMultiPlaneOverlaySupport3");
   }
   /* 缺的那个写名字：缺的可能是打开适配器或建设备的入口，不只两个叠加入口 */
   if (!mpo_kmt_fns.open_adapter)
      mpo_kmt_missing = "D3DKMTOpenAdapterFromLuid";
   else if (!mpo_kmt_fns.create_device)
      mpo_kmt_missing = "D3DKMTCreateDevice";
   else if (!mpo_kmt_fns.destroy_device)
      mpo_kmt_missing = "D3DKMTDestroyDevice";
   else if (!mpo_kmt_fns.close_adapter)
      mpo_kmt_missing = "D3DKMTCloseAdapter";
   else if (!mpo_kmt_fns.get_caps)
      mpo_kmt_missing = "D3DKMTGetMultiPlaneOverlayCaps";
   else if (!mpo_kmt_fns.check3)
      mpo_kmt_missing = "D3DKMTCheckMultiPlaneOverlaySupport3";
   if (mpo_kmt_missing) {
      DebugPrintf("mpo kernel: gdi32 export %s is missing (gdi32=%p); overlay caps "
                  "report 0 planes and checks report unsupported\n",
                  mpo_kmt_missing, (void *)gdi);
   }
   /* 缺导出也算初始化完成：之后每次都回同一个缺的名字，不再重取 */
   return TRUE;
}

/* 每进程只取一次；几个线程同时第一次调用时由 InitOnceExecuteOnce 串行，后到的
 * 线程等第一个取完再读函数表。 */
bool
MpoKmtFnsResolve(MpoKmtFns *out, const char **missing)
{
   if (!InitOnceExecuteOnce(&mpo_kmt_once, MpoKmtFnsResolveOnce, NULL, NULL)) {
      if (out)
         memset(out, 0, sizeof *out);
      if (missing)
         *missing = "(InitOnceExecuteOnce failed)";
      return false;
   }
   if (out)
      *out = mpo_kmt_fns;
   if (missing)
      *missing = mpo_kmt_missing;
   return mpo_kmt_missing == NULL;
}

/* 多平面叠加要问的显示适配器：kmod 的找显示适配器入口（panfrost 构建里有真实现，
 * 纯软件构建靠 /alternatename 落到下面的空实现，回"枚举失败"）。声明照
 * pan_wddm_kmod.h 写，不引 kmod 的 C 头（同本文件对 kmod 其它入口的写法）。 */
extern "C" int pan_wddm_kmod_find_display_adapter(uint64_t *luid,
                                                   unsigned *num_sources);
extern "C" int
d3d10umd_no_find_display_adapter(uint64_t *luid, unsigned *num_sources)
{
   (void)luid;
   (void)num_sources;
   return -1;
}
#pragma comment(linker, "/alternatename:pan_wddm_kmod_find_display_adapter=d3d10umd_no_find_display_adapter")

/* 取要问的适配器。返回 false = 找不到（*why 写原因；枚举与逐台识别的原因由 kmod
 * 写在它自己的日志行里）。 */
static bool
MpoKmtPickAdapter(LUID *luid, const char **why, NTSTATUS *nt)
{
   uint64_t id = 0;
   unsigned num_sources = 0;
   static unsigned pick_log = 0;
   const int ret = pan_wddm_kmod_find_display_adapter(&id, &num_sources);

   *nt = 0;
   if (ret != 0) {
      *why = ret == -1 ? "the kmod adapter enumeration failed (or this build has no kmod)"
                       : "kmod found no display adapter of this driver (ours, with "
                         "NumOfSources > 0)";
      return false;
   }
   luid->LowPart = (DWORD)(id & 0xffffffffu);
   luid->HighPart = (LONG)(uint32_t)(id >> 32);
   if (obs_log_slot(&pick_log)) {
      DebugPrintf("mpo kernel: display adapter luid=%08lx:%08lx NumOfSources=%u "
                  "(kmod pan_wddm_kmod_find_display_adapter)\n",
                  (unsigned long)(uint32_t)luid->HighPart,
                  (unsigned long)luid->LowPart, num_sources);
   }
   return true;
}

/* 打开适配器与（可选）建一个 KMT 设备。核对要用设备句柄，能力只用适配器。 */
struct MpoKmtSession
{
   D3DKMT_HANDLE h_adapter;
   D3DKMT_HANDLE h_device;
   LUID luid;
};

static bool
MpoKmtBegin(const MpoKmtFns &fns, bool with_device, MpoKmtSession *s,
            const char **why, NTSTATUS *nt)
{
   D3DKMT_OPENADAPTERFROMLUID o;

   memset(s, 0, sizeof *s);
   *nt = 0;
   if (!MpoKmtPickAdapter(&s->luid, why, nt))
      return false;

   memset(&o, 0, sizeof o);
   o.AdapterLuid = s->luid;
   *nt = fns.open_adapter(&o);
   if (*nt != 0) {
      *why = "D3DKMTOpenAdapterFromLuid failed";
      return false;
   }
   s->h_adapter = o.hAdapter;

   if (with_device) {
      D3DKMT_CREATEDEVICE c;

      memset(&c, 0, sizeof c);
      c.hAdapter = s->h_adapter;
      *nt = fns.create_device(&c);
      if (*nt != 0) {
         *why = "D3DKMTCreateDevice failed";
         D3DKMT_CLOSEADAPTER close;
         close.hAdapter = s->h_adapter;
         fns.close_adapter(&close);
         s->h_adapter = 0;
         return false;
      }
      s->h_device = c.hDevice;
   }
   return true;
}

static void
MpoKmtEnd(const MpoKmtFns &fns, MpoKmtSession *s)
{
   if (s->h_device) {
      D3DKMT_DESTROYDEVICE d;
      memset(&d, 0, sizeof d);
      d.hDevice = s->h_device;
      fns.destroy_device(&d);
      s->h_device = 0;
   }
   if (s->h_adapter) {
      D3DKMT_CLOSEADAPTER c;
      memset(&c, 0, sizeof c);
      c.hAdapter = s->h_adapter;
      fns.close_adapter(&c);
      s->h_adapter = 0;
   }
}

/* 内核的每源能力。返回 false = 取不到，*why 写原因、*nt 写失败码。
 * max_yuv_planes 收 D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS 的 MaxYUVPlanes：它不在
 * pan_wddm_mpo_kernel_caps 里（D3D12 用户态驱动不用这一项，结构体保持原样），
 * 由这里单独交出。 */
bool
MpoKernelCaps(const MpoKmtFns &fns, D3DDDI_VIDEO_PRESENT_SOURCE_ID source,
              d3d10umd_mpo::KernelCaps *caps, unsigned *max_yuv_planes,
              const char **why, NTSTATUS *nt)
{
   MpoKmtSession s;
   D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS q;

   memset(caps, 0, sizeof *caps);
   if (max_yuv_planes) {
      *max_yuv_planes = 0;
   }
   if (!MpoKmtBegin(fns, false, &s, why, nt))
      return false;

   memset(&q, 0, sizeof q);
   q.hAdapter = s.h_adapter;
   q.VidPnSourceId = source;
   *nt = fns.get_caps(&q);
   MpoKmtEnd(fns, &s);
   if (*nt != 0) {
      *why = "D3DKMTGetMultiPlaneOverlayCaps failed";
      return false;
   }

   caps->call_ok = true;
   caps->max_planes = q.MaxPlanes;
   caps->max_rgb_planes = q.MaxRGBPlanes;
   caps->overlay_caps = q.OverlayCaps.Value;
   caps->max_stretch_factor = q.MaxStretchFactor;
   caps->max_shrink_factor = q.MaxShrinkFactor;
   if (max_yuv_planes) {
      *max_yuv_planes = q.MaxYUVPlanes;
   }
   return true;
}

/* 第 3 版核对。平面表由调用点换好属性；这里填每个平面的 VidPnSourceId、建设备、
 * 交表、拆设备，把内核的答案原样交回（Supported、FailingPlane、TryAgain）以及调用
 * 本身的 NTSTATUS。与开关合成最终答案由调用点做（d3d10umd_mpo::CheckSupportedFor）。 */
bool
MpoKernelCheck3(const MpoKmtFns &fns, D3DDDI_VIDEO_PRESENT_SOURCE_ID source,
                D3DKMT_CHECK_MULTIPLANE_OVERLAY_PLANE3 **planes,
                unsigned plane_count, bool *supported, unsigned *failing_plane,
                unsigned *try_again, const char **why, NTSTATUS *nt)
{
   MpoKmtSession s;
   D3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT3 ask;

   *supported = false;
   *failing_plane = 0;
   *try_again = 0;
   *nt = 0;
   for (unsigned i = 0; i < plane_count; i++) {
      planes[i]->VidPnSourceId = source;
   }
   if (!MpoKmtBegin(fns, true, &s, why, nt)) {
      /* 原因由 MpoKmtBegin 写 */
      return false;
   }

   memset(&ask, 0, sizeof ask);
   ask.hAdapter = s.h_adapter;
   ask.hDevice = s.h_device;
   ask.PlaneCount = plane_count;
   ask.ppOverlayPlanes = planes;
   ask.PostCompositionCount = 0;
   ask.ppPostComposition = NULL;
   *nt = fns.check3(&ask);
   /* 调用本身失败时单独写一行：原值、短名与该看什么，上板只读这一行就够
    * （调用点那一行只带 nt 的十六进制值，没有句柄与原因）。句柄类的失败要能
    * 与"平面属性不合"分开：后者是 nt=0 加内核的 Supported=FALSE 与
    * FailingPlane（见 MpoPresent.h 的 CheckNtName）。 */
   if (*nt != 0) {
      static unsigned fail_log = 0;
      if (obs_log_slot(&fail_log)) {
         DebugPrintf("mpo kernel: CheckMultiPlaneOverlaySupport3 nt=0x%08lx %s "
                     "source=%u planes=%u kmt_hDevice=0x%x plane0_hResource=0x%lx: "
                     "%s\n",
                     (unsigned long)*nt,
                     d3d10umd_mpo::CheckNtName((unsigned long)*nt), (unsigned)source,
                     plane_count, (unsigned)s.h_device,
                     (unsigned long)(plane_count ? planes[0]->hResource : 0),
                     d3d10umd_mpo::CheckNtHint((unsigned long)*nt));
      }
   }
   MpoKmtEnd(fns, &s);

   *supported = ask.Supported != FALSE;
   *failing_plane = ask.ReturnInfo.FailingPlane;
   *try_again = ask.ReturnInfo.TryAgain;
   return true;
}
