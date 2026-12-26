/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9SharedDesc_test.cpp --
 *    D3D9SharedDesc.h 纯逻辑的 PC 单测：D3D9 打开 D3D12 用户态驱动建的共享资源
 *    时的来源判定（含四种视频格式退回头部）、D3D9 特有的四条拒绝、格式换算与
 *    各级子资源的自然几何。
 *
 *    输入三类：
 *      · 开发板实测的头部与描述块：dwm 的共享面（1920x1080、DXGI 87、
 *        MiscFlags 0x2、BindFlags 0xa8、行距 7680）、交换链缓冲的 MiscFlags
 *        0x20002、Vulkan 与 PanVK 导出的描述块、深度模板形状、共享缓冲、第 1 版
 *        描述块；
 *      · D3D12 共享计划的形状（与 SharedDesc_test.cpp 的三张纹理同源）：256x256
 *        B8G8R8A8 渲染目标按 AFBC 0x51（头部有效）、256x256 R8G8B8A8 UAV 按
 *        16x16 交错（头部全 0）、64x64 R8G8B8A8 7 级 mip 线性（头部有效）。行距、
 *        图像大小与总长由两个前端共用的布局函数 pan_wddm_shared_layout 按创建方
 *        同一组属性算出（不手工推演）；
 *      · 枚举里"未指定"一类取值：DXGI_FORMAT_UNKNOWN（0）、资源类型与纹理布局的
 *        未定值（0）、SampleQuality 0、资源标志 NONE。
 *
 *    期望值取自参考实现的输出的同一组值：第 1b
 *    节是 23 个 DXGI 格式的结论，第 2 节是子资源几何，第 3 节是 AFBC 0x51 的
 *    WSI 行距。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 登记（仅 x64 host，原因同那里的
 *    d3d10umd_* 纯逻辑单测）。布局函数所在的 libpanfrost_dep 在 subdir('kmod')
 *    之后才定义、这里看不到，所以把那份函数与它要的几个源文件直接编进本目标
 *    （与 d3d10umd_shared_desc 一项编的是同一份文件与同一组依赖）。
 * 文档：D9-RES-SHR
 */

/* pan_format.h 先于 pan_layout.h 包含：pan_layout.h 把 gen_macros.h、u_format.h
 * 一类头包在 extern "C" 里，C++ 语境下其中的模板类编不过（"templates must have
 * C++ linkage"）。与 SharedDesc_test.cpp 同一处前提。 */
#include "../../../../panfrost/lib/pan_format.h"

#include "../../../../panfrost/lib/pan_wddm_shared_layout.h"
#include "../../../../panfrost/lib/pan_image.h"
#include "../../../../panfrost/lib/pan_mod.h"

#include "D3D9SharedDesc.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 两个命名空间都有 Plan、PlanOf 与 SourceOfOpen。实参里的 Reject 属于
 * d3d10umd_shared_desc，不写限定名时 ADL 会把两边的 PlanOf、SourceOfOpen 一起放
 * 进候选集，调用有歧义；所以本头的入口一律写 d9::，描述块的那一份写 d10::。 */
namespace d10 = d3d10umd_shared_desc;
namespace d9 = d3d10umd_d9shared;

using d10::RES_FLAG_RENDER_TARGET;
using d10::RES_FLAG_SHADER_RESOURCE;
using d10::RES_FLAG_UNORDERED_ACCESS;
using d10::Reject;
using d10::SOURCE_DESCRIPTION;
using d10::SOURCE_HEAD;
using d10::Source;

/* 这两个名字只在 d3d10umd_d9shared 里有，按名字引入不会歧义。 */
using d9::FormatOf;
using d9::LevelOf;

using namespace d3d10umd_d9alloc;

/* 开发板的 GPU 是 G610（panfrost 的 v10，与 SharedDesc_test.cpp 同一取值）。 */
#define TEST_ARCH 10

#define TEST_MOD_U_INTERLEAVED PAN_WDDM_SHARED_MOD_U_INTERLEAVED
#define TEST_MOD_AFBC_051 PAN_WDDM_SHARED_MOD_AFBC_0X51

/* 开发板实测：普通 D3D12 堆的描述 Flags=0x26、Alignment=65536；提交纹理的隐含
 * 堆是 0xa6（另带 0x80）。 */
#define TEST_HEAP_FLAGS 0x26u
#define TEST_HEAP_FLAGS_IMPLICIT 0xa6u
#define TEST_HEAP_ALIGN 65536u

static int g_failures;
static unsigned g_checks;

