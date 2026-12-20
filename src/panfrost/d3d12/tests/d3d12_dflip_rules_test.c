/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 直接翻转候选的单测（meson test，套件 d3d12，名称 D12-PRES-DFLIP；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码是 d3d12_present_rules.h 的纯函数 d3d12_displayable_direct_flip_class
 * 与它调用的共用规则 pan_wddm_display.h 的 pan_wddm_dflip_check（D3D 用户态驱动
 * 回答 dwm 的直接翻转询问也调它）。用例与模块文档
 * rk3588gpu-win/docs/d3d12/present/direct-flip/ 的 design.md、reference.md 逐条对应：
 *   1. 六个可显示格式与 64×64、1366×768、1920×1080、3840×2160 四种尺寸：每种
 *      组合按开发板实测的堆与资源描述算一份计划，核计划的行距、私有标志、dwm
 *      在询问里看到的字段与结论。能扫描的格式按内核显示一侧的段选择：32 位 RGB
 *      线性与 AFBC 都能扫描，R10G10B10A2_UNORM 只在 AFBC 时能扫描，
 *      R16G16B16A16_FLOAT 不能扫描。
 *   2. 开发板实测的一组（1920×1080 B8G8R8A8_UNORM）交给询问的各种对端：同一布局
 *      返回 TRUE，dwm 线性而应用 AFBC 时在修饰符一项返回 FALSE，带 IMMEDIATE 返回 FALSE。
 *   3. 不合格的三种情形各一次：计划本身不可显示、私有标志不是 0x21（plain 档）、
 *      表面描述不过 RkgSurfValidate（AFBC 与线性各一次，原因串取自它）。
 *   4. 线性档与 primary 档下的结论；类别的名字。
 *   5. 缺省档 primary 与内核的 AFBC 回答（开发板实测 hw.flags 0x7）：内核不允许
 *      AFBC 时缓冲按线性建，与 dwm 的线性主表面同布局，询问返回 TRUE。
 *
 * 输入说明：堆与资源描述取开发板上实际收到的值（开发板实测：堆 Flags=0x36 含
 * PRIMARY、资源 ResourceType=3、Flags=0x11、Layout=1）；1920×1080 的
 * B8G8R8A8_UNORM 一组另按开发板实测的 BindFlags 0xa8 与 MiscFlags 0x20002 核对。
 * 1366×768、1920×1080 与 3840×2160 是 D3D 用户态驱动一侧开发板实测过的可显示
 * 缓冲尺寸（模块文档 rk3588gpu-win/docs/d3d-umd/present/afbc-primary/ 的测试一节）。
 */
// 文档：D12-PRES-DFLIP

#include "d3d12_present_rules.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                     \
   } while (0)

/* ---- 计划 ---------------------------------------------------------------- */

/* 开发板实测的交换链缓冲堆描述："heap desc ByteSize=327680 Alignment=65536
 * MemoryPool=0 CPUPageProperty=0 Flags=0x36 CreationNodeMask=1
 * VisibleNodeMask=1"，Flags 含 D3D12DDI_HEAP_FLAG_PRIMARY（0x10）。 */
static void
board_heap_desc(D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->ByteSize = 327680;
   desc->Alignment = 65536;
   desc->MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc->CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc->Flags = (D3D12DDI_HEAP_FLAGS)0x36;
   desc->CreationNodeMask = 1;
   desc->VisibleNodeMask = 1;
}

/* 开发板实测的交换链缓冲资源描述："resource desc … ResourceType=3 Width=256
 * Flags=0x11 Layout=1"。 */
static void
board_resource_desc(D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc->Width = 256;
   desc->Height = 256;
   desc->DepthOrArraySize = 1;
   desc->MipLevels = 1;
   desc->Format = (DXGI_FORMAT)D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM;
   desc->SampleDesc.Count = 1;
   desc->Layout = D3D12DDI_TL_ROW_MAJOR;
   desc->Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x11;
}

