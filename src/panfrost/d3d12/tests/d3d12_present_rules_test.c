/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 呈现参数纯函数的单测（meson test，套件 d3d12，名称 D12-PRES-FLIP (rules)；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_present_rules.h（header-only，不链接 d3d12_present.c）。用例
 * 与模块文档 docs/d3d12/present/flip-present/ 的 design.md、reference.md 逐条对应：
 *   1. 同步间隔的取值：DXGI_DDI_FLIP_INTERVAL_IMMEDIATE 到
 *      _IMMEDIATE_ALLOW_TEARING（0～5）收下且原值回给调用方；6、7、0x7FFFFFFF
 *      与 0xFFFFFFFF 的 known 为假，interval 写 ONE（1）只作日志取名的占位。
 *   2. AllowTearing 与间隔的组合：四种组合（置与不置 × 间隔 0 与 5）各一次；
 *      表外间隔一律不判不一致。
 *   3. Flags 的每一位与保留位：0、七位各单独置一次、全 1；保留位取位 7 起。
 *   4. 间隔的名字：六个取值各一个名字，表外取值回 out-of-table。
 *   5. 脏矩形：0 个带数组、0 个不带数组、1 个、4 个、4 个不带数组；只有"个数非
 *      0 而数组为空"算不一致。
 *   6. 多平面能力：两个平面数各取 0、1、3、8、9 逐一核折算（任一项为 0 报 0 个
 *      平面，否则 min、上限 8、能力组 1 组）；内核没有答成；开发板事实第 3 条
 *      的 `Mpo` 档位（缺省 1 时每口最多 3 个平面、`Mpo`=0 时 1 个、池不可用时
 *      0 个）；源号范围；格式能力位 MULTIPLANE_OVERLAY 的三族九个成员。
 *
 * 输入说明：限制：pfnPresent 尚无开发板实收参数（开发板判据第 3 步取回），因此
 * 按头文件把 FlipInterval 的每个取值与表外值、Flags 的每一位与保留位逐个输入。
 * 开发板事实第 3 条的 qai_dflip 与 qai_iflip 都是 Supported=1、探针报
 * allow_tearing=1，运行时因此会交间隔 5 加 AllowTearing 这一组（见
 * d3d12_present_test.c 的内核能力用例）。多平面能力的两个平面数是内核的出参，
 * 按开发板事实第 3 条注册表 `Mpo` 不存在（缺省 1）时的档位输入。
 *
 * 用例 7 核命令列表 Blt 的三条路（d3d12_present_rules.h 的"命令列表 Blt"一节；
 * Blt 是运行时为交换链内部使用的 DDI，与呈现的翻页路无关）：拷贝、blit 与解
 * 析各一次；旋转、保留位、子资源、矩形、重叠、采样数、整数类别、特性位与深度
 * 模板各拒一次；原因串逐个核对。pfnBlt 同样尚无实收参数，Rotate 按 DDI 头
 * 的全部取值（两个不旋转的与三个旋转、加表外值）输入。
 * 文档：D12-PRES
 */

#include "d3d12_present_rules.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 头文件里两个结构的取值：间隔的六个取值与 Flags 的七位。数值不对时先在这里
 * 失败，日志行与文档的写法都按这一组数值。 */
_Static_assert((unsigned)DXGI_DDI_FLIP_INTERVAL_IMMEDIATE == 0,
               "the immediate interval is 0");
_Static_assert((unsigned)DXGI_DDI_FLIP_INTERVAL_ONE == 1,
               "the interval one is 1");
_Static_assert((unsigned)DXGI_DDI_FLIP_INTERVAL_TWO == 2,
               "the interval two is 2");
_Static_assert((unsigned)DXGI_DDI_FLIP_INTERVAL_THREE == 3,
               "the interval three is 3");
_Static_assert((unsigned)DXGI_DDI_FLIP_INTERVAL_FOUR == 4,
               "the interval four is 4");
_Static_assert((unsigned)DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING == 5,
               "the immediate allow-tearing interval is 5");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                     \
   } while (0)

