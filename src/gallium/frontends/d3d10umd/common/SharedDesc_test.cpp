/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * SharedDesc_test.cpp --
 *    SharedDesc.h 纯逻辑的 PC 单测：资源级私有数据的来源判定、描述块到模板的
 *    换算、按不可信输入的逐条拒绝，以及"按共享布局函数导入"这一标记交接的显式
 *    行距（AFBC 0x51 带显式行距时按 strict 落位、不按宽度重算；16x16 交错按 WSI
 *    行距传入回、还原出与创建侧相同的内部布局）。
 *
 *    D3D12 一侧建的资源（描述块来自 D3D12 用户态驱动的共享计划）：三张纹理照
 *    那份计划的形状与标志构造——256x256 B8G8R8A8 渲染目标按 AFBC 0x51（头部
 *    有效）、256x256 R8G8B8A8 UAV 按 16x16 交错（头部全 0，描述块记 WSI 行距
 *    1024）、64x64 R8G8B8A8 7 级 mip 线性（头部有效）。行距、图像大小与总长由
 *    两个前端共用的布局函数 pan_wddm_shared_layout 按创建方同一组属性算出（不用
 *    手工推演）。
 *
 *    "单测要使用真实输入"：开发板实测原样输入 dwm 的共享面头部（1920x1080、
 *    DXGI 87、MiscFlags 0x2、BindFlags 0xa8、行距 7680）、AFBC 0x51 1366 宽的
 *    行距 5504、普通堆的 Flags 0x26 与 Alignment 65536；枚举里"未指定"的取值
 *    （纹理布局 UNDEFINED=0、SampleQuality=0、DXGI_FORMAT_UNKNOWN=0）各输入
 *    一遍。
 *
 *    布局类别 4（D3D12 之间按同一组建图参数重建的深度模板布局）：描述块核对的布局
 *    一节在查可共享布局表之前按专门的原因拒绝（字段 layout_class、原值 4），PlanOf
 *    照旧返回假、Reject 写出这三项。输入是开发板 -share 的 D32_FLOAT 64x64 按类别 4
 *    打包的一块。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 登记（仅 x64 host，原因同那里的
 *    d3d10umd_* 纯逻辑单测）。布局函数所在的 libpanfrost_dep 在 subdir('kmod')
 *    之后才定义、这里看不到，所以把那份函数与它要的几个源文件直接编进本目标
 *    （与 libpanfrost_lib 编的是同一份文件与同一组依赖）——被测的是真实现，不是
 *    复刻。
 * 文档：D3D-RES-SHR
 */

/* pan_format.h 先于 pan_layout.h 包含：pan_layout.h 把 gen_macros.h、u_format.h
 * 一类头包在 extern "C" 里，C++ 语境下其中的模板类编不过（"templates must have
 * C++ linkage"）。上游的 C++ 单测（src/panfrost/lib/tests/test-layout.cpp）先包含
 * pan_afbc.h，pan_afbc.h 又在 pan_layout.h 之前包含 pan_format.h，效果相同。 */
#include "../../../../panfrost/lib/pan_format.h"

#include "../../../../panfrost/lib/pan_wddm_shared_layout.h"
#include "../../../../panfrost/lib/pan_image.h"
#include "../../../../panfrost/lib/pan_mod.h"

#include "SharedDesc.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_shared_desc;

/* 开发板的 GPU 是 G610（panfrost 的 v10，pan_wddm_shared_layout_test 同一取值）。 */
#define TEST_ARCH 10

/* 16x16 交错与 AFBC 0x51 两个修饰符的数值。两者都取两个前端共用的头
 * （PAN_WDDM_SHARED_MOD_*）：16x16 交错就是 DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED
 * （类别 MISC，类别位 bit 52 置位），布局函数与描述块用的是同一个值。 */
#define TEST_MOD_U_INTERLEAVED PAN_WDDM_SHARED_MOD_U_INTERLEAVED
#define TEST_MOD_AFBC_051 PAN_WDDM_SHARED_MOD_AFBC_0X51

/* 开发板实测：普通 D3D12 堆的描述 Flags=0x26、Alignment=65536（-share 的
 * pfnCreateHeapAndResource 行）。 */
#define TEST_HEAP_FLAGS 0x26u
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

/* 一段资源级私有数据：头部 56 字节 + 描述块 144 字节。 */
struct Private {
   unsigned char bytes[PAN_WDDM_SHARED_PRIV_BYTES];
};

/* 布局里的 WSI 行距：取创建方与 PanVK 导出共用的唯一行距函数
 * pan_wddm_shared_wsi_row_pitch（口径见 pan_wddm_shared_desc.h 的可共享布局表），
 * 单测不另写一份。 */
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
   /* 版本 3 的块自带绑定位：按资源标志换出的三位（与写侧同一组起点）。 */
   d.bind_flags =
      pan_wddm_shared_bind_flags_of_resource_flags(resource_flags);
   d.plane_count = 1;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   return d;
}

/* 按共享布局函数算一次，把行距、图像大小与堆大小填进描述块。modifier 是 DRM 头的
 * 值（布局函数认的那个）；行距取唯一行距函数算的 WSI 行距，类别查可共享布局表，
 * 与创建方 d3d12_shared.c 同一口径。 */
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

/* 打包成资源级私有数据。head 为空时头部全 0（创建方对头部无效的布局就是这么
 * 写的）。 */
