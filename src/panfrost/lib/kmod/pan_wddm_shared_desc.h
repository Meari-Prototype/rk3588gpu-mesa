/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-SHR-RES

/*
 * 两个 Windows 前端（D3D10/11 的 D3D 用户态驱动与 D3D12 用户态驱动）共用的共享
 * 分配描述块：D3D12 用户态驱动建堆与提交资源时，把堆描述、资源描述与布局排在
 * 资源级私有数据的前 56 字节（RKG_SURF_PRIV 头部，内核读）之后，另一进程的
 * D3D12 用户态驱动或 D3D 用户态驱动据此还原同一个堆与资源。规则只有这一份。
 *
 * 纯函数，只依赖标准头，C 与 C++ 都能包含。不包含 Windows、DDI、gallium 与主仓库
 * 契约头：头部按 RKG_SURF_PRIV 的布局另写一个结构（PAN_WDDM_SHARED_HEAD_BYTES
 * 与各字段偏移用编译期断言定下），包含方用 static_assert 与 driver/rk3588gpu_wddm.h
 * RKG_SURF_PRIV 逐字段核对（d3d12_shared_rules.h 与单测各核一次）；用到的 DDI
 * 数值写成常量并注明出处。
 *
 * 一、两段私有数据
 *   资源级私有数据 = 头部（56 字节）+ 描述块（struct pan_wddm_shared_desc）。头部
 *   是内核与 D3D 用户态驱动读的 RKG_SURF_PRIV：线性二维纹理不论 mip 级数与层数都
 *   写有效头部，MipLevels 与 ArraySize 记实际级数与层数；只有单 mip、单层时另按
 *   内核的 RkgSurfValidate 核一遍。AFBC 0x51 只写单 mip、单层且格式在内核能按
 *   AFBC 建的七种里。u-interleaved、缓冲、一维与三维纹理、多采样、
 *   CPU 可访问堆上的纹理，头部 56 字节全写 0，由描述块承担（内核按"没有描述"写
 *   一行限频日志）。
 *   描述块的两个读者是 D3D12 用户态驱动（本进程或另一进程的打开方）与 D3D 用户态
 *   驱动（按 CROSS_API 位走进新路径）。内核只读前 56 字节，不读描述块。
 *
 * 二、为什么建的时候就要写
 *   DDI 不告诉驱动谁会被共享：堆标志没有共享位（WDK 28000 d3d12umddi.h），
 *   资源描述也没有，"The runtime and driver private data must be known at kernel
 *   resource creation time" [参考: ext-src/DirectX-Specs/d3d/ResourceHeaps.md]。
 *   因此每个运行时建的堆与提交资源都带这一段私有数据，是否真的共享由运行时决定。
 *
 * 三、不可信输入
 *   pan_wddm_shared_desc_check 把描述块按不可信输入逐字段核，第一处不合格交回字段
 *   名、原值与英文原因短语，调用方写进日志并拒绝。检查次序固定：标识、堆、资源、
 *   布局；一处不合格即返回，不看后面的字段。数值范围取 D3D12 与 D3D11 的能力上限，
 *   与 d3d12_texture_rules.h、d3d12_heap_rules.h 的校验同一口径（本头不包含它们，
 *   两处改一处时另一处由单测的编译期断言与逐值用例发现）。
 *
 *   四个读者里的另外三个（D3D 用户态驱动、PanVK、kmod 的 Vulkan 导入档）只调这一个
 *   函数；D3D12 用户态驱动另调 pan_wddm_shared_desc_check_d3d12，它多认布局类别 4。
 *   三个函数的分工：
 *     - pan_wddm_shared_desc_check_common：标识、堆、资源三节，另分辨"只建堆"；
 *     - pan_wddm_shared_desc_check_layout：布局一节，纹理的修饰符、平面数与各项的
 *       一致性；开头先拒布局类别 4；
 *     - pan_wddm_shared_desc_check：前两者依次调用，即除 D3D12 用户态驱动之外所有
 *       读者的判定。
 *   布局类别 4（PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD）是 D3D12 之间按同一组建图
 *   参数重建的布局，收可共享布局表表达不了的形状（深度模板、一维、三维与多采样
 *   纹理）打开方不按记下的布局重建，修饰符与行距一类字段都不按可共享布局表核，
 *   因此这类描述块只由 D3D12 用户态驱动打开，其余读者一律按专门的原因拒绝并写出
 *   类别 4。
 */

#ifndef PAN_WDDM_SHARED_DESC_H
#define PAN_WDDM_SHARED_DESC_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__cplusplus)
#define PAN_WDDM_SHARED_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
extern "C" {
#else
#define PAN_WDDM_SHARED_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* ---- 一、头部（与 RKG_SURF_PRIV 同一布局） ------------------------------- */

/* 头部的字节数：内核按 sizeof(RKG_SURF_PRIV) 取，D3D 用户态驱动按同一个数判
 * （主仓库契约头 driver/rk3588gpu_wddm.h 第 15 节 RKG_SURF_PRIV）。 */
#define PAN_WDDM_SHARED_HEAD_BYTES 56u

/* 头部与 D3D10 DDI 的数值 [SDK: 主仓库 driver/rk3588gpu_wddm.h 第 15 节
 * RKG_SURF_PRIV 的 RKG_SURF_PRIV_MAGIC、RKG_SURF_PRIV_VERSION 与
 * RKG_SURF_PRIV_F_STEREO；SDK: um/d3d10umddi.h 的 D3D10_DDI_BIND_* 与
 * D3D10_DDI_RESOURCE_MISC_*]。包含方用 static_assert 与契约头、DDI 头核对。 */
#define PAN_WDDM_SHARED_HEAD_MAGIC 0x544B4752u /* 'TKGR'，RKG_SURF_PRIV_MAGIC */
#define PAN_WDDM_SHARED_HEAD_VERSION 1u
/* flags 的 bit0：立体主表面（RKG_SURF_PRIV_F_STEREO），此时偏移 44 是右视图的
 * 字节偏移（契约头的 RightOffset）。D3D 用户态驱动的立体主表面
 * （d3d10umd/d3d11/StereoPrimary.h）直接按契约头的 RKG_SURF_PRIV 写，不经本结构；
 * 本结构的写者不写立体头部，D3D12 不收立体，打开侧按 d3d12_shared_rules.h 拒收
 * flags 或 reserved 非 0 的头部。定义在这里让包含方断言它与契约头同值。 */
#define PAN_WDDM_SHARED_HEAD_F_STEREO 0x1u

/* [参考: include/drm-uapi/drm_fourcc.h 的 DRM_FORMAT_MOD_ARM_CODE 与
 * DRM_FORMAT_MOD_ARM_TYPE_*]：ARM 修饰符的厂商号 0x08 在第 56～63 位，类别在
 * 第 52～55 位（AFBC 为 0、MISC 为 1）。 */
#define PAN_WDDM_SHARED_MOD_LINEAR 0x0000000000000000ull

/* ARM 16x16 块交错，即 DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED
 * （DRM_FORMAT_MOD_ARM_CODE(DRM_FORMAT_MOD_ARM_TYPE_MISC, 1ULL)）类别位
 * bit 52 置位，与 drm_fourcc.h 一致。少了这一位就会被 drm_is_afbc 当成 AFBC。 */
#define PAN_WDDM_SHARED_MOD_U_INTERLEAVED 0x0810000000000001ull

#define PAN_WDDM_SHARED_MOD_AFBC_0X51 0x0800000000000051ull

/* 头部与描述块 BindFlags 用到的 D3D10 DDI 位：D3D11 一侧可能的整张表，位值取
 * WDK d3d10umddi.h 与 d3d11_1umddi.h（`[SDK: um/d3d10umddi.h 的
 * D3D10_DDI_BIND_*]`）。写的一侧只写其中一部分，打开的一侧收整张表。 */
#define PAN_WDDM_SHARED_BIND_VERTEX_BUFFER 0x00000001u
#define PAN_WDDM_SHARED_BIND_INDEX_BUFFER 0x00000002u
#define PAN_WDDM_SHARED_BIND_CONSTANT_BUFFER 0x00000004u
#define PAN_WDDM_SHARED_BIND_SHADER_RESOURCE 0x00000008u
#define PAN_WDDM_SHARED_BIND_STREAM_OUTPUT 0x00000010u
#define PAN_WDDM_SHARED_BIND_RENDER_TARGET 0x00000020u
#define PAN_WDDM_SHARED_BIND_DEPTH_STENCIL 0x00000040u
#define PAN_WDDM_SHARED_BIND_PRESENT 0x00000080u
#define PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS 0x00000100u
#define PAN_WDDM_SHARED_BIND_DECODER 0x00000200u
#define PAN_WDDM_SHARED_BIND_VIDEO_ENCODER 0x00000400u

/* 两个前端共用的整张表：D3D11 运行时按它记下的描述建视图，共享资源可能带其中的
 * 每一位。描述块核版本 3 的绑定位与打开的两个入口都按这张表判\"未知位\"。 */
#define PAN_WDDM_SHARED_BIND_POSSIBLE                                          \
   (PAN_WDDM_SHARED_BIND_VERTEX_BUFFER | PAN_WDDM_SHARED_BIND_INDEX_BUFFER |   \
    PAN_WDDM_SHARED_BIND_CONSTANT_BUFFER | PAN_WDDM_SHARED_BIND_SHADER_RESOURCE | \
    PAN_WDDM_SHARED_BIND_STREAM_OUTPUT | PAN_WDDM_SHARED_BIND_RENDER_TARGET |  \
    PAN_WDDM_SHARED_BIND_DEPTH_STENCIL | PAN_WDDM_SHARED_BIND_PRESENT |        \
    PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS | PAN_WDDM_SHARED_BIND_DECODER |     \
    PAN_WDDM_SHARED_BIND_VIDEO_ENCODER)

/* 头部 MiscFlags 用到的两位：SHARED，以及可显示计划写的
 * DISPLAYABLE_SURFACE（dwm 的交换链缓冲是 0x20002）。 */
#define PAN_WDDM_SHARED_MISC_SHARED 0x00000002u
#define PAN_WDDM_SHARED_MISC_DISPLAYABLE_SURFACE 0x00020000u

/* RKG_SURF_PRIV 的布局。只供两个前端打包、拆包用；内核一侧的核对（RkgSurfValidate）
 * 仍按契约头的结构，两者逐字节相同（包含方断言）。 */
struct pan_wddm_shared_head {
   uint32_t magic;        /*  0 PAN_WDDM_SHARED_HEAD_MAGIC */
   uint16_t version;      /*  4 PAN_WDDM_SHARED_HEAD_VERSION */
   uint16_t flags;        /*  6 立体含义见契约头 RKG_SURF_PRIV（Flags bit0，
                           * PAN_WDDM_SHARED_HEAD_F_STEREO）；D3D12 不收立体，
                           * 打开侧按 d3d12_shared_rules.h 拒收非 0 */
   uint32_t width;        /*  8 像素 */
   uint32_t height;       /* 12 像素 */
   uint32_t pitch;        /* 16 字节：WSI 行距（口径见可共享布局表）内核只收
                           * 32 位像素的 AFBC，此时等于超级块列数 × 64 */
   uint32_t format;       /* 20 DXGI_FORMAT 原值 */
   uint32_t bind_flags;   /* 24 D3D10_DDI_BIND_* */
   uint32_t misc_flags;   /* 28 D3D10_DDI_RESOURCE_MISC_* */
   uint32_t mip_levels;   /* 32 */
   uint32_t array_size;   /* 36 */
   uint32_t sample_count; /* 40 1 */
   uint32_t reserved;     /* 44 立体含义见契约头 RKG_SURF_PRIV（RightOffset，
                           * 右视图的字节偏移）；D3D12 不收立体，打开侧按
                           * d3d12_shared_rules.h 拒收非 0 */
   uint64_t modifier;     /* 48 线性、u-interleaved 或 AFBC 0x51 */
};

/* 14 个字段的偏移逐个钉住（与契约头的逐字段对照在 d3d12_shared_rules.h 与单测）。 */
PAN_WDDM_SHARED_STATIC_ASSERT(sizeof(struct pan_wddm_shared_head) == 56,
                              "the shared head is 56 bytes");
PAN_WDDM_SHARED_STATIC_ASSERT(sizeof(struct pan_wddm_shared_head) ==
                                 PAN_WDDM_SHARED_HEAD_BYTES,
                              "PAN_WDDM_SHARED_HEAD_BYTES is the head size");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, magic) == 0,
                              "shared head magic at 0");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, version) == 4,
                              "shared head version at 4");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, flags) == 6,
                              "shared head flags at 6");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, width) == 8,
                              "shared head width at 8");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, height) == 12,
                              "shared head height at 12");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, pitch) == 16,
                              "shared head pitch at 16");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, format) == 20,
                              "shared head format at 20");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, bind_flags) == 24,
                              "shared head bind flags at 24");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, misc_flags) == 28,
                              "shared head misc flags at 28");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, mip_levels) == 32,
                              "shared head mip levels at 32");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, array_size) == 36,
                              "shared head array size at 36");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, sample_count) == 40,
                              "shared head sample count at 40");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, reserved) == 44,
                              "shared head reserved at 44");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, modifier) == 48,
                              "shared head modifier at 48");