/* 组 1：同步间隔的六个数收下；表外值 known 为假，interval 的 ONE 只是占位。 */
static void
case_interval_table(void)
{
   static const DXGI_DDI_FLIP_INTERVAL_TYPE table[] = {
      DXGI_DDI_FLIP_INTERVAL_IMMEDIATE,
      DXGI_DDI_FLIP_INTERVAL_ONE,
      DXGI_DDI_FLIP_INTERVAL_TWO,
      DXGI_DDI_FLIP_INTERVAL_THREE,
      DXGI_DDI_FLIP_INTERVAL_FOUR,
      DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING,
   };
   static const uint32_t outside[] = {6, 7, 0x7FFFFFFFu, 0xFFFFFFFFu};
   struct d3d12_present_interval interval;
   unsigned i;

   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      interval = d3d12_present_interval_check((uint32_t)table[i], 0);
      CHECK(interval.known);
      CHECK(interval.interval == table[i]);
      CHECK(!interval.allow_tearing);
      /* 间隔 5 而没有置撕裂位算不一致，其余五个不算。 */
      CHECK(interval.tearing_mismatch ==
            (table[i] == DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING));
   }

   for (i = 0; i < sizeof(outside) / sizeof(outside[0]); i++) {
      interval = d3d12_present_interval_check(outside[i], 0);
      CHECK(!interval.known);
      CHECK(interval.interval == DXGI_DDI_FLIP_INTERVAL_ONE);
      CHECK(!interval.tearing_mismatch);

      /* 置了撕裂位也一样：表外值不判不一致，由表外值的原因行说明。 */
      interval = d3d12_present_interval_check(outside[i], 0x10);
      CHECK(!interval.known);
      CHECK(interval.interval == DXGI_DDI_FLIP_INTERVAL_ONE);
      CHECK(interval.allow_tearing);
      CHECK(!interval.tearing_mismatch);
   }
}

/* 组 2：AllowTearing 与间隔的四种组合。 */
static void
case_interval_tearing(void)
{
   struct d3d12_present_interval interval;

   /* 不置撕裂位、间隔 0（立即呈现）：一致。 */
   interval = d3d12_present_interval_check(
      (uint32_t)DXGI_DDI_FLIP_INTERVAL_IMMEDIATE, 0x0);
   CHECK(interval.known);
   CHECK(!interval.allow_tearing);
   CHECK(!interval.tearing_mismatch);

   /* 置撕裂位、间隔 5：一致，这一组是开发板上内核报两项翻转能力时的路径。 */
   interval = d3d12_present_interval_check(
      (uint32_t)DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING, 0x10);
   CHECK(interval.known);
   CHECK(interval.allow_tearing);
   CHECK(!interval.tearing_mismatch);

   /* 置撕裂位、间隔 0：不一致，两侧都不改写。 */
   interval = d3d12_present_interval_check(
      (uint32_t)DXGI_DDI_FLIP_INTERVAL_IMMEDIATE, 0x10);
   CHECK(interval.known);
   CHECK(interval.allow_tearing);
   CHECK(interval.tearing_mismatch);
   CHECK(interval.interval == DXGI_DDI_FLIP_INTERVAL_IMMEDIATE);

   /* 不置撕裂位、间隔 5：不一致。 */
   interval = d3d12_present_interval_check(
      (uint32_t)DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING, 0x0);
   CHECK(interval.known);
   CHECK(!interval.allow_tearing);
   CHECK(interval.tearing_mismatch);
   CHECK(interval.interval == DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING);

   /* 撕裂位与其它位同时置：只看位 4。 */
   interval = d3d12_present_interval_check(
      (uint32_t)DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING, 0xFFFFFFFFu);
   CHECK(interval.allow_tearing);
   CHECK(!interval.tearing_mismatch);
}