static struct d3d12_displayable_plan
plan_for(unsigned format, unsigned width, unsigned height,
         enum d3d12_displayable_mode mode)
{
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 resource;

   board_heap_desc(&heap);
   board_resource_desc(&resource);
   resource.Width = width;
   resource.Height = height;
   resource.Format = (DXGI_FORMAT)format;
   return d3d12_displayable_plan(&heap, &resource, mode);
}

/* ---- 1：六个格式 × 四种尺寸 --------------------------------------------- */

/* 四种尺寸：64×64 是 AFBC 块（16×16）与行距对齐（256 字节）都整除的最小一组，
 * 1366×768 的两种布局行距不同（线性 5632、AFBC 5504），1920×1080 与 3840×2160
 * 是开发板上用过的可显示缓冲尺寸。 */
static const struct {
   unsigned width;
   unsigned height;
} dflip_sizes[] = {
   {64, 64},
   {1366, 768},
   {1920, 1080},
   {3840, 2160},
};

/* 每种可显示格式一组期望值：布局、私有标志、计划行距（AFBC 为 ⌈宽 ÷ 16⌉ × 64，
 * 线性为 256 字节对齐的每行字节数）、是否候选与询问的原因。询问对同一份缓冲与
 * 一份同尺寸、同格式、同布局的 dwm 缓冲回答。 */
static const struct {
   unsigned format;
   unsigned layout; /* D3D12_DISPLAYABLE_LAYOUT_* */
   unsigned priv_flags;
   unsigned pitch[4];
   int candidate;
   enum pan_wddm_dflip_reason query;
} dflip_formats[] = {
   /* R16G16B16A16_FLOAT：按线性建、私有标志 0，不能扫描。 */
   {D3D12_DISPLAYABLE_FORMAT_R16G16B16A16_FLOAT,
    D3D12_DISPLAYABLE_LAYOUT_LINEAR, 0x0,
    {512, 11008, 15360, 30720}, 0, PAN_WDDM_DFLIP_NOT_SCANNABLE},
   /* R10G10B10A2_UNORM：按 AFBC 建、私有标志 0x21；AFBC 下内核把它放进可扫描
    * 段，询问返回 TRUE，计划是候选（窗口由内核在翻页时核）。 */
   {D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM,
    D3D12_DISPLAYABLE_LAYOUT_AFBC, 0x21,
    {256, 5504, 7680, 15360}, 1, PAN_WDDM_DFLIP_OK},
   /* R8G8B8A8 族两个：换算成 A8B8G8R8，内核能扫描，询问返回 TRUE。 */
   {D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM,
    D3D12_DISPLAYABLE_LAYOUT_AFBC, 0x21,
    {256, 5504, 7680, 15360}, 1, PAN_WDDM_DFLIP_OK},
   {D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM_SRGB,
    D3D12_DISPLAYABLE_LAYOUT_AFBC, 0x21,
    {256, 5504, 7680, 15360}, 1, PAN_WDDM_DFLIP_OK},
   /* B8G8R8A8 族两个：换算成 A8R8G8B8。 */
   {D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM,
    D3D12_DISPLAYABLE_LAYOUT_AFBC, 0x21,
    {256, 5504, 7680, 15360}, 1, PAN_WDDM_DFLIP_OK},
   {D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM_SRGB,
    D3D12_DISPLAYABLE_LAYOUT_AFBC, 0x21,
    {256, 5504, 7680, 15360}, 1, PAN_WDDM_DFLIP_OK},
};