static void
pack(struct Private *p, const struct pan_wddm_shared_head *head,
     const struct pan_wddm_shared_desc *d)
{
   CHECK(pan_wddm_shared_priv_pack(head, d, p->bytes, sizeof p->bytes));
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

/* ---- 一、来源判定 --------------------------------------------------------- */

static void
test_source(void)
{
   struct Private p;
   struct pan_wddm_shared_desc d;
   struct pan_wddm_shared_head head;

   /* 开发板实测的 dwm 共享面只有 56 字节头部（D3D11 建的共享资源）：现有路径。 */
   memset(&p, 0, sizeof p);
   head = dwm_head();
   memcpy(p.bytes, &head, sizeof head);
   CHECK(SourceOf(p.bytes, PAN_WDDM_SHARED_HEAD_BYTES) == SOURCE_HEAD);

   /* 头部 56 字节的边界：55 字节按现有路径；头部有效、长度够而尾巴不是描述块
    * （魔数不是 'D12S'）也按现有路径——这是"现有路径逐字节不变"的那一类。 */
   CHECK(SourceOf(p.bytes, 55) == SOURCE_HEAD);
   CHECK(SourceOf(p.bytes, PAN_WDDM_SHARED_PRIV_BYTES) == SOURCE_HEAD);

   /* 头部 Magic 为 0 且长度够描述块：描述块一路。 */
   memset(&p, 0, sizeof p);
   d = desc_base(87, 256, 256, 1, 1,
                 RES_FLAG_RENDER_TARGET | RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM, TEST_MOD_AFBC_051,
                          0));
   pack(&p, NULL, &d);
   CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);

   /* 长度差 1 字节：不够描述块，仍按现有路径（现有路径按"bad RKG_SURF_PRIV"
    * 拒，日志与改前相同）。 */
   CHECK(SourceOf(p.bytes, PAN_WDDM_SHARED_PRIV_BYTES - 1) == SOURCE_HEAD);

   /* 描述块合格时，头部的魔数既不是 0 也不是 RKG_SURF_PRIV_MAGIC 不影响来源：
    * 按描述块一路，与 D3D12 打开方取同一段。 */
   memcpy(p.bytes, &head, sizeof head);
   ((struct pan_wddm_shared_head *)p.bytes)->magic = 0x12345678u;
   CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);

   /* 头部有效且标着呈现用途的表面照旧走头部一路：开发板实测的 dwm 头部
    * （BindFlags 0xa8 带 PRESENT 0x80）、MiscFlags 带 DISPLAYABLE_SURFACE（开发板
    * 实测交换链缓冲的 0x20002）、头部 flags 非 0（立体主表面）各一组；去掉 PRESENT
    * 的同一头部（BindFlags 0x28，PanVK 导出写的就是这类）按描述块。 */
   memcpy(p.bytes, &head, sizeof head);
   CHECK((head.bind_flags & PAN_WDDM_SHARED_BIND_PRESENT) != 0);
   CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_HEAD);
   {
      struct pan_wddm_shared_head h = head;

      h.bind_flags &= ~PAN_WDDM_SHARED_BIND_PRESENT;
      memcpy(p.bytes, &h, sizeof h);
      CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);
      h = head;
      h.bind_flags &= ~PAN_WDDM_SHARED_BIND_PRESENT;
      h.misc_flags = PAN_WDDM_SHARED_MISC_SHARED |
                     PAN_WDDM_SHARED_MISC_DISPLAYABLE_SURFACE;
      CHECK(h.misc_flags == 0x20002u);
      memcpy(p.bytes, &h, sizeof h);
      CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_HEAD);
      h = head;
      h.bind_flags &= ~PAN_WDDM_SHARED_BIND_PRESENT;
      h.flags = 1;
      memcpy(p.bytes, &h, sizeof h);
      CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_HEAD);
      /* 同样的呈现头部而魔数无效：不是呈现表面，按描述块。 */
      h.magic = 0;
      memcpy(p.bytes, &h, sizeof h);
      CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);
   }
}

/* ---- 二、三张 D3D12 纹理的换算 -------------------------------------------- */

/* D3D12 共享计划的形状（D3D12 前端 d3d12_shared_rules.h 的 d3d12_shared_*
 * 规则，与创建方同一组）。alloc_size
 * 交回给调用方（打开分配的 RKG_ALLOC_PRIV2.Size）。 */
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

static void
test_textures(void)
{
   struct Private p;
   struct pan_wddm_shared_desc d;
   struct pan_image_layout layout = {};
   uint64_t alloc_size = 0;
   Plan plan;
   Reject reject;

   /* 渲染目标按 AFBC 0x51：头部有效（不带呈现用途），描述块合格，走描述块一路
    * （头部只给内核核对分配）。 */
   texture_rt(&p, &alloc_size);
   CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(plan.modifier == TEST_MOD_AFBC_051);

   /* UAV 纹理按 16x16 交错：头部全 0，走描述块一路。 */
   texture_uav(&p, &alloc_size);
   CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(plan.format == 28);
   CHECK(plan.layers == 1);
   CHECK(plan.mip_levels == 1);
   /* SHADER_RESOURCE(0x10) → 0x8，UNORDERED_ACCESS(0x80) → 0x100。 */
   CHECK(plan.bind_flags ==
         (PAN_WDDM_SHARED_BIND_SHADER_RESOURCE |
          PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS));
   CHECK(plan.misc_flags == PAN_WDDM_SHARED_MISC_SHARED);
   CHECK(plan.layout_class == PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED);
   CHECK(plan.modifier == TEST_MOD_U_INTERLEAVED);
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                TEST_MOD_U_INTERLEAVED, 0, &layout));
   /* 描述块记 WSI 行距：16x16 交错块的内部行距 16384 除以一块的 16 行，得 1024；
    * 总长是内部布局的 262144。 */
   CHECK(plan.row_pitch ==
         layout_wsi_row_pitch(&layout, PIPE_FORMAT_R8G8B8A8_UNORM,
                              TEST_MOD_U_INTERLEAVED));
   CHECK(plan.row_pitch == 1024u);
   CHECK(plan.image_size == layout.data_size_B);
   CHECK(plan.image_size == 262144u);

   /* 7 级 mip 线性：头部有效（头部记 7 级），描述块合格，同样走描述块一路。 */
   texture_mips(&p, &alloc_size);
   CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);

   /* 同一段描述块也经描述块一路换算一次（多 mip 的模板是同一个）：mip 与层数
    * 照描述块还原。 */
   d = desc_base(28, 64, 64, 7, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   pack(&p, NULL, &d);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(plan.mip_levels == 7);
   CHECK(plan.layers == 1);
   CHECK(plan.bind_flags == PAN_WDDM_SHARED_BIND_SHADER_RESOURCE);
   CHECK(plan.layout_class == PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 64, 64, 1, 7,
                                PAN_WDDM_SHARED_MOD_LINEAR, 0, &layout));
   CHECK(plan.image_size == layout.data_size_B);
}

/* ---- 三、AFBC 0x51 带显式行距的导入对照 ------------------------------------ */

/* pan_resource.c 的 WDDM 分支在 winsys_handle 带"按共享布局函数导入"标记时，
 * 用 pan_wddm_shared_layout 重算布局并要求总长与描述块记的（winsys_handle.size）
 * 相同；显式行距按 strict 口径落位（AFBC 也按创建方给的行距，不按宽度重算）。
 * 开发板实测 1366 宽的行距是 5504。 */