/* 组 3：Flags 的每一位与保留位。 */
static void
case_flags_bits(void)
{
   static const uint32_t single[] = {
      0x00000001u, 0x00000002u, 0x00000004u, 0x00000008u,
      0x00000010u, 0x00000020u, 0x00000040u,
   };
   struct d3d12_present_flags flags;
   unsigned i;

   flags = d3d12_present_flags(0);
   CHECK(!flags.blt && !flags.flip && !flags.prefer_right &&
         !flags.temporary_mono && !flags.allow_tearing &&
         !flags.allow_flexible_refresh && !flags.no_scanout_transform);
   CHECK(flags.reserved_bits == 0);

   for (i = 0; i < sizeof(single) / sizeof(single[0]); i++) {
      flags = d3d12_present_flags(single[i]);
      CHECK(flags.blt == (i == 0));
      CHECK(flags.flip == (i == 1));
      CHECK(flags.prefer_right == (i == 2));
      CHECK(flags.temporary_mono == (i == 3));
      CHECK(flags.allow_tearing == (i == 4));
      CHECK(flags.allow_flexible_refresh == (i == 5));
      CHECK(flags.no_scanout_transform == (i == 6));
      /* 保留位从位 7 起，七位单独置时都是 0。 */
      CHECK(flags.reserved_bits == 0);
   }

   /* 保留位：位 7、位 31 与两者同时。 */
   flags = d3d12_present_flags(0x00000080u);
   CHECK(!flags.blt && !flags.flip && !flags.allow_tearing);
   CHECK(flags.reserved_bits == 0x1u);

   flags = d3d12_present_flags(0x80000000u);
   CHECK(flags.reserved_bits == 0x01000000u);

   flags = d3d12_present_flags(0xFFFFFFFFu);
   CHECK(flags.blt && flags.flip && flags.prefer_right &&
         flags.temporary_mono && flags.allow_tearing &&
         flags.allow_flexible_refresh && flags.no_scanout_transform);
   CHECK(flags.reserved_bits == 0x01FFFFFFu);
}

/* 组 4：间隔的名字。 */
static void
case_interval_name(void)
{
   CHECK(strcmp(d3d12_present_interval_name(DXGI_DDI_FLIP_INTERVAL_IMMEDIATE),
                "immediate") == 0);
   CHECK(strcmp(d3d12_present_interval_name(DXGI_DDI_FLIP_INTERVAL_ONE), "one") ==
         0);
   CHECK(strcmp(d3d12_present_interval_name(DXGI_DDI_FLIP_INTERVAL_TWO), "two") ==
         0);
   CHECK(strcmp(d3d12_present_interval_name(DXGI_DDI_FLIP_INTERVAL_THREE),
                "three") == 0);
   CHECK(strcmp(d3d12_present_interval_name(DXGI_DDI_FLIP_INTERVAL_FOUR),
                "four") == 0);
   CHECK(strcmp(d3d12_present_interval_name(
                   DXGI_DDI_FLIP_INTERVAL_IMMEDIATE_ALLOW_TEARING),
                "immediate-allow-tearing") == 0);
   CHECK(strcmp(d3d12_present_interval_name((DXGI_DDI_FLIP_INTERVAL_TYPE)6),
                "out-of-table") == 0);
   CHECK(strcmp(d3d12_present_interval_name(
                   (DXGI_DDI_FLIP_INTERVAL_TYPE)0xFFFFFFFFu),
                "out-of-table") == 0);
}

/* 组 5：脏矩形的个数与数组。 */
static void
case_dirty_rects(void)
{
   struct d3d12_present_dirty_rects rects;

   rects = d3d12_present_dirty_rects(0, true);
   CHECK(rects.count == 0 && rects.array_present && !rects.inconsistent);

   rects = d3d12_present_dirty_rects(0, false);
   CHECK(rects.count == 0 && !rects.array_present && !rects.inconsistent);

   rects = d3d12_present_dirty_rects(1, true);
   CHECK(rects.count == 1 && rects.array_present && !rects.inconsistent);

   rects = d3d12_present_dirty_rects(4, true);
   CHECK(rects.count == 4 && rects.array_present && !rects.inconsistent);

   /* 个数非 0 而数组为空：不一致，但照样呈现（调用方只写详细行）。 */
   rects = d3d12_present_dirty_rects(4, false);
   CHECK(rects.count == 4 && !rects.array_present && rects.inconsistent);
}

/* 组 6：多平面能力的两处规则（模块文档 docs/d3d12/present/direct-flip/ 的
 * design.md 的"多平面能力"）。 */
