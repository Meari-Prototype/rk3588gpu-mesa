/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * MpoKernel.h --
 *    多平面叠加的内核查询（D3D11 与 D3D9 两个前端共用）。
 *
 *    一、做什么
 *    D3D11 一侧的三叠加入口在 DxgiFns.cpp，D3D9 一侧的同类入口在 D3D9Mpo.cpp；
 *    两边要的是同一组内核回答：适配器的每源能力、逐平面的第 3 版核对。取回答的
 *    现场代码在本文件，判定与折算在 MpoPresent.h 与 pan_wddm_display.h。
 *
 *    二、取回答的写法
 *    这几个入口在 gdi32 里，按名字动态取（软件档把 D3DKMT.cpp 的桩链进来，静态
 *    引用会落到桩上；动态取也能在没有这些导出的系统上退回"不支持"）。缺哪个导出
 *    就写哪个的名字，不只写两个叠加入口。
 *    适配器选择：UMD 内取不到本设备 LUID（回调传输建的 kmod dev 把 hAdapter、
 *    hDevice 留 0），要问的适配器由 kmod 的 pan_wddm_kmod_find_display_adapter 给出：
 *    按本驱动的识别（类型查询与 'QKGR' 私有应答，KMT 传输按名字从 gdi32 取查询
 *    入口，不落到本库 D3DKMT.cpp 的同名桩上）取带显示源的那一台，间接显示设备与
 *    别家的适配器不取；D3D12 用户态驱动用同一个入口。适配器用
 *    D3DKMTOpenAdapterFromLuid 打开；核对另建一个 KMT 设备（D3DKMTCreateDevice），
 *    用完就拆。每次调用各开一次：适配器重启后旧句柄会失效，缓存反而要判失效。
 *    核对用的 KMT 设备与平面交的分配句柄不同源（分属两次建）：内核按 hDevice 认
 *    分配的归属。运行时那个 KMT 设备句柄在 UMD 内取不到——回调传输建的 kmod dev
 *    把 hAdapter、hDevice 恒留 0（pan_wddm_kmod.h 的 pan_wddm_kmod_dev_create_from_rt），
 *    所以"改用运行时设备句柄核对"这条路走不通。
 *    UMD 手里也只有分配句柄（hAllocation），没有资源句柄：kmod 只在带 CreateResource
 *    的建法（可共享分配）上收 ca.hResource（pan_wddm_kmod.c 的 wbo->h_kmt_resource），
 *    普通分配没有资源句柄可交。核对时按分配句柄交给内核，内核不认就回
 *    STATUS_INVALID_HANDLE（0xC0000008），由 MpoKernelCheck3 写一行带原值的日志
 *    （MpoPresent.h 的 CheckNtName）；开发板以这一行为准。
 *
 *    三、失败怎么报
 *    取不到回答时三个入口返回 false，*why 写原因（进程内静态串或调用点的缓冲区，
 *    由调用点持有），*nt 写内核的失败码，调用点写日志。原因只写一次，限频的计数
 *    器在调用点。
 * 文档：D3D-PRES-MPO
 */

#ifndef D3D10UMD_MPO_KERNEL_H
#define D3D10UMD_MPO_KERNEL_H

#include "DriverIncludes.h"
#include "MpoPresent.h"

/* 平台头只取 DriverIncludes.h，不取 DxgiFns.h：D3D9 一侧包含本头时
 * D3D9Private.h 已把 D3D_UMD_INTERFACE_VERSION 定在 WDDM1_3，而 DxgiFns.h 声明
 * 1.4/1.5 表的 DXGI 入口，那些结构在低于 WDDM2_0 的档里不存在。本头的声明
 * 不需要 DxgiFns.h 的任何内容。 */

/* gdi32 里多平面叠加的两个入口与打开适配器要用的几个入口。取一次，进程内共用。 */
struct MpoKmtFns
{
   PFND3DKMT_OPENADAPTERFROMLUID open_adapter;
   PFND3DKMT_CREATEDEVICE create_device;
   PFND3DKMT_DESTROYDEVICE destroy_device;
   PFND3DKMT_CLOSEADAPTER close_adapter;
   PFND3DKMT_GETMULTIPLANEOVERLAYCAPS get_caps;
   PFND3DKMT_CHECKMULTIPLANEOVERLAYSUPPORT3 check3;
};

/* 取函数表。返回 false = 缺导出，*missing 写缺的那个名字（一次性初始化本身失败时
 * 写 "(InitOnceExecuteOnce failed)"）。第一次调用取，之后进程内共用；几个线程同时
 * 第一次调用时只取一次，后到的线程等取完再读，可以从任意线程调用。 */
bool
MpoKmtFnsResolve(MpoKmtFns *out, const char **missing);

/* 内核的每源能力。返回 false = 取不到，*why 写原因、*nt 写失败码。
 * max_yuv_planes 收 D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS 的 MaxYUVPlanes：它不在
 * pan_wddm_mpo_kernel_caps 里（D3D12 用户态驱动不用这一项，结构体保持原样），
 * 由这里单独交出。 */
bool
MpoKernelCaps(const MpoKmtFns &fns, D3DDDI_VIDEO_PRESENT_SOURCE_ID source,
              d3d10umd_mpo::KernelCaps *caps, unsigned *max_yuv_planes,
              const char **why, NTSTATUS *nt);

/* 第 3 版核对：planes 是已换成内核属性的平面指针表（每项带 hResource 与
 * pPlaneAttributes），source 是本源的 VidPnSourceId，由这里填进每个平面。
 * 返回 false = 没问成（打开适配器或建设备失败），*why 写原因、*nt 写失败码；
 * 返回 true 时 *supported 是内核的 Supported（原样），*failing_plane 与
 * *try_again 是内核的第一个不受支持平面与重试位，*nt 是内核调用本身的失败码。
 * 与开关合成最终答案由调用点用 d3d10umd_mpo::CheckSupportedFor 做。 */
bool
MpoKernelCheck3(const MpoKmtFns &fns, D3DDDI_VIDEO_PRESENT_SOURCE_ID source,
                D3DKMT_CHECK_MULTIPLANE_OVERLAY_PLANE3 **planes,
                unsigned plane_count, bool *supported, unsigned *failing_plane,
                unsigned *try_again, const char **why, NTSTATUS *nt);

#endif /* D3D10UMD_MPO_KERNEL_H */