static void
test_afbc_explicit_pitch(void)
{
   struct pan_image_layout implicit = {};
   struct pan_image_layout pinned = {};
   struct pan_image_layout wider = {};
   struct pan_image_layout too_small = {};
   struct Private p;
   struct pan_wddm_shared_desc d;
   Plan plan;
   Reject reject;

   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 1366, 768, 1, 1,
                                TEST_MOD_AFBC_051, 0, &implicit));
   CHECK(layout_wsi_row_pitch(&implicit, PIPE_FORMAT_B8G8R8A8_UNORM,
                              TEST_MOD_AFBC_051) == 5504);

   /* 创建方的布局：显式行距等于隐式行距时两项逐字段相同。 */
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 1366, 768, 1, 1,
                                TEST_MOD_AFBC_051, 5504, &pinned));
   CHECK(layout_wsi_row_pitch(&pinned, PIPE_FORMAT_B8G8R8A8_UNORM,
                              TEST_MOD_AFBC_051) == 5504);
   /* 显式行距算出的总长不按 4096 取整（pan_resource.c 的注释），级大小与隐式的
    * 相同；导入方对描述块记的总长按"不超过"核。 */
   CHECK(pinned.slices[0].size_B == implicit.slices[0].size_B);
   CHECK(pinned.data_size_B <= implicit.data_size_B);

   /* strict 口径：显式行距比隐式宽时按给的值落位（非 strict 会忽略它、回到
    * 5504），总长随之变大——导入方按 strict 才算得出与创建方相同的总长。 */
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 1366, 768, 1, 1,
                                TEST_MOD_AFBC_051, 5504 + 256, &wider));
   CHECK(layout_wsi_row_pitch(&wider, PIPE_FORMAT_B8G8R8A8_UNORM,
                              TEST_MOD_AFBC_051) == 5504 + 256);
   CHECK(wider.data_size_B > implicit.data_size_B);

   /* 行距不够宽时按 strict 拒绝（AFBC 的 WSI 行距放不下 1366 像素）。 */
   CHECK(!pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_B8G8R8A8_UNORM,
                                 MALI_TEXTURE_DIMENSION_2D, 1366, 768, 1, 1,
                                 TEST_MOD_AFBC_051, 1024, &too_small));

   /* 同一份布局写进描述块（头部全 0、CROSS_API、渲染目标）：打开方按描述块还原
    * 行距与总长，与创建方逐字段相同。 */
   d = desc_base(87, 1366, 768, 1, 1,
                 RES_FLAG_RENDER_TARGET | RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM, TEST_MOD_AFBC_051,
                          5504 + 256));
   CHECK(d.row_pitch == 5504 + 256);
   CHECK(d.image_size == wider.data_size_B);
   pack(&p, NULL, &d);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(plan.modifier == TEST_MOD_AFBC_051);
   CHECK(plan.row_pitch == 5504 + 256);
   CHECK(plan.image_size == wider.data_size_B);
   CHECK(plan.bind_flags ==
         (PAN_WDDM_SHARED_BIND_RENDER_TARGET |
          PAN_WDDM_SHARED_BIND_SHADER_RESOURCE));
   CHECK(plan.layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC);
}

/* ---- 四、16x16 交错带 WSI 行距的导入对照 ------------------------------------ */

/* 创建方把 u-interleaved 的 WSI 行距（内部 tile 行字节 ÷ 16）记进描述块；打开方
 * 把它当 explicit_row_pitch 传入回 pan_wddm_shared_layout，算出与创建方逐字段相同的
 * 布局。与 AFBC 的显式行距同一组前提（单级、单层、二维）。 */
static void
test_u_interleaved_import(void)
{
   struct pan_image_layout created = {};
   struct pan_image_layout imported = {};
   struct Private p;
   struct pan_wddm_shared_desc d;
   Plan plan;
   Reject reject;

   /* 创建侧：隐式布局，256×256 R8G8B8A8 的内部行距 16384、总长 262144。 */
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                TEST_MOD_U_INTERLEAVED, 0, &created));
   CHECK(created.slices[0].tiled_or_linear.row_stride_B == 16384u);
   CHECK(created.data_size_B == 262144u);

   /* 描述块：同一形状的 UAV，行距记 WSI 的 1024、图像大小 262144。 */
   d = desc_base(28, 256, 256, 1, 1,
                 RES_FLAG_SHADER_RESOURCE | RES_FLAG_UNORDERED_ACCESS);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          TEST_MOD_U_INTERLEAVED, 0));
   CHECK(d.layout_class == PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED);
   CHECK(d.row_pitch == 1024u);
   CHECK(d.image_size == 262144u);
   pack(&p, NULL, &d);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(plan.row_pitch == 1024u);
   CHECK(plan.image_size == 262144u);
   CHECK(plan.layout_class == PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED);

   /* 导入侧（pan_resource.c 的 WDDM 分支按 wddm_shared_layout 标记调用共用函数，
    * explicit_row_pitch 取描述块的行距）：内部行距回到 16384，总长 262144。 */
   CHECK(pan_wddm_shared_layout(TEST_ARCH, PIPE_FORMAT_R8G8B8A8_UNORM,
                                MALI_TEXTURE_DIMENSION_2D, 256, 256, 1, 1,
                                TEST_MOD_U_INTERLEAVED,
                                (uint32_t)plan.row_pitch, &imported));
   CHECK(imported.slices[0].offset_B == created.slices[0].offset_B);
   CHECK(imported.slices[0].size_B == created.slices[0].size_B);
   CHECK(imported.slices[0].tiled_or_linear.row_stride_B ==
         created.slices[0].tiled_or_linear.row_stride_B);
   CHECK(imported.slices[0].tiled_or_linear.row_stride_B == 16384u);
   CHECK(imported.slices[0].tiled_or_linear.surface_stride_B ==
         created.slices[0].tiled_or_linear.surface_stride_B);
   CHECK(imported.data_size_B == created.data_size_B);
   CHECK(imported.data_size_B == 262144u);
}

/* ---- 五、逐条拒绝 --------------------------------------------------------- */

