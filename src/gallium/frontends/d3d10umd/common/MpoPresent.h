/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * MpoPresent.h --
 *    DXGI 1.2 三个多平面叠加入口的纯逻辑（PC 单测
 *    MpoPresent_test.cpp，不依赖 windows.h / D3D / gallium）。
 * 文档：D3D-PRES-MPO
 *
 *    一、做什么
 *    DXGI 1.2 表的 pfnGetMultiplaneOverlayCaps、pfnCheckMultiplaneOverlaySupport
 *    与 pfnPresentMultiplaneOverlay 的现场代码在 DxgiFns.cpp；本文件放三样能在电脑
 *    上直接测的东西：开关判定、内核能力到 DXGI 能力的折算、平面属性与呈现清单的
 *    换算。D3DKMT 的调用与资源解析留在 DxgiFns.cpp。
 *
 *    二、开关（UmdPolicy.h 的每进程开关 MPO_SWITCH：环境变量 → 适配器键 →
 *    旧固定路径 → DLL 同目录，任一处关即关；每进程第一次需要时读一次，开与关
 *    都记一行）
 *      环境变量 RK_UMD_MPO 恰好为 "0"       关（RK_UMD_MPO=1 等同缺省）
 *      适配器键的 REG_DWORD RK_UMD_MPO=1    关
 *      C:\rock5t\rk_umd_mpo_off.txt          关
 *      DLL 同目录的 rk_umd_mpo_off.txt      关
 *    缺省开。开着不等于能用：能不能用还要看内核的回答（第 4 节）——内核的多平面
 *    开关 `Mpo` 缺省 0，那时内核报 1 个平面（只有桌面）、核对只放行单平面；本模块
 *    照内核的答案转，两个以上叠加不会发生。
 *    开关关时三个入口与不支持多平面叠加的驱动相同：能力报 0 个平面、核对回
 *    不支持、呈现返回 DXGI_DDI_ERR_UNSUPPORTED。
 *
 *    三、能力（pfnGetMultiplaneOverlayCaps）
 *    只有两处都满足时才有平面：开关开着，且内核的 D3DKMTGetMultiPlaneOverlayCaps
 *    答成（NTSTATUS == 0）。满足时报 MaxPlanes，上限 8（D3DKMT 的平面上限
 *    [SDK: shared/d3dkmthk.h 的 D3DKMT_MAX_MULTIPLANE_OVERLAY_PLANES]）。内核的
 *    MaxYUVPlanes 大于 0 时报 2 个能力组（组 0 是 RGB 平面、组 1 是 YUV 平面），
 *    否则报 1 组。内核答的 MaxPlanes 或 MaxRGBPlanes 为 0 时报 0 个平面；其余情况
 *    报 0 个平面，原因由调用点写（内核没答成时带 NTSTATUS）。
 *    组能力（pfnGetMultiplaneOverlayGroupCaps）与能力用同一次内核查询：组 0 的平
 *    面数是 min(MaxRGBPlanes, 8)，组 1 的是 min(MaxYUVPlanes, 8)；两个倍率取内核
 *    原值，能力位由 D3DKMT_MULTIPLANE_OVERLAY_CAPS 按位换成
 *    DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS 并按组加 RGB 或 YUV（内核报 0x54 时
 *    组 0 为 0xA2、组 1 为 0xE2），内核没报 StretchYUV 时组 1 报不出拉伸、放大倍率
 *    为 1.0 [SDK: shared/d3dkmthk.h 的 D3DKMT_MULTIPLANE_OVERLAY_CAPS；SDK:
 *    um/dxgiddi.h 的 DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS]；组号越界
 *    或没有能力组时五项为 0。折算规则与 D3D12 用户态驱动共用（pan_wddm_display.h）。
 *
 *    四、核对（pfnCheckMultiplaneOverlaySupport）
 *    按内核 D3DKMTCheckMultiPlaneOverlaySupport3 的 Supported 回；取不到（导出
 *    缺失、打开适配器或建设备失败、调用失败）回不支持并写原因。内核的
 *    FailingPlane 也写进日志：那是第一个不受支持的平面（0 起）。
 *
 *    五、呈现（pfnPresentMultiplaneOverlay）
 *    每平面一个分配句柄，顺序与 pPresentPlanes 相同；没开着的平面给 0。任一个
 *    开着的平面没有 KMT 分配句柄或子资源号不是 0，就整次拒绝，一笔都不交——与
 *    内核多平面翻页"任一平面不合整次拒绝"同一口径。
 *    层号不判，也不按层号重排：回调结构只有分配数组、没有层号 [SDK: um/dxgiddi.h
 *    的 DXGIDDICB_PRESENT_MULTIPLANE_OVERLAY]，运行时按数组下标把 AllocationInfo[i] 配返回 pPresentPlanes[i]，层号由
 *    运行时取自平面表交给内核（D3DKMT_MULTIPLANE_OVERLAY 带 LayerIndex [SDK:
 *    shared/d3dkmthk.h]）（按下标配对）[推断]。平面表可以只提要换的层、也
 *    可以不按层号排：dwm 只换叠加层时平面表只有一项、层号 1（开发板实测）。这种
 *    呈现返回失败时 dwm 判硬件设备不可用，退出独立翻转、拆掉设备重建，重建期间屏上
 *    是清零的主表面（开发板实测）。层号是否越界、是否重复由内核的多平面翻页判。
 *    YUV 平面的颜色空间随清单记下：1.2 的平面属性只带 YCbCrFlags，换算
 *    不出颜色空间的整次拒绝。
 *
 *    六、格式能力位
 *    11.x 设备的 CheckFormatSupport 另报 D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY
 *    （0x8000，运行时折成 D3D11_FORMAT_SUPPORT2_MULTIPLANE_OVERLAY）[SDK:
 *    um/d3d10umddi.h；um/d3d11.h]。对 B8G8R8A8、B8G8R8X8、R8G8B8A8 三族的成员与
 *    视频格式 NV12、YUY2 报：VOP2 的 RGB 叠加窗口只收线性 RGB，Esmart 叠加窗口能扫
 *    这两种线性 YUV。这一位说的是格式本身，能不能用仍由能力与核对按内核回答。
 *    NV12、YUY2 的这一位或在视频格式能力位上（Device.cpp 的视频格式分支在返回前
 *    加），与 RGB 格式走同一判定（OverlayFormatSupportBit）。D3D11 运行时只在格式
 *    带这一位时把 BIND_DECODER 纹理建成共享的，DXGI 的解码交换链要把它交给 dwm；
 *    IDXGIOutput3::CheckOverlaySupport 也取这一位。
 *
 *    七、叠加颜色空间
 *    1.4 表的 pfnCheckMultiplaneOverlayColorSpaceSupport 按同一张收下集合回答
 *    （pan_wddm_display.h 的 pan_wddm_mpo_overlay_color_space_ok）：RGB 三族收 0 与
 *    12，NV12 与 YUY2 收 5、6、7、8、13、16，其余格式或取值返回 Supported=FALSE。
 *    这一入口只说平面能不能用这个颜色空间，本次输出是 SDR 还是 HDR 由内核按当前
 *    输出判。核对与呈现两侧对 1.2 的平面属性走同一处：RGB 平面的颜色空间写 0
 *    （RGB_FULL_G22_NONE_P709），NV12、YUY2 平面按 YCbCrFlags 换成颜色空间（限幅加
 *    BT.709 是 8、限幅是 6、BT.709 是 9、都不带是 7），带 xvYCC 或未定义的位时换算
 *    不出颜色空间，核对整次返回 Supported=FALSE、呈现整次回
 *    DXGI_DDI_ERR_UNSUPPORTED；1.4 的平面带颜色空间，给了就原样用。内核的多平面
 *    翻页只收分配句柄，颜色空间随日志记下，供与系统送去的标志对照。
 */