static void
case_formats_and_sizes(void)
{
   unsigned f;
   unsigned s;

   for (f = 0; f < sizeof(dflip_formats) / sizeof(dflip_formats[0]); f++) {
      for (s = 0; s < sizeof(dflip_sizes) / sizeof(dflip_sizes[0]); s++) {
         struct d3d12_displayable_plan plan =
            plan_for(dflip_formats[f].format, dflip_sizes[s].width,
                     dflip_sizes[s].height, D3D12_DISPLAYABLE_MODE_SEG2);
         struct pan_wddm_dflip_resource r;
         struct pan_wddm_dflip_decision d;
         enum d3d12_displayable_flip_class flip_class;
         const char *reason = NULL;

         CHECK(plan.displayable == 1);
         CHECK(plan.layout == dflip_formats[f].layout);
         CHECK(plan.pitch == dflip_formats[f].pitch[s]);
         CHECK(plan.priv_flags == dflip_formats[f].priv_flags);
         CHECK(plan.surface.Width == dflip_sizes[s].width);
         CHECK(plan.surface.Height == dflip_sizes[s].height);
         CHECK(plan.surface.Format == dflip_formats[f].format);

         /* dwm 在询问里看到的事实：私有数据里的格式、宽高与行距，布局给出的
          * 修饰符，单级单层单采样的二维纹理。 */
         r = d3d12_displayable_dflip_resource(&plan);
         CHECK(r.present && r.has_allocation);
         CHECK(r.format == dflip_formats[f].format);
         CHECK(r.width == dflip_sizes[s].width);
         CHECK(r.height == dflip_sizes[s].height);
         CHECK(r.pitch == dflip_formats[f].pitch[s]);
         CHECK(r.mip_levels == 1 && r.array_size == 1 && r.samples == 1);
         CHECK(r.target == PAN_WDDM_DFLIP_TARGET_2D);
         CHECK(r.modifier ==
               (dflip_formats[f].layout == D3D12_DISPLAYABLE_LAYOUT_AFBC
                   ? PAN_WDDM_MODIFIER_AFBC
                   : PAN_WDDM_MODIFIER_LINEAR));
         /* 开发板实测应用的翻页模型缓冲为 MiscFlags=0x20002、BindFlags=0xa8。 */
         CHECK(plan.surface.MiscFlags == 0x20002u);
         CHECK(plan.surface.BindFlags == 0xa8u);

         d = pan_wddm_dflip_check(&r, &r, 0);
         CHECK(d.reason == dflip_formats[f].query);
         CHECK(d.supported == (dflip_formats[f].query == PAN_WDDM_DFLIP_OK));

         /* 候选的结论与询问一致：不一致时开发板上 direct flip= 一项会把判读引向
          * 错误的一边。 */
         flip_class = d3d12_displayable_direct_flip_class(&plan, &reason);
         CHECK((flip_class == D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE) ==
               (dflip_formats[f].candidate != 0));
         if (dflip_formats[f].candidate)
            CHECK(reason == NULL);
         else
            CHECK(reason != NULL &&
                  strcmp(reason, pan_wddm_dflip_reason_name(
                                    dflip_formats[f].query)) == 0);
      }
   }
}

/* ---- 2：开发板实测的一组与询问的对端 ------------------------------------ */

/* 开发板实测的一组：1920×1080、B8G8R8A8_UNORM、行距 7680、应用侧
 * MiscFlags=0x20002、BindFlags=0xa8。 */