static void
test_rejects(void)
{
   struct Private p;
   struct pan_wddm_shared_desc d;
   Plan plan;
   Reject reject;
   uint64_t alloc_size = 0;

   /* CROSS_API 未置位：创建方的布局本驱动复现不了。 */
   texture_uav(&p, &alloc_size);
   ((struct pan_wddm_shared_desc *)(p.bytes +
      PAN_WDDM_SHARED_HEAD_BYTES))->flags &= ~PAN_WDDM_SHARED_DESC_F_CROSS_API;
   CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(strcmp(reject.field, "flags") == 0);
   CHECK(reject.value == PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
   CHECK(strstr(reject.reason, "has no CROSS_API bit") == reject.reason);

   /* PanVK 导出的非专用 1 MiB 内存：描述块带覆盖整个堆的缓冲（flags 0x9、
    * ResourceType 1、Flags 0x90、ROW_MAJOR，与运行时建 ID3D12Heap 时连带的缓冲
    * 同一组字段），不带 CROSS_API。缓冲没有图像布局可复现，跨 API 位只对图像有
    * 意义，因此按缓冲一路展开：字节数个 R8_UINT，绑定位取描述块的 bind_flags。 */
   {
      struct pan_wddm_shared_desc b = {};

      b.magic = PAN_WDDM_SHARED_DESC_MAGIC;
      b.version = PAN_WDDM_SHARED_DESC_VERSION;
      b.size = sizeof(struct pan_wddm_shared_desc);
      b.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
      b.heap_byte_size = 1048576u;
      b.heap_alignment = TEST_HEAP_ALIGN;
      b.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
      b.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
      b.heap_flags = TEST_HEAP_FLAGS;
      b.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
      b.width = 1048576u;
      b.buffer_byte_size = 1048576u;
      b.height = 1;
      b.depth_or_array_size = 1;
      b.mip_levels = 1;
      b.sample_count = 1;
      b.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
      b.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                         PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;
      b.bind_flags = PAN_WDDM_SHARED_BIND_VERTEX_BUFFER |
                     PAN_WDDM_SHARED_BIND_INDEX_BUFFER |
                     PAN_WDDM_SHARED_BIND_CONSTANT_BUFFER |
                     PAN_WDDM_SHARED_BIND_STREAM_OUTPUT;
      pack(&p, NULL, &b);
      CHECK(PlanOf(p.bytes, sizeof p.bytes, 1048576u, &plan, &reject));
      CHECK(plan.buffer);
      CHECK(plan.buffer_byte_size == 1048576u);
      CHECK(plan.bind_flags == (PAN_WDDM_SHARED_BIND_VERTEX_BUFFER |
                                PAN_WDDM_SHARED_BIND_INDEX_BUFFER |
                                PAN_WDDM_SHARED_BIND_CONSTANT_BUFFER |
                                PAN_WDDM_SHARED_BIND_STREAM_OUTPUT));
      CHECK(plan.misc_flags == PAN_WDDM_SHARED_MISC_SHARED);

      /* 缓冲带深度模板位：缓冲门拒，纹理门不看这一位。 */
      b.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                         PAN_WDDM_SHARED_RF_DEPTH_STENCIL;
      pack(&p, NULL, &b);
      CHECK(!PlanOf(p.bytes, sizeof p.bytes, 1048576u, &plan, &reject));
      CHECK(reject.field != NULL && strcmp(reject.field, "resource_flags") == 0);
      CHECK(reject.value == (PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                             PAN_WDDM_SHARED_RF_DEPTH_STENCIL));
      CHECK(reject.reason != NULL &&
            strstr(reject.reason, "which a D3D11 buffer cannot share") != NULL);
      b.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                         PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;

      /* 缓冲的采样数不是 1：缓冲没有采样数，按形状拒。 */
      b.sample_count = 2;
      pack(&p, NULL, &b);
      CHECK(!PlanOf(p.bytes, sizeof p.bytes, 1048576u, &plan, &reject));
      CHECK(reject.field != NULL && strcmp(reject.field, "height") == 0);
      CHECK(reject.reason != NULL &&
            strstr(reject.reason, "a buffer is not 1x1") == reject.reason);
      b.sample_count = 1;

      /* 只有堆（flags 只带 VK_EXPORT）：写"不带资源"，同样不写"布局复现不了"。 */
      memset(&b.resource_type, 0,
             sizeof(b) - offsetof(struct pan_wddm_shared_desc, resource_type));
      b.flags = PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
      pack(&p, NULL, &b);
      CHECK(!PlanOf(p.bytes, sizeof p.bytes, 1048576u, &plan, &reject));
      CHECK(reject.field != NULL && strcmp(reject.field, "flags") == 0);
      CHECK(reject.value == PAN_WDDM_SHARED_DESC_F_VK_EXPORT);
      CHECK(reject.reason != NULL &&
            strstr(reject.reason, "has no resource description") ==
               reject.reason);
   }

   /* AFBC 一族且绑定带 UAV：UAV 写进影子副本。 */
   d = desc_base(87, 256, 256, 1, 1,
                 RES_FLAG_SHADER_RESOURCE | RES_FLAG_UNORDERED_ACCESS);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM, TEST_MOD_AFBC_051,
                          0));
   pack(&p, NULL, &d);
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(strcmp(reject.field, "modifier") == 0);
   CHECK(reject.value == TEST_MOD_AFBC_051);
   CHECK(strstr(reject.reason, "shadow copy") != NULL);

   /* 深度模板：不是 D3D11 能共享的形状。 */
   d = desc_base(28, 256, 256, 1, 1,
                 RES_FLAG_SHADER_RESOURCE | RES_FLAG_DEPTH_STENCIL);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   pack(&p, NULL, &d);
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(strcmp(reject.field, "resource_flags") == 0);
   CHECK(reject.value ==
         (RES_FLAG_SHADER_RESOURCE | RES_FLAG_DEPTH_STENCIL));

   /* 图像大小超过打开的分配（RKG_ALLOC_PRIV2.Size）：堆大小照分配、图像更大。 */
   d = desc_base(28, 256, 256, 1, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   alloc_size = d.heap_byte_size;
   d.image_size = alloc_size + 64;
   pack(&p, NULL, &d);
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(strcmp(reject.field, "image_size") == 0);
   CHECK(reject.value == alloc_size + 64);
   CHECK(strcmp(reject.reason, "is larger than the heap") == 0);

   /* 格式 0（DXGI_FORMAT_UNKNOWN，"未指定"）：描述块自身拒绝。 */
   d = desc_base(0, 256, 256, 1, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.format = 0;
   pack(&p, NULL, &d);
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(strcmp(reject.field, "format") == 0);
   CHECK(reject.value == 0);
   CHECK(strcmp(reject.reason, "is DXGI_FORMAT_UNKNOWN") == 0);

   /* 魔数错：描述块自身拒绝，字段与取值写出。 */
   texture_uav(&p, &alloc_size);
   ((struct pan_wddm_shared_desc *)(p.bytes +
      PAN_WDDM_SHARED_HEAD_BYTES))->magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(strcmp(reject.field, "magic") == 0);
   CHECK(reject.value == PAN_WDDM_SHARED_HEAD_MAGIC);
   CHECK(strcmp(reject.reason,
                "is not the D3D12 shared description block ('D12S')") == 0);

   /* 头部有效但只有 56 字节的私有数据到了描述块换算：来源是现有路径，
    * PlanOf 不参与。另核 PlanOf 对长度不足的描述块写出字段与取值。 */
   memset(&p, 0, sizeof p);
   {
      struct pan_wddm_shared_head head = dwm_head();
      memcpy(p.bytes, &head, sizeof head);
   }
   CHECK(SourceOf(p.bytes, PAN_WDDM_SHARED_HEAD_BYTES) == SOURCE_HEAD);
   CHECK(!PlanOf(p.bytes, PAN_WDDM_SHARED_HEAD_BYTES, 0, &plan, &reject));
   CHECK(strcmp(reject.field, "PrivateDriverDataSize") == 0);
   CHECK(reject.value == PAN_WDDM_SHARED_HEAD_BYTES);

   /* u-interleaved 的描述块而行距与计划不同：WSI 行距为 1024，这里写不满足可共享
    * 布局表里 16x16 交错那一行对齐（4 字节）的 1026。描述块自身的核对拒绝（行距、
    * 层距、总长三项各一条；过得了描述块这一关而布局不同的由 pan_resource.c 调
    * 三个打开方共用的 pan_wddm_shared_layout_check 拒，见第六节）。 */
   texture_uav(&p, &alloc_size);
   ((struct pan_wddm_shared_desc *)(p.bytes +
      PAN_WDDM_SHARED_HEAD_BYTES))->row_pitch = 1024u + 2u;
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "row_pitch") == 0);
   CHECK(reject.value == 1024u + 2u);
   CHECK(reject.reason != NULL &&
         strcmp(reject.reason, "is not a multiple of the row pitch alignment "
                               "of its modifier") == 0);

   /* 层距与计划不同（单层应为 0）：给一个没按 64 对齐的层距。 */
   texture_uav(&p, &alloc_size);
   ((struct pan_wddm_shared_desc *)(p.bytes +
      PAN_WDDM_SHARED_HEAD_BYTES))->slice_pitch = 8192u + 16u;
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(strcmp(reject.field, "slice_pitch") == 0);
   CHECK(reject.value == 8192u + 16u);
   CHECK(strcmp(reject.reason, "is not a multiple of 64") == 0);

   /* 总长与计划不同：图像大小比打开的分配大一个对齐单位。 */
   texture_uav(&p, &alloc_size);
   ((struct pan_wddm_shared_desc *)(p.bytes +
      PAN_WDDM_SHARED_HEAD_BYTES))->image_size = alloc_size + 64u;
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, alloc_size, &plan, &reject));
   CHECK(strcmp(reject.field, "image_size") == 0);
   CHECK(reject.value == alloc_size + 64u);
   CHECK(strcmp(reject.reason, "is larger than the heap") == 0);

   /* 布局类别 4（D3D12 之间按同一组建图参数重建的深度模板布局）：打开方按参数重建，
    * 本驱动不认，按描述块核对的专门原因拒绝。输入取开发板 -share 的 D32_FLOAT 64x64
    * （堆 65536/65536/0xa6、资源标志 0x12、单平面、AFBC 16x16 SPARSE 的修饰符
    * 0x0800000000000041、整幅 65536），头部 56 字节全 0；数值取自 ds_expect
    * 脚本的第 2 节。 */
   {
      struct pan_wddm_shared_desc ds = {};

      ds.magic = PAN_WDDM_SHARED_DESC_MAGIC;
      ds.version = PAN_WDDM_SHARED_DESC_VERSION;
      ds.size = sizeof(struct pan_wddm_shared_desc);
      ds.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
      ds.heap_byte_size = 65536;
      ds.heap_alignment = TEST_HEAP_ALIGN;
      ds.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
      ds.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
      ds.heap_flags = 0xa6u;
      ds.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
      ds.format = 40u; /* DXGI_FORMAT_D32_FLOAT */
      ds.width = 64;
      ds.height = 64;
      ds.depth_or_array_size = 1;
      ds.mip_levels = 1;
      ds.sample_count = 1;
      ds.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
      /* 开发板实测的资源标志 0x12：SHADER_RESOURCE | DEPTH_STENCIL */
      ds.resource_flags = RES_FLAG_SHADER_RESOURCE | RES_FLAG_DEPTH_STENCIL;
      ds.plane_count = 1;
      ds.layout_class = PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD;
      ds.modifier = 0x0800000000000041ull;
      ds.image_size = 65536;
      pack(&p, NULL, &ds);
      CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);
      CHECK(!PlanOf(p.bytes, sizeof p.bytes, 65536, &plan, &reject));
      CHECK(reject.field != NULL &&
            strcmp(reject.field, "layout_class") == 0);
      CHECK(reject.value == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
      CHECK(reject.reason != NULL &&
            strcmp(reject.reason,
                   "is the D3D12 rebuild layout, only the D3D12 "
                   "driver opens it") == 0);
   }
}