/* ---- 二、描述块 ----------------------------------------------------------- */

/* 魔数取 ASCII "D12S" 的多字符常量值（首字符在最高字节，与契约头的 'TKGR'、
 * 'AKGR' 写法相同）与 RKG_SURF_PRIV_MAGIC（0x544B4752）、RKG_ALLOC_PRIV_MAGIC
 * （0x414B4752）以及契约头里其它私有数据魔数都不同。 */
#define PAN_WDDM_SHARED_DESC_MAGIC 0x44313253u /* 'D12S' */
/* 版本号：3 是当前写者写的版本，2 是上一版、读者照旧收。
 *
 * 版本 3 在偏移 136 的 64 位字段里记写侧算出的绑定位：低 32 位是
 * D3D10 DDI 的绑定位（整张表见 PAN_WDDM_SHARED_BIND_POSSIBLE），高 32 位恒 0。
 * 结构大小与各字段偏移都不变，因此两段私有数据的总长、内核与别的读者看到的
 * 布局一个字节都不动。版本 2 的块这一字段恒 0，读的方按资源标志换出
 * SHADER_RESOURCE、RENDER_TARGET 与 UNORDERED_ACCESS 三位（版本 3 之前的同一
 * 口径），写侧补齐的缓冲四位与 DECODER、VIDEO_ENCODER 因此只在版本 3 的块里
 * 出现。其余版本（含更高版本）按"版本不是 3 或 2"写原因拒绝：同一驱动包里的
 * 两个写者与四个读者一起更新，不存在跨包混用。 */
#define PAN_WDDM_SHARED_DESC_VERSION 3u
#define PAN_WDDM_SHARED_DESC_VERSION_PREVIOUS 2u

/* 描述块的 flags：位 0 带资源描述（不带时只建堆），位 1 D3D 用户态驱动可按本块
 * 打开（CROSS_API），位 2 头部是有效的 RKG_SURF_PRIV（HEAD_VALID），位 3 本块由
 * PanVK 导出 Vulkan 内存时写（VK_EXPORT）不透明句柄只在本驱动内部有效，导入方
 * 按这一位认来源。 */
#define PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE 0x00000001u
#define PAN_WDDM_SHARED_DESC_F_CROSS_API 0x00000002u
#define PAN_WDDM_SHARED_DESC_F_HEAD_VALID 0x00000004u
#define PAN_WDDM_SHARED_DESC_F_VK_EXPORT 0x00000008u
#define PAN_WDDM_SHARED_DESC_F_KNOWN                                            \
   (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE | PAN_WDDM_SHARED_DESC_F_CROSS_API |    \
    PAN_WDDM_SHARED_DESC_F_HEAD_VALID | PAN_WDDM_SHARED_DESC_F_VK_EXPORT)

/* 布局类别：描述块与打开计划按它选路线。前三类与可共享布局表的三行一一对应；
 * 视频线性是 NV12、P010 的两平面布局（修饰符是线性）。 */
#define PAN_WDDM_SHARED_LAYOUT_LINEAR 0u
#define PAN_WDDM_SHARED_LAYOUT_AFBC 1u
#define PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED 2u
#define PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR 3u

/* D3D12 用户态驱动之间按同一组建图参数重建的布局：打开方不按记下的布局重建图像，
 * 而是按还原的资源描述与堆的 CPU 可见性算普通掩码建图像，建成后的查询交回的修饰符、
 * 平面数与整幅大小要与描述块逐值相等。这种描述块的 row_pitch、slice_pitch 与
 * plane1_offset 都是 0，修饰符可以在可共享布局表之外（深度模板用 AFBC 16x16
 * SPARSE，0x0800000000000041）。只有 D3D12 用户态驱动按它打开
 * （pan_wddm_shared_desc_check_d3d12）其余读者拒绝，原因见
 * pan_wddm_shared_desc_check_layout。
 *
 * 这一类收的是可共享布局表表达不了的形状：深度模板（表里没有深度格式用的 AFBC
 * 修饰符）、一维与三维纹理（显式修饰符只收二维）、多采样纹理（显式修饰符只收单
 * 采样），四种形状的共同点是 D3D11 一侧本来就不能共享，其余三个读者本来就打不开。
 * 二维单采样颜色纹理仍按表里的修饰符记，不写这一类：它们要留给 D3D 用户态驱动按
 * 跨 API 位打开。例外是 PanVK 给它选了表外修饰符（不做 YTR 的 R8、R8G8 与 sRGB
 * 格式用 AFBC 16x16 SPARSE 0x0800000000000041）表表达不了，跨 API 位本来就置
 * 不上，同样写这一类，D3D12 之间仍能打开。
 *
 * 取值加了一个、结构不变，版本仍是 2：同一驱动包里的读者与写者一起更新，没有跨包
 * 混用的情形；版本 3 要让所有读者一起改版本判定，收益为零。 */
#define PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD 4u

/* pan_wddm_shared_layout_class_of 对表外修饰符的返回值，不是描述块的合法取值。 */
#define PAN_WDDM_SHARED_LAYOUT_NONE 0xFFFFFFFFu

