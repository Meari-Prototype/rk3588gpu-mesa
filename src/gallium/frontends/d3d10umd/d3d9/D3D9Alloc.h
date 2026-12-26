/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Alloc.h --
 *    D3D9 资源分配接本项目分配私有数据的纯判定（D3D9Resource.cpp
 *    调用，单测 D3D9Alloc_test.cpp）。五块内容：
 *      1. 格式对照（共享与打开）：分配私有数据 RKG_SURF_PRIV 的 Format 字段按
 *         共享头约定装 DXGI_FORMAT 原值（driver/rk3588gpu_wddm.h §15：dxgkrnl
 *         只透传，打开方按它还原），D3D9 侧写入与打开时解码都走这一张表。
 *         D3D9Ex 共享资源建分配时按它写 DXGI 原值，打开别的 API 建的共享面时
 *         按它解返回 D3D9 格式。表里每行带用途位：建共享与打开解回（两个方向是
 *         同一条对应关系，A8R8G8B8 ↔ B8G8R8A8 一类）、只在打开时解回（D3D9
 *         没有 sRGB 格式，三个 `_SRGB` 值解回对应的 UNORM 格式）、非共享的呈现
 *         表面可以走自建线性分配。没有 DXGI 对应值的 D3D9 格式（A2R10G10B10
 *         的 BGR 序、D24X8 这类）不进表，三个函数都返回 0。
 *      2. 自建分配的判定：什么样的 D3D9 资源由前端自己 pfnAllocateCb 建分配并
 *         挂到运行时资源上（呈现用的交换链表面与可呈现的普通渲染目标，以及
 *         带 SharedResource 的 D3D9Ex 共享资源，运行时据此建共享句柄），
 *         其余走 gallium 屏建资源（panfrost kmod 建分配时自己填分
 *         配级 RKG_ALLOC_PRIV2）。不满足时给出原因，供"拒绝要写原因"日志；
 *         共享资源命中不可共享组合时该原因同时是按 DDI 返回 E_INVALIDARG 的
 *         依据。非共享呈现表面的格式另按 own_alloc_format 判：能共享的格式
 *         不一定走自建线性分配（FP16 留在屏建，保留 panfrost 的平铺）。
 *      3. RKG_SURF_PRIV / RKG_ALLOC_PRIV2 的字段构建：魔数、版本、几何（256 B
 *         对齐的线性布局、单 mip 单 array 单采样）、扫描出标志与请求尺寸。
 *      4. 打开方对 RKG_SURF_PRIV 的校验口径（跨进程来的数据按不可信输入核，
 *         阈值与 D3D10/11 前端 Resource.cpp 的 OpenResource 同一套）。
 *      5. CPU 映射不了的分配与它的拷贝路线：哪些分配不能 Lock2（自建的主
 *         表面与打开的分配按同一条分配级私有标志规则判），拷贝、读回与上传
 *         碰到这类资源时改走 GPU blit 还是拒绝。
 *    这里只收不依赖 windows.h / WDK 头 / gallium 的判定；契约头里的值写死并
 *    注明出处，D3D9Resource.cpp 用 static_assert 对齐（做法同 D3D9Caps.h）。
 * 文档：D9-RES-ALLOC
 */

#ifndef D3D10UMD_D3D9_ALLOC_H
#define D3D10UMD_D3D9_ALLOC_H

#include <stdint.h>