#define CHECK(cond)                                                            \
   do {                                                                        \
      ++g_checks;                                                              \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

#define CHECK_MSG(cond, ...)                                                   \
   do {                                                                        \
      ++g_checks;                                                              \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                  \
         fprintf(stderr, __VA_ARGS__);                                         \
         fprintf(stderr, "\n");                                                \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 一段资源级私有数据：头部 56 字节 + 描述块 152 字节。 */
struct Private {
   unsigned char bytes[PAN_WDDM_SHARED_PRIV_BYTES];
};

/* 拒绝原因原文（与 D3D9SharedDesc.h 里的常量串逐字相同：日志与单测共用一份）。 */
static const char *const REASON_VIDEO =
   "is a D3D9 video format, which opens through the RKG_SURF_PRIV head only";
static const char *const REASON_NOT_TRANSLATED =
   "is not a format the D3D9 driver translates";
static const char *const REASON_DEPTH =
   "is a depth format, D3D9 does not share depth-stencil surfaces";
static const char *const REASON_LAYERS =
   "is not 1, D3D9 has no texture arrays";

/* 布局里的 WSI 行距：取创建方与 PanVK 导出共用的唯一行距函数
 * pan_wddm_shared_wsi_row_pitch，单测不另写一份。 */
static uint32_t
layout_wsi_row_pitch(const struct pan_image_layout *layout,
                     enum pipe_format format, uint64_t modifier)
{
   return pan_wddm_shared_wsi_row_pitch(TEST_ARCH, format, modifier, layout, 0);
}

/* 描述块的骨架：堆字段取开发板实测的普通堆（L0、CPU 不可访问、0x26、65536），
 * 资源与布局由各用例填。 */
static struct pan_wddm_shared_desc
desc_base(unsigned format, unsigned width, unsigned height, unsigned mip_levels,
          unsigned layers, unsigned resource_flags)
{
   struct pan_wddm_shared_desc d = {};

   d.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   d.version = PAN_WDDM_SHARED_DESC_VERSION;
   d.size = sizeof(struct pan_wddm_shared_desc);
   d.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
             PAN_WDDM_SHARED_DESC_F_CROSS_API;
   d.compat_flags = 0;

   d.heap_byte_size = 0;   /* 由 layout_into_desc 填 */
   d.heap_alignment = TEST_HEAP_ALIGN;
   d.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   d.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   d.heap_flags = TEST_HEAP_FLAGS;

   d.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   d.format = format;
   d.width = width;
   d.height = height;
   d.depth_or_array_size = layers;
   d.mip_levels = mip_levels;
   d.sample_count = 1;
   d.sample_quality = 0;
   d.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   d.resource_flags = resource_flags;
   /* 版本 3 的块自带绑定位：按资源标志换出的三位。 */
   d.bind_flags =
      pan_wddm_shared_bind_flags_of_resource_flags(resource_flags);
   d.plane_count = 1;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   return d;
}

/* 按共享布局函数算一次，把修饰符、行距、图像大小与堆大小填进描述块。 */
static bool
layout_into_desc(struct pan_wddm_shared_desc *d, enum pipe_format format,
                 uint64_t modifier, uint32_t explicit_row_pitch)
{
   struct pan_image_layout layout = {};

   if (!pan_wddm_shared_layout(TEST_ARCH, format, MALI_TEXTURE_DIMENSION_2D,
                               d->width, d->height, d->depth_or_array_size,
                               d->mip_levels, modifier, explicit_row_pitch,
                               &layout))
      return false;

   d->layout_class = pan_wddm_shared_layout_class_of(modifier);
   d->modifier = modifier;
   d->row_pitch = layout_wsi_row_pitch(&layout, format, modifier);
   d->image_size = layout.data_size_B;
   d->slice_pitch = 0;
   d->plane1_offset = 0;
   d->heap_byte_size = layout.data_size_B;
   return true;
}

/* 打包成资源级私有数据。head 为空时头部全 0。 */
static void
pack(struct Private *p, const struct pan_wddm_shared_head *head,
     const struct pan_wddm_shared_desc *d)
{
   CHECK(pan_wddm_shared_priv_pack(head, d, p->bytes, sizeof p->bytes));
}

/* 只写 56 字节头部（现有头部一路的输入：D3D11 建的共享资源、dwm 的共享面）。 */
static void
pack_head_only(struct Private *p, const struct pan_wddm_shared_head *head)
{
   memset(p, 0, sizeof *p);
   memcpy(p->bytes, head, sizeof *head);
}

/* 打开方按描述块导入时的布局核对，三步与 panfrost_resource_from_handle 对
 * WINSYS_HANDLE_TYPE_WDDM_ALLOCATION 的走法相同（src/gallium/drivers/panfrost/
 * pan_resource.c）：先用打开方的 pipe 格式、描述块记的修饰符与行距重算布局
 * （pan_wddm_shared_layout），再取六项布局事实（pan_wddm_shared_layout_facts_of），
 * 最后与描述块逐项比（pan_wddm_shared_layout_check）。
 *
 * open_format 是打开方（D3D9）把描述块的 DXGI 值换成的 pipe 格式；sRGB 值换出的
 * 是 UNORM 格式。行距取描述块的 row_pitch，与 D3D9Resource.cpp 填 whandle.stride
 * 的口径相同；多级与多层的布局不看它，与共用布局函数的前提一致。
 *
 * 回真表示描述块记的布局与打开方算出的布局逐项相同，diff 写接受（item 为 NONE）；
 * 回假时 diff 写第一处差异（哪一项、两侧的值与英文原因）。 */
static bool
import_check(const struct pan_wddm_shared_desc *d, enum pipe_format open_format,
             struct pan_wddm_shared_diff *diff)
{
   struct pan_image_layout layout = {};
   struct pan_wddm_shared_layout_facts facts = {};

   if (!pan_wddm_shared_layout(TEST_ARCH, open_format,
                               MALI_TEXTURE_DIMENSION_2D, d->width, d->height,
                               d->depth_or_array_size, d->mip_levels,
                               d->modifier, (uint32_t)d->row_pitch, &layout))
      return false;
   (void)pan_wddm_shared_layout_facts_of(TEST_ARCH, open_format, d->modifier,
                                        d->depth_or_array_size, 1, &layout,
                                        NULL, &facts);
   return pan_wddm_shared_layout_check(d, &facts, diff);
}

/* 开发板实测的 dwm 共享面：1920x1080 B8G8R8A8（87）、MiscFlags 0x2、
 * BindFlags 0xa8、行距 7680、线性。 */
static struct pan_wddm_shared_head
dwm_head(void)
{
   struct pan_wddm_shared_head h = {};

   h.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   h.version = PAN_WDDM_SHARED_HEAD_VERSION;
   h.flags = 0;
   h.width = 1920;
   h.height = 1080;
   h.pitch = 7680;
   h.format = 87;
   h.bind_flags = 0xa8;
   h.misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   h.mip_levels = 1;
   h.array_size = 1;
   h.sample_count = 1;
   h.reserved = 0;
   h.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   return h;
}

/* D3D9 自己建的共享渲染目标纹理头部：64x64 A8R8G8B8、渲染目标 | 着色器资源 |
 * 呈现、MiscFlags 0x2、行距 256。字段由 D3D9Alloc.h 的 surf_priv_fill 算（建资源
 * 一侧写的就是这一组值），再按 RKG_SURF_PRIV 的布局抄进头部：D3D9SurfPriv 是同一
 * 套字段的纯逻辑镜像（多一个 reserved），D3D9Resource.cpp 逐字段抄进契约结构，
 * 两者不按字节相同，不能直接 memcpy。 */
static struct pan_wddm_shared_head
d3d9_self_shared_head(void)
{
   D3D9AllocInfo in = {};
   D3D9SurfPriv priv = {};
   struct pan_wddm_shared_head h = {};

   in.format = FMT_A8R8G8B8;
   in.surf_count = 1;
   in.mip_levels = 1;
   in.render_target = true;
   in.texture = true;
   in.shared = true;
   CHECK(surf_priv_fill(&in, 64, 64, pitch_for(64, 4), &priv));

   h.magic = priv.magic;
   h.version = (uint16_t)priv.version;
   h.flags = (uint16_t)priv.flags;
   h.width = priv.width;
   h.height = priv.height;
   h.pitch = priv.pitch;
   h.format = priv.format;
   h.bind_flags = priv.bind_flags;
   h.misc_flags = priv.misc_flags;
   h.mip_levels = priv.mip_levels;
   h.array_size = priv.array_size;
   h.sample_count = priv.sample_count;
   h.reserved = priv.reserved;
   h.modifier = priv.modifier;
   return h;
}

/* 头部有效的 D3D12 资源（线性多 mip、AFBC 0x51 两类）：头部按同一布局填。 */
static struct pan_wddm_shared_head
valid_head(const struct pan_wddm_shared_desc *d)
{
   struct pan_wddm_shared_head h = {};

   h.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   h.version = PAN_WDDM_SHARED_HEAD_VERSION;
   h.width = d->width;
   h.height = d->height;
   h.pitch = (uint32_t)d->row_pitch;
   h.format = d->format;
   h.bind_flags = (d->resource_flags & RES_FLAG_RENDER_TARGET)
                     ? PAN_WDDM_SHARED_BIND_RENDER_TARGET
                     : PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   h.misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   h.mip_levels = d->mip_levels;
   h.array_size = d->depth_or_array_size;
   h.sample_count = 1;
   h.reserved = 0;
   h.modifier = d->modifier;
   return h;
}

/* ---- 三张 D3D12 纹理（与 SharedDesc_test.cpp 同源） ------------------------ */

static void
texture_rt(struct Private *p, uint64_t *alloc_size)
{
   struct pan_wddm_shared_desc d =
      desc_base(87, 256, 256, 1, 1,
                RES_FLAG_RENDER_TARGET | RES_FLAG_SHADER_RESOURCE);
   struct pan_wddm_shared_head head;

   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM, TEST_MOD_AFBC_051,
                          0));
   d.flags |= PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   head = valid_head(&d);
   pack(p, &head, &d);
   *alloc_size = d.heap_byte_size;
}

static void
texture_uav(struct Private *p, uint64_t *alloc_size)
{
   struct pan_wddm_shared_desc d =
      desc_base(28, 256, 256, 1, 1,
                RES_FLAG_SHADER_RESOURCE | RES_FLAG_UNORDERED_ACCESS);

   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          TEST_MOD_U_INTERLEAVED, 0));
   pack(p, NULL, &d);
   *alloc_size = d.heap_byte_size;
}

static void
texture_mips(struct Private *p, uint64_t *alloc_size)
{
   struct pan_wddm_shared_desc d =
      desc_base(28, 64, 64, 7, 1, RES_FLAG_SHADER_RESOURCE);
   struct pan_wddm_shared_head head;

   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.flags |= PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   head = valid_head(&d);
   pack(p, &head, &d);
   *alloc_size = d.heap_byte_size;
}