/* 可共享布局表：能写进描述块、两个 D3D 前端能按它建与打开、PanVK 导出能写成资源
 * 修饰符只有表里三种。描述块的核对、两个前端共用的布局函数
 * （src/panfrost/lib/pan_wddm_shared_layout.h）、D3D12 建共享资源与 PanVK 导出都
 * 查这张表，不另写修饰符集合。AFBC 只收 0x51（16x16 超级块、YTR、SPARSE）
 * D3D11 与 D3D12 两个创建方只建这一种 AFBC，AFBC 的其它变体（32x8、SPLIT、
 * TILED 等）与 AFRC 不在表内，按"不可共享"处理。
 *
 * 描述块的 row_pitch 与头部的 pitch 记 mip 0、平面 0 的 WSI 行距，即 panfrost
 * 各修饰符处理表的 get_wsi_row_pitch（src/panfrost/lib/pan_mod.c）。只有一个
 * 函数算它：pan_wddm_shared_wsi_row_pitch（同上头文件）。各行的 pitch_rule 写
 * 口径的名字：
 *   - 线性：布局的行距；
 *   - 16x16 交错：交错块的行字节（内部行距）除以一块的元素行数（16）
 *   - AFBC：超级块列数 × 超级块载荷字节 ÷ 超级块高。16x16 超级块即超级块列数 ×
 *     16 × 每像素字节数；只有 4 字节像素时等于超级块列数 × 64。
 * 各行的 pitch_align 是这种口径的行距必然满足的对齐，描述块核对按它核：
 *   - 线性 64：PanVK 的线性行距按 64 字节对齐，D3D12 的行主序行距同为 64
 *     （PAN_WDDM_SHARED_PITCH_ALIGN）
 *   - 16x16 交错 4：交错块行字节按 64 字节对齐，除以 16 后只剩 4 字节对齐（宽 100
 *     R8 是 1792 / 16 = 112）
 *   - AFBC 16：超级块列数 × 16 × 每像素字节数，DXGI 格式的每像素字节数是整数（宽
 *     100 的 R8G8B8 是 7 × 16 × 3 = 336）。
 * 线性行距的创建口径与各导入路径的容忍值（契约头 §15 的两种口径）：
 *   - 创建口径 256：D3D10/11/9 建共享与主表面（契约头 RKG_SURF_PITCH_ALIGN）；
 *   - D3D 打开带描述块：64（pan_wddm_bo.c 的 D3D 打开分支，按
 *     PAN_WDDM_SHARED_PITCH_ALIGN = 契约头 RKG_SURF_IMPORT_PITCH_ALIGN）；
 *   - VK 导入只有头部、无描述块：256（同一函数的 VK 导入分支）；
 *   - PanVK 按句柄类型：D3D11 纹理 256、D3D12 资源 64（panvk_image_mod_rules.h）；
 *     panvk_ext_mem_win32.h 核 64；
 *   - vcore 打开视频表面：16（VideoFormatLayout.h 的 vfmtLayoutWithPitch）；
 *   - 内核：不核对齐，只核下界（driver/surfdesc.h 的 RkgSurfValidate）。 */
struct pan_wddm_shared_mod_row {
   uint64_t modifier;     /* DRM 修饰符原值 */
   uint32_t layout_class; /* PAN_WDDM_SHARED_LAYOUT_*（视频线性另按平面数定） */
   uint32_t pitch_align;  /* WSI 行距的对齐（字节） */
   const char *name;      /* 日志里的名字 */
   const char *pitch_rule; /* 行距口径的名字 */
};

static inline const struct pan_wddm_shared_mod_row *
pan_wddm_shared_mod_table(unsigned *count)
{
   static const struct pan_wddm_shared_mod_row rows[] = {
      { PAN_WDDM_SHARED_MOD_LINEAR, PAN_WDDM_SHARED_LAYOUT_LINEAR, 64u,
        "linear", "row stride" },
      { PAN_WDDM_SHARED_MOD_U_INTERLEAVED, PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED,
        4u, "16x16 block u-interleaved", "tile row stride / 16" },
      { PAN_WDDM_SHARED_MOD_AFBC_0X51, PAN_WDDM_SHARED_LAYOUT_AFBC, 16u,
        "AFBC 16x16 YTR SPARSE (0x51)",
        "superblock columns x superblock payload / superblock height" },
   };

   if (count != NULL)
      *count = (unsigned)(sizeof(rows) / sizeof(rows[0]));
   return rows;
}

/* 修饰符在表里的那一行；不在表内回 NULL。 */
static inline const struct pan_wddm_shared_mod_row *
pan_wddm_shared_mod_find(uint64_t modifier)
{
   unsigned count;
   const struct pan_wddm_shared_mod_row *rows =
      pan_wddm_shared_mod_table(&count);

   for (unsigned i = 0; i < count; i++) {
      if (rows[i].modifier == modifier)
         return &rows[i];
   }
   return NULL;
}

/* 修饰符的布局类别（单平面）表外回 PAN_WDDM_SHARED_LAYOUT_NONE。两平面视频的
 * PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR 由调用方按格式另定，修饰符仍是线性。 */
static inline uint32_t
pan_wddm_shared_layout_class_of(uint64_t modifier)
{
   const struct pan_wddm_shared_mod_row *row =
      pan_wddm_shared_mod_find(modifier);

   return row != NULL ? row->layout_class : PAN_WDDM_SHARED_LAYOUT_NONE;
}

/* DDI 的数值：堆与资源的字段取值集合，取自 WDK 10.0.28000 的 um/d3d12umddi.h
 * [SDK: WDK 28000 um/d3d12umddi.h 的 D3D12DDI_TEXTURE_LAYOUT、D3D12DDI_CPU_PAGE_PROPERTY
 * 与 D3D12DDI_MEMORY_POOL、D3D12DDI_HEAP_FLAGS、
 * D3D12DDI_RESOURCE_FLAGS_0003、D3D12DDI_RESOURCE_TYPE]。D3D12
 * 用户态驱动包含 DDI 头，在 d3d12_shared_rules.h 里用编译期断言把这里的每个数值
 * 与 DDI 枚举、与它自己建堆和建资源时收下的已知位集核成相同：建方收下的位，开方
 * 必须认得。 */
#define PAN_WDDM_SHARED_MEMORY_POOL_L0 0u
#define PAN_WDDM_SHARED_MEMORY_POOL_L1 1u

#define PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE 0u
#define PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE 1u
#define PAN_WDDM_SHARED_CPU_PAGE_WRITE_BACK 2u

/* 堆标志（D3D12DDI_HEAP_FLAG_*）。前三位是"允许"的意思：三位都置才允许缓冲、
 * 非渲染目标纹理与渲染目标纹理三类资源，0 表示三类都不允许。开发板实测运行时给
 * 应用建的默认堆是 0x26（三类都允许），CPU 能映射的堆（上传堆、回读堆）另带
 * COHERENT_SYSTEMWIDE 为 0x2e；提交资源的隐含堆另带 0115_IMPLICIT（0x80），
 * 例如提交纹理为 0xa6。WDK 26100 的同名枚举没有 0x80，只到 0x40。 */
#define PAN_WDDM_SHARED_HEAP_FLAG_NON_RT_DS_TEXTURES 0x00000002u
#define PAN_WDDM_SHARED_HEAP_FLAG_BUFFERS 0x00000004u
#define PAN_WDDM_SHARED_HEAP_FLAG_COHERENT_SYSTEMWIDE 0x00000008u
#define PAN_WDDM_SHARED_HEAP_FLAG_PRIMARY 0x00000010u
#define PAN_WDDM_SHARED_HEAP_FLAG_RT_DS_TEXTURES 0x00000020u
#define PAN_WDDM_SHARED_HEAP_FLAG_DENY_L0_DEMOTION 0x00000040u
#define PAN_WDDM_SHARED_HEAP_FLAG_IMPLICIT 0x00000080u

#define PAN_WDDM_SHARED_HEAP_FLAGS_KNOWN                                       \
   (PAN_WDDM_SHARED_HEAP_FLAG_NON_RT_DS_TEXTURES |                             \
    PAN_WDDM_SHARED_HEAP_FLAG_BUFFERS |                                        \
    PAN_WDDM_SHARED_HEAP_FLAG_COHERENT_SYSTEMWIDE |                            \
    PAN_WDDM_SHARED_HEAP_FLAG_PRIMARY |                                        \
    PAN_WDDM_SHARED_HEAP_FLAG_RT_DS_TEXTURES |                                 \
    PAN_WDDM_SHARED_HEAP_FLAG_DENY_L0_DEMOTION |                               \
    PAN_WDDM_SHARED_HEAP_FLAG_IMPLICIT)

/* 三类资源都允许的堆（运行时给默认堆的 0x26）。 */
#define PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL                                   \
   (PAN_WDDM_SHARED_HEAP_FLAG_NON_RT_DS_TEXTURES |                             \
    PAN_WDDM_SHARED_HEAP_FLAG_BUFFERS |                                        \
    PAN_WDDM_SHARED_HEAP_FLAG_RT_DS_TEXTURES)