static void
case_multiplane(void)
{
   /* 两个平面数各取 0、1、3、8、9：任一项为 0 报 0 个平面与 0 个能力组，其余取
    * 两者的小值，超过 8 截到 8，能力组报 1。 */
   static const unsigned values[] = {0, 1, 3, 8, 9};
   struct d3d12_present_mpo_caps caps;
   unsigned i;
   unsigned j;

   for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
      for (j = 0; j < sizeof(values) / sizeof(values[0]); j++) {
         unsigned min = values[i] < values[j] ? values[i] : values[j];
         unsigned planes = min > 8 ? 8 : min;

         caps = d3d12_present_mpo_caps(true, values[i], values[j]);
         CHECK(caps.max_planes == planes);
         CHECK(caps.num_capability_groups == (planes > 0 ? 1u : 0u));
      }
   }

   /* 内核没有答成：不论两个平面数是多少都报 0 个平面。 */
   caps = d3d12_present_mpo_caps(false, 3, 3);
   CHECK(caps.max_planes == 0 && caps.num_capability_groups == 0);
   caps = d3d12_present_mpo_caps(false, 0, 0);
   CHECK(caps.max_planes == 0 && caps.num_capability_groups == 0);

   /* 开发板事实第 3 条：注册表 Parameters 下的 `Mpo` 不存在（缺省 1，内核按每口
    * 的层池报平面数，最多 3 个、含桌面）；档位表里 `Mpo`=0 时每源 1 个平面；池不
    * 可用时六项出参全 0。这几组是内核回答的平面数。 */
   caps = d3d12_present_mpo_caps(true, 3, 3);
   CHECK(caps.max_planes == 3 && caps.num_capability_groups == 1);
   caps = d3d12_present_mpo_caps(true, 2, 2);
   CHECK(caps.max_planes == 2 && caps.num_capability_groups == 1);
   caps = d3d12_present_mpo_caps(true, 1, 1);
   CHECK(caps.max_planes == 1 && caps.num_capability_groups == 1);
   caps = d3d12_present_mpo_caps(true, 0, 0);
   CHECK(caps.max_planes == 0 && caps.num_capability_groups == 0);

   /* 组能力的能力位换算（pan_wddm_display.h）：D3DKMT_MULTIPLANE_OVERLAY_CAPS 的
    * 位逐个换成 DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS 的同义位，组类型恒加
    * RGB（0x20）；StretchRGB、StretchYUV、Version3DDISupport 与保留位不进
    * [SDK: shared/d3dkmthk.h 的 D3DKMT_MULTIPLANE_OVERLAY_CAPS；SDK:
    * um/dxgiddi.h 的 DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS]。 */
   {
      static const struct {
         unsigned kmt;
         unsigned dxgi;
      } bits[] = {
         {0x001, 0x0200}, /* Rotation */
         {0x002, 0x0001}, /* RotationWithoutIndependentFlip */
         {0x004, 0x0002}, /* VerticalFlip */
         {0x008, 0x0004}, /* HorizontalFlip */
         {0x010, 0x0000}, /* StretchRGB */
         {0x020, 0x0000}, /* StretchYUV */
         {0x040, 0x0080}, /* BilinearFilter */
         {0x080, 0x0100}, /* HighFilter */
         {0x100, 0x1000}, /* Shared */
         {0x200, 0x2000}, /* Immediate */
         {0x400, 0x4000}, /* Plane0ForVirtualModeOnly */
         {0x800, 0x0000}, /* Version3DDISupport */
         {0x80000000u, 0x0000}, /* Reserved */
      };
      struct pan_wddm_mpo_kernel_caps kernel;
      struct pan_wddm_mpo_group_caps group;

      for (i = 0; i < sizeof(bits) / sizeof(bits[0]); i++)
         CHECK(pan_wddm_mpo_feature_caps_from_kmt(bits[i].kmt) ==
               (bits[i].dxgi | 0x20u));
      CHECK(pan_wddm_mpo_feature_caps_from_kmt(0) == 0x20u);
      /* 内核文档的缺省能力 0x54（垂直翻转、拉伸 RGB、双线性滤波）换成 0xA2。 */
      CHECK(pan_wddm_mpo_feature_caps_from_kmt(0x54) == 0xA2u);
      CHECK(pan_wddm_mpo_feature_caps_from_kmt(0xFFFFFFFFu) == 0x73A7u);

      /* 组 0 的平面数与能力折算相同，倍率原值；组 1 越界；内核没答成时没有组。 */
      memset(&kernel, 0, sizeof(kernel));
      kernel.call_ok = true;
      kernel.max_planes = 3;
      kernel.max_rgb_planes = 3;
      kernel.overlay_caps = 0x54;
      kernel.max_stretch_factor = 8.0f;
      kernel.max_shrink_factor = 1.0f;
      CHECK(pan_wddm_mpo_group_caps_for(&kernel, 0, &group) ==
            PAN_WDDM_MPO_GROUP_OK);
      CHECK(group.num_planes == 3 && group.overlay_caps == 0xA2u &&
            group.max_stretch_factor == 8.0f &&
            group.max_shrink_factor == 1.0f && group.stereo_caps == 0);
      kernel.max_planes = 9;
      kernel.max_rgb_planes = 9;
      CHECK(pan_wddm_mpo_group_caps_for(&kernel, 0, &group) ==
            PAN_WDDM_MPO_GROUP_OK);
      CHECK(group.num_planes == 8);
      CHECK(pan_wddm_mpo_group_caps_for(&kernel, 1, &group) ==
            PAN_WDDM_MPO_GROUP_INDEX);
      CHECK(group.num_planes == 0 && group.overlay_caps == 0);
      kernel.call_ok = false;
      CHECK(pan_wddm_mpo_group_caps_for(&kernel, 0, &group) ==
            PAN_WDDM_MPO_GROUP_NONE);
      CHECK(group.num_planes == 0);
   }

   /* 源号的范围：源的个数取自适配器，编号从 0 起；未初始化的源号越界。 */
   CHECK(d3d12_present_mpo_source_ok(0, 2));
   CHECK(d3d12_present_mpo_source_ok(1, 2));
   CHECK(!d3d12_present_mpo_source_ok(2, 2));
   CHECK(!d3d12_present_mpo_source_ok(0xFFFFFFFFu, 2));
   CHECK(!d3d12_present_mpo_source_ok(0, 0));

   /* 格式位 MULTIPLANE_OVERLAY：三族的九个成员报，同族的表外格式不报。 */
   CHECK(d3d12_present_mpo_overlay_format(DXGI_FORMAT_R8G8B8A8_TYPELESS));
   CHECK(d3d12_present_mpo_overlay_format(DXGI_FORMAT_R8G8B8A8_UNORM));
   CHECK(d3d12_present_mpo_overlay_format(DXGI_FORMAT_R8G8B8A8_UNORM_SRGB));
   CHECK(d3d12_present_mpo_overlay_format(DXGI_FORMAT_B8G8R8A8_TYPELESS));
   CHECK(d3d12_present_mpo_overlay_format(DXGI_FORMAT_B8G8R8A8_UNORM));
   CHECK(d3d12_present_mpo_overlay_format(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB));
   CHECK(d3d12_present_mpo_overlay_format(DXGI_FORMAT_B8G8R8X8_TYPELESS));
   CHECK(d3d12_present_mpo_overlay_format(DXGI_FORMAT_B8G8R8X8_UNORM));
   CHECK(d3d12_present_mpo_overlay_format(DXGI_FORMAT_B8G8R8X8_UNORM_SRGB));
   CHECK(!d3d12_present_mpo_overlay_format(DXGI_FORMAT_R8G8B8A8_UINT));
   CHECK(!d3d12_present_mpo_overlay_format(DXGI_FORMAT_R8G8B8A8_SNORM));
   CHECK(!d3d12_present_mpo_overlay_format(DXGI_FORMAT_R8G8B8A8_SINT));
   CHECK(!d3d12_present_mpo_overlay_format(DXGI_FORMAT_R16G16B16A16_FLOAT));
   CHECK(!d3d12_present_mpo_overlay_format(DXGI_FORMAT_R10G10B10A2_UNORM));
   CHECK(!d3d12_present_mpo_overlay_format(DXGI_FORMAT_UNKNOWN));
   CHECK(!d3d12_present_mpo_overlay_format(0xFFFFFFFFu));
}