/* 两块视频格式的描述块。NV12 两平面（色度平面在亮度最后一行之后，与
 * pan_wddm_shared_desc_test 的同一块同形），YUY2 单平面。 */
static void
nv12_desc(struct pan_wddm_shared_desc *d)
{
   *d = desc_base(DXGIF_NV12, 256, 256, 1, 1, RES_FLAG_SHADER_RESOURCE);
   d->layout_class = PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR;
   d->modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   d->row_pitch = 256;
   d->image_size = 256u * 256u * 3u / 2u;
   d->slice_pitch = 0;
   d->plane1_offset = 256u * 255u;
   d->plane_count = 2;
   d->heap_byte_size = d->image_size;
}

static void
yuy2_desc(struct pan_wddm_shared_desc *d)
{
   *d = desc_base(DXGIF_YUY2, 64, 64, 1, 1, RES_FLAG_SHADER_RESOURCE);
   d->layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   d->modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   d->row_pitch = 256;
   d->image_size = 64u * 256u;
   d->slice_pitch = 0;
   d->plane1_offset = 0;
   d->plane_count = 1;
   d->heap_byte_size = d->image_size;
}

/* ---- 一、来源判定（S1～S12） ---------------------------------------------- */

static void
test_source_of_open(void)
{
   struct Private p;
   struct pan_wddm_shared_desc d;
   struct pan_wddm_shared_head head;
   Reject fallback;
   uint64_t alloc_size = 0;

   /* S1：开发板实测的 dwm 共享面只有 56 字节头部（D3D11 建的共享资源）。 */
   head = dwm_head();
   pack_head_only(&p, &head);
   CHECK(d9::SourceOfOpen(p.bytes, PAN_WDDM_SHARED_HEAD_BYTES, true, 8355840u,
                          &fallback) == SOURCE_HEAD);
   CHECK(fallback.field == NULL);

   /* S2：D3D9 自己建的共享渲染目标纹理头部（56 字节）。 */
   head = d3d9_self_shared_head();
   CHECK(head.magic == PAN_WDDM_SHARED_HEAD_MAGIC);
   CHECK(head.version == PAN_WDDM_SHARED_HEAD_VERSION);
   CHECK(head.format == DXGI_B8G8R8A8_UNORM);
   CHECK(head.bind_flags == (BIND_RENDER_TARGET | BIND_SHADER_RESOURCE |
                             BIND_PRESENT));
   CHECK(head.misc_flags == MISC_SHARED);
   CHECK(head.pitch == 256);
   pack_head_only(&p, &head);
   CHECK(d9::SourceOfOpen(p.bytes, PAN_WDDM_SHARED_HEAD_BYTES, true, 65536u,
                          &fallback) == SOURCE_HEAD);
   CHECK(fallback.field == NULL);

   /* S3：AFBC 0x51 的渲染目标，头部有效（不带呈现用途）：描述块优先。 */
   texture_rt(&p, &alloc_size);
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, true, alloc_size, &fallback) ==
                          SOURCE_DESCRIPTION);
   CHECK(fallback.field == NULL);

   /* S4：16x16 交错的 UAV，头部全 0：描述块一路。 */
   texture_uav(&p, &alloc_size);
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, true, alloc_size, &fallback) ==
                          SOURCE_DESCRIPTION);
   CHECK(fallback.field == NULL);

   /* S5：7 级线性 mip，头部有效：描述块一路。 */
   texture_mips(&p, &alloc_size);
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, true, alloc_size, &fallback) ==
                          SOURCE_DESCRIPTION);
   CHECK(fallback.field == NULL);

   /* S6：同一块清掉 CROSS_API：描述块按 D3D11 的条件不合格，头部有效，退回头部，
    * fallback 写描述块的第一处不合格（flags 与那条原因）。 */
   d = desc_base(28, 64, 64, 7, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.flags |= PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   d.flags &= ~(uint32_t)PAN_WDDM_SHARED_DESC_F_CROSS_API;
   head = valid_head(&d);
   pack(&p, &head, &d);
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, true, d.heap_byte_size,
                          &fallback) == SOURCE_HEAD);
   CHECK(fallback.field != NULL && strcmp(fallback.field, "flags") == 0);
   CHECK(fallback.reason != NULL &&
         strstr(fallback.reason, "has no CROSS_API bit") != NULL);

   /* S7：S4 清掉 CROSS_API（头部全 0）：仍走描述块一路，由那一路写拒绝。 */
   texture_uav(&p, &alloc_size);
   ((struct pan_wddm_shared_desc *)(p.bytes + PAN_WDDM_SHARED_HEAD_BYTES))->flags
      &= ~(uint32_t)PAN_WDDM_SHARED_DESC_F_CROSS_API;
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, true, alloc_size, &fallback) ==
                          SOURCE_DESCRIPTION);
   CHECK(fallback.field == NULL);

   /* S8：NV12 两平面视频描述块，头部有效：头部（两平面布局只有头部的视频路线
    * 建得出），fallback 写 plane_count —— 描述块自身的核对已过，这一条出自
    * "D3D11 能不能按描述块打开"的平面数。 */
   nv12_desc(&d);
   head = valid_head(&d);
   pack(&p, &head, &d);
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, true, d.heap_byte_size,
                          &fallback) == SOURCE_HEAD);
   CHECK(fallback.field != NULL && strcmp(fallback.field, "plane_count") == 0);
   CHECK(fallback.value == 2);

   /* S9：YUY2 单平面视频描述块，头部有效：描述块合格，但格式是 D3D9 视频格式，
    * 退回头部，写出格式与原因。 */
   yuy2_desc(&d);
   head = valid_head(&d);
   pack(&p, &head, &d);
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, true, d.heap_byte_size,
                          &fallback) == SOURCE_HEAD);
   CHECK(fallback.field != NULL && strcmp(fallback.field, "format") == 0);
   CHECK(fallback.value == DXGIF_YUY2);
   CHECK(fallback.reason != NULL && strcmp(fallback.reason, REASON_VIDEO) == 0);

   /* S10：S9 头部魔数清 0：头部无效，没有更合适的问法，按描述块一路（由那一路
    * 按格式拒绝，见 P9）。 */
   head = valid_head(&d);
   head.magic = 0;
   pack(&p, &head, &d);
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, true, d.heap_byte_size,
                          &fallback) == SOURCE_DESCRIPTION);
   CHECK(fallback.field == NULL);

   /* S11：头部有效、MiscFlags 0x20002（开发板实测的交换链缓冲）加合格描述块：
    * 呈现用途例外，按头部。 */
   d = desc_base(28, 64, 64, 7, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.flags |= PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   head = valid_head(&d);
   head.bind_flags &= ~(uint32_t)PAN_WDDM_SHARED_BIND_PRESENT;
   head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED |
                     PAN_WDDM_SHARED_MISC_DISPLAYABLE_SURFACE;
   CHECK(head.misc_flags == 0x20002u);
   pack(&p, &head, &d);
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, true, d.heap_byte_size,
                          &fallback) == SOURCE_HEAD);
   CHECK(fallback.field == NULL);

   /* S12：S5 但拿不到打开的分配大小：照旧按描述块一路（不去猜堆大小）。 */
   texture_mips(&p, &alloc_size);
   CHECK(d9::SourceOfOpen(p.bytes, sizeof p.bytes, false, 0, &fallback) ==
                          SOURCE_DESCRIPTION);
   CHECK(fallback.field == NULL);
}

/* ---- 二、格式换算（F1：脚本第 1b 节的 23 个 DXGI 值） ---------------------- */

struct FormatCase {
   uint32_t dxgi;
   uint32_t d3d9;      /* 0 = 拒绝 */
   const char *reason; /* 拒绝时的原因原文 */
};