/* ---- 六、按描述块打开时的布局核对 ------------------------------------------ */

/* pan_resource.c 的 panfrost_resource_from_handle 对带描述块的 WDDM 分配做的同一组
 * 调用：共用布局函数按描述块的属性重算（显式行距取描述块的行距），取六项事实，交
 * 三个打开方共用的 pan_wddm_shared_layout_check。 */
static bool
umd_layout_accepts(const struct pan_wddm_shared_desc *d, enum pipe_format format,
                   struct pan_wddm_shared_diff *diff)
{
   struct pan_image_layout layout = {};
   struct pan_wddm_shared_layout_facts facts;

   if (!pan_wddm_shared_layout(TEST_ARCH, format, MALI_TEXTURE_DIMENSION_2D,
                               d->width, d->height, d->depth_or_array_size,
                               d->mip_levels, d->modifier,
                               (uint32_t)d->row_pitch, &layout))
      return false;
   (void)pan_wddm_shared_layout_facts_of(TEST_ARCH, format, d->modifier,
                                         d->depth_or_array_size, 1, &layout,
                                         NULL, &facts);
   return pan_wddm_shared_layout_check(d, &facts, diff);
}

static void
test_open_layout_check(void)
{
   struct Private p;
   struct pan_wddm_shared_desc d;
   struct pan_wddm_shared_diff diff;
   Plan plan;
   Reject reject;

   /* 开发板实测的 PanVK 导出描述块（第 15 包 vk_export_image_to_d3d12 的 desc
    * 行）：bc1_unorm 64x64 线性、row_pitch 128、image_size 4096；r8g8b8a8_srgb
    * 64x64 AFBC 0x51、row_pitch 256、image_size 20480。两块都按描述块一路还原、
    * 按描述块的行距重算后与描述块逐项相同。 */
   d = desc_base(71, 64, 64, 1, 1, RES_FLAG_SHADER_RESOURCE);
   d.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   d.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   d.row_pitch = 128;
   d.image_size = 4096;
   d.heap_byte_size = 65536;
   pack(&p, NULL, &d);
   CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK_MSG(umd_layout_accepts(&d, PIPE_FORMAT_DXT1_RGBA, &diff),
             "board bc1_unorm desc: %s=%" PRIu64 " recomputed %" PRIu64,
             diff.field ? diff.field : "-", diff.recorded, diff.local);

   d = desc_base(29, 64, 64, 1, 1, RES_FLAG_SHADER_RESOURCE);
   d.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   d.modifier = TEST_MOD_AFBC_051;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   d.row_pitch = 256;
   d.image_size = 20480;
   d.heap_byte_size = 65536;
   pack(&p, NULL, &d);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK_MSG(umd_layout_accepts(&d, PIPE_FORMAT_R8G8B8A8_SRGB, &diff),
             "board r8g8b8a8_srgb desc: %s=%" PRIu64 " recomputed %" PRIu64,
             diff.field ? diff.field : "-", diff.recorded, diff.local);

   /* 7 级 mip 线性 64x64：总长或层距改 64 字节都拒绝，差异字段写对（描述块自身
    * 的核对放得过：堆比总长大一页、层距是 64 的倍数）。 */
   d = desc_base(28, 64, 64, 7, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.heap_byte_size += 4096;
   CHECK(umd_layout_accepts(&d, PIPE_FORMAT_R8G8B8A8_UNORM, &diff));
   d.image_size += 64;
   pack(&p, NULL, &d);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(!umd_layout_accepts(&d, PIPE_FORMAT_R8G8B8A8_UNORM, &diff));
   CHECK(diff.item == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE &&
         strcmp(diff.field, "image_size") == 0);
   d.image_size -= 64;
   d.slice_pitch = 64;
   pack(&p, NULL, &d);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(!umd_layout_accepts(&d, PIPE_FORMAT_R8G8B8A8_UNORM, &diff));
   CHECK(diff.item == PAN_WDDM_SHARED_DIFF_SLICE_PITCH &&
         strcmp(diff.field, "slice_pitch") == 0 && diff.recorded == 64 &&
         diff.local == 0);

   /* 描述块记的总长比重算的大一页：改前 pan_resource.c 只核"重算的总长不超过
    * 描述块记的"，这一块被收下；现在按 4 KiB 取整后相等核，拒绝。 */
   d = desc_base(28, 256, 256, 1, 1, RES_FLAG_SHADER_RESOURCE);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.heap_byte_size += 4096;
   d.image_size += 4096;
   CHECK(!umd_layout_accepts(&d, PIPE_FORMAT_R8G8B8A8_UNORM, &diff));
   CHECK(diff.item == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE);
}

/* ---- 来源判定的退回：描述块不合格、头部有效时按头部 -------------------------- */

/* D3D12 用户态驱动建的 7 级 mip 线性纹理：头部有效（线性颜色表面）。跨 API 位
 * 置上时按描述块；跨 API 位没置上（例如布局与共用布局函数不同）时描述块按
 * D3D11 的条件不合格，头部有效，按头部一路，reject 写描述块的第一处不合格
 * （flags）。同一块头部魔数清 0、或无法获得分配 Size 时照旧按描述块一路（由那一路
 * 写拒绝原因）。56 字节的 dwm 头部不受影响。 */
static void
test_source_open_fallback(void)
{
   struct Private p;
   struct pan_wddm_shared_desc d =
      desc_base(28, 64, 64, 7, 1, RES_FLAG_SHADER_RESOURCE);
   struct pan_wddm_shared_head head;
   Reject reject;

   CHECK(layout_into_desc(&d, PIPE_FORMAT_R8G8B8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.flags |= PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   head = valid_head(&d);
   pack(&p, &head, &d);
   CHECK(SourceOfOpen(p.bytes, sizeof p.bytes, true, d.heap_byte_size,
                      &reject) == SOURCE_DESCRIPTION);
   CHECK(reject.field == NULL);

   d.flags &= ~PAN_WDDM_SHARED_DESC_F_CROSS_API;
   pack(&p, &head, &d);
   CHECK(SourceOf(p.bytes, sizeof p.bytes) == SOURCE_DESCRIPTION);
   CHECK(SourceOfOpen(p.bytes, sizeof p.bytes, true, d.heap_byte_size,
                      &reject) == SOURCE_HEAD);
   CHECK(reject.field != NULL && strcmp(reject.field, "flags") == 0);
   CHECK(reject.reason != NULL);

   CHECK(SourceOfOpen(p.bytes, sizeof p.bytes, false, 0, &reject) ==
         SOURCE_DESCRIPTION);
   CHECK(reject.field == NULL);

   pack(&p, NULL, &d);
   CHECK(SourceOfOpen(p.bytes, sizeof p.bytes, true, d.heap_byte_size,
                      &reject) == SOURCE_DESCRIPTION);
   CHECK(reject.field == NULL);

   memset(&p, 0, sizeof p);
   head = dwm_head();
   memcpy(p.bytes, &head, sizeof head);
   CHECK(SourceOfOpen(p.bytes, PAN_WDDM_SHARED_HEAD_BYTES, true, 8355840u,
                      &reject) == SOURCE_HEAD);
   CHECK(reject.field == NULL);
}

/* ---- 同进程共享分配句柄的引用与归属（A6.1） -------------------------------- */

/* 同一进程打开自己建的共享资源时，运行时可能回同一个分配句柄，kmod 按首次的
 * 归属（自有）处理：创建方先销毁时，最后一次放会拿创建方的运行时资源句柄发
 * Deallocate2，而那个句柄已经被运行时回收。前端按分配句柄记一份引用
 * （OwnHandles）：打开时认出"这个句柄是本进程建的"（OwnOfOpen），销毁时按还剩
 * 几次引用定这一次放怎么落（OwnReleaseOf）。
 *
 * 句柄取开发板实测的两个：创建方的 0x80000540（投屏宿主的视频暂存资源）、打开
 * 方的 0x40001a80（IddCx 交出的帧）。 */
static void
test_own_handles(void)
{
   OwnHandles t = {};
   const unsigned own_handle = 0x80000540u;
   const unsigned frame_handle = 0x40001a80u;

   /* 1. 空表：什么都没登记。打开按借来（现状），销毁按调用方给的归属落 */
   CHECK(OwnOfOpen(&t, own_handle) == OWN_OPEN_FOREIGN);
   CHECK(OwnReleaseOf(&t, own_handle, true) == OWN_RELEASE_OWNED);
   CHECK(OwnReleaseOf(&t, own_handle, false) == OWN_RELEASE_BORROWED);
   CHECK(t.overflow == 0);

   /* 2. 创建方登记之后：打开这个句柄的一律认出是自有的分配；创建方自己是唯一
    *    引用时按 hRTResource 发 Deallocate2（现状，不改） */
   CHECK(OwnRefAdd(&t, own_handle, true));
   CHECK(OwnOfOpen(&t, own_handle) == OWN_OPEN_SELF);
   CHECK(OwnReleaseOf(&t, own_handle, true) == OWN_RELEASE_OWNED);
   CHECK(OwnRefDrop(&t, own_handle, true));
   CHECK(OwnOfOpen(&t, own_handle) == OWN_OPEN_FOREIGN);

   /* 3. 问题单那一组：创建方 + 打开自己建的（同一个分配句柄） */
   CHECK(OwnRefAdd(&t, own_handle, true));
   CHECK(OwnRefAdd(&t, own_handle, false));
   CHECK(OwnOfOpen(&t, own_handle) == OWN_OPEN_SELF);
   /* 创建方先销毁：本进程还有一次引用（打开来的那份），最后一次放会落在它手上，
    * 不能再用创建方的 hRTResource 发 Deallocate2 → 放弃归属 */
   CHECK(OwnReleaseOf(&t, own_handle, true) == OWN_RELEASE_DISOWN);
   /* 打开来的那份放：只放引用（Unlock2），不发 Deallocate2——分配归运行时 */
   CHECK(OwnReleaseOf(&t, own_handle, false) == OWN_RELEASE_BORROWED);
   CHECK(OwnRefDrop(&t, own_handle, true));
   CHECK(OwnReleaseOf(&t, own_handle, false) == OWN_RELEASE_BORROWED);
   CHECK(OwnOfOpen(&t, own_handle) == OWN_OPEN_FOREIGN);
   CHECK(OwnRefDrop(&t, own_handle, false));
   CHECK(OwnOfOpen(&t, own_handle) == OWN_OPEN_FOREIGN);
   /* 表清回空 */
   for (unsigned i = 0; i < OWN_HANDLE_SLOTS; ++i)
      CHECK(t.slot[i].handle == 0 && t.slot[i].refs == 0);

   /* 4. 反向次序：打开方那份先销毁（创建方还在）：创建方仍是最后一次放，
    *    照旧按 hRTResource 销毁 */
   CHECK(OwnRefAdd(&t, own_handle, true));
   CHECK(OwnRefAdd(&t, own_handle, false));
   CHECK(OwnRefDrop(&t, own_handle, false));
   CHECK(OwnReleaseOf(&t, own_handle, true) == OWN_RELEASE_OWNED);
   CHECK(OwnRefDrop(&t, own_handle, true));
   CHECK(OwnOfOpen(&t, own_handle) == OWN_OPEN_FOREIGN);

   /* 5. 另一台进程建、本进程只打开来的分配（跨进程共享的常态）：登记里没有创建
    *    方，打开不按自有，销毁只 Unlock2 */
   CHECK(OwnRefAdd(&t, frame_handle, false));
   CHECK(OwnOfOpen(&t, frame_handle) == OWN_OPEN_FOREIGN);
   CHECK(OwnReleaseOf(&t, frame_handle, false) == OWN_RELEASE_BORROWED);
   CHECK(OwnRefDrop(&t, frame_handle, false));
   CHECK(OwnOfOpen(&t, frame_handle) == OWN_OPEN_FOREIGN);

   /* 6. 句柄 0（非共享路径 / 软件档）不登记、不判定 */
   CHECK(!OwnRefAdd(&t, 0, true));
   CHECK(!OwnRefDrop(&t, 0, true));
   CHECK(OwnOfOpen(&t, 0) == OWN_OPEN_FOREIGN);
   CHECK(OwnReleaseOf(&t, 0, true) == OWN_RELEASE_OWNED);
   CHECK(OwnReleaseOf(&t, 0, false) == OWN_RELEASE_BORROWED);

   /* 7. 多出来的放不把引用数按到 0 以下：创建方登记一次、放两次之后，打开仍按
    *    借来、销毁仍按自有 */
   CHECK(OwnRefAdd(&t, own_handle, true));
   CHECK(OwnRefDrop(&t, own_handle, true));
   CHECK(!OwnRefDrop(&t, own_handle, true));
   CHECK(OwnOfOpen(&t, own_handle) == OWN_OPEN_FOREIGN);

   /* 8. 表满：超出 OWN_HANDLE_SLOTS 的句柄登记不上（回 false 并计数），判定按
    *    "没登记过"处理——只会少认出一次自有，不会把别人的分配当自有 */
   {
      OwnHandles full = {};
      for (unsigned i = 0; i < OWN_HANDLE_SLOTS; ++i)
         CHECK(OwnRefAdd(&full, 0x1000u + i * 4u, true));
      CHECK(!OwnRefAdd(&full, 0x90000000u, true));
      CHECK(full.overflow == 1);
      CHECK(OwnOfOpen(&full, 0x90000000u) == OWN_OPEN_FOREIGN);
      CHECK(OwnOfOpen(&full, 0x1000u + (OWN_HANDLE_SLOTS - 1) * 4u) ==
            OWN_OPEN_SELF);
      /* 同一句柄再登记走加引用，不占新槽 */
      CHECK(OwnRefAdd(&full, 0x1000u, false));
      CHECK(full.overflow == 1);
      CHECK(OwnReleaseOf(&full, 0x1000u, true) == OWN_RELEASE_DISOWN);
   }
}

/* 描述块的绑定位：版本 3 的字段逐位读回，版本 2 的块按资源标志换出三位，缓冲的
 * 描述块打开后带四个槽位（写侧与读侧一一对应）。 */
static void
test_bind_flags(void)
{
   static const uint32_t bits[] = {
      PAN_WDDM_SHARED_BIND_VERTEX_BUFFER,
      PAN_WDDM_SHARED_BIND_INDEX_BUFFER,
      PAN_WDDM_SHARED_BIND_CONSTANT_BUFFER,
      PAN_WDDM_SHARED_BIND_SHADER_RESOURCE,
      PAN_WDDM_SHARED_BIND_STREAM_OUTPUT,
      PAN_WDDM_SHARED_BIND_RENDER_TARGET,
      PAN_WDDM_SHARED_BIND_DEPTH_STENCIL,
      PAN_WDDM_SHARED_BIND_PRESENT,
      PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS,
      PAN_WDDM_SHARED_BIND_DECODER,
      PAN_WDDM_SHARED_BIND_VIDEO_ENCODER,
   };
   struct Private p;
   struct pan_wddm_shared_desc d;
   Plan plan;
   Reject reject;
   unsigned i;

   /* 版本 3：字段里的每一位都原样还原，一位不多一位不少。 */
   for (i = 0; i < sizeof(bits) / sizeof(bits[0]); i++) {
      d = desc_base(87, 256, 256, 1, 1, 0);
      CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM,
                             PAN_WDDM_SHARED_MOD_LINEAR, 0));
      d.bind_flags = bits[i];
      pack(&p, NULL, &d);
      CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
      CHECK(plan.bind_flags == bits[i]);
      CHECK(!plan.buffer);
   }

   /* 版本 2 的块没有绑定位字段：按资源标志换出 SHADER_RESOURCE、RENDER_TARGET 与
    * UNORDERED_ACCESS 三位（版本 3 之前的口径）。 */
   d = desc_base(87, 256, 256, 1, 1,
                 RES_FLAG_SHADER_RESOURCE | RES_FLAG_RENDER_TARGET |
                    RES_FLAG_UNORDERED_ACCESS);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.version = PAN_WDDM_SHARED_DESC_VERSION_PREVIOUS;
   d.bind_flags = 0;
   pack(&p, NULL, &d);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(plan.bind_flags == (PAN_WDDM_SHARED_BIND_SHADER_RESOURCE |
                             PAN_WDDM_SHARED_BIND_RENDER_TARGET |
                             PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS));

   /* 版本 3 的块：表外的位与高 32 位非 0 都按字段拒。 */
   d = desc_base(87, 256, 256, 1, 1, 0);
   CHECK(layout_into_desc(&d, PIPE_FORMAT_B8G8R8A8_UNORM,
                          PAN_WDDM_SHARED_MOD_LINEAR, 0));
   d.bind_flags = 0x800u;
   CHECK(!pan_wddm_shared_desc_check(&d, sizeof d, d.heap_byte_size,
                                     &reject.field, &reject.value,
                                     &reject.reason));
   CHECK(reject.field != NULL && strcmp(reject.field, "bind_flags") == 0);
   CHECK(reject.reason != NULL &&
         strstr(reject.reason, "unknown bind flag bit") != NULL);
   d.bind_flags = 1ull << 32;
   CHECK(!pan_wddm_shared_desc_check(&d, sizeof d, d.heap_byte_size,
                                     &reject.field, &reject.value,
                                     &reject.reason));
   CHECK(reject.field != NULL && strcmp(reject.field, "bind_flags") == 0);
   CHECK(reject.reason != NULL &&
         strstr(reject.reason, "above the 32-bit bind flag set") != NULL);
   /* 版本 2 的块里这一字段非 0 也拒。 */
   d.version = PAN_WDDM_SHARED_DESC_VERSION_PREVIOUS;
   d.bind_flags = PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   CHECK(!pan_wddm_shared_desc_check(&d, sizeof d, d.heap_byte_size,
                                     &reject.field, &reject.value,
                                     &reject.reason));
   CHECK(reject.field != NULL && strcmp(reject.field, "bind_flags") == 0);
   CHECK(reject.reason != NULL && strstr(reject.reason, "is not 0") != NULL);

   /* 缓冲的描述块：四个槽位加资源标志换出的两位，打开后按缓冲还原（没有图像布局，
    * 不带 CROSS_API）。 */
   d = desc_base(0, 0, 0, 1, 1, 0);
   d.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   d.format = 0;
   d.width = pan_wddm_shared_buffer_width(262144u);
   d.buffer_byte_size = 262144u;
   d.height = 1;
   d.depth_or_array_size = 1;
   d.mip_levels = 1;
   d.sample_count = 1;
   d.sample_quality = 0;
   d.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   d.resource_flags =
      PAN_WDDM_SHARED_RF_SHADER_RESOURCE | PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;
   d.bind_flags =
      PAN_WDDM_SHARED_BIND_POSSIBLE &
      ~(uint32_t)PAN_WDDM_SHARED_BIND_RENDER_TARGET;
   d.plane_count = 0;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   d.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   d.image_size = 0;
   d.row_pitch = 0;
   d.slice_pitch = 0;
   d.plane1_offset = 0;
   d.heap_byte_size = 262144u;
   d.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
   pack(&p, NULL, &d);
   CHECK(PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(plan.buffer);
   CHECK(plan.buffer_byte_size == 262144u);
   CHECK(plan.bind_flags == d.bind_flags);
   CHECK(plan.misc_flags == PAN_WDDM_SHARED_MISC_SHARED);

   /* 缓冲的深度模板标志按 D3D11 共享不了拒（与纹理同一组资源标志的判定）。 */
   d.resource_flags |= PAN_WDDM_SHARED_RF_DEPTH_STENCIL;
   pack(&p, NULL, &d);
   CHECK(!PlanOf(p.bytes, sizeof p.bytes, d.heap_byte_size, &plan, &reject));
   CHECK(reject.field != NULL && strcmp(reject.field, "resource_flags") == 0);
}

int
main(void)
{
   test_source();
   test_source_open_fallback();
   test_textures();
   test_afbc_explicit_pitch();
   test_u_interleaved_import();
   test_rejects();
   test_open_layout_check();
   test_own_handles();
   test_bind_flags();
   if (g_failures) {
      fprintf(stderr, "d3d10umd_shared_desc_test: FAIL (%d checks failed)\n",
              g_failures);
      return 1;
   }
   printf("d3d10umd_shared_desc_test: PASS (0 checks failed)\n");
   return 0;
}