/* ---- 组 7：命令列表 Blt 的三条路 ----------------------------------------- */

/* Blt 的特性缺省：blit 一路要的三位全置（两端都给这一组）。 */
#define BLT_FEATURES_DEFAULT                                                  \
   (D3D12_PRESENT_BLT_FEATURE_BLIT_SRC | D3D12_PRESENT_BLT_FEATURE_BLIT_DST | \
    D3D12_PRESENT_BLT_FEATURE_FILTER_LINEAR)

/* 二维纹理的建资源描述：1 级 mip、1 层，布局未指定。深度模板的用例给
 * D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL，判定按它取深度平面。 */
static D3D12DDIARG_CREATERESOURCE_0109
tex(DXGI_FORMAT format, unsigned width, unsigned height, unsigned samples,
    D3D12DDI_RESOURCE_FLAGS_0003 flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = format;
   desc.SampleDesc.Count = samples;
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   desc.Flags = flags;
   return desc;
}

/* 一次 Blt 的 DDI 参数：句柄留空（判定不读句柄），子资源、两端矩形、提示位与
 * 旋转照填。 */
static D3D12DDIARG_BLT
blt(UINT src_sub, UINT src_left, UINT src_top, UINT src_right, UINT src_bottom,
    UINT dst_sub, UINT dst_left, UINT dst_top, UINT dst_right, UINT dst_bottom,
    UINT flags, DXGI_DDI_MODE_ROTATION rotate)
{
   D3D12DDIARG_BLT args;

   memset(&args, 0, sizeof(args));
   args.SrcSubresource = src_sub;
   args.SrcLeft = src_left;
   args.SrcTop = src_top;
   args.SrcRight = src_right;
   args.SrcBottom = src_bottom;
   args.DstSubresource = dst_sub;
   args.DstLeft = dst_left;
   args.DstTop = dst_top;
   args.DstRight = dst_right;
   args.DstBottom = dst_bottom;
   args.Flags.Value = flags;
   args.Rotate = rotate;
   return args;
}