/* 期望值与脚本第 1b 节逐行相同：13 个打开（含 115 → 26、10 → 113、三个 _SRGB
 * 值解回 UNORM）、4 个视频格式、3 个深度格式、3 个不换算。 */
static const struct FormatCase g_format_cases[] = {
   {  0,  0, REASON_NOT_TRANSLATED },   /* DXGI_FORMAT_UNKNOWN，未指定 */
   { 10, 113, NULL },                   /* R16G16B16A16_FLOAT → A16B16G16R16F */
   { 11, 36, NULL },                    /* R16G16B16A16_UNORM → A16B16G16R16 */
   { 24, 31, NULL },                    /* R10G10B10A2_UNORM → A2B10G10R10 */
   { 27,  0, REASON_NOT_TRANSLATED },   /* R8G8B8A8_TYPELESS */
   { 28, 32, NULL },                    /* R8G8B8A8_UNORM → A8B8G8R8 */
   { 29, 32, NULL },                    /* R8G8B8A8_UNORM_SRGB → A8B8G8R8 */
   { 40,  0, REASON_DEPTH },            /* D32_FLOAT → D32F_LOCKABLE */
   { 45,  0, REASON_DEPTH },            /* D24_UNORM_S8_UINT → D24S8 */
   { 55,  0, REASON_DEPTH },            /* D16_UNORM → D16 */
   { 65, 28, NULL },                    /* A8_UNORM → A8 */
   { 71,  0, REASON_NOT_TRANSLATED },   /* BC1_UNORM */
   { 85, 23, NULL },                    /* B5G6R5_UNORM → R5G6B5 */
   { 86, 25, NULL },                    /* B5G5R5A1_UNORM → A1R5G5B5 */
   { 87, 21, NULL },                    /* B8G8R8A8_UNORM → A8R8G8B8 */
   { 88, 22, NULL },                    /* B8G8R8X8_UNORM → X8R8G8B8 */
   { 91, 21, NULL },                    /* B8G8R8A8_UNORM_SRGB → A8R8G8B8 */
   { 93, 22, NULL },                    /* B8G8R8X8_UNORM_SRGB → X8R8G8B8 */
   {100,  0, REASON_VIDEO },            /* AYUV */
   {103,  0, REASON_VIDEO },            /* NV12 */
   {104,  0, REASON_VIDEO },            /* P010 */
   {107,  0, REASON_VIDEO },            /* YUY2 */
   {115, 26, NULL },                    /* B4G4R4A4_UNORM → A4R4G4B4 */
};

static void
test_format_of(void)
{
   Reject reject;

   CHECK(sizeof g_format_cases / sizeof g_format_cases[0] == 23);
   for (unsigned i = 0; i < sizeof g_format_cases / sizeof g_format_cases[0];
        ++i) {
      const struct FormatCase *c = &g_format_cases[i];
      uint32_t d3d9 = 0;

      if (c->d3d9 != 0) {
         CHECK_MSG(FormatOf(c->dxgi, &d3d9, &reject),
                   "dxgi %u should open as d3d9 %u", c->dxgi, c->d3d9);
         CHECK(d3d9 == c->d3d9);
         CHECK(reject.field == NULL);
      } else {
         CHECK_MSG(!FormatOf(c->dxgi, &d3d9, &reject),
                   "dxgi %u should be rejected", c->dxgi);
         CHECK(reject.field != NULL && strcmp(reject.field, "format") == 0);
         CHECK(reject.value == c->dxgi);
         CHECK_MSG(reject.reason != NULL &&
                   strcmp(reject.reason, c->reason) == 0,
                   "dxgi %u reason: %s", c->dxgi,
                   reject.reason ? reject.reason : "-");
      }
   }
}

/* ---- 三、模板换算（P1～P4、P16 第三项） ----------------------------------- */

static void
test_plan_of(void)
{
   struct Private p;
   struct pan_wddm_shared_desc d;
   struct pan_image_layout layout = {};
   uint64_t alloc_size = 0;
   d9::Plan plan;
   Reject reject;

   /* P1：256x256 B8G8R8A8 渲染目标按 AFBC 0x51 打开成 A8R8G8B8。 */
   texture_rt(&p, &alloc_size);
   CHECK(d9::PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(plan.d3d9_format == FMT_A8R8G8B8);
   CHECK(plan.desc.format == 87);
   CHECK(plan.desc.width == 256 && plan.desc.height == 256);
   CHECK(plan.desc.layers == 1);
   CHECK(plan.desc.mip_levels == 1);
   /* 渲染目标 0x1 → 0x20，着色器资源 0x10 → 0x8。 */
   CHECK(plan.desc.bind_flags ==
         (PAN_WDDM_SHARED_BIND_RENDER_TARGET |
          PAN_WDDM_SHARED_BIND_SHADER_RESOURCE));
   CHECK(plan.desc.bind_flags == 0x28u);
   CHECK(plan.desc.layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC);
   CHECK(plan.desc.modifier == TEST_MOD_AFBC_051);
   CHECK(plan.desc.modifier == 0x0800000000000051ull);
   CHECK(plan.desc.row_pitch == 1024u);

   /* P2：256x256 R8G8B8A8 UAV 按 16x16 交错打开成 A8B8G8R8。行距取共用布局
    * 函数算的 WSI 行距（交错块内部行距 16384 除以 16 行）。 */
   texture_uav(&p, &alloc_size);
   CHECK(d9::PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(plan.d3d9_format == FMT_A8B8G8R8);
   CHECK(plan.desc.mip_levels == 1);
   CHECK(plan.desc.bind_flags ==
         (PAN_WDDM_SHARED_BIND_SHADER_RESOURCE |
          PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS));
   CHECK((plan.desc.bind_flags & 0x8u) != 0);
   CHECK((plan.desc.bind_flags & 0x100u) != 0);
   CHECK(plan.desc.layout_class == PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED);
   CHECK(plan.desc.modifier == 0x0810000000000001ull);
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
TEST_MOD_U_INTERLEAVED, 0, &layout));
   CHECK(plan.desc.row_pitch ==
         layout_wsi_row_pitch(&layout, PIPE_FORMAT_R8G8B8A8_UNORM,
                              TEST_MOD_U_INTERLEAVED));

   /* P3：64x64 7 级线性 mip；各级的自然几何取脚本第 2 节第二组。 */
   {
      static const struct {
         unsigned width, height, pitch, slice_pitch;
      } levels[] = {
         { 64, 64, 256, 16384 },
         { 32, 32, 128, 4096 },
         { 16, 16, 64, 1024 },
         { 8, 8, 32, 256 },
         { 4, 4, 16, 64 },
         { 2, 2, 8, 16 },
         { 1, 1, 4, 4 },
      };

      texture_mips(&p, &alloc_size);
      CHECK(d9::PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
      CHECK(plan.d3d9_format == FMT_A8B8G8R8);
      CHECK(plan.desc.mip_levels == 7);
      for (unsigned level = 0; level < 7; ++level) {
         unsigned width = 0, height = 0, pitch = 0, slice_pitch = 0;

         LevelOf(&plan, level, 4, &width, &height, &pitch, &slice_pitch);
         CHECK_MSG(width == levels[level].width &&
                   height == levels[level].height,
                   "level %u size: %ux%u", level, width, height);
         CHECK_MSG(pitch == levels[level].pitch &&
                   slice_pitch == levels[level].slice_pitch,
                   "level %u pitch %u slice %u", level, pitch, slice_pitch);
      }
      /* 超出级的右移取最小值 1（宽高不为 0）。 */
      {
         unsigned width = 0, height = 0, pitch = 0, slice_pitch = 0;

         LevelOf(&plan, 7, 4, &width, &height, &pitch, &slice_pitch);
         CHECK(width == 1 && height == 1 && pitch == 4 && slice_pitch == 4);
      }
      /* 每像素 8 字节（A16B16G16R16）的行距按同一口径。 */
      {
         unsigned width = 0, height = 0, pitch = 0, slice_pitch = 0;

         LevelOf(&plan, 0, 8, &width, &height, &pitch, &slice_pitch);
         CHECK(width == 64 && height == 64 && pitch == 512);
         CHECK(slice_pitch == 512u * 64u);
      }
   }

   /* P4：开发板实测的 Vulkan 导出（R8G8B8A8_UNORM 256x256、7 级、1 层、AFBC
    * 0x51、desc_flags 0xb、alloc_size 360448）。 */
   {
      static const struct {
         unsigned width, height, pitch, slice_pitch;
      } levels[] = {
         { 256, 256, 1024, 262144 },
         { 128, 128, 512, 65536 },
         { 64, 64, 256, 16384 },
         { 32, 32, 128, 4096 },
         { 16, 16, 64, 1024 },
         { 8, 8, 32, 256 },
         { 4, 4, 16, 64 },
      };

      d = desc_base(28, 256, 256, 7, 1, RES_FLAG_SHADER_RESOURCE);
      CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM, TEST_MOD_AFBC_051,
                             0));
      d.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
      CHECK(d.flags == 0xbu);
      CHECK(d.image_size <= 360448u);
      pack(&p, NULL, &d);
      CHECK_MSG(PlanOf(p.bytes, sizeof p.bytes, 360448u, &plan, &reject),
                "board vulkan export: %s=%" PRIu64 " %s",
                reject.field ? reject.field : "-", reject.value,
                reject.reason ? reject.reason : "-");
      CHECK(plan.d3d9_format == FMT_A8B8G8R8);
      CHECK(plan.desc.mip_levels == 7);
      for (unsigned level = 0; level < 7; ++level) {
         unsigned width = 0, height = 0, pitch = 0, slice_pitch = 0;

         LevelOf(&plan, level, 4, &width, &height, &pitch, &slice_pitch);
         CHECK_MSG(width == levels[level].width &&
                   height == levels[level].height,
                   "level %u size: %ux%u", level, width, height);
         CHECK_MSG(pitch == levels[level].pitch &&
                   slice_pitch == levels[level].slice_pitch,
                   "level %u pitch %u slice %u", level, pitch, slice_pitch);
      }
   }

   /* P16 第三项：纹理布局 UNDEFINED、SampleQuality 0、资源标志 NONE（只供拷贝）
    * 都合法，打开成不带绑定的纹理。 */
   d = desc_base(87, 64, 64, 1, 1, 0);
   d.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   d.sample_quality = 0;
   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   pack(&p, NULL, &d);
   CHECK(d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(plan.d3d9_format == FMT_A8R8G8B8);
   CHECK(plan.desc.bind_flags == 0);
}