#ifndef D3D10UMD_MPO_PRESENT_H
#define D3D10UMD_MPO_PRESENT_H

#include "UmdPolicy.h"

namespace d3d10umd_mpo {

/* 开关文件与变量 */
#define D3D10UMD_MPO_SWITCH_ENV "RK_UMD_MPO"
#define D3D10UMD_MPO_OFF_SWITCH_PATH "C:\\rock5t\\rk_umd_mpo_off.txt"
#define D3D10UMD_MPO_OFF_SWITCH_NAME "rk_umd_mpo_off.txt"

/* 关闭开关：缺省开，环境变量写 "0"、适配器键 RK_UMD_MPO=1 或两处文件任一在即关。
 * 判定与读取同 GPU 交帧的关闭开关（UmdPolicy.h 的 EvaluateProcessSwitch，
 * DxgiFns.cpp 的 ReadProcessSwitch）。 */
static const d3d10umd_policy::ProcessSwitchSpec MPO_SWITCH = {
   "mpo", D3D10UMD_MPO_SWITCH_ENV, '0', D3D10UMD_MPO_OFF_SWITCH_PATH,
   L"RK_UMD_MPO", D3D10UMD_MPO_OFF_SWITCH_NAME, true,
};

/* ---- 能力折算 ------------------------------------------- */

/* 能力与组能力的折算是与 D3D12 用户态驱动共用的显示规则，写在
 * pan_wddm_display.h（经 UmdPolicy.h、AfbcPrimary.h 包含），这里只给名字空间里的
 * 别名与开关一层。 */

/* 平面数上限：D3DKMT_MAX_MULTIPLANE_OVERLAY_PLANES [SDK: shared/d3dkmthk.h] */
enum { MAX_PLANES = PAN_WDDM_MPO_MAX_PLANES };

/* 内核 D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS 里折算用到的字段
 * [SDK: shared/d3dkmthk.h]。call_ok = NTSTATUS == 0。 */
typedef struct pan_wddm_mpo_kernel_caps KernelCaps;

/* DXGI_DDI_MULTIPLANE_OVERLAY_CAPS 的两个字段 [SDK: um/dxgiddi.h] */
typedef struct pan_wddm_mpo_caps Caps;

/* DXGI_DDI_MULTIPLANE_OVERLAY_GROUP_CAPS 的五个字段 [SDK: um/dxgiddi.h] */
typedef struct pan_wddm_mpo_group_caps GroupCaps;

/* 能力：开关关时报 0 个平面，开着时按 pan_wddm_mpo_caps_for_yuv（报 MaxPlanes，
 * 上限 8；MaxYUVPlanes 大于 0 时报 2 个能力组；内核没答成或平面数为 0 时 0 组）。
 * max_yuv_planes 是内核 D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS 的 MaxYUVPlanes，
 * 不在 KernelCaps 里（D3D12 用户态驱动不用它，结构体保持原样）。 */
inline Caps
CapsFor(bool switch_on, const KernelCaps &kernel, unsigned max_yuv_planes)
{
   const Caps none = { 0, 0 };

   return switch_on ? pan_wddm_mpo_caps_for_yuv(&kernel, max_yuv_planes) : none;
}

/* 组能力：开关关时没有能力组；开着时按 pan_wddm_mpo_group_caps_for_yuv（组 0 是
 * RGB 平面、组 1 是 YUV 平面，倍率取内核原值，能力位按位换成 DXGI 的位并按组加
 * RGB 或 YUV）。 */
inline enum pan_wddm_mpo_group_result
GroupCapsFor(bool switch_on, const KernelCaps &kernel, unsigned max_yuv_planes,
             unsigned group_index, GroupCaps *out)
{
   const KernelCaps none = KernelCaps();

   return pan_wddm_mpo_group_caps_for_yuv(switch_on ? &kernel : &none,
                                          switch_on ? max_yuv_planes : 0u,
                                          group_index, out);
}

inline bool
CapsUsable(const Caps &caps)
{
   return caps.max_planes > 0;
}

/* ---- 格式能力位 ----------------------------------------- */

/* DXGI 格式值写死，Device.cpp 用 static_assert 与 SDK 的 DXGI_FORMAT 同判 */
enum : unsigned {
   DXGI_FMT_R8G8B8A8_TYPELESS = 27,
   DXGI_FMT_R8G8B8A8_UNORM = 28,
   DXGI_FMT_R8G8B8A8_UNORM_SRGB = 29,
   DXGI_FMT_B8G8R8A8_UNORM = 87,
   DXGI_FMT_B8G8R8X8_UNORM = 88,
   DXGI_FMT_B8G8R8A8_TYPELESS = 90,
   DXGI_FMT_B8G8R8A8_UNORM_SRGB = 91,
   DXGI_FMT_B8G8R8X8_TYPELESS = 92,
   DXGI_FMT_B8G8R8X8_UNORM_SRGB = 93,
   /* 视频格式：NV12 与 YUY2 报叠加位，P010 与 AYUV 不报 */
   DXGI_FMT_AYUV = PAN_WDDM_DXGI_AYUV,
   DXGI_FMT_NV12 = PAN_WDDM_DXGI_NV12,
   DXGI_FMT_P010 = PAN_WDDM_DXGI_P010,
   DXGI_FMT_YUY2 = PAN_WDDM_DXGI_YUY2,
};

/* D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY，0x00008000 "format supports multi
 * plane overlay" [SDK: um/d3d10umddi.h] */
enum : unsigned { FORMAT_SUPPORT_MULTIPLANE_OVERLAY = 0x00008000 };

/* 三族的全部成员（TYPELESS、UNORM、SRGB）与 NV12、YUY2 都报，P010 与 AYUV 不报。
 * X8R8G8B8 族也报：桌面的 B8G8R8X8 平面不取 Alpha。表与 D3D12 用户态驱动共用
 * pan_wddm_mpo_overlay_format 与 pan_wddm_mpo_overlay_format_yuv。 */
inline bool
OverlayFormat(unsigned dxgi_format)
{
   return pan_wddm_mpo_overlay_format(dxgi_format) ||
          pan_wddm_mpo_overlay_format_yuv(dxgi_format);
}

/* CheckFormatSupport 要或上的叠加位：11.x 设备、叠加开关开、格式在叠加格式表里
 * 三条都成立时返回 FORMAT_SUPPORT_MULTIPLANE_OVERLAY，否则返回 0。RGB 格式与视频格式
 * 共用这一处，10.x 设备与开关关时的应答与没有这一位时逐位相同。 */
inline unsigned
OverlayFormatSupportBit(bool d3d11, bool switch_on, unsigned dxgi_format)
{
   return (d3d11 && switch_on && OverlayFormat(dxgi_format))
             ? (unsigned)FORMAT_SUPPORT_MULTIPLANE_OVERLAY
             : 0u;
}

static_assert(DXGI_FMT_R8G8B8A8_TYPELESS == PAN_WDDM_DXGI_R8G8B8A8_TYPELESS &&
                 DXGI_FMT_B8G8R8A8_TYPELESS == PAN_WDDM_DXGI_B8G8R8A8_TYPELESS &&
                 DXGI_FMT_B8G8R8X8_TYPELESS == PAN_WDDM_DXGI_B8G8R8X8_TYPELESS &&
                 DXGI_FMT_B8G8R8X8_UNORM_SRGB == PAN_WDDM_DXGI_B8G8R8X8_UNORM_SRGB &&
                 DXGI_FMT_NV12 == PAN_WDDM_DXGI_NV12 &&
                 DXGI_FMT_YUY2 == PAN_WDDM_DXGI_YUY2,
              "DXGI format values match the shared display rules");

/* ---- 叠加颜色空间 --------------------------------------- */

/* 1.4 表的叠加颜色空间核对：平面能不能用这个颜色空间。收下集合见
 * pan_wddm_display.h 的 pan_wddm_mpo_overlay_color_space_ok。 */
inline bool
OverlayColorSpaceOk(unsigned dxgi_format, unsigned color_space)
{
   return pan_wddm_mpo_overlay_color_space_ok(dxgi_format, color_space);
}

/* 1.2 平面属性的 YCbCrFlags 换成颜色空间；换不出来（xvYCC 或未定义的位）时回假，
 * *color_space 不动。 */
inline bool
ColorSpaceFromYcbcrFlags(unsigned flags, unsigned *color_space)
{
   return pan_wddm_mpo_color_space_from_ycbcr_flags(flags, color_space);
}

/* ---- 平面属性换算（DXGI 的枚举 → 内核的枚举） -------------------------- */

/* 两种枚举的取值逐项相同，只有 DXGI 的"未指定"要落到内核的恒等
 * [SDK: um/dxgiddi.h 的 DXGI_DDI_MODE_ROTATION；shared/d3dukmdt.h 的
 * D3DDDI_ROTATION] */
enum : unsigned {
   KMT_ROTATION_IDENTITY = 1,
   KMT_BLEND_OPAQUE = 0,
   KMT_BLEND_ALPHABLEND = 1,
   KMT_FLAG_VERTICAL_FLIP = 0x1,
   KMT_FLAG_HORIZONTAL_FLIP = 0x2,
   /* RGB 平面的颜色空间：全范围、G22、BT.709；YUV 平面的颜色空间按
    * YCbCrFlags 换算
    * [SDK: shared/d3dukmdt.h 的 D3DDDI_COLOR_SPACE_TYPE] */
   KMT_COLOR_SPACE_RGB_FULL_G22_NONE_P709 = 0,
   /* 缺省 SDR 白电平：倍数 1000 = 80 尼特 [SDK: um/wingdi.h] */
   KMT_SDR_WHITE_LEVEL_DEFAULT = 1000,
};

inline unsigned
KernelRotation(unsigned dxgi_rotation)
{
   /* 0 = DXGI_DDI_MODE_ROTATION_UNSPECIFIED：按恒等交给内核，内核再按自己的
    * 规则判（本驱动只支持恒等） */
   return dxgi_rotation == 0 ? KMT_ROTATION_IDENTITY : dxgi_rotation;
}

inline unsigned
KernelBlend(unsigned dxgi_blend)
{
   return dxgi_blend == 1 ? KMT_BLEND_ALPHABLEND : KMT_BLEND_OPAQUE;
}

/* 核对与呈现都只带翻转两位。"只判这一次，别锁住资源"的 STATIC_CHECK（0x4）只在
 * WDDM 3.0 起定义 [SDK: shared/d3dkmthk.h]，本驱动报的接口是 2.6，dxgkrnl
 * 可能按非法位返回 STATUS_INVALID_PARAMETER，所以不带。DXGI 的 0x4 起三位（合成后、
 * 免扫描变换、免渲染呈现）本驱动没有对应的写法，丢掉。 */
inline unsigned
CheckFlagsFor(unsigned dxgi_flags)
{
   return dxgi_flags & (KMT_FLAG_VERTICAL_FLIP | KMT_FLAG_HORIZONTAL_FLIP);
}

inline unsigned
PresentFlagsFor(unsigned dxgi_flags)
{
   return dxgi_flags & (KMT_FLAG_VERTICAL_FLIP | KMT_FLAG_HORIZONTAL_FLIP);
}

/* 拉伸质量的取值逐项相同（1 = 双线性、2 = 更高），0 = 未定，原样交内核判
 * [SDK: um/dxgiddi.h 的 DXGI_DDI_MULTIPLANE_OVERLAY_STRETCH_QUALITY；
 * shared/d3dkmthk.h] */
inline unsigned
KernelStretchQuality(unsigned dxgi_quality)
{
   return dxgi_quality <= 2 ? dxgi_quality : 0;
}

inline unsigned
RgbColorSpace()
{
   return KMT_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
}

/* 1.2 平面属性的颜色空间：RGB 平面写全范围 G22 P709，NV12、YUY2 平面按
 * YCbCrFlags 换算。核对与呈现共用这一处，两边对同一份平面属性给出同一个结论；
 * 换不出来（xvYCC 或未定义的位）时回假，*color_space 不动。 */
inline bool
ColorSpaceFromPlaneAttributes(unsigned dxgi_format, unsigned ycbcr_flags,
                              unsigned *color_space)
{
   if (!pan_wddm_mpo_overlay_format_yuv(dxgi_format)) {
      *color_space = RgbColorSpace();
      return true;
   }
   return pan_wddm_mpo_color_space_from_ycbcr_flags(ycbcr_flags, color_space);
}

inline unsigned
SdrWhiteLevelDefault()
{
   return KMT_SDR_WHITE_LEVEL_DEFAULT;
}

/* ---- 核对的结果 ----------------------------------------- */

inline bool
CheckSupportedFor(bool switch_on, bool kernel_call_ok, bool kernel_supported)
{
   return switch_on && kernel_call_ok && kernel_supported;
}

/* ---- 核对调用本身的 NTSTATUS ------------------------------------------- */

/* 两个要单独认出来的失败码 [SDK: shared/ntstatus.h]：
 *   0xC0000008 STATUS_INVALID_HANDLE    —— 内核不认识这次调用里交的某个句柄；
 *   0xC000000D STATUS_INVALID_PARAMETER —— 某个字段不在内核认定的范围里。
 * 两个都不是"平面属性不合"：属性不合时内核回 NTSTATUS 0 并把 Supported 置假、
 * 在 ReturnInfo.FailingPlane 指出第一个不受支持的平面。 */
static const unsigned long KMT_STATUS_INVALID_HANDLE = 0xC0000008ul;
static const unsigned long KMT_STATUS_INVALID_PARAMETER = 0xC000000Dul;

/* NTSTATUS 的短名，写进核对失败的日志行。没有列出来的码一律回
 * "unknown status"（原值由调用点照十六进制写出，不猜名字）。 */
inline const char *
CheckNtName(unsigned long nt)
{
   switch (nt) {
   case 0:
      return "ok";
   case KMT_STATUS_INVALID_HANDLE:
      return "STATUS_INVALID_HANDLE";
   case KMT_STATUS_INVALID_PARAMETER:
      return "STATUS_INVALID_PARAMETER";
   default:
      return "unknown status";
   }
}

/* 同一个 NTSTATUS 之后该看什么，写进同一行。句柄类的失败把这一侧缺的两个正品
 * 句柄都写出来，字段类的失败指向属性与平面数。 */
inline const char *
CheckNtHint(unsigned long nt)
{
   switch (nt) {
   case 0:
      return "the kernel answered the check";
   case KMT_STATUS_INVALID_HANDLE:
      /* 本驱动交上去的两个句柄都可能不被认：KMT 设备是为这次核对现建的
       * （不是运行时那个），hResource 位置交的是分配句柄而不是资源句柄。
       * 运行时设备的 KMT 句柄在 UMD 内取不到（回调传输建的 kmod 设备把
       * hAdapter、hDevice 恒留 0），普通分配的建法也不收资源句柄（kmod 只在
       * 带 CreateResource 的建法上收 ca.hResource）。 */
      return "the kernel does not know a handle in this call: the KMT device is "
             "created for the check and is not the runtime's, and hResource "
             "carries the allocation handle, not a resource handle";
   case KMT_STATUS_INVALID_PARAMETER:
      return "a field of the call is outside what the kernel accepts (plane "
             "count, an attribute value, or a flag)";
   default:
      return "the kernel refused the call; the raw value is in this line";
   }
}

/* ---- 呈现清单 ------------------------------------------- */

enum PresentReject {
   PRESENT_OK = 0,
   PRESENT_OFF_SWITCH,          /* 开关关着 */
   PRESENT_BAD_COUNT,           /* 平面数 0 或超过上限 */
   PRESENT_NULL_PLANES,         /* 平面数为正但平面表为空 */
   PRESENT_PLANE_NO_ALLOC,      /* 开着的平面没有 KMT 分配句柄 */
   PRESENT_BAD_SUBRESOURCE,     /* 子资源号不是 0 */
   PRESENT_YCBCR_FLAGS,         /* YCbCrFlags 带 xvYCC 或未定义的位，换算不出颜色空间 */
};

inline const char *
PresentRejectName(PresentReject reason)
{
   switch (reason) {
   case PRESENT_OFF_SWITCH:
      return "overlay presentation is off (switch)";
   case PRESENT_BAD_COUNT:
      return "plane count out of range 1..8";
   case PRESENT_NULL_PLANES:
      return "pPresentPlanes is NULL";
   case PRESENT_PLANE_NO_ALLOC:
      return "plane resource has no KMT allocation handle";
   case PRESENT_BAD_SUBRESOURCE:
      return "sub-resource index != 0 (one allocation per resource)";
   case PRESENT_YCBCR_FLAGS:
      return "the plane's ycbcr flags carry xvYCC or an undefined bit, so they "
             "name no color space";
   case PRESENT_OK:
   default:
      return "ok";
   }
}

/* 一个平面交给调用点的几个数。调用点按 pPresentPlanes 原样填：layer 是
 * LayerIndex，不参与判定，只用来标出层号与下标不同的平面表。
 * format 是资源的 DXGI 格式原值（取不到时 0），ycbcr_flags 是 1.2 平面属性的
 * YCbCrFlags；color_space_given 为真时 color_space 是 1.4 平面属性给的颜色空间、
 * 原样用，为假时按 format 与 ycbcr_flags 换算。 */
struct PresentPlane {
   bool enabled;
   bool has_allocation;
   unsigned allocation;
   unsigned sub_resource;
   unsigned layer;
   unsigned format;
   unsigned ycbcr_flags;
   bool color_space_given;
   unsigned color_space;
};

/* 每平面一个分配句柄，顺序与平面表相同；没开着的平面给 0。color_space 是每平面
 * 的颜色空间（没开着的平面给 0），供调用点写进日志。
 * layer_order_differs：有开着的平面层号不等于数组下标（例如只提叠加层），
 * 调用点据此另写一行每个平面的层号与分配句柄，上板与内核翻页行对照。 */
struct PresentList {
   unsigned count;
   unsigned allocation[MAX_PLANES];
   unsigned sub_resource[MAX_PLANES];
   unsigned color_space[MAX_PLANES];
   bool layer_order_differs;
   PresentReject reject;
};

inline PresentList
BuildPresentList(bool switch_on, const PresentPlane *planes, unsigned count)
{
   PresentList list = {};

   list.reject = PRESENT_OK;
   if (!switch_on) {
      list.reject = PRESENT_OFF_SWITCH;
      return list;
   }
   if (count == 0 || count > MAX_PLANES) {
      list.reject = PRESENT_BAD_COUNT;
      return list;
   }
   if (planes == nullptr) {
      list.reject = PRESENT_NULL_PLANES;
      return list;
   }

   for (unsigned i = 0; i < count; ++i) {
      list.allocation[i] = 0;
      list.sub_resource[i] = 0;
      list.color_space[i] = 0;
      if (!planes[i].enabled)
         continue;
      if (!planes[i].has_allocation) {
         list.reject = PRESENT_PLANE_NO_ALLOC;
         return list;
      }
      if (planes[i].sub_resource != 0) {
         list.reject = PRESENT_BAD_SUBRESOURCE;
         return list;
      }
      /* 颜色空间：1.4 给了就原样用；1.2 的平面属性按格式与 YCbCrFlags 换算（RGB
       * 平面写全范围 G22 P709，YUV 平面按 YCbCrFlags），换不出来整次拒绝 */
      if (planes[i].color_space_given) {
         list.color_space[i] = planes[i].color_space;
      } else if (!ColorSpaceFromPlaneAttributes(planes[i].format,
                                                planes[i].ycbcr_flags,
                                                &list.color_space[i])) {
         list.reject = PRESENT_YCBCR_FLAGS;
         return list;
      }
      if (planes[i].layer != i)
         list.layer_order_differs = true;
      list.allocation[i] = planes[i].allocation;
      list.sub_resource[i] = planes[i].sub_resource;
   }
   list.count = count;
   return list;
}

} /* namespace d3d10umd_mpo */

/* 开关的读取（环境变量 → 适配器键 → 旧固定路径 → DLL 同目录，每进程读一次并
 * 记一行），实现在 DxgiFns.cpp。Device.cpp 的 11.1 格式能力位用它；where 是首次
 * 读取的调用点名字，写进那一行。 */
bool d3d10umd_mpo_enabled(const char *where);

#endif /* D3D10UMD_MPO_PRESENT_H */