static void
case_board_fact(void)
{
   struct d3d12_displayable_plan plan =
      plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
               D3D12_DISPLAYABLE_MODE_SEG2);
   struct pan_wddm_dflip_resource app;
   struct pan_wddm_dflip_resource dwm;
   const char *reason = NULL;

   CHECK(plan.displayable == 1);
   CHECK(plan.pitch == 7680);
   CHECK(plan.surface.BindFlags == 0xa8);
   CHECK(plan.surface.MiscFlags == 0x20002);
   CHECK(plan.priv_flags == 0x21);

   app = d3d12_displayable_dflip_resource(&plan);
   dwm = app;
   CHECK(pan_wddm_dflip_check(&app, &dwm, 0).supported);
   /* 询问带 IMMEDIATE 时一律返回 FALSE；其余位不影响。 */
   CHECK(pan_wddm_dflip_check(&app, &dwm, PAN_WDDM_DFLIP_CHECK_IMMEDIATE)
            .reason == PAN_WDDM_DFLIP_IMMEDIATE);
   CHECK(pan_wddm_dflip_check(&app, &dwm, 0x2u).supported);

   /* 应用的缓冲按 AFBC 建、dwm 的缓冲是线性：1920 宽时两种布局的行距都是
    * 7680，只比行距分不开，询问在修饰符一项返回 FALSE；两份都是线性时通过。 */
   {
      struct d3d12_displayable_plan linear =
         plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                  D3D12_DISPLAYABLE_MODE_LINEAR);
      struct pan_wddm_dflip_resource lin =
         d3d12_displayable_dflip_resource(&linear);

      CHECK(linear.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
      CHECK(lin.modifier == PAN_WDDM_MODIFIER_LINEAR);
      CHECK(lin.pitch == 7680);
      CHECK(app.modifier == PAN_WDDM_MODIFIER_AFBC);
      CHECK(app.pitch == lin.pitch);
      CHECK(pan_wddm_dflip_check(&app, &lin, 0).reason ==
            PAN_WDDM_DFLIP_MODIFIER);
      CHECK(pan_wddm_dflip_check(&lin, &lin, 0).supported);
   }

   /* 1366 宽：线性行距 5632、AFBC 行距 5504，两份同布局时通过。 */
   {
      struct d3d12_displayable_plan p1366 =
         plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1366, 768,
                  D3D12_DISPLAYABLE_MODE_SEG2);
      struct pan_wddm_dflip_resource a = d3d12_displayable_dflip_resource(&p1366);

      CHECK(a.pitch == 5504);
      CHECK(pan_wddm_dflip_check(&a, &a, 0).supported);
   }

   CHECK(d3d12_displayable_direct_flip_class(&plan, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE);
   CHECK(reason == NULL);
}

/* ---- 3：不合格的三种情形 ------------------------------------------------ */