namespace d3d10umd_d9alloc {

/* ------------------------------------------------------------------ */
/* 共享契约头与本项目前端在用的常量（D3D9Resource.cpp static_assert 对齐） */
/* ------------------------------------------------------------------ */

/* 资源级私有数据 RKG_SURF_PRIV（driver/rk3588gpu_wddm.h） */
static const uint32_t SURF_MAGIC = 0x544B4752u;        /* 'TKGR' */
static const uint32_t SURF_VERSION = 1;

/* 分配级私有数据 RKG_ALLOC_PRIV2（Base 是 §8 的 RKG_ALLOC_PRIV）
 * 定义见 driver/rk3588gpu_wddm.h。 */
static const uint32_t ALLOC_MAGIC = 0x414B4752u;       /* 'AKGR' */
static const uint32_t ALLOC_VERSION_2 = 2;
static const uint32_t ALLOC_F_NO_CPU_VISIBLE = 0x0001u; /* 创建方不 Lock2 这块分配 */
static const uint32_t ALLOC_F_SCANOUT = 0x0008u;       /* 主表面候选，只放第 2 段 */
static const uint32_t ALLOC_F_DISPLAYABLE = 0x0020u;   /* 翻页模型交换链的可显示缓冲 */

/* 布局约定：恒线性（DRM_FORMAT_MOD_LINEAR = 0）、256 B 行距（契约头 §15 的创建
 * 口径 RKG_SURF_PITCH_ALIGN，由 D3D9Resource.cpp 的 static_assert 核对）
 * 见 driver/rk3588gpu_wddm.h。 */
static const uint64_t MODIFIER_LINEAR = 0;
static const uint32_t PITCH_ALIGN = 256;

/* 结构大小（共享头 §13/§15 的 static_assert 同值）
 * 见 driver/rk3588gpu_wddm.h。 */
static const uint32_t SURF_SIZE = 56;
static const uint32_t ALLOC_PRIV2_SIZE = 48;
static const uint32_t ALLOC_PRIV_SIZE = 32;

/* 打开方对 RKG_SURF_PRIV 的上限（与 D3D10/11 前端 Resource.cpp 的
 * RKG_SURF_MAX_DIM / RKG_SURF_MAX_PITCH 同值：D3D11 Texture2D 最大边长
 * 16384；Pitch 按最大 16 B/像素算）。 */
static const uint32_t MAX_DIM = 16384u;
static const uint32_t MAX_PITCH = 16384u * 16u;

/* D3D10_DDI_BIND_* 里 RKG_SURF_PRIV.BindFlags 会装的位
 * [SDK: um/d3d10umddi.h] */
static const uint32_t BIND_SHADER_RESOURCE = 0x08u;
static const uint32_t BIND_RENDER_TARGET = 0x20u;
static const uint32_t BIND_DEPTH_STENCIL = 0x40u;
static const uint32_t BIND_PRESENT = 0x80u;

/* D3D10_DDI_RESOURCE_MISC_SHARED：共享资源在 RKG_SURF_PRIV.MiscFlags 里的位。
 * D3D9 DDI 没有 MiscFlags，共享意图在 Flags.SharedResource（0x800），写私有
 * 数据时翻成这个位，D3D10/11 侧打开方按共享头约定认它
 * [SDK: um/d3d10umddi.h] */
static const uint32_t MISC_SHARED = 0x2u;

/* ------------------------------------------------------------------ */
/* 1. 格式对照（共享与打开）与非共享呈现表面的自建分配判据               */
/* ------------------------------------------------------------------ */

/* D3DDDIFORMAT 值 [SDK: shared/d3dukmdt.h]
 * DXGI_FORMAT 值 [SDK: shared/dxgiformat.h] */
static const uint32_t FMT_A8R8G8B8 = 21;
static const uint32_t FMT_X8R8G8B8 = 22;
static const uint32_t FMT_R5G6B5 = 23;
static const uint32_t FMT_A1R5G5B5 = 25;
static const uint32_t FMT_A4R4G4B4 = 26;
static const uint32_t FMT_A8 = 28;
static const uint32_t FMT_A2B10G10R10 = 31;
static const uint32_t FMT_A8B8G8R8 = 32;          /* [SDK: shared/d3dukmdt.h] */
static const uint32_t FMT_A16B16G16R16 = 36;      /* [SDK: shared/d3dukmdt.h] */
static const uint32_t FMT_D24S8 = 75;
static const uint32_t FMT_D16 = 80;
static const uint32_t FMT_D32F_LOCKABLE = 82;
static const uint32_t FMT_A16B16G16R16F = 113;    /* [SDK: shared/d3dukmdt.h] */

static const uint32_t DXGI_R16G16B16A16_FLOAT = 10;   /* [SDK: shared/dxgiformat.h] */
static const uint32_t DXGI_R16G16B16A16_UNORM = 11;  /* [SDK: shared/dxgiformat.h] */
static const uint32_t DXGI_R10G10B10A2_UNORM = 24;
static const uint32_t DXGI_R8G8B8A8_UNORM = 28;      /* [SDK: shared/dxgiformat.h] */
static const uint32_t DXGI_R8G8B8A8_UNORM_SRGB = 29; /* [SDK: shared/dxgiformat.h] */
static const uint32_t DXGI_B8G8R8A8_UNORM = 87;
static const uint32_t DXGI_B8G8R8A8_UNORM_SRGB = 91; /* [SDK: shared/dxgiformat.h] */
static const uint32_t DXGI_B8G8R8X8_UNORM = 88;
static const uint32_t DXGI_B8G8R8X8_UNORM_SRGB = 93; /* [SDK: shared/dxgiformat.h] */
static const uint32_t DXGI_B5G6R5_UNORM = 85;
static const uint32_t DXGI_B5G5R5A1_UNORM = 86;
static const uint32_t DXGI_B4G4R4A4_UNORM = 115;
static const uint32_t DXGI_A8_UNORM = 65;
static const uint32_t DXGI_D24_UNORM_S8_UINT = 45;
static const uint32_t DXGI_D16_UNORM = 55;
static const uint32_t DXGI_D32_FLOAT = 40;

/* 一行的用途位，可以同时有多个：
 *   FORMAT_SHARE  建共享资源时写进 RKG_SURF_PRIV.Format，打开时按它解回；
 *   FORMAT_OPEN   只在打开时解回（D3D9 没有 sRGB 格式，sRGB 是采样状态
 *                 D3DSAMP_SRGBTEXTURE 与渲染状态 D3DRS_SRGBWRITEENABLE，
 *                 不存在与 `_SRGB` 值对应的 D3D9 格式）；
 *   FORMAT_OWN    非共享的呈现表面可以走自建线性分配（own_alloc_format）。 */
static const uint32_t FORMAT_SHARE = 0x1u;
static const uint32_t FORMAT_OPEN = 0x2u;
static const uint32_t FORMAT_OWN = 0x4u;

/* 格式对照表：每行是一对通道语义逐位一致的格式加用途位。三个函数都从这一张
 * 表查，没有第二份 switch：
 *   - A16B16G16R16F ↔ R16G16B16A16_FLOAT 只共享：D3D9Ex 共享纹理建分配时写
 *     DXGI 10，D3D11 打开方按它认出 FP16；非共享的 FP16 渲染目标不进这一组，
 *     理由见 own_alloc_format。
 *   - 三个 `_SRGB` 只打开：打开别的 API 建的 sRGB 纹理时解回对应的 UNORM
 *     D3D9 格式（29 → A8B8G8R8、91 → A8R8G8B8、93 → X8R8G8B8，与运行时的
 *     换算表和内核 driver/surfdesc.h 的 RkgSurfDxgiToD3dddi 相同）。D3D9 自己
 *     建的共享资源永远写 UNORM 的值，所以这三行不带 FORMAT_SHARE。
 *   - 其余 12 对既共享又可走自建分配，与原表相同。 */
struct D3D9FormatRow {
   uint32_t d3d9;              /* D3DDDIFORMAT */
   uint32_t dxgi;              /* DXGI_FORMAT */
   uint32_t use;               /* FORMAT_* 位 */
};

static const D3D9FormatRow FORMAT_ROWS[] = {
   { FMT_A8R8G8B8,        DXGI_B8G8R8A8_UNORM,      FORMAT_SHARE | FORMAT_OWN },
   { FMT_X8R8G8B8,        DXGI_B8G8R8X8_UNORM,      FORMAT_SHARE | FORMAT_OWN },
   { FMT_A8B8G8R8,        DXGI_R8G8B8A8_UNORM,      FORMAT_SHARE | FORMAT_OWN },
   { FMT_A16B16G16R16,    DXGI_R16G16B16A16_UNORM,  FORMAT_SHARE | FORMAT_OWN },
   { FMT_R5G6B5,          DXGI_B5G6R5_UNORM,        FORMAT_SHARE | FORMAT_OWN },
   { FMT_A1R5G5B5,        DXGI_B5G5R5A1_UNORM,      FORMAT_SHARE | FORMAT_OWN },
   { FMT_A4R4G4B4,        DXGI_B4G4R4A4_UNORM,      FORMAT_SHARE | FORMAT_OWN },
   { FMT_A8,              DXGI_A8_UNORM,            FORMAT_SHARE | FORMAT_OWN },
   { FMT_A2B10G10R10,     DXGI_R10G10B10A2_UNORM,   FORMAT_SHARE | FORMAT_OWN },
   { FMT_D24S8,           DXGI_D24_UNORM_S8_UINT,   FORMAT_SHARE | FORMAT_OWN },
   { FMT_D16,             DXGI_D16_UNORM,           FORMAT_SHARE | FORMAT_OWN },
   { FMT_D32F_LOCKABLE,   DXGI_D32_FLOAT,           FORMAT_SHARE | FORMAT_OWN },
   { FMT_A16B16G16R16F,   DXGI_R16G16B16A16_FLOAT,  FORMAT_SHARE },
   { FMT_A8B8G8R8,        DXGI_R8G8B8A8_UNORM_SRGB, FORMAT_OPEN },
   { FMT_A8R8G8B8,        DXGI_B8G8R8A8_UNORM_SRGB, FORMAT_OPEN },
   { FMT_X8R8G8B8,        DXGI_B8G8R8X8_UNORM_SRGB, FORMAT_OPEN },
};

static const uint32_t FORMAT_ROW_COUNT =
   (uint32_t)(sizeof(FORMAT_ROWS) / sizeof(FORMAT_ROWS[0]));

/* D3DDDIFORMAT → DXGI_FORMAT（RKG_SURF_PRIV.Format 的值），取带 FORMAT_SHARE
 * 的行。0 = 没有对应值，该格式不能建共享资源、也不进自建分配。X8R8G8B8 装成
 * B8G8R8X8：两边都是"无 alpha 的 32 位 BGR"，panfrost 的 pipe 映射
 * （D3D9Resource.cpp D3D9FormatToPipe）也是同一对。A8B8G8R8 / A16B16G16R16 装
 * RGBA 序的 DXGI 值：D3D9Ex 共享纹理建分配时要让 D3D11 侧打开方认得。 */
inline uint32_t
format_to_dxgi(uint32_t d3d9_format)
{
   for (uint32_t i = 0; i < FORMAT_ROW_COUNT; ++i) {
      if (FORMAT_ROWS[i].d3d9 == d3d9_format &&
          (FORMAT_ROWS[i].use & FORMAT_SHARE))
         return FORMAT_ROWS[i].dxgi;
   }
   return 0;
}

/* 非共享的呈现表面能不能走自建线性分配（只给 own_path 的非共享一支用）。
 * 自建分配恒线性、256 B 行距，屏建时 panfrost 按用途选 AFBC 或平铺。D3D9 的
 * 交换链与显示模式格式里没有 FP16（主表面只扫 32 位 RGB 两档），非共享的
 * FP16 渲染目标不会被呈现，没有理由放弃平铺；所以它虽有共享与打开的对照值，
 * 不进这一组。判定在表里（FORMAT_OWN 位），不写死在 own_path 里。 */
inline bool
own_alloc_format(uint32_t d3d9_format)
{
   for (uint32_t i = 0; i < FORMAT_ROW_COUNT; ++i) {
      if (FORMAT_ROWS[i].d3d9 == d3d9_format &&
          (FORMAT_ROWS[i].use & FORMAT_OWN))
         return true;
   }
   return false;
}

/* DXGI_FORMAT → D3DDDIFORMAT（OpenResource 解码 RKG_SURF_PRIV.Format）。
 * 0 = 不认（RKG_SURF_PRIV 是跨进程输入，按不可信核）。带共享与只打开用途的
 * 行都收：同一个 D3D9 格式有两行时按 DXGI 值各走各的（87/91、88/93、28/29）。 */
inline uint32_t
dxgi_to_format(uint32_t dxgi_format)
{
   for (uint32_t i = 0; i < FORMAT_ROW_COUNT; ++i) {
      if (FORMAT_ROWS[i].dxgi == dxgi_format &&
          (FORMAT_ROWS[i].use & (FORMAT_SHARE | FORMAT_OPEN)))
         return FORMAT_ROWS[i].d3d9;
   }
   return 0;
}

/* ------------------------------------------------------------------ */
/* 2. 自建分配的判定                                                     */
/* ------------------------------------------------------------------ */

/* 资源类型按位收进来（D3DDDI_RESOURCEFLAGS 是 WDK 位域，位序留在
 * D3D9Resource.cpp，这里只收判过的布尔值）。 */
struct D3D9AllocInfo {
   uint32_t format;            /* D3DDDIFORMAT 原值 */
   uint32_t surf_count;
   uint32_t mip_levels;
   uint32_t multisample_type;
   bool primary;               /* Flags.Primary */
   bool discard_rt;            /* Flags.DiscardRenderTarget */
   bool render_target;         /* Flags.RenderTarget */
   bool zbuffer;               /* Flags.ZBuffer */
   bool texture;               /* Flags.Texture */
   bool cubemap;               /* Flags.CubeMap */
   bool volume;                /* Flags.Volume */
   bool vertex_buffer;         /* Flags.VertexBuffer */
   bool index_buffer;          /* Flags.IndexBuffer */
   bool autogen_mipmap;        /* Flags.AutogenMipmap */
   bool shared;                /* Flags.SharedResource（D3D9Ex 共享资源，0x800） */
   bool systemmem;             /* Pool 是 SYSTEMMEM / STAGINGMEM（共享资源要求默认池） */
};

/* 走自建分配的原因；OWN_YES = 走，其余值同时是"不走"的日志原因编号。
 * 判据（与 D3D10/11 前端按 D3D10_DDI_BIND_PRESENT 收后备缓冲同一套口径）：
 *   - 收运行时呈现的表面：交换链表面（Primary / DiscardRenderTarget）与可呈现
 *     的普通渲染目标（RenderTarget 且不带 Texture / CubeMap / Volume）。
 *     窗口交换链的 D3DSWAPEFFECT_COPY 后备缓冲两者都不带，但它是普通渲染目标
 *     ——D3D10/11 前端的窗口后备缓冲正是靠 BIND_PRESENT 走共享路径。只收交换链
 *     表面时，这类后备缓冲落到屏建、没有 KMT 分配句柄，Present 交不出去
 *     （开发板实测）。
 *   - 带采样用途的渲染目标（纹理、立方体、体纹理）留在屏建，保住 panfrost 的
 *     OPTIMAL 平铺。
 *   - panfrost 的线性 explicit 布局只支持单面、单 mip、单 array、无 MSAA
 *     的 2D（pan_layout.c），多 mip / 多面 / MSAA 不进。 */
enum D3D9AllocOwnReason {
   OWN_YES = 0,
   OWN_NO_NOT_SWAPCHAIN,       /* 既不是交换链表面，也不是渲染目标 */
   OWN_NO_SAMPLED_RT,          /* 渲染目标带采样用途（纹理、立方体、体纹理） */
   OWN_NO_MULTI_SURFACE,       /* 面数多于 1 */
   OWN_NO_MIP_CHAIN,           /* mip 链或 autogen mip */
   OWN_NO_MSAA,                /* 多重采样 */
   OWN_NO_VOLUME,              /* 体纹理或立方体（非 2D） */
   OWN_NO_FORMAT,              /* 格式没有 DXGI 对应值，无法记入 RKG_SURF_PRIV */
   OWN_NO_BUFFER,              /* 共享的顶点/索引缓冲（自建分配只收表面） */
   OWN_NO_DEPTH,               /* 深度模板（共享或非共享）不走自建分配 */
   OWN_NO_POOL,                /* 共享但池是 SYSTEMMEM/STAGING（共享要求默认池） */
   OWN_NO_TILED_FORMAT,        /* 格式可以共享，但非共享的呈现表面保留屏建的平铺 */
   OWN_REASON_COUNT
};

/* 呈现用的表面：交换链表面，或可呈现的普通渲染目标。own_path 的判定与
 * surf_priv_fill 的 BIND_PRESENT 共用这一个口径，两个前端按同一组表面交帧。 */
inline bool
presentable_surface(const D3D9AllocInfo *in)
{
   if (!in)
      return false;
   if (in->primary || in->discard_rt)
      return true;
   return in->render_target && !in->texture && !in->cubemap && !in->volume;
}

/* 颜色目标：主表面、丢弃型交换链表面或渲染目标，深度模板除外。运行时在
 * D3DPRESENTFLAG_DISCARD_DEPTHSTENCIL 下建的自动深度模板也带
 * DiscardRenderTarget 到达（开发板实测 flags=0x00001082、格式 75 =
 * D3DDDIFMT_D24S8），它不是颜色面：不能被当作缺省渲染目标，也不进
 * "颜色目标没有 KMT 分配"与"交换链表面走屏建"两条说明。 */
inline bool
color_target(const D3D9AllocInfo *in)
{
   if (!in || in->zbuffer)
      return false;
   return in->primary || in->discard_rt || in->render_target;
}

/* 显示目标绑定（D3D9Resource.cpp 的 D3D9PipeBind 用同一口径）：主表面、
 * 丢弃型渲染目标、共享的渲染目标纹理（D3D9Ex FLIPEX 后备缓冲带
 * SharedResource+Texture，交内核翻页要可扫描）都是显示目标；带采样的普通
 * （非共享）渲染到纹理保持 OPTIMAL 平铺。surf_priv_fill 的 BIND_PRESENT 用
 * 它，打开方按 BIND_PRESENT 还原显示目标语义，两边对称。 */
inline bool
display_target(const D3D9AllocInfo *in)
{
   if (!in)
      return false;
   if (in->primary)
      return true;
   if (in->multisample_type)
      return false;
   return in->discard_rt ||
          (in->render_target && !in->cubemap && !in->volume &&
           (in->shared || !in->texture));
}

/* 分配级 F_SCANOUT 与 D3DDDI_ALLOCATIONINFO2.Flags.Primary 的判定：主表面
 * 候选。带 Flags.Primary 的资源都要能上屏，共享的主表面也一样：D3D9Ex 的
 * 全屏主表面以 SharedResource|Primary|Texture 到达（0x00018881，开发板实测，
 * 见 rk3588gpu-win/docs/d3d9/present/fullscreen/README.md 的"窗口建设备后 Reset 到全屏"），
 * DWM 打开这份共享面合成。不给 Primary 位与第 2 段时它落在段 1（光圈、CPU
 * 可见），内核没有可扫描的主表面。
 *
 * 共享分配带 Primary 位在非旧模式设备上被接受是 [推断]：依据是同一内核驱动
 * 在 D3D11 共享可显示分配上实测通过（rk3588gpu-win/docs/display/present/independent-flip/
 * README.md 的"系统为什么拒绝共享分配带 Primary 位"），D3D9 这条路径待
 * d3d9probe -fsreset 上板核对；不报 CpuVisible 时段集合只放第 2 段即可。 */
inline bool
alloc_scanout(const D3D9AllocInfo *in)
{
   return in && in->primary;
}

inline D3D9AllocOwnReason
own_path(const D3D9AllocInfo *in)
{
   if (!in)
      return OWN_NO_NOT_SWAPCHAIN;
   if (!in->shared) {
      /* D24S8 默认深度面实收 DiscardRenderTarget|NotLockable|ZBuffer：
       * discard_rt 不能把它变成呈现表面，更不能给 KMD 送颜色共享描述。 */
      if (in->zbuffer)
         return OWN_NO_DEPTH;
      if (!presentable_surface(in))
         return in->render_target ? OWN_NO_SAMPLED_RT : OWN_NO_NOT_SWAPCHAIN;
      if (in->vertex_buffer || in->index_buffer || in->cubemap || in->volume)
         return OWN_NO_VOLUME;
      if (in->surf_count != 1)
         return OWN_NO_MULTI_SURFACE;
      if (in->mip_levels > 1 || in->autogen_mipmap)
         return OWN_NO_MIP_CHAIN;
      if (in->multisample_type)
         return OWN_NO_MSAA;
      /* 格式判据与共享一支不同：这里问的是"非共享的呈现表面能不能走自建
       * 线性分配"，不是"格式有没有对照值"。FP16 有对照值但保留屏建的平铺，
       * 原因单列，日志里不写成没有格式。 */
      if (!own_alloc_format(in->format))
         return format_to_dxgi(in->format) ? OWN_NO_TILED_FORMAT
                                           : OWN_NO_FORMAT;
      return OWN_YES;
   }

   /* 带 SharedResource 的建资源：按 D3D10/11 前端共享资源的做法
    * 走自建分配（运行时据此建共享句柄），不受"交换链表面"限制；但自建分配
    * 的形状约束（单面、单 mip、无 MSAA、2D、格式可互映）必须过，过不了时
    * 调用方按 DDI 返回 E_INVALIDARG，不退回屏建——退回会让运行时"建成了、
    * 取不到共享句柄"。判定次序 = 日志原因次序。 */
   if (in->vertex_buffer || in->index_buffer)
      return OWN_NO_BUFFER;
   if (in->zbuffer)
      return OWN_NO_DEPTH;
   if (in->systemmem)
      return OWN_NO_POOL;
   if (in->cubemap || in->volume)
      return OWN_NO_VOLUME;
   if (in->surf_count != 1)
      return OWN_NO_MULTI_SURFACE;
   if (in->mip_levels > 1 || in->autogen_mipmap)
      return OWN_NO_MIP_CHAIN;
   if (in->multisample_type)
      return OWN_NO_MSAA;
   if (!format_to_dxgi(in->format))
      return OWN_NO_FORMAT;
   return OWN_YES;
}

/* ------------------------------------------------------------------ */
/* 3. 两级私有数据的字段构建                                             */
/* ------------------------------------------------------------------ */

/* RKG_SURF_PRIV 的字段集（布局与共享头 §15 一致；D3D9Resource.cpp 按字段
 * 填真结构，static_assert 对齐大小与偏移）。 */
struct D3D9SurfPriv {
   uint32_t magic;
   uint32_t version;
   uint32_t flags;             /* 0（保留） */
   uint32_t width;             /* 像素 */
   uint32_t height;            /* 像素 */
   uint32_t pitch;             /* 字节，256 B 对齐 */
   uint32_t format;            /* DXGI_FORMAT 原值 */
   uint32_t bind_flags;        /* D3D10_DDI_BIND_* 原值 */
   uint32_t misc_flags;        /* D3D10_DDI_RESOURCE_MISC_*，共享资源装 MISC_SHARED */
   uint32_t mip_levels;        /* 恒 1 */
   uint32_t array_size;        /* 恒 1 */
   uint32_t sample_count;      /* 恒 1 */
   uint32_t reserved;          /* 0 */
   uint64_t modifier;          /* DRM_FORMAT_MOD_LINEAR */
};

/* RKG_ALLOC_PRIV2 的字段集（Base 头三个字段 + §13 的三个）。 */
struct D3D9AllocPriv2 {
   uint32_t magic;
   uint32_t version;
   uint32_t flags;             /* RKG_ALLOC_PRIV_F_*，主表面装 F_SCANOUT */
   uint64_t size;              /* 请求字节数（KMD 按 4 KiB 取整后回） */
   uint32_t alignment;         /* 0 = 4 KiB */
   uint32_t reserved;          /* 0 */
};

/* 行距：宽 × 每像素字节按 256 B 向上取整；溢出 32 位时返回 0（调用方拒绝）。 */
inline uint32_t
pitch_for(uint32_t width, uint32_t bytes_per_pixel)
{
   const uint64_t row = (uint64_t)width * bytes_per_pixel;
   const uint64_t pitch = (row + PITCH_ALIGN - 1) & ~((uint64_t)PITCH_ALIGN - 1);
   return pitch > 0xFFFFFFFFu ? 0u : (uint32_t)pitch;
}

/* 填 RKG_SURF_PRIV 字段集。几何与行距由调用方核过（宽高非 0、256 B 对齐），
 * 这里只做拼装；失败只可能是入参格式没有 DXGI 映射。BindFlags 按 D3D9 的
 * 资源类型算：深度模板、颜色目标（渲染 / 主表面 / 丢弃）、纹理取样三族，
 * 呈现位给显示目标（display_target，含共享的渲染目标纹理）；MiscFlags 写
 * MISC_SHARED 让打开方认出共享资源（D3D9 DDI 没有这个位，从 Flags 翻译）。 */
inline bool
surf_priv_fill(const D3D9AllocInfo *in, uint32_t width, uint32_t height,
               uint32_t pitch, D3D9SurfPriv *out)
{
   if (!in || !out || !width || !height || !pitch)
      return false;
   const uint32_t dxgi = format_to_dxgi(in->format);
   if (!dxgi)
      return false;

   const bool color = in->render_target || in->primary || in->discard_rt;
   const bool sampled = in->texture || in->cubemap || in->volume;

   out->magic = SURF_MAGIC;
   out->version = SURF_VERSION;
   out->flags = 0;
   out->width = width;
   out->height = height;
   out->pitch = pitch;
   out->format = dxgi;
   out->bind_flags =
      (uint32_t)((in->zbuffer ? BIND_DEPTH_STENCIL : 0u) |
                 (color ? BIND_RENDER_TARGET : 0u) |
                 (sampled ? BIND_SHADER_RESOURCE : 0u) |
                 (display_target(in) ? BIND_PRESENT : 0u));
   out->misc_flags = in->shared ? MISC_SHARED : 0u;
   out->mip_levels = 1;
   out->array_size = 1;
   out->sample_count = 1;
   out->reserved = 0;
   out->modifier = MODIFIER_LINEAR;
   return true;
}

/* 填 RKG_ALLOC_PRIV2 字段集。scanout = 主表面候选（KMD 只放可扫描的第 2
 * 段），D3D9 侧对应 Flags.Primary；其余交换链表面保持 0（CPU 可见，Lock2
 * 读回要用，kmod 同口径）。 */
inline void
alloc_priv2_fill(uint64_t size, bool scanout, D3D9AllocPriv2 *out)
{
   if (!out)
      return;
   out->magic = ALLOC_MAGIC;
   out->version = ALLOC_VERSION_2;
   out->flags = scanout ? ALLOC_F_SCANOUT : 0u;
   out->size = size;
   out->alignment = 0;
   out->reserved = 0;
}

/* ------------------------------------------------------------------ */
/* 4. 打开方对 RKG_SURF_PRIV 的校验（跨进程输入，按不可信核）            */
/* ------------------------------------------------------------------ */

/* 核魔数、版本、布局约定与几何上限（与 D3D10/11 前端 Resource.cpp
 * OpenResource 的同一套：魔数 / 版本 / 单 mip 单 array 单采样、宽高非 0
 * 且不超上限、行距非 0 且不超上限、恒线性）。返回 false 时 *out_reason
 * 是 OWN_REASON_COUNT 外的独立编号（bad_surf_* 一族），供日志挑原因。 */
enum D3D9AllocSurfCheck {
   SURF_OK = 0,
   SURF_BAD_MAGIC,
   SURF_BAD_VERSION,
   SURF_BAD_LAYOUT,            /* 单 mip 单 array 单采样或非线性被破 */
   SURF_BAD_GEOMETRY,          /* 宽高或行距为 0、超上限 */
};

inline D3D9AllocSurfCheck
surf_priv_check(uint32_t struct_size, const D3D9SurfPriv *in)
{
   if (!in || struct_size < SURF_SIZE)
      return SURF_BAD_MAGIC;
   if (in->magic != SURF_MAGIC)
      return SURF_BAD_MAGIC;
   if (in->version != SURF_VERSION)
      return SURF_BAD_VERSION;
   if (in->mip_levels != 1 || in->array_size != 1 || in->sample_count != 1 ||
       in->modifier != MODIFIER_LINEAR)
      return SURF_BAD_LAYOUT;
   if (!in->width || !in->height || in->width > MAX_DIM || in->height > MAX_DIM ||
       !in->pitch || in->pitch > MAX_PITCH)
      return SURF_BAD_GEOMETRY;
   return SURF_OK;
}

/* ------------------------------------------------------------------ */
/* 5. CPU 映射不了的分配与它的拷贝路线                                   */
/* ------------------------------------------------------------------ */

/* 分配级私有标志（RKG_ALLOC_PRIV2.Base.Flags）对应的分配能不能被 CPU 映射。
 * 建资源（alloc_cpu_invisible）与打开资源（open_cpu_invisible）只用这一条
 * 规则。内核建分配时按私有标志与段选择定 FlagsWddm2.CpuVisible，只有两种
 * 分配不报（driver/alloc.c 的 RkgDxgkCreateAllocation）：
 *   - F_SCANOUT 的主表面：显示打开且第 2 段存在时只放第 2 段；第 2 段不是
 *     光圈段，WDDM 3.0 起的编译档不报 CpuVisible（driver/ddilevel.h 的
 *     RkgDdiLevelAllocCpuVisible：dxgmms2 拒绝"CpuVisible 而段集合没有光圈
 *     段"的分配，dwm 主表面的 ManagedPrimary 位不豁免）。
 *   - F_DISPLAYABLE | F_NO_CPU_VISIBLE 的可显示缓冲（D3D10/11 前端的共享
 *     可显示表面）：显示打开、第 2 段存在且格式能扫描时只放第 2 段并报
 *     CpuVisible = 0（driver/dispout_calc.c 的 RkgDispCalcAllocSegPlan）。
 * dxgkrnl 拒绝对不报 CpuVisible 的分配做 Lock2。开发板实测：全屏主表面两块
 * 分配建成 "segment 2 only, not cpu visible"，对它们的 D3DKMTLock2 回
 * 0xC000000D（STATUS_INVALID_PARAMETER），panfrost 的 CPU 拷贝（两边都映射）
 * 随之失败，目的面保持原样。
 * 显示开关、第 2 段与编译档是内核的运行状态，私有数据里没有，打开方也查不到；
 * 所以只看私有标志，带 F_SCANOUT 或 F_NO_CPU_VISIBLE 的一律按映射不了处理。
 * 单带 F_NO_CPU_VISIBLE 时内核仍报 CpuVisible（段 1 是光圈段），但创建方声明
 * 不映射它，D3D10/11 前端按同一位判映射不了（UmdPolicy.h 的
 * AllocPrivCpuInvisible）；GPU 路径对映射得了的分配同样正确，只多一次拷贝。 */
inline bool
alloc_flags_cpu_invisible(uint32_t priv_flags)
{
   return (priv_flags & (ALLOC_F_SCANOUT | ALLOC_F_NO_CPU_VISIBLE)) != 0;
}

/* 自建分配写进 RKG_ALLOC_PRIV2.Base.Flags 的值，与 alloc_priv2_fill 同一口径：
 * 主表面装 F_SCANOUT，其余 0。 */
inline uint32_t
alloc_priv_flags(const D3D9AllocInfo *in)
{
   return alloc_scanout(in) ? ALLOC_F_SCANOUT : 0u;
}

/* 自建分配能不能被 CPU 映射：按它将写进分配级私有数据的标志判。只对前端
 * 自建的分配有意义（own_path 为 OWN_YES 时调用）。 */
inline bool
alloc_cpu_invisible(const D3D9AllocInfo *in)
{
   return alloc_flags_cpu_invisible(alloc_priv_flags(in));
}

/* 打开方判定 CPU 映射时依据的来源。OPEN_CPU_ALLOC_FLAGS 以外的值都是"依据
 * 定不下"，按映射不了处理，日志按它写一次原因。 */
enum D3D9OpenCpuBasis {
   OPEN_CPU_ALLOC_FLAGS = 0,     /* 按首个分配的 RKG_ALLOC_PRIV2.Base.Flags 判 */
   OPEN_CPU_MULTI_ALLOC,         /* 分配不止一个：本驱动的共享资源只有一个分配 */
   OPEN_CPU_NO_ALLOC_PRIV,       /* 首个分配没带私有数据，或不足 RKG_ALLOC_PRIV2 */
   OPEN_CPU_FOREIGN_ALLOC_PRIV,  /* 魔数或版本不是本驱动的 RKG_ALLOC_PRIV2 */
   OPEN_CPU_BASIS_COUNT
};

/* 打开信息里与 CPU 映射有关的字段（D3D9Resource.cpp 从
 * D3DDDIARG_OPENRESOURCE 收集）。私有数据是跨进程来的，按不可信输入读：
 * priv_size 不够 RKG_ALLOC_PRIV 头时 magic / version / flags 填 0。 */
struct D3D9OpenAllocView {
   uint32_t alloc_count;   /* NumAllocations */
   uint32_t priv_size;     /* 首个分配的 PrivateDriverDataSize；指针为空时 0 */
   uint32_t magic;         /* Base.Magic */
   uint32_t version;       /* Base.Version */
   uint32_t flags;         /* Base.Flags */
};

struct D3D9OpenCpuDecision {
   bool cpu_invisible;
   D3D9OpenCpuBasis basis;
   uint32_t flags;         /* 判定所用的私有标志；basis 不是 ALLOC_FLAGS 时 0 */
};

/* 打开的分配能不能被 CPU 映射。运行时把创建方交给 dxgkrnl 的分配级私有数据
 * 原样交给打开方（D3DDDI_OPENALLOCATIONINFO.pPrivateDriverData），内核建分配时
 * 不改写它，所以打开方读到的标志就是内核据以定 CpuVisible 的那一份。资源级
 * RKG_SURF_PRIV 没有放置信息，不参与判定；按内核资源句柄导入的打开同样看分配
 * 级私有数据。依据定不下时按映射不了处理。 */
inline D3D9OpenCpuDecision
open_cpu_invisible(const D3D9OpenAllocView *v)
{
   D3D9OpenCpuDecision d = { true, OPEN_CPU_NO_ALLOC_PRIV, 0u };
   if (!v)
      return d;
   if (v->alloc_count != 1) {
      d.basis = OPEN_CPU_MULTI_ALLOC;
      return d;
   }
   if (v->priv_size < ALLOC_PRIV2_SIZE)
      return d;
   if (v->magic != ALLOC_MAGIC || v->version != ALLOC_VERSION_2) {
      d.basis = OPEN_CPU_FOREIGN_ALLOC_PRIV;
      return d;
   }
   d.basis = OPEN_CPU_ALLOC_FLAGS;
   d.flags = v->flags;
   d.cpu_invisible = alloc_flags_cpu_invisible(v->flags);
   return d;
}

inline const char *
open_cpu_basis_name(D3D9OpenCpuBasis b)
{
   switch (b) {
   case OPEN_CPU_ALLOC_FLAGS: return "alloc-priv-flags";
   case OPEN_CPU_MULTI_ALLOC: return "multi-allocation";
   case OPEN_CPU_NO_ALLOC_PRIV: return "no-alloc-priv";
   case OPEN_CPU_FOREIGN_ALLOC_PRIV: return "foreign-alloc-priv";
   case OPEN_CPU_BASIS_COUNT: break;
   }
   return "unknown";
}

/* 拷贝的一边。gallium 侧的值由 D3D9Resource.cpp 收集：
 *   tex2d       pipe 目标是 2D 或 2D 数组（层号在 box.z 里）；
 *   rt_ok       屏答这一边的格式能作渲染目标（blit 的目的要能画）；
 *   sampler_ok  屏答这一边的格式能作采样视图（blit 的源要能采样）。 */
struct D3D9CopySide {
   bool cpu_invisible;
   bool tex2d;
   unsigned samples;
   bool depth_stencil;
   bool compressed;
   bool rt_ok;
   bool sampler_ok;
};

enum D3D9CopyRoute {
   COPY_ROUTE_CPU = 0,     /* 两边都映射得了：照旧走 CPU（映射或 resource_copy_region） */
   COPY_ROUTE_GPU_BLIT,    /* 有一边映射不了、blit 合法：pipe->blit */
   COPY_ROUTE_REFUSE,      /* 有一边映射不了、blit 也不合法：不拷贝，写原因 */
};

/* REFUSE 的原因；次序 = copy_route 的判定次序，第一个命中的进日志。 */
enum D3D9CopyRefuse {
   COPY_REFUSE_NONE = 0,
   COPY_REFUSE_NOT_2D,       /* 有一边不是 2D 纹理（立方体、体纹理、缓冲） */
   COPY_REFUSE_SAMPLES,      /* 有一边多重采样 */
   COPY_REFUSE_DEPTH,        /* 深度模板格式 */
   COPY_REFUSE_COMPRESSED,   /* 块压缩格式 */
   COPY_REFUSE_FORMAT,       /* 源格式不能采样，或目的格式不能作渲染目标 */
   COPY_REFUSE_COUNT
};

struct D3D9CopyDecision {
   D3D9CopyRoute route;
   D3D9CopyRefuse reason;    /* route = REFUSE 时第一个命中的原因，其余 NONE */
};

inline const char *
copy_refuse_name(D3D9CopyRefuse r)
{
   switch (r) {
   case COPY_REFUSE_NONE: return "none";
   case COPY_REFUSE_NOT_2D: return "not-2d";
   case COPY_REFUSE_SAMPLES: return "multisampled";
   case COPY_REFUSE_DEPTH: return "depth-stencil";
   case COPY_REFUSE_COMPRESSED: return "block-compressed";
   case COPY_REFUSE_FORMAT: return "format-not-rt-or-sampler";
   case COPY_REFUSE_COUNT: break;
   }
   return "unknown";
}

/* 一次像素拷贝（Blt 的同尺寸拷贝、读回暂存资源的填充与写回、上传暂存
 * 纹理到目的面）走哪条路。两边都映射得了时不变，走 CPU；有一边映射
 * 不了时只能由 GPU 读写那一边：u_blitter 把源当纹理采样、把目的当渲染目标
 * 画，要求两边都是单采样的 2D 颜色面，源格式能采样、目的格式能作渲染目标。
 * 不满足时拒绝并写原因，不退返回 CPU：CPU 路径对这类分配必然失败，而 gallium
 * 的拷贝接口不回错，退回只会让目的面静默保持原样。 */
inline D3D9CopyDecision
copy_route(const D3D9CopySide *src, const D3D9CopySide *dst)
{
   D3D9CopyDecision d = { COPY_ROUTE_CPU, COPY_REFUSE_NONE };
   if (!src || !dst || (!src->cpu_invisible && !dst->cpu_invisible))
      return d;

   d.route = COPY_ROUTE_REFUSE;
   const D3D9CopySide *sides[2] = { src, dst };
   for (unsigned i = 0; i < 2; ++i) {
      d.reason = COPY_REFUSE_NOT_2D;
      if (!sides[i]->tex2d)
         return d;
      d.reason = COPY_REFUSE_SAMPLES;
      if (sides[i]->samples > 1)
         return d;
      d.reason = COPY_REFUSE_DEPTH;
      if (sides[i]->depth_stencil)
         return d;
      d.reason = COPY_REFUSE_COMPRESSED;
      if (sides[i]->compressed)
         return d;
   }
   d.reason = COPY_REFUSE_FORMAT;
   if (!src->sampler_ok || !dst->rt_ok)
      return d;

   d.route = COPY_ROUTE_GPU_BLIT;
   d.reason = COPY_REFUSE_NONE;
   return d;
}

} /* namespace d3d10umd_d9alloc */

#endif /* D3D10UMD_D3D9_ALLOC_H */