#define PAN_WDDM_SHARED_RT_BUFFER 1u
#define PAN_WDDM_SHARED_RT_TEXTURE1D 2u
#define PAN_WDDM_SHARED_RT_TEXTURE2D 3u
#define PAN_WDDM_SHARED_RT_TEXTURE3D 4u

/* 资源标志（D3D12DDI_RESOURCE_FLAG_*）。已知位集到 0x2000 为止：0x4000 的三位
 * （视频处理 LUT 与紧凑对齐）D3D12 用户态驱动建资源时按未知位拒绝，描述块里不会
 * 出现，开方也不收。 */
#define PAN_WDDM_SHARED_RF_RENDER_TARGET 0x00000001u
#define PAN_WDDM_SHARED_RF_DEPTH_STENCIL 0x00000002u
#define PAN_WDDM_SHARED_RF_CROSS_ADAPTER 0x00000004u
#define PAN_WDDM_SHARED_RF_SIMULTANEOUS_ACCESS 0x00000008u
#define PAN_WDDM_SHARED_RF_SHADER_RESOURCE 0x00000010u
#define PAN_WDDM_SHARED_RF_VIDEO_DECODE_REFERENCE_ONLY 0x00000020u
#define PAN_WDDM_SHARED_RF_CONTENT_PROTECTION 0x00000040u
#define PAN_WDDM_SHARED_RF_UNORDERED_ACCESS 0x00000080u

#define PAN_WDDM_SHARED_RESOURCE_FLAGS_KNOWN                                   \
   (0x1u | 0x2u | 0x4u | 0x8u | 0x10u | 0x20u | 0x40u | 0x80u | 0x100u |      \
    0x200u | 0x400u | 0x800u | 0x1000u | 0x2000u)

#define PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED 0u
#define PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR 1u

/* 字段范围：宽高与队列（D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION、D3D11 的
 * D3D11_REQ_MIP_LEVELS 与 D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION）行距的上限
 * 取 16384 像素 × 16 字节（与内核的 RKG_SURF_MAX_PITCH 同口径）。缓冲的真实字节
 * 数记在 64 位的 buffer_byte_size；32 位的 width 字段装不下 4 GiB 以上的缓冲，
 * 记 buffer_byte_size 与 PAN_WDDM_SHARED_MAX_BUFFER_SIZE（UINT32_MAX）中较小的
 * 一个（pan_wddm_shared_buffer_width）。采样数只收 1、2、4、8（D3D12 的能力值）。 */
#define PAN_WDDM_SHARED_MAX_TEXTURE_DIMENSION 16384u
#define PAN_WDDM_SHARED_MAX_MIP_LEVELS 15u
#define PAN_WDDM_SHARED_MAX_ARRAY_SIZE 2048u
#define PAN_WDDM_SHARED_MAX_BUFFER_SIZE 0xFFFFFFFFull
#define PAN_WDDM_SHARED_MAX_PITCH (16384ull * 16ull)
#define PAN_WDDM_SHARED_PITCH_ALIGN 64u   /* = 契约头 RKG_SURF_IMPORT_PITCH_ALIGN，d3d12_shared_rules.h 核 */

struct pan_wddm_shared_desc {
   /* 标识。size 是本结构的字节数，两端的 struct 不同版本时据此分辨。 */
   uint32_t magic;        /*   0 'D12S' */
   uint16_t version;      /*   4 PAN_WDDM_SHARED_DESC_VERSION */
   uint16_t size;         /*   6 sizeof(struct pan_wddm_shared_desc) */
   uint32_t flags;        /*   8 PAN_WDDM_SHARED_DESC_F_* */
   uint32_t compat_flags; /*  12 恒 0，留给 11On12 与 9On12 的资源标志与布局 */

   /* 堆：D3D12DDIARG_CREATEHEAP_0001 的原值，节点掩码不记（本驱动单节点）。 */
   uint64_t heap_byte_size;        /*  16 */
   uint64_t heap_alignment;        /*  24 */
   uint32_t heap_memory_pool;      /*  32 */
   uint32_t heap_cpu_page_property;/*  36 */
   uint32_t heap_flags;            /*  40 */

   /* 资源（flags 带 HAS_RESOURCE 时有效）D3D12DDIARG_CREATERESOURCE_0109 的原值，
    * MipLevels 记解析成完整链之后的值，DepthOrArraySize 记层数（三维纹理记深度）。 */
   uint32_t resource_type;         /*  44 */
   uint32_t format;                /*  48 DXGI_FORMAT */
   uint32_t width;                 /*  52 缓冲为字节数，纹理为像素 */
   uint32_t height;                /*  56 */
   uint32_t depth_or_array_size;   /*  60 */
   uint32_t mip_levels;            /*  64 */
   uint32_t sample_count;          /*  68 */
   uint32_t sample_quality;        /*  72 */
   uint32_t layout;                /*  76 D3D12DDI_TEXTURE_LAYOUT */
   uint32_t resource_flags;        /*  80 D3D12DDI_RESOURCE_FLAG_* */
   uint32_t plane_count;           /*  84 1 或 2（NV12、P010） */
   uint32_t layout_class;          /*  88 PAN_WDDM_SHARED_LAYOUT_* */

   /* 布局（纹理时）修饰符是 64 位，其余按字节。row_pitch 与 slice_pitch 取
    * mip 0、平面 0，plane1_offset 是色度平面在分配内的起点。 */
   uint64_t modifier;              /*  96 */
   uint64_t image_size;            /* 104 布局总长（字节） */
   uint64_t row_pitch;             /* 112 */
   uint64_t slice_pitch;           /* 120 层距，单层为 0 */
   uint64_t plane1_offset;         /* 128 两平面格式的色度起点，单平面为 0 */
   uint64_t bind_flags;            /* 136 版本 2：恒 0；版本 3：写侧的 D3D10 DDI
                                    * 绑定位（低 32 位），高 32 位恒 0 */

   /* 缓冲（resource_type 为 BUFFER）的真实字节数，可以超过 4 GiB；纹理与只建堆
    * 描述块为 0。 */
   uint64_t buffer_byte_size;      /* 144 */
};

/* 资源级私有数据的总长：头部 + 描述块。 */
#define PAN_WDDM_SHARED_PRIV_BYTES                                             \
   (PAN_WDDM_SHARED_HEAD_BYTES + sizeof(struct pan_wddm_shared_desc))

PAN_WDDM_SHARED_STATIC_ASSERT(sizeof(struct pan_wddm_shared_desc) == 152,
                              "the shared description block is 152 bytes");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_desc, size) == 6,
                              "shared desc size at 6");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_desc, compat_flags) == 12,
                              "shared desc compat_flags at 12");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_desc, heap_byte_size) == 16,
                              "shared desc heap_byte_size at 16");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_desc, resource_type) == 44,
                              "shared desc resource_type at 44");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_desc, plane_count) == 84,
                              "shared desc plane_count at 84");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_desc, modifier) == 96,
                              "shared desc modifier at 96");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_desc, bind_flags) == 136,
                              "shared desc bind flags at 136");
PAN_WDDM_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_desc,
                                       buffer_byte_size) == 144,
                              "shared desc buffer_byte_size at 144");
PAN_WDDM_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_PRIV_BYTES == 208,
                              "the resource private data is 208 bytes");

/* 缓冲描述块的 32 位 width：真实字节数与 UINT32_MAX 中较小的一个。两个写者与核对
 * 都用它，4 GiB 以上的缓冲 width 记 0xFFFFFFFF，真实大小看 buffer_byte_size。 */
static inline uint32_t
pan_wddm_shared_buffer_width(uint64_t buffer_byte_size)
{
   return buffer_byte_size > PAN_WDDM_SHARED_MAX_BUFFER_SIZE
             ? (uint32_t)PAN_WDDM_SHARED_MAX_BUFFER_SIZE
             : (uint32_t)buffer_byte_size;
}

/* 资源标志换出的绑定位：SHADER_RESOURCE、RENDER_TARGET 与 UNORDERED_ACCESS 三位。
 * 版本 2 的描述块没有绑定位字段，读者按这三位还原；版本 3 的写者拿它当起点再按形状
 * 加缓冲四位与解码、编码两位。 */
static inline uint32_t
pan_wddm_shared_bind_flags_of_resource_flags(uint32_t resource_flags)
{
   uint32_t bind = 0;

   if ((resource_flags & PAN_WDDM_SHARED_RF_SHADER_RESOURCE) != 0)
      bind |= PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   if ((resource_flags & PAN_WDDM_SHARED_RF_RENDER_TARGET) != 0)
      bind |= PAN_WDDM_SHARED_BIND_RENDER_TARGET;
   if ((resource_flags & PAN_WDDM_SHARED_RF_UNORDERED_ACCESS) != 0)
      bind |= PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS;
   return bind;
}

/* 描述块记的 D3D10 DDI 绑定位。版本 3 取字段原样（写侧算好的整张表里的若干位）；
 * 版本 2 的块没有这一项，按资源标志换出 SHADER_RESOURCE、RENDER_TARGET 与
 * UNORDERED_ACCESS 三位——版本 3 之前的两个读者都是这一口径，旧块的行为因此
 * 不变。只建堆与不带资源的块返回 0。 */