/* ---- 四、逐条拒绝（P5～P17；P7、P8 为打开）与布局类别 4 一例 ------------------ */

static void
test_plan_rejects(void)
{
   struct Private p;
   struct pan_wddm_shared_desc d;
   d9::Plan plan;
   Reject reject;

   /* P5：开发板实测的 Vulkan 导出 64x64、1 级、4 层：D3D9 没有纹理数组。 */
   d = desc_base(28, 64, 64, 1, 4, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM, TEST_MOD_AFBC_051,
                          0));
   d.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   CHECK(d.image_size <= 69632u);
   pack(&p, NULL, &d);
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, 69632u, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "depth_or_array_size") == 0);
   CHECK(reject.value == 4);
   CHECK(reject.reason != NULL && strcmp(reject.reason, REASON_LAYERS) == 0);

   /* P6：开发板实测的 PanVK 导出 bc1_unorm 64x64 线性（BC1 不在互映表内）。 */
   d = desc_base(71, 64, 64, 1, 1, RES_FLAG_SHADER_RESOURCE);
   d.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   d.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   d.row_pitch = 128;
   d.image_size = 4096;
   d.heap_byte_size = 65536;
   pack(&p, NULL, &d);
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "format") == 0);
   CHECK(reject.value == 71);
   CHECK(reject.reason != NULL &&
         strcmp(reject.reason, REASON_NOT_TRANSLATED) == 0);

   /* P7：开发板实测的 PanVK 导出 r8g8b8a8_srgb 64x64 AFBC 0x51：`_SRGB` 值解回
    * A8B8G8R8 打开，行距与图像大小照描述块（打开方的 UNORM 格式重算的布局与
    * 创建方按 sRGB 格式写的一致，见 pan_afbc.h 的 pan_afbc_format）。 */
   d = desc_base(29, 64, 64, 1, 1, RES_FLAG_SHADER_RESOURCE);
   d.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   d.modifier = TEST_MOD_AFBC_051;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   d.row_pitch = 256;
   d.image_size = 20480;
   d.heap_byte_size = 65536;
   pack(&p, NULL, &d);
   CHECK(d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(plan.d3d9_format == FMT_A8B8G8R8);
   CHECK(plan.desc.format == 29);
   CHECK(plan.desc.row_pitch == 256);
   CHECK(plan.desc.image_size == 20480);
   /* 打开方把 29 换成 A8B8G8R8、pipe 格式是 R8G8B8A8_UNORM：照导入三步核一次，
    * 开发板实测的 sRGB 描述块按 UNORM 重算的布局与它记的逐项相同。 */
   {
      struct pan_wddm_shared_diff diff;

      CHECK_MSG(import_check(&d, PIPE_FORMAT_R8G8B8A8_UNORM, &diff),
                "sRGB description block: %s=%" PRIu64 " local %" PRIu64 " (%s)",
                diff.field ? diff.field : "-", diff.recorded, diff.local,
                diff.reason ? diff.reason : "-");
      CHECK(diff.item == PAN_WDDM_SHARED_DIFF_NONE);
   }

   /* P8：R16G16B16A16_FLOAT（10）解回 A16B16G16R16F 打开：描述块按打开方的
    * pipe 格式 PIPE_FORMAT_R16G16B16A16_FLOAT 算（AFBC 0x51，WSI 行距 512、
    * 图像大小 36864 = 4 KiB 头 + 64×64×8 载荷），不再手写图像大小。 */
   d = desc_base(10, 64, 64, 1, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R16G16B16A16_FLOAT, TEST_MOD_AFBC_051,
                          0));
   pack(&p, NULL, &d);
   CHECK(d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(plan.d3d9_format == FMT_A16B16G16R16F);
   CHECK(plan.desc.format == 10);
   CHECK(plan.desc.row_pitch == 512);
   /* 模板每像素 8 字节：64×64、行距 512、片距 32768（脚本第 3 节）。 */
   {
      unsigned width = 0, height = 0, pitch = 0, slice_pitch = 0;

      LevelOf(&plan, 0, 8, &width, &height, &pitch, &slice_pitch);
      CHECK(width == 64 && height == 64);
      CHECK(pitch == 512 && slice_pitch == 32768);
   }
   /* 打开方的 pipe 格式也是 R16G16B16A16_FLOAT：导入三步核过。 */
   {
      struct pan_wddm_shared_diff diff;

      CHECK_MSG(import_check(&d, PIPE_FORMAT_R16G16B16A16_FLOAT, &diff),
                "FP16 AFBC description block: %s=%" PRIu64 " local %" PRIu64
                " (%s)",
                diff.field ? diff.field : "-", diff.recorded, diff.local,
                diff.reason ? diff.reason : "-");
      CHECK(diff.item == PAN_WDDM_SHARED_DIFF_NONE);
   }

   /* P9：YUY2 描述块而头部无效（S10）：按格式拒绝。 */
   yuy2_desc(&d);
   {
      struct pan_wddm_shared_head head = valid_head(&d);

      head.magic = 0;
      pack(&p, &head, &d);
   }
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "format") == 0);
   CHECK(reject.value == 107);
   CHECK(reject.reason != NULL && strcmp(reject.reason, REASON_VIDEO) == 0);

   /* P10：D24_UNORM_S8_UINT（45）而资源标志不带深度模板：格式是深度格式，D3D9
    * 不共享深度模板表面（与建资源一侧按 depth-stencil 拒绝对称）。 */
   d = desc_base(45, 64, 64, 1, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.format = 45;
   pack(&p, NULL, &d);
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "format") == 0);
   CHECK(reject.value == 45);
   CHECK(reject.reason != NULL && strcmp(reject.reason, REASON_DEPTH) == 0);

   /* P11：AFBC 0x51 的纹理绑成 UAV：描述块自身按影子副本拒绝（SharedDesc.h 的
    * 那一条，D3D9 不另判）。 */
   d = desc_base(87, 256, 256, 1, 1,
                 RES_FLAG_SHADER_RESOURCE | RES_FLAG_UNORDERED_ACCESS);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM, TEST_MOD_AFBC_051,
                          0));
   pack(&p, NULL, &d);
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "modifier") == 0);
   CHECK(reject.reason != NULL && strstr(reject.reason, "shadow copy") != NULL);

   /* P12：开发板实测的深度模板形状（D32_FLOAT、隐含堆 0xa6、资源标志 0x12）：
    * 资源标志带深度模板，D3D11 共享不了。 */
   d = desc_base(40, 64, 64, 1, 1,
                 RES_FLAG_SHADER_RESOURCE | PAN_WDDM_SHARED_RF_DEPTH_STENCIL);
   d.heap_flags = TEST_HEAP_FLAGS_IMPLICIT;
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.format = 40;
   CHECK(d.resource_flags == 0x12u);
   pack(&p, NULL, &d);
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "resource_flags") == 0);
   CHECK(reject.value == 0x12u);

   /* P13：开发板实测的共享缓冲（堆 262144、Flags 0x26；缓冲 Width 262144、
    * Flags 0x90）：不是二维纹理。 */
   {
      struct pan_wddm_shared_desc b = {};

      b.magic = PAN_WDDM_SHARED_DESC_MAGIC;
      b.version = PAN_WDDM_SHARED_DESC_VERSION;
      b.size = sizeof(struct pan_wddm_shared_desc);
      b.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
      b.heap_byte_size = 262144u;
      b.heap_alignment = TEST_HEAP_ALIGN;
      b.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
      b.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
      b.heap_flags = TEST_HEAP_FLAGS;
      b.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
      b.format = 0;
      b.width = 262144u;
      b.buffer_byte_size = 262144u;
      b.height = 1;
      b.depth_or_array_size = 1;
      b.mip_levels = 1;
      b.sample_count = 1;
      b.sample_quality = 0;
      b.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
      b.resource_flags = 0x90u;
      b.bind_flags = PAN_WDDM_SHARED_BIND_POSSIBLE;
      pack(&p, NULL, &b);
      CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, b.heap_byte_size, &plan, &reject));
      CHECK(reject.field != NULL && strcmp(reject.field, "resource_type") == 0);
      CHECK(reject.value == PAN_WDDM_SHARED_RT_BUFFER);
      CHECK(reject.reason != NULL &&
            strstr(reject.reason, "is not a 2D texture") != NULL);
   }

   /* P14：只建堆的描述块（flags 不含 HAS_RESOURCE）：没有资源可打开。 */
   {
      struct pan_wddm_shared_desc b = {};

      b.magic = PAN_WDDM_SHARED_DESC_MAGIC;
      b.version = PAN_WDDM_SHARED_DESC_VERSION;
      b.size = sizeof(struct pan_wddm_shared_desc);
      b.flags = PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
      b.heap_byte_size = 1048576u;
      b.heap_alignment = TEST_HEAP_ALIGN;
      b.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
      b.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
      b.heap_flags = TEST_HEAP_FLAGS;
      pack(&p, NULL, &b);
      CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, b.heap_byte_size, &plan, &reject));
      CHECK(reject.field != NULL && strcmp(reject.field, "flags") == 0);
      CHECK(reject.value == PAN_WDDM_SHARED_DESC_F_VK_EXPORT);
      CHECK(reject.reason != NULL &&
            strstr(reject.reason, "has no resource description") != NULL);
   }

   /* P15：开发板实测的第 1 版描述块（desc_version 1、desc_flags 0x1、
   * alloc_size 262144）：读者收第 2 版与第 3 版，前后两版都不收。 */
   d = desc_base(87, 256, 256, 1, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.version = 1;
   d.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
   pack(&p, NULL, &d);
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, 262144u, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "version") == 0);
   CHECK(reject.value == 1);
   CHECK(reject.reason != NULL && strcmp(reject.reason, "is not 3 or 2") == 0);

   /* P16 第一项：DXGI_FORMAT_UNKNOWN（0，未指定）。 */
   d = desc_base(0, 256, 256, 1, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.format = 0;
   pack(&p, NULL, &d);
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "format") == 0);
   CHECK(reject.value == 0);
   CHECK(reject.reason != NULL &&
         strcmp(reject.reason, "is DXGI_FORMAT_UNKNOWN") == 0);

   /* P16 第二项：资源类型未定（D3D12_RESOURCE_DIMENSION_UNKNOWN，0）。 */
   d = desc_base(87, 64, 64, 1, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.resource_type = 0;
   pack(&p, NULL, &d);
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "resource_type") == 0);
   CHECK(reject.value == 0);

   /* P17：打开的分配（RKG_ALLOC_PRIV2.Size）比描述块记的图像小 4096：描述块自身
    * 的核对按堆大小拒绝（阈值与原因照 pan_wddm_shared_desc_check）。 */
   texture_rt(&p, &d.heap_byte_size);
   CHECK(!d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size - 4096u, &plan,
                     &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "heap_byte_size") == 0);
   CHECK(reject.value == d.heap_byte_size);
   CHECK(reject.reason != NULL &&
         strcmp(reject.reason, "is larger than the allocation") == 0);

   /* 布局类别 4（D3D12 之间按同一组建图参数重建的深度模板布局，描述块里记的取值是
    * 4）：打开方不按记下的修饰符重建，D3D9 一侧做不到，描述块核对的布局一节按专门
    * 原因拒绝；这一路与 D3D10/11 前端共用同一份核对，D3D9 不另写判定。输入取
    * 开发板 -share 的 D32_FLOAT 64x64 原样字节：头部 56 字节全 0 加脚本
    * ds_expect.py 第 2 节算出的 152 字节描述块（开发板实测：隐含堆 ByteSize
    * 65536、Alignment 65536、Flags 0xa6，资源 Flags 0x12，单平面，AFBC 16x16
    * SPARSE 的修饰符 0x0800000000000041，整幅 65536）。字节由脚本算出、不手工
    * 推演；与 d3d12\tests\d3d12_shared_test.c 的 ds_block_d32_float 同一份输出。 */
   {
      static const unsigned char ds_block_d32_float[152] = {
         0x53, 0x32, 0x31, 0x44, 0x02, 0x00, 0x98, 0x00, 0x01, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00, 0x00, 0xa6, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
         0x28, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
         0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00,
         0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
         0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00,
         0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
         0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      };
      struct pan_wddm_shared_desc ds = {};
      struct Private raw;

      /* 同一组字段写出来的描述块与脚本的字节逐字相同：字段名与取值写在下面，读字节时
       * 有据可查；判定用的是原样字节。 */
      ds.magic = PAN_WDDM_SHARED_DESC_MAGIC;
      ds.version = PAN_WDDM_SHARED_DESC_VERSION_PREVIOUS;
      ds.size = sizeof(struct pan_wddm_shared_desc);
      ds.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
      ds.heap_byte_size = 65536u;
      ds.heap_alignment = TEST_HEAP_ALIGN;
      ds.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
      ds.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
      ds.heap_flags = TEST_HEAP_FLAGS_IMPLICIT;
      ds.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
      ds.format = 40u; /* DXGI_FORMAT_D32_FLOAT */
      ds.width = 64;
      ds.height = 64;
      ds.depth_or_array_size = 1;
      ds.mip_levels = 1;
      ds.sample_count = 1;
      ds.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
      ds.resource_flags =
         RES_FLAG_SHADER_RESOURCE | PAN_WDDM_SHARED_RF_DEPTH_STENCIL;
      ds.plane_count = 1;
      ds.layout_class = PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD;
      ds.modifier = 0x0800000000000041ull;
      ds.image_size = 65536u;
      CHECK(ds.resource_flags == 0x12u);
      memset(&raw, 0, sizeof raw); /* 头部 56 字节全 0 */
      CHECK(sizeof raw.bytes == PAN_WDDM_SHARED_HEAD_BYTES + 152u);
      memcpy(raw.bytes + PAN_WDDM_SHARED_HEAD_BYTES, ds_block_d32_float,
             sizeof ds_block_d32_float);
      pack(&p, NULL, &ds);
      CHECK(memcmp(p.bytes, raw.bytes, sizeof raw.bytes) == 0);
      CHECK(!d9::PlanOf(raw.bytes, sizeof raw.bytes, ds.heap_byte_size, &plan,
                        &reject));
      CHECK(reject.field != NULL && strcmp(reject.field, "layout_class") == 0);
      CHECK(reject.value == 4);
      CHECK(reject.reason != NULL &&
            strstr(reject.reason,
                   "is the D3D12 rebuild layout, only the D3D12 "
                   "driver opens it") != NULL);
   }
}