static void
case_not_a_candidate(void)
{
   struct d3d12_displayable_plan plan;
   const char *reason = NULL;
   enum d3d12_displayable_flip_class flip_class;

   /* 计划本身不可显示：堆没有 PRIMARY 标志。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 heap;
      D3D12DDIARG_CREATERESOURCE_0109 resource;

      board_heap_desc(&heap);
      board_resource_desc(&resource);
      heap.Flags = (D3D12DDI_HEAP_FLAGS)0x26;
      plan = d3d12_displayable_plan(&heap, &resource,
                                    D3D12_DISPLAYABLE_MODE_SEG2);
      CHECK(plan.displayable == 0);
      flip_class = d3d12_displayable_direct_flip_class(&plan, &reason);
      CHECK(flip_class == D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
      CHECK(reason != NULL &&
            strcmp(reason, "the plan is not a displayable plan") == 0);
   }

   /* 私有标志不是 0x21：plain 档。询问能通过，卡在第二项。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_PLAIN);
   CHECK(plan.displayable == 1);
   CHECK(plan.priv_flags == 0);
   flip_class = d3d12_displayable_direct_flip_class(&plan, &reason);
   CHECK(flip_class == D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
   CHECK(reason != NULL &&
         strcmp(reason,
                "the allocation private flags are not 0x21 "
                "(F_DISPLAYABLE | F_NO_CPU_VISIBLE)") == 0);

   /* 表面描述不过 RkgSurfValidate：AFBC 的行距多 64 字节。询问只比两份是否相同，
    * 能通过；内核的核对要求 Wb × 64。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.displayable == 1);
   plan.surface.Pitch = plan.pitch + 64;
   flip_class = d3d12_displayable_direct_flip_class(&plan, &reason);
   CHECK(flip_class == D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
   CHECK(reason != NULL &&
         strcmp(reason, "pitch is not Wb x 64 for AFBC") == 0);

   /* 同一条规则的线性分支：行距 64 低于一行的字节数。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_LINEAR);
   CHECK(plan.displayable == 1);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   plan.surface.Pitch = 64;
   flip_class = d3d12_displayable_direct_flip_class(&plan, &reason);
   CHECK(flip_class == D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
   CHECK(reason != NULL &&
         strcmp(reason,
                "pitch below width x bytes-per-pixel or above the limit") == 0);

   /* 行距为 0 时询问先拒（行距取不到）。 */
   plan.surface.Pitch = 0;
   flip_class = d3d12_displayable_direct_flip_class(&plan, &reason);
   CHECK(flip_class == D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
   CHECK(reason != NULL &&
         strcmp(reason, pan_wddm_dflip_reason_name(PAN_WDDM_DFLIP_PITCH)) == 0);

   /* 计划为空、原因出参为空：都不许崩。 */
   CHECK(d3d12_displayable_direct_flip_class(NULL, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
   CHECK(reason != NULL &&
         strcmp(reason, "the plan is not a displayable plan") == 0);
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_R16G16B16A16_FLOAT, 64, 64,
                   D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(d3d12_displayable_direct_flip_class(&plan, NULL) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
}

/* ---- 4：线性档、primary 档与类别的名字 ---------------------------------- */

static void
case_modes_and_names(void)
{
   struct d3d12_displayable_plan plan;
   const char *reason = NULL;

   /* 线性档的 8 位格式仍是候选：私有标志 0x21，行距按 256 字节对齐。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1366, 768,
                   D3D12_DISPLAYABLE_MODE_LINEAR);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.pitch == 5632);
   CHECK(plan.priv_flags == 0x21);
   CHECK(d3d12_displayable_direct_flip_class(&plan, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE);
   CHECK(reason == NULL);

   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_LINEAR);
   CHECK(plan.pitch == 7680);
   CHECK(d3d12_displayable_direct_flip_class(&plan, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE);

   /* 10 位按线性建时私有标志是 0，线性的 A2B10G10R10 内核不放进可扫描段，询问
    * 在能否扫描一项返回 FALSE。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_LINEAR);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.priv_flags == 0);
   CHECK(plan.pitch == 7680);
   CHECK(d3d12_displayable_direct_flip_class(&plan, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
   CHECK(reason != NULL &&
         strcmp(reason,
                pan_wddm_dflip_reason_name(PAN_WDDM_DFLIP_NOT_SCANNABLE)) == 0);

   /* 带 UNORDERED_ACCESS 的 10 位缓冲按线性建，结论同上。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 heap;
      D3D12DDIARG_CREATERESOURCE_0109 resource;

      board_heap_desc(&heap);
      board_resource_desc(&resource);
      resource.Format =
         (DXGI_FORMAT)D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM;
      /* RENDER_TARGET | SHADER_RESOURCE | UNORDERED_ACCESS（DDI 的取值 0x1、0x10、
       * 0x80 [SDK: um/d3d12umddi.h 的 D3D12DDI_RESOURCE_FLAGS_0003]） */
      resource.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
         D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
         D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
         D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
      plan = d3d12_displayable_plan(&heap, &resource,
                                    D3D12_DISPLAYABLE_MODE_SEG2);
      CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
      CHECK(d3d12_displayable_direct_flip_class(&plan, NULL) ==
            D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
   }

   /* primary 档只加分配的 PRIMARY 位与显示源号，私有标志与布局同 seg2，结论
    * 不变。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_PRIMARY);
   CHECK(plan.allocation_primary == 1);
   CHECK(plan.priv_flags == 0x21);
   CHECK(d3d12_displayable_direct_flip_class(&plan, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE);

   /* 类别的名字与内核的翻页分类名相同。 */
   CHECK(strcmp(d3d12_displayable_flip_class_name(
                   D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE),
                "displayable allocation") == 0);
   CHECK(strcmp(d3d12_displayable_flip_class_name(
                   D3D12_DISPLAYABLE_FLIP_CLASS_OTHER),
                "other") == 0);
}

/* ---- 5：缺省档与内核的 AFBC 回答 ---------------------------------------- */

/* 开发板实测：DeskCluster = 1（第二个口桌面在 ESMART0）时，dwm 的主表面按
 * 线性建，D3D12 的交换链缓冲按 AFBC 建。打包值格式同 d3d12_adapter_afbc_qai，
 * 载荷 168 字节。 */
static void
case_kernel_afbc_answer(void)
{
   const unsigned long long forbidden =
      (1ull << 40) | (168ull << 32) | 0x7ull;
   const unsigned long long allowed = (1ull << 40) | (168ull << 32) | 0xFull;
   const enum d3d12_displayable_mode unset =
      d3d12_displayable_mode_for(NULL).mode;
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 resource;
   struct d3d12_displayable_afbc_input in;
   struct d3d12_displayable_plan app_plan;
   struct d3d12_displayable_plan dwm_plan;
   struct pan_wddm_dflip_resource app;
   struct pan_wddm_dflip_resource dwm;
   const char *reason = NULL;

   board_heap_desc(&heap);
   board_resource_desc(&resource);
   resource.Width = 1920;
   resource.Height = 1080;
   resource.Format = (DXGI_FORMAT)D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM;

   /* dwm 的主表面：线性、行距 7680（同尺寸同格式的线性计划代替）。 */
   dwm_plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                       D3D12_DISPLAYABLE_MODE_LINEAR);
   dwm = d3d12_displayable_dflip_resource(&dwm_plan);

   /* 内核不允许 AFBC：缺省档的缓冲按线性建，与 dwm 的主表面同布局，层 0 的直接
    * 翻转询问返回 TRUE；分配照置 PRIMARY。 */
   in = d3d12_displayable_afbc_from_qai(forbidden);
   app_plan = d3d12_displayable_plan_with_afbc(&heap, &resource, unset, &in);
   CHECK(app_plan.mode == D3D12_DISPLAYABLE_MODE_PRIMARY);
   CHECK(app_plan.allocation_primary == 1);
   CHECK(app_plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(app_plan.priv_flags == 0x21);
   app = d3d12_displayable_dflip_resource(&app_plan);
   CHECK(pan_wddm_dflip_check(&app, &dwm, 0).supported);
   CHECK(d3d12_displayable_direct_flip_class(&app_plan, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE);
   CHECK(reason == NULL);

   /* 不按内核回答时，同一 dwm 主表面在修饰符一项返回 FALSE。 */
   in = d3d12_displayable_afbc_from_qai(allowed);
   app_plan = d3d12_displayable_plan_with_afbc(&heap, &resource, unset, &in);
   CHECK(app_plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   app = d3d12_displayable_dflip_resource(&app_plan);
   CHECK(pan_wddm_dflip_check(&app, &dwm, 0).reason == PAN_WDDM_DFLIP_MODIFIER);
   /* 内核允许 AFBC 时 dwm 的主表面同样按 AFBC 建，两份同布局时返回 TRUE。 */
   CHECK(pan_wddm_dflip_check(&app, &app, 0).supported);

   /* 10 位：内核不允许 AFBC 时按线性建，不能扫描，不是候选。 */
   resource.Format = (DXGI_FORMAT)D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM;
   in = d3d12_displayable_afbc_from_qai(forbidden);
   app_plan = d3d12_displayable_plan_with_afbc(&heap, &resource, unset, &in);
   CHECK(app_plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(d3d12_displayable_direct_flip_class(&app_plan, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_OTHER);
}

int
main(void)
{
   case_formats_and_sizes();
   case_board_fact();
   case_not_a_candidate();
   case_modes_and_names();
   case_kernel_afbc_answer();

   printf("d3d12_dflip_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