static inline uint32_t
pan_wddm_shared_desc_bind_flags(const struct pan_wddm_shared_desc *desc)
{
   if (desc == NULL || (desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0)
      return 0;
   if (desc->version >= PAN_WDDM_SHARED_DESC_VERSION)
      return (uint32_t)desc->bind_flags;
   return pan_wddm_shared_bind_flags_of_resource_flags(desc->resource_flags);
}

/* DXGI 格式的块几何：一个块的像素宽高与字节数。 */
struct pan_wddm_shared_dxgi_block {
   uint32_t width;
   uint32_t height;
   uint32_t bytes;
};

/*
 * 按 DXGI 格式值回答块几何，取值照 [SDK: shared/dxgiformat.h] 的枚举与各格式
 * 位宽，口径与 D3D12 前端的资源代表（d3d12_texture_rules_block_geometry）
 * 相同，两处由 d3d12_shared_rules_test 逐个格式核对：
 *   - 块压缩格式 BC1～BC7（含 TYPELESS）块宽高 4x4，BC1 与 BC4 一个块 8 字节，
 *     其余 16 字节；
 *   - 带模板的两族（R32G8X24 为 19～22，R24G8 为 44～47）按代表回答 8 与 4
 *     字节；
 *   - 其余颜色格式一个像素一个块，字节数是格式的位宽除以 8。
 * 下列取值回答"未知"（回 0，*out 为 1x1、0 字节）DXGI_FORMAT_UNKNOWN；四个
 * 深度格式（D32_FLOAT_S8X24_UINT 20、D32_FLOAT 40、D24_UNORM_S8_UINT 45、
 * D16_UNORM 55，只有深度模板资源用它们，前端不带深度模板标志时同样没有块
 * 字节）R1_UNORM（一个像素 1 位，不是整字节）两个打包的 2x1 格式
 * R8G8_B8G8_UNORM 与 G8R8_G8B8_UNORM；R10G10B10_XR_BIAS_A2_UNORM（89，只用于
 * 显示扫描输出）视频格式（100，含平面格式与调色板格式）表外取值。视频
 * 格式以外的各项，前端同样回答 0 字节；视频格式只按 64 KiB 缺省对齐，前端回答
 * 放置对齐时同样如此。PanVK 导出写进描述块的格式由 Vulkan 格式换算而来，不会
 * 是这些取值。已知时回 1。
 */
static inline int
pan_wddm_shared_dxgi_block_geometry(uint32_t dxgi_format,
                                    struct pan_wddm_shared_dxgi_block *out)
{
   uint32_t bytes = 0;

   out->width = 1;
   out->height = 1;
   out->bytes = 0;

   if ((dxgi_format >= 70u && dxgi_format <= 84u) ||
       (dxgi_format >= 94u && dxgi_format <= 99u)) {
      /* BC1 70～72、BC4 79～81 一个块 8 字节；BC2、BC3、BC5、BC6H、BC7 16 字节 */
      out->width = 4;
      out->height = 4;
      out->bytes = (dxgi_format <= 72u ||
                    (dxgi_format >= 79u && dxgi_format <= 81u))
                      ? 8u
                      : 16u;
      return 1;
   }

   switch (dxgi_format) {
   case 1: case 2: case 3: case 4:           /* R32G32B32A32 */
      bytes = 16;
      break;
   case 5: case 6: case 7: case 8:           /* R32G32B32 */
      bytes = 12;
      break;
   case 9: case 10: case 11: case 12:        /* R16G16B16A16 */
   case 13: case 14:
   case 15: case 16: case 17: case 18:       /* R32G32 */
   case 19: case 21: case 22:                /* R32G8X24 族（20 是深度） */
      bytes = 8;
      break;
   case 23: case 24: case 25:                /* R10G10B10A2 */
   case 26:                                  /* R11G11B10_FLOAT */
   case 27: case 28: case 29: case 30:       /* R8G8B8A8 */
   case 31: case 32:
   case 33: case 34: case 35: case 36:       /* R16G16 */
   case 37: case 38:
   case 39: case 41: case 42: case 43:       /* R32（40 是深度） */
   case 44: case 46: case 47:                /* R24G8 族（45 是深度） */
   case 67:                                  /* R9G9B9E5_SHAREDEXP */
   case 87: case 88:                         /* B8G8R8A8、B8G8R8X8 */
   case 90: case 91: case 92: case 93:       /* B8G8R8A8、B8G8R8X8 的另两项 */
      bytes = 4;
      break;
   case 48: case 49: case 50: case 51:       /* R8G8 */
   case 52:
   case 53: case 54: case 56: case 57:       /* R16（55 是深度） */
   case 58: case 59:
   case 85: case 86:                         /* B5G6R5、B5G5R5A1 */
   case 115:                                 /* B4G4R4A4 */
   case 191:                                 /* A4B4G4R4 */
      bytes = 2;
      break;
   case 60: case 61: case 62: case 63:       /* R8 */
   case 64:
   case 65:                                  /* A8_UNORM */
      bytes = 1;
      break;
   default:
      return 0;
   }
   out->bytes = bytes;
   return 1;
}

/* DXGI 格式一行像素块的高度：取自上面的块几何（块压缩格式是 4，其余是 1，
 * "未知"的格式按 1）。头部的 Pitch 对块压缩格式是一行 4x4 块的字节数，
 * Pitch × 行数核分配大小时行数按块行算 */
static inline uint32_t
pan_wddm_shared_dxgi_block_height(uint32_t dxgi_format)
{
   struct pan_wddm_shared_dxgi_block block;

   (void)pan_wddm_shared_dxgi_block_geometry(dxgi_format, &block);
   return block.height;
}

/* ---- 三、打包与核对 ------------------------------------------------------- */

/* 把头部与描述块拼成资源级私有数据。head 与 desc 都可以为空（为空的一段写 0：
 * 头部无效时全 0，与"内核不描述这份分配"同一写法）。out_size 不足时不写并回假。 */
static inline int
pan_wddm_shared_priv_pack(const struct pan_wddm_shared_head *head,
                          const struct pan_wddm_shared_desc *desc, void *out,
                          size_t out_size)
{
   unsigned char *bytes = (unsigned char *)out;

   if (bytes == NULL || out_size < PAN_WDDM_SHARED_PRIV_BYTES)
      return 0;
   if (head != NULL)
      memcpy(bytes, head, PAN_WDDM_SHARED_HEAD_BYTES);
   else
      memset(bytes, 0, PAN_WDDM_SHARED_HEAD_BYTES);
   if (desc != NULL)
      memcpy(bytes + PAN_WDDM_SHARED_HEAD_BYTES, desc,
             sizeof(struct pan_wddm_shared_desc));
   else
      memset(bytes + PAN_WDDM_SHARED_HEAD_BYTES, 0,
             sizeof(struct pan_wddm_shared_desc));
   return 1;
}

/* pan_wddm_shared_desc_check_common 的三种结果：不合格（已经写出字段与原因）、只
 * 建堆的合格描述块（资源与布局字段没有意义，不再读）、带资源且通用三节合格的描述
 * 块（布局另核）。 */
#define PAN_WDDM_SHARED_CHECK_REJECT 0
#define PAN_WDDM_SHARED_CHECK_HEAP_ONLY 1
#define PAN_WDDM_SHARED_CHECK_LAYOUT 2

/* 描述块的通用三节：标识、堆、资源（文件头第三节）。三个读者（D3D 用户态驱动、
 * PanVK、kmod 的 Vulkan 导入档）与 D3D12 用户态驱动都要过的判定，只写一份。
 *
 * 合格回 PAN_WDDM_SHARED_CHECK_HEAP_ONLY 或 PAN_WDDM_SHARED_CHECK_LAYOUT；不合格回
 * PAN_WDDM_SHARED_CHECK_REJECT，并把第一处不合格的字段名、原值与英文原因短语交给
 * 调用方（三者都可以为空）。alloc_size 是这个分配在内核里的实际字节数
 * （RKG_ALLOC_PRIV2.Size），堆与图像都要放得进它。 */
static inline int
pan_wddm_shared_desc_check_common(const void *data, size_t size,
                                  uint64_t alloc_size, const char **field,
                                  uint64_t *value, const char **reason)
{
   const struct pan_wddm_shared_desc *desc;
   uint32_t flags;
   uint32_t mip;
   uint64_t buffer_size;
   uint64_t full_chain;

   if (field != NULL)
      *field = NULL;
   if (value != NULL)
      *value = 0;
   if (reason != NULL)
      *reason = NULL;

#define PAN_WDDM_SHARED_REJECT(f, v, r)                                        \
   do {                                                                        \
      if (field != NULL)                                                       \
         *field = (f);                                                         \
      if (value != NULL)                                                       \
         *value = (uint64_t)(v);                                               \
      if (reason != NULL)                                                      \
         *reason = (r);                                                        \
      return PAN_WDDM_SHARED_CHECK_REJECT;                                     \
   } while (0)

   if (data == NULL)
      PAN_WDDM_SHARED_REJECT("pPrivateDriverData", 0, "is NULL");
   if (size < sizeof(struct pan_wddm_shared_desc))
      PAN_WDDM_SHARED_REJECT("PrivateDriverDataSize", size,
                             "is shorter than the description block");
   desc = (const struct pan_wddm_shared_desc *)data;
   if (desc->magic != PAN_WDDM_SHARED_DESC_MAGIC)
      PAN_WDDM_SHARED_REJECT("magic", desc->magic,
                             "is not the D3D12 shared description block ('D12S')");
   if (desc->version != PAN_WDDM_SHARED_DESC_VERSION &&
       desc->version != PAN_WDDM_SHARED_DESC_VERSION_PREVIOUS)
      PAN_WDDM_SHARED_REJECT("version", desc->version, "is not 3 or 2");
   if (desc->size != sizeof(struct pan_wddm_shared_desc))
      PAN_WDDM_SHARED_REJECT("size", desc->size,
                             "is not the size of this description block");
   flags = desc->flags;
   if ((flags & ~PAN_WDDM_SHARED_DESC_F_KNOWN) != 0)
      PAN_WDDM_SHARED_REJECT("flags", flags, "has unknown bits");
   if (desc->compat_flags != 0)
      PAN_WDDM_SHARED_REJECT("compat_flags", desc->compat_flags, "is not 0");
   /* 绑定位：版本 2 的块这一字段恒 0；版本 3 是写侧算出的 D3D10 DDI 位（低 32
    * 位）加高 32 位的 0。表外的位与高 32 位非 0 一律拒。 */
   if (desc->version == PAN_WDDM_SHARED_DESC_VERSION_PREVIOUS) {
      if (desc->bind_flags != 0)
         PAN_WDDM_SHARED_REJECT("bind_flags", desc->bind_flags, "is not 0");
   } else {
      if ((desc->bind_flags >> 32) != 0)
         PAN_WDDM_SHARED_REJECT("bind_flags", desc->bind_flags,
                                "has bits above the 32-bit bind flag set");
      if ((desc->bind_flags & ~(uint64_t)PAN_WDDM_SHARED_BIND_POSSIBLE) != 0)
         PAN_WDDM_SHARED_REJECT("bind_flags", desc->bind_flags,
                                "has an unknown bind flag bit");
   }

   /* 堆：四个数值字段与一个位字段。 */
   if (desc->heap_byte_size == 0)
      PAN_WDDM_SHARED_REJECT("heap_byte_size", desc->heap_byte_size, "is zero");
   if (desc->heap_byte_size > alloc_size)
      PAN_WDDM_SHARED_REJECT("heap_byte_size", desc->heap_byte_size,
                             "is larger than the allocation");
   if (desc->heap_alignment != 0 && desc->heap_alignment != 65536 &&
       desc->heap_alignment != 4194304)
      PAN_WDDM_SHARED_REJECT("heap_alignment", desc->heap_alignment,
                             "is not 0, 65536 or 4194304");
   if (desc->heap_memory_pool != PAN_WDDM_SHARED_MEMORY_POOL_L0 &&
       desc->heap_memory_pool != PAN_WDDM_SHARED_MEMORY_POOL_L1)
      PAN_WDDM_SHARED_REJECT("heap_memory_pool", desc->heap_memory_pool,
                             "is not L0 or L1");
   if (desc->heap_cpu_page_property != PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE &&
       desc->heap_cpu_page_property != PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE &&
       desc->heap_cpu_page_property != PAN_WDDM_SHARED_CPU_PAGE_WRITE_BACK)
      PAN_WDDM_SHARED_REJECT("heap_cpu_page_property",
                             desc->heap_cpu_page_property,
                             "is not NOT_AVAILABLE, WRITE_COMBINE or WRITE_BACK");
   if ((desc->heap_flags & ~(uint32_t)PAN_WDDM_SHARED_HEAP_FLAGS_KNOWN) != 0)
      PAN_WDDM_SHARED_REJECT("heap_flags", desc->heap_flags, "has unknown bits");

   /* 只建堆的描块到这里为止：后面四个字段没有意义，不读。 */
   if ((flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0)
      return PAN_WDDM_SHARED_CHECK_HEAP_ONLY;

   /* 资源：类型、宽高深与层数、mip、采样、布局、标志。 */
   if (desc->resource_type != PAN_WDDM_SHARED_RT_BUFFER &&
       desc->resource_type != PAN_WDDM_SHARED_RT_TEXTURE1D &&
       desc->resource_type != PAN_WDDM_SHARED_RT_TEXTURE2D &&
       desc->resource_type != PAN_WDDM_SHARED_RT_TEXTURE3D)
      PAN_WDDM_SHARED_REJECT("resource_type", desc->resource_type,
                             "is not BUFFER, TEXTURE1D, TEXTURE2D or TEXTURE3D");
   if (desc->resource_type == PAN_WDDM_SHARED_RT_BUFFER) {
      /* 缓冲：真实字节数在 buffer_byte_size，width 是它截到 32 位的值，其余
       * 字段必须是 D3D12 建缓冲时的取值。 */
      buffer_size = desc->buffer_byte_size;
      if (buffer_size == 0)
         PAN_WDDM_SHARED_REJECT("buffer_byte_size", buffer_size,
                                "buffer size is 0");
      if (buffer_size > desc->heap_byte_size)
         PAN_WDDM_SHARED_REJECT("buffer_byte_size", buffer_size,
                                "buffer size is larger than the heap");
      if (desc->width != pan_wddm_shared_buffer_width(buffer_size))
         PAN_WDDM_SHARED_REJECT("width", desc->width,
                                "is not the buffer size clamped to 4294967295");
      if (desc->height != 1 || desc->depth_or_array_size != 1 ||
          desc->mip_levels != 1 || desc->sample_count != 1)
         PAN_WDDM_SHARED_REJECT("height", desc->height,
                                "a buffer is not 1x1 with one mip and one sample");
   } else {
      if (desc->buffer_byte_size != 0)
         PAN_WDDM_SHARED_REJECT("buffer_byte_size", desc->buffer_byte_size,
                                "is not 0 for a texture");
      if (desc->format == 0)
         PAN_WDDM_SHARED_REJECT("format", desc->format, "is DXGI_FORMAT_UNKNOWN");
      if (desc->width == 0 ||
          desc->width > PAN_WDDM_SHARED_MAX_TEXTURE_DIMENSION)
         PAN_WDDM_SHARED_REJECT("width", desc->width,
                                "texture width is 0 or above 16384");
      if (desc->height == 0 ||
          desc->height > PAN_WDDM_SHARED_MAX_TEXTURE_DIMENSION)
         PAN_WDDM_SHARED_REJECT("height", desc->height,
                                "texture height is 0 or above 16384");
      if (desc->depth_or_array_size == 0 ||
          desc->depth_or_array_size > PAN_WDDM_SHARED_MAX_ARRAY_SIZE)
         PAN_WDDM_SHARED_REJECT("depth_or_array_size",
                                desc->depth_or_array_size,
                                "depth or array size is 0 or above 2048");
      if (desc->mip_levels == 0 ||
          desc->mip_levels > PAN_WDDM_SHARED_MAX_MIP_LEVELS)
         PAN_WDDM_SHARED_REJECT("mip_levels", desc->mip_levels,
                                "mip levels is 0 or above 15");
      /* 完整 mip 链的级数：最宽一边逐次除 2，各边都取 1 时是 1 级。 */
      full_chain = desc->width;
      if (desc->height > full_chain)
         full_chain = desc->height;
      if (desc->resource_type == PAN_WDDM_SHARED_RT_TEXTURE3D &&
          desc->depth_or_array_size > full_chain)
         full_chain = desc->depth_or_array_size;
      mip = 1;
      while ((full_chain >> mip) > 0)
         mip++;
      if (desc->mip_levels > mip)
         PAN_WDDM_SHARED_REJECT("mip_levels", desc->mip_levels,
                                "is more than the full mip chain");
   }
   if (desc->sample_count != 1 && desc->sample_count != 2 &&
       desc->sample_count != 4 && desc->sample_count != 8)
      PAN_WDDM_SHARED_REJECT("sample_count", desc->sample_count,
                             "is not 1, 2, 4 or 8");
   if (desc->sample_count == 1 && desc->sample_quality != 0)
      PAN_WDDM_SHARED_REJECT("sample_quality", desc->sample_quality,
                             "is not 0 for one sample");
   if (desc->layout != PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED &&
       desc->layout != PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR)
      PAN_WDDM_SHARED_REJECT("layout", desc->layout,
                             "is not UNDEFINED or ROW_MAJOR");
   if ((desc->resource_flags & ~(uint32_t)PAN_WDDM_SHARED_RESOURCE_FLAGS_KNOWN) != 0)
      PAN_WDDM_SHARED_REJECT("resource_flags", desc->resource_flags,
                             "has unknown bits");

   return PAN_WDDM_SHARED_CHECK_LAYOUT;

#undef PAN_WDDM_SHARED_REJECT
}

/* 描述块的布局一节：只有纹理有。修饰符、平面数与各类的字面范围，修饰符与类别都查
 * 可共享布局表。合格回 1；不合格回 0，并把第一处不合格的字段名、原值与英文原因短语
 * 交给调用方（三者都可以为空）。
 *
 * 布局类别 4（PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD）排在最前拒绝：这类描述块按
 * 同一组建图参数重建，修饰符可以在可共享布局表之外（深度模板用 AFBC 16x16
 * SPARSE），行距与色度起点为 0，按本节其余各项核只会写出"修饰符不在表内"一类看不出
 * 真正原因的行。它由 pan_wddm_shared_desc_check_d3d12 按另一套规则核；除 D3D12
 * 用户态驱动以外的读者一律按这里的原因拒绝。 */
static inline int
pan_wddm_shared_desc_check_layout(const struct pan_wddm_shared_desc *desc,
                                  const char **field, uint64_t *value,
                                  const char **reason)
{
   if (field != NULL)
      *field = NULL;
   if (value != NULL)
      *value = 0;
   if (reason != NULL)
      *reason = NULL;

#define PAN_WDDM_SHARED_REJECT(f, v, r)                                        \
   do {                                                                        \
      if (field != NULL)                                                       \
         *field = (f);                                                         \
      if (value != NULL)                                                       \
         *value = (uint64_t)(v);                                               \
      if (reason != NULL)                                                      \
         *reason = (r);                                                        \
      return 0;                                                                \
   } while (0)

   /* 布局：只有纹理有。修饰符、平面数与各类的字面范围。修饰符与类别都查可共享
    * 布局表。 */
   if (desc->resource_type != PAN_WDDM_SHARED_RT_BUFFER) {
      const struct pan_wddm_shared_mod_row *mod_row;

      if (desc->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD)
         PAN_WDDM_SHARED_REJECT("layout_class", desc->layout_class,
                                "is the D3D12 rebuild layout, only the D3D12 "
                                "driver opens it");
      mod_row = pan_wddm_shared_mod_find(desc->modifier);
      if (mod_row == NULL)
         PAN_WDDM_SHARED_REJECT("modifier", desc->modifier,
                                "is not in the shareable layout table");
      if (desc->plane_count != 1 && desc->plane_count != 2)
         PAN_WDDM_SHARED_REJECT("plane_count", desc->plane_count,
                                "is not 1 or 2");
      if (desc->plane_count == 2 && desc->plane1_offset == 0)
         PAN_WDDM_SHARED_REJECT("plane1_offset", desc->plane1_offset,
                                "is 0 for a two-plane layout");
      if (desc->plane_count == 1 && desc->plane1_offset != 0)
         PAN_WDDM_SHARED_REJECT("plane1_offset", desc->plane1_offset,
                                "is not 0 for a one-plane layout");
      if (desc->layout_class != PAN_WDDM_SHARED_LAYOUT_LINEAR &&
          desc->layout_class != PAN_WDDM_SHARED_LAYOUT_AFBC &&
          desc->layout_class != PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED &&
          desc->layout_class != PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR)
         PAN_WDDM_SHARED_REJECT("layout_class", desc->layout_class,
                                "is not linear, AFBC, u-interleaved or video");
      /* 视频线性是线性修饰符的两平面布局；其余类别必须是表里这个修饰符那一行
       * 类别。 */
      if (desc->layout_class == PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR) {
         if (mod_row->layout_class != PAN_WDDM_SHARED_LAYOUT_LINEAR ||
             desc->plane_count != 2)
            PAN_WDDM_SHARED_REJECT("layout_class", desc->layout_class,
                                   "a video layout is not linear with two planes");
      } else if (desc->layout_class != mod_row->layout_class) {
         PAN_WDDM_SHARED_REJECT("modifier", desc->modifier,
                                "does not match the layout class in the "
                                "shareable layout table");
      }
      if (desc->row_pitch == 0 || desc->row_pitch > PAN_WDDM_SHARED_MAX_PITCH)
         PAN_WDDM_SHARED_REJECT("row_pitch", desc->row_pitch,
                                "is 0 or above 262144");
      if ((desc->row_pitch % mod_row->pitch_align) != 0)
         PAN_WDDM_SHARED_REJECT("row_pitch", desc->row_pitch,
                                "is not a multiple of the row pitch alignment "
                                "of its modifier");
      if (desc->image_size == 0)
         PAN_WDDM_SHARED_REJECT("image_size", desc->image_size, "is zero");
      if (desc->image_size > desc->heap_byte_size)
         PAN_WDDM_SHARED_REJECT("image_size", desc->image_size,
                                "is larger than the heap");
      if (desc->slice_pitch != 0 &&
          (desc->slice_pitch % PAN_WDDM_SHARED_PITCH_ALIGN) != 0)
         PAN_WDDM_SHARED_REJECT("slice_pitch", desc->slice_pitch,
                                "is not a multiple of 64");
      if (desc->plane1_offset >= desc->image_size)
         PAN_WDDM_SHARED_REJECT("plane1_offset", desc->plane1_offset,
                                "is not inside the image");
   }
   return 1;

#undef PAN_WDDM_SHARED_REJECT
}

/* 描述块的核对（文件头第三节）三个读者（D3D 用户态驱动、PanVK、kmod 的 Vulkan
 * 导入档）的判定。合格回 1；不合格回 0，并把第一处不合格的字段名、原值与英文原因
 * 短语交给调用方（三者都可以为空）。alloc_size 是这个分配在内核里的实际字节数
 * （RKG_ALLOC_PRIV2.Size），堆与图像都要放得进它。
 *
 * 布局类别 4 按布局一节开头的原因拒绝：这类描述块只由 D3D12 用户态驱动打开。 */
static inline int
pan_wddm_shared_desc_check(const void *data, size_t size, uint64_t alloc_size,
                           const char **field, uint64_t *value,
                           const char **reason)
{
   int result =
      pan_wddm_shared_desc_check_common(data, size, alloc_size, field, value,
                                        reason);

   if (result != PAN_WDDM_SHARED_CHECK_LAYOUT)
      return result == PAN_WDDM_SHARED_CHECK_HEAP_ONLY;
   return pan_wddm_shared_desc_check_layout(
      (const struct pan_wddm_shared_desc *)data, field, value, reason);
}

/* D3D12 用户态驱动对描述块的核对：创建方写完之后自核一次，打开方认描述块时核一次。
 * 与公共核对同一份通用三节，布局一侧多认布局类别 4（D3D12 之间按同一组建图参数重建
 * 深度模板布局）。合格回 1；不合格回 0，字段名、原值与英文原因短语同上。
 *
 * 判定次序（第一处不合格即返回）
 *   1. 通用三节不合格时按它的原因拒绝；只建堆的描述块合格；
 *   2. 不是"带资源、不是缓冲、类别 4"的，交布局一节（与公共核对同一结果，那里已
 *      排除类别 4）
 *   3. 类别 4 的规则见下。这类描述块的修饰符与行距都不按可共享布局表核：打开方不按
 *      记下的布局重建，而是按还原的资源描述与堆的 CPU 可见性算普通掩码建图像，建成
 *      后的查询交回同一组修饰符、平面数与整幅大小即算对上。类别 4 收的形状是一维、
 *      二维与三维纹理（深度模板、多采样纹理与修饰符在表外的二维颜色纹理也在其中），
 *      缓冲走布局一节；运行时填回的行主序布局三种维度都收。
 */
static inline int
pan_wddm_shared_desc_check_d3d12(const void *data, size_t size,
                                 uint64_t alloc_size, const char **field,
                                 uint64_t *value, const char **reason)
{
   const struct pan_wddm_shared_desc *desc;
   int result =
      pan_wddm_shared_desc_check_common(data, size, alloc_size, field, value,
                                        reason);

   if (result != PAN_WDDM_SHARED_CHECK_LAYOUT)
      return result == PAN_WDDM_SHARED_CHECK_HEAP_ONLY;
   desc = (const struct pan_wddm_shared_desc *)data;
   if (desc->resource_type == PAN_WDDM_SHARED_RT_BUFFER ||
       desc->layout_class != PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD)
      return pan_wddm_shared_desc_check_layout(desc, field, value, reason);

#define PAN_WDDM_SHARED_REJECT(f, v, r)                                        \
   do {                                                                        \
      if (field != NULL)                                                       \
         *field = (f);                                                         \
      if (value != NULL)                                                       \
         *value = (uint64_t)(v);                                               \
      if (reason != NULL)                                                      \
         *reason = (r);                                                        \
      return 0;                                                                \
   } while (0)

   /* 资源类型不再另核：通用三节已把取值限到缓冲、一维、二维、三维四种，缓冲在这一
    * 支之外，剩下三种都收。资源标志与采样数同样不另核：深度模板、一维、三维与多采样
    * 都写这一类，创造条件是"D3D11 一侧本来就不能共享"，四种形状各自的原因写在
    * 创建方（d3d12_shared.c）。
    * 布局字段同样不另核（通用三节已限到 UNDEFINED 与 ROW_MAJOR）D3D12 运行时把分配
    * 信息回答的布局填进建立入口的描述，一维、三维与二维颜色纹理都可能以不带
    * pRowMajorLayout 的 ROW_MAJOR 到达（开发板实测：ResourceType=2 Width=256、
    * ResourceType=4 32x32x4，以及 ResourceType=3 64x64 R8_UNORM，Flags=0x10
    * Layout=1），创建方按普通掩码建；还原出的描述同样不带 pRowMajorLayout，打开方
    * 算出同一个掩码（d3d12_layout_rules_layout_mask 只对带 pRowMajorLayout 的描述
    * 取仅线性掩码）。应用显式要的二维行主序（带 pRowMajorLayout）走线性一类，不写
    * 类别 4。 */
   /* 这种描述块不写头部、不走跨 API 打开、不由 PanVK 导出：三位都置不上。 */
   if ((desc->flags & (PAN_WDDM_SHARED_DESC_F_CROSS_API |
                       PAN_WDDM_SHARED_DESC_F_HEAD_VALID |
                       PAN_WDDM_SHARED_DESC_F_VK_EXPORT)) != 0)
      PAN_WDDM_SHARED_REJECT("flags", desc->flags,
                             "a D3D12 rebuild layout carries no cross-API, head "
                             "or Vulkan export bit");
   /* 修饰符是线性，或 ARM 厂商号（第 56～63 位为 0x08）下的任一种：深度模板在开发板
    * 上是 AFBC 16x16 SPARSE，多重采样与小尺寸是 u-interleaved，CPU 可见的堆上是
    * 线性，三者都要收。 */
   if (desc->modifier != PAN_WDDM_SHARED_MOD_LINEAR &&
       (desc->modifier >> 56) != 0x08u)
      PAN_WDDM_SHARED_REJECT("modifier", desc->modifier,
                             "is not linear or an ARM modifier");
   if (desc->plane_count != 1 && desc->plane_count != 2)
      PAN_WDDM_SHARED_REJECT("plane_count", desc->plane_count, "is not 1 or 2");
   /* 打开方按参数重建，不按这三个字段放置：它们必须是 0，否则写者与读者对布局的
    * 理解已经不一致。 */
   if (desc->row_pitch != 0)
      PAN_WDDM_SHARED_REJECT("row_pitch", desc->row_pitch,
                             "is not 0 for a D3D12 rebuild layout");
   if (desc->slice_pitch != 0)
      PAN_WDDM_SHARED_REJECT("slice_pitch", desc->slice_pitch,
                             "is not 0 for a D3D12 rebuild layout");
   if (desc->plane1_offset != 0)
      PAN_WDDM_SHARED_REJECT("plane1_offset", desc->plane1_offset,
                             "is not 0 for a D3D12 rebuild layout");
   if (desc->image_size == 0)
      PAN_WDDM_SHARED_REJECT("image_size", desc->image_size, "is zero");
   if (desc->image_size > desc->heap_byte_size)
      PAN_WDDM_SHARED_REJECT("image_size", desc->image_size,
                             "is larger than the heap");
   return 1;

#undef PAN_WDDM_SHARED_REJECT
}

/* ---- 四、D3D11 一侧能否按描述块打开 -------------------------------------- */

/* D3D11 共享不了的资源标志：深度模板与跨适配器的组合不是 D3D11 能共享的形状，
 * 受保护内容要受保护资源会话。 */
#define PAN_WDDM_SHARED_RF_D3D11_UNOPENABLE                                     \
   (PAN_WDDM_SHARED_RF_DEPTH_STENCIL | PAN_WDDM_SHARED_RF_CROSS_ADAPTER |       \
    PAN_WDDM_SHARED_RF_CONTENT_PROTECTION)

/* pan_wddm_shared_desc_d3d11_check 的结果。 */
#define PAN_WDDM_SHARED_D3D11_OK 0
/* 不是 D3D11 能打开的形状：不带资源、不是二维纹理、多重采样、两平面或带上面三种
 * 资源标志之一。 */
#define PAN_WDDM_SHARED_D3D11_SHAPE 1
/* 形状可以，但不带 CROSS_API：创建方的布局与共用布局函数不同，打开方复现不了。 */
#define PAN_WDDM_SHARED_D3D11_NOT_CROSS_API 2

/* 一份已过 pan_wddm_shared_desc_check 的描述块能不能当作 D3D11 纹理按描述块打开。
 * D3D 用户态驱动按描述块打开 D3D12 的共享资源与 PanVK 按 D3D11 纹理句柄导入带
 * 描述块的资源都调这一个函数。判定次序（第一处不合格即返回）
 *   1. 带资源（HAS_RESOURCE）
 *   2. 资源是二维纹理；
 *   3. 单采样；
 *   4. 单平面（视频两平面格式的创建方写有效头部，按头部的视频路线打开）
 *   5. CROSS_API 置位。排在资源与形状之后：只有堆或只有缓冲的描述块本来就不置
 *      这一位，原因要写"不带资源""不是二维纹理"，而不是"布局复现不了"；
 *   6. 资源标志不带 PAN_WDDM_SHARED_RF_D3D11_UNOPENABLE 的任一位。
 * 合格回 PAN_WDDM_SHARED_D3D11_OK；否则回另两种结果之一，并把第一处不合格的
 * 字段名、原值与英文原因短语交给调用方（三者都可以为空）。 */
static inline int
pan_wddm_shared_desc_d3d11_check(const struct pan_wddm_shared_desc *desc,
                                 const char **field, uint64_t *value,
                                 const char **reason)
{
   const char *f = NULL;
   uint64_t v = 0;
   const char *r = NULL;
   int result = PAN_WDDM_SHARED_D3D11_SHAPE;

   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0) {
      f = "flags";
      v = desc->flags;
      r = "has no resource description, a D3D11 texture needs one";
   } else if (desc->resource_type != PAN_WDDM_SHARED_RT_TEXTURE2D) {
      f = "resource_type";
      v = desc->resource_type;
      r = "is not a 2D texture, a D3D11 shared texture is one";
   } else if (desc->sample_count != 1) {
      f = "sample_count";
      v = desc->sample_count;
      r = "is not one sample, the D3D11 driver opens single-sampled textures "
          "only";
   } else if (desc->plane_count != 1) {
      f = "plane_count";
      v = desc->plane_count;
      r = "is not 1, a two-plane video layout is opened from the head only";
   } else if ((desc->flags & PAN_WDDM_SHARED_DESC_F_CROSS_API) == 0) {
      f = "flags";
      v = desc->flags;
      r = "has no CROSS_API bit, the creator's layout differs from the shared "
          "layout and cannot be reproduced";
      result = PAN_WDDM_SHARED_D3D11_NOT_CROSS_API;
   } else if ((desc->resource_flags & PAN_WDDM_SHARED_RF_D3D11_UNOPENABLE) !=
              0) {
      f = "resource_flags";
      v = desc->resource_flags;
      r = "has a depth stencil, cross adapter or protected content flag, which "
          "a D3D11 texture cannot share";
   } else {
      result = PAN_WDDM_SHARED_D3D11_OK;
   }

   if (field != NULL)
      *field = f;
   if (value != NULL)
      *value = v;
   if (reason != NULL)
      *reason = r;
   return result;
}

/* 一份已过 pan_wddm_shared_desc_check 的描述块能不能当作 D3D11 缓冲按描述块打开
 * （D3D 用户态驱动的描述块一路调它）。与纹理那一条同一组判定，去掉二维、单平面
 * 与 CROSS_API 三项：缓冲没有图像布局，跨 API 位记的是"图像的布局能按共用函数
 * 复现"，对缓冲既不成立也不影响能否打开。
 *   1. 带资源（HAS_RESOURCE）；
 *   2. 资源是缓冲；
 *   3. 单采样（D3D12 的缓冲没有采样数，这一条是防线）；
 *   4. 资源标志不带 PAN_WDDM_SHARED_RF_D3D11_UNOPENABLE 的任一位。
 * 返回 PAN_WDDM_SHARED_D3D11_OK 或 PAN_WDDM_SHARED_D3D11_SHAPE，并按上面三处
 * 写出第一处不合格的字段名、原值与英文原因短语（三者都可以为空）。 */
static inline int
pan_wddm_shared_desc_d3d11_buffer_check(const struct pan_wddm_shared_desc *desc,
                                        const char **field, uint64_t *value,
                                        const char **reason)
{
   const char *f = NULL;
   uint64_t v = 0;
   const char *r = NULL;
   int result = PAN_WDDM_SHARED_D3D11_SHAPE;

   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0) {
      f = "flags";
      v = desc->flags;
      r = "has no resource description, a D3D11 buffer needs one";
   } else if (desc->resource_type != PAN_WDDM_SHARED_RT_BUFFER) {
      f = "resource_type";
      v = desc->resource_type;
      r = "is not a buffer, a D3D11 shared buffer is one";
   } else if (desc->sample_count != 1) {
      f = "sample_count";
      v = desc->sample_count;
      r = "is not one sample";
   } else if ((desc->resource_flags & PAN_WDDM_SHARED_RF_D3D11_UNOPENABLE) !=
              0) {
      f = "resource_flags";
      v = desc->resource_flags;
      r = "has a depth stencil, cross adapter or protected content flag, which "
          "a D3D11 buffer cannot share";
   } else {
      result = PAN_WDDM_SHARED_D3D11_OK;
   }

   if (field != NULL)
      *field = f;
   if (value != NULL)
      *value = v;
   if (reason != NULL)
      *reason = r;
   return result;
}

#if defined(__cplusplus)
} /* extern "C" */
#endif

#undef PAN_WDDM_SHARED_STATIC_ASSERT

#endif /* PAN_WDDM_SHARED_DESC_H */