/* ---- 五、打开 FP16 与 sRGB（P18、P19） ------------------------------------ */

static void
test_open_fp16_srgb(void)
{
   struct Private p;
   struct pan_wddm_shared_desc d;
   struct pan_wddm_shared_diff diff;
   d9::Plan plan;
   Reject reject;

   /* P18：D3D11 建的 R16G16B16A16_FLOAT 共享纹理（64x64、7 级、线性）交 D3D9
    * 打开。模板每像素 8 字节，各级几何取脚本第 3 节“64x64 A16B16G16R16F 7 级”
    * 七行。 */
   {
      static const struct {
         unsigned width, height, pitch, slice_pitch;
      } levels[] = {
         { 64, 64, 512, 32768 },
         { 32, 32, 256, 8192 },
         { 16, 16, 128, 2048 },
         { 8, 8, 64, 512 },
         { 4, 4, 32, 128 },
         { 2, 2, 16, 32 },
         { 1, 1, 8, 8 },
      };

      d = desc_base(10, 64, 64, 7, 1, RES_FLAG_SHADER_RESOURCE);
      CHECK(layout_into_desc(&d, PIPE_FORMAT_R16G16B16A16_FLOAT,
                             PAN_WDDM_SHARED_MOD_LINEAR, 0));
      pack(&p, NULL, &d);
      CHECK_MSG(d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan,
                           &reject),
                "FP16 mip chain: %s=%" PRIu64 " (%s)",
                reject.field ? reject.field : "-", reject.value,
                reject.reason ? reject.reason : "-");
      CHECK(plan.d3d9_format == FMT_A16B16G16R16F);
      CHECK(plan.desc.mip_levels == 7);
      for (unsigned level = 0; level < 7; ++level) {
         unsigned width = 0, height = 0, pitch = 0, slice_pitch = 0;

         LevelOf(&plan, level, 8, &width, &height, &pitch, &slice_pitch);
         CHECK_MSG(width == levels[level].width &&
                   height == levels[level].height,
                   "level %u size: %ux%u", level, width, height);
         CHECK_MSG(pitch == levels[level].pitch &&
                   slice_pitch == levels[level].slice_pitch,
                   "level %u pitch %u slice %u", level, pitch, slice_pitch);
      }
      CHECK_MSG(import_check(&d, PIPE_FORMAT_R16G16B16A16_FLOAT, &diff),
                "FP16 mip chain: %s=%" PRIu64 " local %" PRIu64 " (%s)",
                diff.field ? diff.field : "-", diff.recorded, diff.local,
                diff.reason ? diff.reason : "-");
      CHECK(diff.item == PAN_WDDM_SHARED_DIFF_NONE);
   }

   /* P19：D3D12 建的 B8G8R8A8_UNORM_SRGB（91）与 B8G8R8X8_UNORM_SRGB（93）
    * 共享纹理（64x64、AFBC 0x51）交 D3D9 打开：sRGB 值分别解回 A8R8G8B8 与
    * X8R8G8B8（与运行时换算表、内核 RkgSurfDxgiToD3dddi 相同）；描述块按创建方
    * 的 sRGB pipe 格式算，打开方的 UNORM 格式照导入三步核对通过。 */
   {
      static const struct {
         uint32_t dxgi;
         uint32_t d3d9;
         enum pipe_format srgb;
         enum pipe_format unorm;
      } cases[] = {
         { 91, FMT_A8R8G8B8, PIPE_FORMAT_B8G8R8A8_SRGB,
           PIPE_FORMAT_B8G8R8A8_UNORM },
         { 93, FMT_X8R8G8B8, PIPE_FORMAT_B8G8R8X8_SRGB,
           PIPE_FORMAT_B8G8R8X8_UNORM },
      };

      for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
         bool laid_out;

         d = desc_base(cases[i].dxgi, 64, 64, 1, 1, RES_FLAG_SHADER_RESOURCE);
         laid_out = layout_into_desc(&d, cases[i].srgb, TEST_MOD_AFBC_051, 0);
         CHECK_MSG(laid_out,
                   "dxgi %u: the shared layout function rejected the sRGB AFBC "
                   "shape", cases[i].dxgi);
         if (!laid_out)
            continue;
         pack(&p, NULL, &d);
         CHECK_MSG(d9::PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan,
                              &reject),
                   "dxgi %u: %s=%" PRIu64 " (%s)", cases[i].dxgi,
                   reject.field ? reject.field : "-", reject.value,
                   reject.reason ? reject.reason : "-");
         CHECK(plan.d3d9_format == cases[i].d3d9);
         CHECK(plan.desc.format == cases[i].dxgi);
         CHECK(plan.desc.row_pitch == 256);
         CHECK_MSG(import_check(&d, cases[i].unorm, &diff),
                   "dxgi %u imported as %s: %s=%" PRIu64 " local %" PRIu64
                   " (%s)",
                   cases[i].dxgi, util_format_name(cases[i].unorm),
                   diff.field ? diff.field : "-", diff.recorded, diff.local,
                   diff.reason ? diff.reason : "-");
         CHECK(diff.item == PAN_WDDM_SHARED_DIFF_NONE);
      }
   }
}