/* 把参数与特性位装进输入结构再判定，各行只写差异的字段。 */
static enum d3d12_present_blt_error
blt_run(const D3D12DDIARG_CREATERESOURCE_0109 *src,
        const D3D12DDIARG_CREATERESOURCE_0109 *dst, D3D12DDIARG_BLT args,
        uint64_t src_features, uint64_t dst_features, bool same_resource,
        struct d3d12_present_blt_plan *plan)
{
   struct d3d12_present_blt_input in;

   in.args = &args;
   in.src = src;
   in.dst = dst;
   in.same_resource = same_resource;
   in.src_features = src_features;
   in.dst_features = dst_features;
   return d3d12_present_blt_plan_make(&in, plan);
}

static void
case_blt_plan(void)
{
   /* 用例的资源：A 与 B 同格式差一档尺寸、C 换格式、M 多采样、U/S 整数、
    * D/D2 深度模板；撇号（a2 等）是另一份同参数的描述。RT 位只描述用途，
    * 判定只读深度模板位。 */
   static const struct {
      enum d3d12_present_blt_error err;
      const char *name;
   } blt_errors[] = {
      {D3D12_PRESENT_BLT_OK, "ok"},
      {D3D12_PRESENT_BLT_ERR_ROTATE, "blt rotation"},
      {D3D12_PRESENT_BLT_ERR_FLAGS, "blt reserved flags"},
      {D3D12_PRESENT_BLT_ERR_DIMENSION, "blt dimension"},
      {D3D12_PRESENT_BLT_ERR_SUBRESOURCE, "blt subresource"},
      {D3D12_PRESENT_BLT_ERR_SRC_RECT, "blt source rect"},
      {D3D12_PRESENT_BLT_ERR_DST_RECT, "blt destination rect"},
      {D3D12_PRESENT_BLT_ERR_OVERLAP, "blt overlap"},
      {D3D12_PRESENT_BLT_ERR_SAMPLES, "blt sample count"},
      {D3D12_PRESENT_BLT_ERR_RESOLVE_STRETCH,
       "blt resolve with stretch or conversion"},
      {D3D12_PRESENT_BLT_ERR_RESOLVE_INTEGER,
       "blt resolve of an integer format"},
      {D3D12_PRESENT_BLT_ERR_DEPTH, "blt depth stencil stretch or conversion"},
      {D3D12_PRESENT_BLT_ERR_INTEGER_MISMATCH, "blt integer class mismatch"},
      {D3D12_PRESENT_BLT_ERR_SRC_FEATURES,
       "blt source format cannot be blitted"},
      {D3D12_PRESENT_BLT_ERR_DST_FEATURES,
       "blt destination format cannot be blitted"},
   };
   D3D12DDIARG_CREATERESOURCE_0109 a, a2, b, c, m, m2, u, u2, s, d, d2, d22;
   D3D12DDIARG_CREATERESOURCE_0109 src3d;
   struct d3d12_present_blt_plan plan;
   D3D12DDIARG_BLT args;
   const uint64_t f = BLT_FEATURES_DEFAULT;
   unsigned i;

   a = tex(DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, 1,
           D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   a2 = a;
   b = tex(DXGI_FORMAT_B8G8R8A8_UNORM, 32, 32, 1,
           D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   c = tex(DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1,
           D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   m = tex(DXGI_FORMAT_B8G8R8A8_UNORM, 64, 64, 4,
           D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET);
   m2 = m;
   u = tex(DXGI_FORMAT_R32_UINT, 64, 64, 1, (D3D12DDI_RESOURCE_FLAGS_0003)0);
   u2 = u;
   s = tex(DXGI_FORMAT_R32_SINT, 64, 64, 1, (D3D12DDI_RESOURCE_FLAGS_0003)0);
   d = tex(DXGI_FORMAT_D32_FLOAT, 64, 64, 1,
           D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   d2 = tex(DXGI_FORMAT_D32_FLOAT, 32, 32, 1,
            D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL);
   d22 = d;
   src3d = a;
   src3d.ResourceType = D3D12DDI_RT_TEXTURE3D;

   /* 1. 同格式同尺寸（两份描述，不是同一资源）：拷贝，矩形整幅，两端颜色。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &a2, args, f, f, false, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_COPY);
   CHECK(plan.src_rect[0][0] == 0 && plan.src_rect[0][1] == 0 &&
         plan.src_rect[0][2] == 0);
   CHECK(plan.src_rect[1][0] == 64 && plan.src_rect[1][1] == 64 &&
         plan.src_rect[1][2] == 1);
   CHECK(plan.dst_rect[0][0] == 0 && plan.dst_rect[0][1] == 0 &&
         plan.dst_rect[0][2] == 0);
   CHECK(plan.dst_rect[1][0] == 64 && plan.dst_rect[1][1] == 64 &&
         plan.dst_rect[1][2] == 1);
   CHECK(plan.src_aspects == D3D12_TCOPY_ASPECT_COLOR &&
         plan.dst_aspects == D3D12_TCOPY_ASPECT_COLOR);

   /* 2. 同格式不同尺寸：blit，要线性，不降级。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 32, 32, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &b, args, f, f, false, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_BLIT);
   CHECK(plan.filter == D3D12_PRESENT_BLT_FILTER_LINEAR);
   CHECK(!plan.filter_degraded);

   /* 3. 同尺寸换格式：blit，要线性。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &c, args, f, f, false, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_BLIT);
   CHECK(plan.filter == D3D12_PRESENT_BLT_FILTER_LINEAR);

   /* 4. 源只有 BLIT_SRC（没有线性过滤）：blit 降为点采样。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 32, 32, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &b, args, D3D12_PRESENT_BLT_FEATURE_BLIT_SRC, f, false,
                 &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_BLIT);
   CHECK(plan.filter == D3D12_PRESENT_BLT_FILTER_NEAREST);
   CHECK(plan.filter_degraded);

   /* 5. 源没有任何特性：源特性拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 32, 32, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &b, args, 0, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_SRC_FEATURES);

   /* 6. 目的只有 BLIT_SRC（缺 BLIT_DST）：目的特性拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 32, 32, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &b, args, f, D3D12_PRESENT_BLT_FEATURE_BLIT_SRC, false,
                 &plan) == D3D12_PRESENT_BLT_ERR_DST_FEATURES);

   /* 7. 多采样到单采样、同尺寸同格式：解析。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&m, &a, args, f, f, false, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_RESOLVE);

   /* 8. 多采样到单采样、拉伸：拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 32, 32, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&m, &b, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_RESOLVE_STRETCH);

   /* 9. 多采样到单采样、换格式族：拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&m, &c, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_RESOLVE_STRETCH);

   /* 10. 单采样到多采样：采样数拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &m, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_SAMPLES);

   /* 11. 两端多采样、同尺寸同格式：拷贝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&m, &m2, args, f, f, false, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_COPY);

   /* 12. 整数格式的缩小：blit，整数一律点采样。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 32, 32, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&u, &u2, args, f, f, false, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_BLIT);
   CHECK(plan.filter == D3D12_PRESENT_BLT_FILTER_NEAREST);
   CHECK(!plan.filter_degraded);

   /* 13. 无符号到有符号（同尺寸）：整数类别拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&u, &s, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_INTEGER_MISMATCH);

   /* 14. 非整数到无符号（同尺寸）：整数类别拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &u, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_INTEGER_MISMATCH);

   /* 15. 深度模板同尺寸同格式：拷贝，两端深度平面。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&d, &d22, args, f, f, false, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_COPY);
   CHECK(plan.src_aspects == D3D12_TCOPY_ASPECT_DEPTH &&
         plan.dst_aspects == D3D12_TCOPY_ASPECT_DEPTH);

   /* 16. 深度模板不同尺寸：深度模板不走 blit，拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 32, 32, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&d, &d2, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_DEPTH);

   /* 17. Rotate = UNSPECIFIED（0）也是不旋转：拷贝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_UNSPECIFIED);
   CHECK(blt_run(&a, &a2, args, f, f, false, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_COPY);

   /* 18. Rotate 的三个旋转取值：拒绝。 */
   for (i = 2; i <= 4; i++) {
      args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
                 (DXGI_DDI_MODE_ROTATION)i);
      CHECK(blt_run(&a, &a2, args, f, f, false, &plan) ==
            D3D12_PRESENT_BLT_ERR_ROTATE);
   }

   /* 19. Rotate 的表外值（5）：拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              (DXGI_DDI_MODE_ROTATION)5);
   CHECK(blt_run(&a, &a2, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_ROTATE);

   /* 20. Flags 四个提示位全置：提示位不改变路径，仍是拷贝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0xFu,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &a2, args, f, f, false, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_COPY);

   /* 21. Flags 的保留位（0x10）：拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0x10u,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &a2, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_FLAGS);

   /* 22. 源矩形为空（右等于左）：拒绝。 */
   args = blt(0, 10, 10, 10, 20, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &a2, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_SRC_RECT);

   /* 23. 源矩形越出 mip 宽（65 > 64）：拒绝。 */
   args = blt(0, 0, 0, 65, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &a2, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_SRC_RECT);

   /* 24. 目的矩形为空（下等于上）：拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 0, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &a2, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_DST_RECT);

   /* 25. 同一资源同一子资源、两端矩形相交：拒绝。 */
   args = blt(0, 0, 0, 32, 32, 0, 16, 16, 48, 48, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &a, args, f, f, true, &plan) ==
         D3D12_PRESENT_BLT_ERR_OVERLAP);

   /* 26. 同一资源同一子资源、矩形分离：拷贝，目的矩形照填。 */
   args = blt(0, 0, 0, 32, 32, 0, 32, 32, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &a, args, f, f, true, &plan) == D3D12_PRESENT_BLT_OK);
   CHECK(plan.path == D3D12_PRESENT_BLT_COPY);
   CHECK(plan.dst_rect[0][0] == 32 && plan.dst_rect[0][1] == 32 &&
         plan.dst_rect[0][2] == 0);
   CHECK(plan.dst_rect[1][0] == 64 && plan.dst_rect[1][1] == 64 &&
         plan.dst_rect[1][2] == 1);

   /* 27. 源子资源越界（单 mip 单层单平面只有子资源 0）：拒绝。 */
   args = blt(1, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&a, &a2, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_SUBRESOURCE);

   /* 28. 源是三维纹理：拒绝。 */
   args = blt(0, 0, 0, 64, 64, 0, 0, 0, 64, 64, 0,
              DXGI_DDI_MODE_ROTATION_IDENTITY);
   CHECK(blt_run(&src3d, &a2, args, f, f, false, &plan) ==
         D3D12_PRESENT_BLT_ERR_DIMENSION);

   /* 29. 原因串：15 个枚举值逐一核对，表外值回 unknown。 */
   for (i = 0; i < sizeof(blt_errors) / sizeof(blt_errors[0]); i++)
      CHECK(strcmp(d3d12_present_blt_error_name(blt_errors[i].err),
                   blt_errors[i].name) == 0);
   CHECK(strcmp(d3d12_present_blt_error_name(
                   (enum d3d12_present_blt_error)99),
                "unknown") == 0);
}

int
main(void)
{
   case_interval_table();
   case_interval_tearing();
   case_flags_bits();
   case_interval_name();
   case_dirty_rects();
   case_multiplane();
   case_blt_plan();

   printf("d3d12_present_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