/* ---- 六、sRGB 与 UNORM 的布局相同矩阵（L1） ------------------------------- */

/* 三对 sRGB/UNORM 格式 × 三种修饰符 × 三种形状，每格：
 *   - 两种格式分别调共用布局函数，二者同为成功或同为失败；
 *   - 都成功时各级偏移、行距、层距与总长逐项相同（pan_wddm_shared_layout_compare）；
 *   - 以 sRGB 格式造描述块、以 UNORM 格式照导入三步核过，反过来也过。
 * 每格打一行 INFO：格式、修饰符、形状与总长；失败的一格写明是哪一步、哪个字段。
 * 两种格式的每像素字节数相同，sRGB 只改解释；AFBC 由 pan_afbc.h 的
 * pan_afbc_format 归到同一个模式，线性与 16x16 交错只看每像素字节数。 */
static void
test_layout_equivalence(void)
{
   static const struct {
      uint32_t dxgi;
      enum pipe_format srgb;
      enum pipe_format unorm;
      const char *name;
   } pairs[] = {
      { 29, PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8" },
      { 91, PIPE_FORMAT_B8G8R8A8_SRGB, PIPE_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8" },
      { 93, PIPE_FORMAT_B8G8R8X8_SRGB, PIPE_FORMAT_B8G8R8X8_UNORM, "B8G8R8X8" },
   };
   static const struct {
      uint64_t modifier;
      const char *name;
   } mods[] = {
      { PAN_WDDM_SHARED_MOD_LINEAR, "linear" },
      { TEST_MOD_U_INTERLEAVED, "u-interleaved" },
      { TEST_MOD_AFBC_051, "afbc-0x51" },
   };
   static const struct {
      unsigned width, height, mip_levels;
      const char *name;
   } shapes[] = {
      { 64, 64, 1, "64x64 mips 1" },
      { 100, 60, 1, "100x60 mips 1" },
      { 64, 64, 7, "64x64 mips 7" },
   };

   for (unsigned p = 0; p < sizeof pairs / sizeof pairs[0]; ++p) {
      for (unsigned m = 0; m < sizeof mods / sizeof mods[0]; ++m) {
         for (unsigned s = 0; s < sizeof shapes / sizeof shapes[0]; ++s) {
            struct pan_image_layout srgb_layout = {};
            struct pan_image_layout unorm_layout = {};
            const bool srgb_ok = pan_wddm_shared_layout(
               TEST_ARCH, pairs[p].srgb, MALI_TEXTURE_DIMENSION_2D,
               shapes[s].width, shapes[s].height, 1, shapes[s].mip_levels,
               mods[m].modifier, 0, &srgb_layout);
            const bool unorm_ok = pan_wddm_shared_layout(
               TEST_ARCH, pairs[p].unorm, MALI_TEXTURE_DIMENSION_2D,
               shapes[s].width, shapes[s].height, 1, shapes[s].mip_levels,
               mods[m].modifier, 0, &unorm_layout);

            CHECK_MSG(srgb_ok == unorm_ok,
                      "%s/%s/%s: the shared layout function accepted sRGB %d "
                      "and UNORM %d", pairs[p].name, mods[m].name,
                      shapes[s].name, (int)srgb_ok, (int)unorm_ok);
            if (!srgb_ok || !unorm_ok) {
               printf("INFO L1 %s/%s/%s: step=shared-layout-style both "
                      "rejected (sRGB %d, UNORM %d), data_size_B=0\n",
                      pairs[p].name, mods[m].name, shapes[s].name,
                      (int)srgb_ok, (int)unorm_ok);
               continue;
            }

            {
               unsigned level = 0;
               uint64_t srgb_value = 0, unorm_value = 0;
               const char *what = pan_wddm_shared_layout_compare(
                  &srgb_layout, &unorm_layout, shapes[s].mip_levels,
                  mods[m].modifier, &level, &srgb_value, &unorm_value);

               CHECK_MSG(what == NULL,
                         "%s/%s/%s: the layouts differ in %s at level %u: "
                         "sRGB %" PRIu64 " UNORM %" PRIu64, pairs[p].name,
                         mods[m].name, shapes[s].name, what ? what : "-", level,
                         srgb_value, unorm_value);
               if (what != NULL) {
                  printf("INFO L1 %s/%s/%s: step=layout-compare field=%s "
                         "level=%u sRGB=%" PRIu64 " UNORM=%" PRIu64
                         ", data_size_B=%" PRIu64 "\n",
                         pairs[p].name, mods[m].name, shapes[s].name, what,
                         level, srgb_value, unorm_value,
                         (uint64_t)srgb_layout.data_size_B);
                  continue;
               }
            }

            {
               struct pan_wddm_shared_desc srgb_block;
               struct pan_wddm_shared_desc unorm_block;
               struct pan_wddm_shared_diff as_unorm = {};
               struct pan_wddm_shared_diff as_srgb = {};
               bool srgb_block_ok, unorm_block_ok;
               bool import_as_unorm, import_as_srgb;

               srgb_block =
                  desc_base(pairs[p].dxgi, shapes[s].width, shapes[s].height,
                            shapes[s].mip_levels, 1, RES_FLAG_SHADER_RESOURCE);
               unorm_block = srgb_block;
               srgb_block_ok = layout_into_desc(&srgb_block, pairs[p].srgb,
                                                mods[m].modifier, 0);
               unorm_block_ok = layout_into_desc(&unorm_block, pairs[p].unorm,
                                                 mods[m].modifier, 0);
               import_as_unorm = srgb_block_ok &&
                  import_check(&srgb_block, pairs[p].unorm, &as_unorm);
               import_as_srgb = unorm_block_ok &&
                  import_check(&unorm_block, pairs[p].srgb, &as_srgb);

               CHECK_MSG(srgb_block_ok && unorm_block_ok,
                         "%s/%s/%s: a description block could not be built",
                         pairs[p].name, mods[m].name, shapes[s].name);
               CHECK_MSG(import_as_unorm,
                         "%s/%s/%s: the sRGB description block did not import "
                         "as %s: %s=%" PRIu64 " local %" PRIu64,
                         pairs[p].name, mods[m].name, shapes[s].name,
                         util_format_name(pairs[p].unorm),
                         as_unorm.field ? as_unorm.field : "-",
                         as_unorm.recorded, as_unorm.local);
               CHECK_MSG(import_as_srgb,
                         "%s/%s/%s: the UNORM description block did not import "
                         "as %s: %s=%" PRIu64 " local %" PRIu64,
                         pairs[p].name, mods[m].name, shapes[s].name,
                         util_format_name(pairs[p].srgb),
                         as_srgb.field ? as_srgb.field : "-", as_srgb.recorded,
                         as_srgb.local);
               if (!import_as_unorm || !import_as_srgb) {
                  printf("INFO L1 %s/%s/%s: step=import-check sRGB->UNORM %s "
                         "(%s=%" PRIu64 " local %" PRIu64 "), UNORM->sRGB %s "
                         "(%s=%" PRIu64 " local %" PRIu64 "), "
                         "data_size_B=%" PRIu64 "\n",
                         pairs[p].name, mods[m].name, shapes[s].name,
                         import_as_unorm ? "ok" : "rejected",
                         as_unorm.field ? as_unorm.field : "-",
                         as_unorm.recorded, as_unorm.local,
                         import_as_srgb ? "ok" : "rejected",
                         as_srgb.field ? as_srgb.field : "-", as_srgb.recorded,
                         as_srgb.local, (uint64_t)srgb_layout.data_size_B);
                  continue;
               }
            }

            printf("INFO L1 %s/%s/%s: both layouts agree, data_size_B=%" PRIu64
                   "\n",
                   pairs[p].name, mods[m].name, shapes[s].name,
                   (uint64_t)srgb_layout.data_size_B);
         }
      }
   }
}

int
main(void)
{
   test_source_of_open();
   test_format_of();
   test_plan_of();
   test_plan_rejects();
   test_open_fp16_srgb();
   test_layout_equivalence();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_d3d9_shared_desc_test: FAIL (%d checks failed)\n",
              g_failures);
      return 1;
   }
   printf("d3d10umd_d3d9_shared_desc_test: PASS (0 checks failed)\n");
   return 0;
}
