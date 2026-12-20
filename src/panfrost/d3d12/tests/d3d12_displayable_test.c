/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 可显示资源的判定与建法计划的单测（meson test，套件 d3d12，名称按被测模块的
 * 文档号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码是 d3d12_present_rules.h 的纯函数，用例与模块文档
 * rk3588gpu-win/docs/d3d12/present/displayable/design.md 的"判定"与"计划"两节逐条对应：
 *   1. 开发板实测的交换链缓冲描述原样输入：堆 Flags=0x36（含 PRIMARY）、
 *      ByteSize=327680、Alignment=65536、MemoryPool=0、CPUPageProperty=0；
 *      资源 ResourceType=3、256×256、格式 28、Flags=0x11、Layout=1。计划按
 *      AFBC 16×16|YTR|SPARSE 建，私有标志 0x21，表面描述逐字段核对。
 *   2. 六个可显示格式与它们的 _SRGB 视图；表外格式（DXGI_FORMAT_UNKNOWN、
 *      B8G8R8X8 与它的 _SRGB 视图、R16G16B16A16_UNORM、NV12、0xFFFFFFFF）。
 *   3. 宽高 0、1、16、17、1366、1920、3840、16384、16385；mip 0、1、2；
 *      层 0、1、2；采样 0、1、4。
 *   4. Layout 的每个取值：未指定、行主序、两种 64 KB 平铺、设备自选与表外值。
 *   5. 堆标志每一位单独出现与各自与 PRIMARY 组合；堆描述为空；没有资源描述；
 *      资源是缓冲。
 *   6. 四个档位与不认识的值：布局类别、行距、私有标志、分配的 PRIMARY 位与
 *      显示源号。1920×1080 B8G8R8A8 线性档的行距 7680，BindFlags 与 MiscFlags
 *      与开发板实测的 0xa8、0x20002 相同。
 *   7. 每个收下的计划按最小分配大小过一遍 RkgSurfValidate（内核核对分配用的
 *      同一份），并核对少一个字节时它拒绝。
 *   8. 计划到建图像参数的换算：两个可显示掩码、线性路线的行距、采样数 0 换成 1。
 *   9. 接线：经填表入口按开发板实测的两份描述建一次交换链缓冲，四个档位各一次，
 *      核对 pfnAllocateCb 收到的资源一级私有数据逐字节等于计划的 RKG_SURF_PRIV、
 *      每条分配的 RKG_ALLOC_PRIV2 的私有标志与大小、分配的 PRIMARY 位与显示源号。
 *  10. 接受的一条：64×64 的 B8G8R8A8（AFBC 与线性两种布局的计划行距都是 256，
 *      与假后端交回的子资源行距相同）建出，核对两个可显示掩码、`displayable
 *      resource:` 行、纹理对象记下的计划与建拆的分配计数；只拆堆时由堆的拆除
 *      入口拆掉链上的这张纹理。开发板实测的 256×256 描述的行距是 1024，与假后端
 *      固定的 256 不同，那一组走第 12 条的"核对不符"。
 *  11. 拒绝：PRIMARY 堆上的缓冲、多 mip 的纹理、一维纹理各一次；只有堆没有资源
 *      描述的可显示堆无法创建分配，拆除时写一行原因。
 *  12. 三类失败各一次：后端查询答不出、建图像失败、建成后核对不符；每次分配都
 *      收回，原因各只写一次。
 *  13. 不能显示资源的堆与纹理：两级私有数据的字节、标志与大小与加入可显示资源
 *      之前相同（按字节核对 RKG_ALLOC_PRIV2）。
 *  14. 分配信息：优化标志带 PRIMARY 且描述可显示时按计划回答大小与对齐（开发板
 *      实测的 256×256 描述是 size=327680、alignment=65536、Layout=ROW_MAJOR），
 *      没有这一位与优化标志其余各位时回答不变，带这一位而描述不可显示（多 mip、
 *      缓冲）时写原因并回答不变，计划的最小分配大小大于后端查询大小时取计划；
 *      已建出的可显示资源与普通纹理按建立时记下的值回答。
 *
 * 输入说明：判定与计划的输入是运行时交下的两个描述，除自行设想的边界值外，
 * 按开发板上实际收到的值原样输入（开发板实测，见第 1 节）；假后端的查询与子
 * 资源回答按交换链缓冲的形状给（大小不小于计划的最小分配大小）。
 */
// 文档：D12-PRES-DISP

#include "d3d12_present_rules.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_displayable.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_shared.h"
#include "d3d12_texture.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                     \
   } while (0)

/* 开发板实测的交换链缓冲堆描述（pfnCreateHeapAndResource 的 args 行）：
 * "heap desc ByteSize=327680 Alignment=65536 MemoryPool=0 CPUPageProperty=0
 * Flags=0x36 CreationNodeMask=1 VisibleNodeMask=1"，Flags 含
 * D3D12DDI_HEAP_FLAG_PRIMARY（0x10）。 */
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

/* 开发板实测的交换链缓冲资源描述（同一次调用）：
 * "resource desc … ResourceType=3 Width=256 Flags=0x11 Layout=1"；同进程的分配
 * 信息行为 "texture format 28, 256x256x1, mips 1, samples 1"。 */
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

/* 由尺寸、格式与档位算一份计划，堆与资源的其余字段取开发板实测的描述。 */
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

/* 计划的表面描述按 alloc_size 过 RkgSurfValidate；合格时原因串为空。 */
static void
check_validates(const struct d3d12_displayable_plan *plan, uint64_t alloc_size)
{
   RKG_SURF_DESC desc;
   const char *why = NULL;

   CHECK(RkgSurfValidate(&plan->surface, alloc_size, &desc, &why) == 1);
   CHECK(why == NULL);
   CHECK(desc.Width == plan->width);
   CHECK(desc.Height == plan->height);
   CHECK(desc.Pitch == plan->pitch);
   CHECK(desc.Layout ==
         (plan->layout == D3D12_DISPLAYABLE_LAYOUT_AFBC ? 1u : 0u));
}

/* 收下的计划与拒绝的计划各核对一次原因、字段与 HRESULT。 */
static void
check_rejected(const struct d3d12_displayable_plan *plan,
               enum d3d12_displayable_reject reason, const char *field)
{
   CHECK(plan->displayable == 0);
   CHECK(plan->reason == reason);
   CHECK(plan->error.hr == E_INVALIDARG);
   CHECK(plan->error.reason == d3d12_displayable_reject_name(reason));
   CHECK(plan->error.field != NULL && strcmp(plan->error.field, field) == 0);
}

/* 1. 开发板实测的交换链缓冲描述：计划与表面描述逐字段核对。 */
static void
case_board_fact(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 resource;
   struct d3d12_displayable_verdict verdict;
   struct d3d12_displayable_plan plan;
   RKG_SURF_DESC desc;
   const char *why = NULL;

   board_heap_desc(&heap);
   board_resource_desc(&resource);

   verdict = d3d12_displayable_judge(&heap, &resource);
   CHECK(verdict.displayable == 1);
   CHECK(verdict.reason == D3D12_DISPLAYABLE_OK);
   CHECK(verdict.error.hr == S_OK);
   CHECK(verdict.error.field == NULL);
   CHECK(verdict.error.reason == NULL);

   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.displayable == 1);
   CHECK(plan.reason == D3D12_DISPLAYABLE_OK);
   CHECK(plan.mode == D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   CHECK(plan.width == 256 && plan.height == 256);
   CHECK(plan.format == D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM);
   /* 16×16 的块：Wb = 16，行距 16 × 64 = 1024；头 4096 字节，数据区
    * 262144 字节，总长 266240 字节。 */
   CHECK(plan.pitch == 1024);
   CHECK(plan.size == 266240);
   CHECK(plan.priv_flags ==
         (unsigned)(RKG_ALLOC_PRIV_F_DISPLAYABLE |
                    RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE));
   CHECK(plan.allocation_primary == 0);
   CHECK(plan.vidpn_source_id == 0);

   CHECK(plan.surface.Magic == RKG_SURF_PRIV_MAGIC);
   CHECK(plan.surface.Version == RKG_SURF_PRIV_VERSION);
   CHECK(plan.surface.Flags == 0);
   CHECK(plan.surface.Width == 256);
   CHECK(plan.surface.Height == 256);
   CHECK(plan.surface.Pitch == 1024);
   CHECK(plan.surface.Format == D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM);
   /* 开发板实测应用的翻页模型缓冲为 BindFlags=0xa8、MiscFlags=0x20002。 */
   CHECK(plan.surface.BindFlags == 0xa8);
   CHECK(plan.surface.MiscFlags == 0x20002);
   CHECK(plan.surface.MipLevels == 1);
   CHECK(plan.surface.ArraySize == 1);
   CHECK(plan.surface.SampleCount == 1);
   CHECK(plan.surface.Reserved == 0);
   CHECK(plan.surface.Modifier == RKG_SURF_MOD_AFBC);

   /* 最小分配大小放得进开发板上回答的堆大小 327680。 */
   CHECK(plan.size <= heap.ByteSize);
   check_validates(&plan, heap.ByteSize);
   check_validates(&plan, plan.size);

   /* 少一个字节时内核的核对拒绝：计划的大小是这条布局的下限。 */
   CHECK(RkgSurfValidate(&plan.surface, plan.size - 1, &desc, &why) == 0);
   CHECK(why != NULL);
   CHECK(plan.unordered_access == 0);

   /* 开发板实测的标志 0x11（RENDER_TARGET | SHADER_RESOURCE）加 DDI 的
    * UNORDERED_ACCESS 位 0x80，共 0x91（DXGI_USAGE_UNORDERED_ACCESS 的交换链）：PanVK 对存储图像不用 AFBC，计划在 seg2 与 primary 两档都取线性；
    * 线性行距 256 × 4 按 256 对齐为 1024，大小 1024 × 256，BindFlags 多出 UAV 位。 */
   resource.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      (unsigned)resource.Flags |
      (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
   CHECK((unsigned)resource.Flags == 0x91u);
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.displayable == 1);
   CHECK(plan.unordered_access == 1);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.pitch == 1024);
   CHECK(plan.size == 262144);
   CHECK(plan.surface.Modifier == RKG_SURF_MOD_LINEAR);
   CHECK((plan.surface.BindFlags & D3D12_DISPLAYABLE_BIND_UNORDERED_ACCESS) !=
         0);
   check_validates(&plan, plan.size);
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_PRIMARY);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   check_validates(&plan, plan.size);
}

/* 2. 六个可显示格式与表外格式。 */
static void
case_formats(void)
{
   static const unsigned formats[] = {
      D3D12_DISPLAYABLE_FORMAT_R16G16B16A16_FLOAT,
      D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM,
      D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM,
      D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM_SRGB,
      D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM,
      D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM_SRGB,
   };
   static const unsigned rejected[] = {
      0u,    /* DXGI_FORMAT_UNKNOWN，枚举里"未指定"的取值 */
      2u,    /* R32G32B32A32_FLOAT */
      11u,   /* R16G16B16A16_UNORM */
      88u,   /* B8G8R8X8_UNORM，D3D 用户态驱动能按 AFBC 建，D3D12 交换链没有 */
      93u,   /* B8G8R8X8_UNORM_SRGB */
      103u,  /* NV12 */
      0xffffffffu,
   };
   struct d3d12_displayable_plan plan;
   unsigned i;

   for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
      plan = plan_for(formats[i], 1920, 1080, D3D12_DISPLAYABLE_MODE_SEG2);
      CHECK(plan.displayable == 1);
      CHECK(plan.format == formats[i]);
      if (formats[i] == D3D12_DISPLAYABLE_FORMAT_R16G16B16A16_FLOAT) {
         /* 换算格式不能扫描：按线性建，私有标志 0。 */
         CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
         CHECK(plan.surface.Modifier == RKG_SURF_MOD_LINEAR);
         CHECK(plan.priv_flags == 0u);
         CHECK(plan.pitch == 15360);
      } else {
         CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
         CHECK(plan.surface.Modifier == RKG_SURF_MOD_AFBC);
         CHECK(plan.priv_flags ==
               (unsigned)(RKG_ALLOC_PRIV_F_DISPLAYABLE |
                          RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE));
         CHECK(plan.pitch == 7680);
      }
      check_validates(&plan, plan.size);
   }

   for (i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      plan = plan_for(rejected[i], 1920, 1080, D3D12_DISPLAYABLE_MODE_SEG2);
      check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_FORMAT, "Format");
      CHECK(plan.error.value == rejected[i]);
      /* 理由是收下时才算的表，拒绝时其余字段为 0。 */
      CHECK(plan.pitch == 0 && plan.size == 0 && plan.priv_flags == 0);
   }

   CHECK(d3d12_displayable_format_ok(87u) == 1);
   CHECK(d3d12_displayable_format_ok(88u) == 0);
   CHECK(d3d12_displayable_format_afbc_ok(24u) == 1);
   CHECK(d3d12_displayable_format_afbc_ok(10u) == 0);
}

/* 3. 宽高、mip、层、采样的边界。 */
static void
case_sizes(void)
{
   static const unsigned sizes[] = {1u, 16u, 17u, 1366u, 1920u, 3840u, 16384u};
   struct d3d12_displayable_plan plan;
   unsigned i;
   unsigned width_block;
   unsigned height_block;

   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
      /* 宽取边界值、高取 17：两个方向各过一遍。 */
      plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, sizes[i], 17u,
                      D3D12_DISPLAYABLE_MODE_SEG2);
      CHECK(plan.displayable == 1);
      width_block = (sizes[i] + 15u) / 16u;
      CHECK(plan.pitch == width_block * 64u);
      check_validates(&plan, plan.size);

      plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 17u, sizes[i],
                      D3D12_DISPLAYABLE_MODE_SEG2);
      CHECK(plan.displayable == 1);
      height_block = (sizes[i] + 15u) / 16u;
      /* 头 Wb × Hb × 16 向 128 对齐，数据区 Wb × Hb × 1024。 */
      CHECK(plan.pitch == 2u * 64u);
      CHECK(plan.size == (((2u * height_block * 16u + 127u) & ~127u) +
                          2u * height_block * 1024u));
      check_validates(&plan, plan.size);

      /* 线性档的行距：(宽 × 4 + 255) & ~255，大小 = 行距 × 高。 */
      plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, sizes[i], 17u,
                      D3D12_DISPLAYABLE_MODE_LINEAR);
      CHECK(plan.displayable == 1);
      CHECK(plan.pitch ==
            (unsigned)(((unsigned long long)sizes[i] * 4u + 255u) & ~255ull));
      CHECK(plan.size == (uint64_t)plan.pitch * 17u);
      check_validates(&plan, plan.size);
   }

   /* 16385 超过内核的上限 16384；0 是"未指定"里的空表面。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 16385u, 16u,
                   D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_SIZE, "Width");
   CHECK(plan.error.value == 16385u);

   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 16u, 16385u,
                   D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_SIZE, "Height");

   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 0u, 16u,
                   D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_SIZE, "Width");

   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 16u, 0u,
                   D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_SIZE, "Height");
}

static void
case_mips_layers_samples(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 resource;
   struct d3d12_displayable_plan plan;

   board_heap_desc(&heap);
   board_resource_desc(&resource);

   resource.MipLevels = 1;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.displayable == 1);
   resource.MipLevels = 0;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_MIP, "MipLevels");
   resource.MipLevels = 2;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_MIP, "MipLevels");
   CHECK(plan.error.value == 2u);
   resource.MipLevels = 1;

   resource.DepthOrArraySize = 1;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.displayable == 1);
   resource.DepthOrArraySize = 0;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_ARRAY, "DepthOrArraySize");
   resource.DepthOrArraySize = 2;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_ARRAY, "DepthOrArraySize");
   CHECK(plan.error.value == 2u);
   resource.DepthOrArraySize = 1;

   /* 采样数只收 1：头文件里"未指定"的 0 与纹理规则同一口径拒绝（纹理规则
    * 对 0 回"不在格式的采样数掩码里"），分配信息与建立两处的回答因此一致。 */
   resource.SampleDesc.Count = 0;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_SAMPLES, "SampleDesc.Count");
   CHECK(plan.error.value == 0u);
   CHECK(strcmp(plan.error.reason, "is not 1") == 0);
   resource.SampleDesc.Count = 1;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.displayable == 1);
   resource.SampleDesc.Count = 4;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_SAMPLES, "SampleDesc.Count");
   CHECK(plan.error.value == 4u);
}

/* 4. Layout 的每个取值。 */
static void
case_layouts(void)
{
   static const unsigned laid_out[] = {
      (unsigned)D3D12DDI_TL_UNDEFINED,
      (unsigned)D3D12DDI_TL_ROW_MAJOR,
   };
   static const unsigned rejected[] = {
      (unsigned)D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE,
      (unsigned)D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE,
      (unsigned)D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,
      4u,
      0xffffffffu,
   };
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 resource;
   struct d3d12_displayable_plan plan;
   unsigned i;

   board_heap_desc(&heap);
   board_resource_desc(&resource);

   for (i = 0; i < sizeof(laid_out) / sizeof(laid_out[0]); i++) {
      resource.Layout = (D3D12DDI_TEXTURE_LAYOUT)laid_out[i];
      plan = d3d12_displayable_plan(&heap, &resource,
                                    D3D12_DISPLAYABLE_MODE_SEG2);
      CHECK(plan.displayable == 1);
      CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   }
   for (i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
      resource.Layout = (D3D12DDI_TEXTURE_LAYOUT)rejected[i];
      plan = d3d12_displayable_plan(&heap, &resource,
                                    D3D12_DISPLAYABLE_MODE_SEG2);
      check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_LAYOUT, "Layout");
      CHECK(plan.error.value == rejected[i]);
   }
}

/* 5. 堆标志每一位、两类 PRIMARY 堆的拒绝与缓冲。 */
static void
case_heap_flags(void)
{
   /* 头文件里 PRIMARY 以外的五位：NON_RT_DS_TEXTURES 0x2、BUFFERS 0x4、
    * COHERENT_SYSTEMWIDE 0x8、RT_DS_TEXTURES 0x20、0041_DENY_L0_DEMOTION
    * 0x40。 */
   static const unsigned bits[] = {0x2u, 0x4u, 0x8u, 0x20u, 0x40u};
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 resource;
   struct d3d12_displayable_plan plan;
   struct d3d12_displayable_verdict verdict;
   unsigned i;

   board_heap_desc(&heap);
   board_resource_desc(&resource);

   for (i = 0; i < sizeof(bits) / sizeof(bits[0]); i++) {
      heap.Flags = (D3D12DDI_HEAP_FLAGS)bits[i];
      verdict = d3d12_displayable_judge(&heap, &resource);
      CHECK(verdict.displayable == 0);
      CHECK(verdict.reason == D3D12_DISPLAYABLE_REJECT_NOT_PRIMARY);
      CHECK(verdict.error.value == bits[i]);

      heap.Flags = (D3D12DDI_HEAP_FLAGS)(bits[i] | 0x10u);
      verdict = d3d12_displayable_judge(&heap, &resource);
      CHECK(verdict.displayable == 1);
   }

   heap.Flags = (D3D12DDI_HEAP_FLAGS)0;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   check_rejected(&plan, D3D12_DISPLAYABLE_REJECT_NOT_PRIMARY, "Flags");

   /* 单独 PRIMARY 与开发板实测的 0x36（含 BUFFERS、NON_RT_DS_TEXTURES、
    * RT_DS_TEXTURES 与 PRIMARY）。 */
   heap.Flags = (D3D12DDI_HEAP_FLAGS)0x10u;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.displayable == 1);
   heap.Flags = (D3D12DDI_HEAP_FLAGS)0x7eu;
   plan = d3d12_displayable_plan(&heap, &resource,
                                 D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.displayable == 1);

   /* 没有堆描述、只有堆的 PRIMARY 堆、资源是缓冲。 */
   verdict = d3d12_displayable_judge(NULL, &resource);
   CHECK(verdict.displayable == 0);
   CHECK(verdict.reason == D3D12_DISPLAYABLE_REJECT_NO_HEAP);

   board_heap_desc(&heap);
   verdict = d3d12_displayable_judge(&heap, NULL);
   CHECK(verdict.displayable == 0);
   CHECK(verdict.reason == D3D12_DISPLAYABLE_REJECT_HEAP_ONLY_PRIMARY);
   CHECK(strcmp(verdict.error.reason,
                "a PRIMARY heap is created without a resource description") ==
         0);

   /* 堆没有 PRIMARY 时先报这一条，不报只有堆。 */
   heap.Flags = (D3D12DDI_HEAP_FLAGS)0x26u;
   verdict = d3d12_displayable_judge(&heap, NULL);
   CHECK(verdict.reason == D3D12_DISPLAYABLE_REJECT_NOT_PRIMARY);

   board_heap_desc(&heap);
   resource.ResourceType = D3D12DDI_RT_BUFFER;
   verdict = d3d12_displayable_judge(&heap, &resource);
   CHECK(verdict.displayable == 0);
   CHECK(verdict.reason == D3D12_DISPLAYABLE_REJECT_PRIMARY_BUFFER);
   CHECK(verdict.error.value == (unsigned)D3D12DDI_RT_BUFFER);

   resource.ResourceType = D3D12DDI_RT_TEXTURE1D;
   verdict = d3d12_displayable_judge(&heap, &resource);
   CHECK(verdict.reason == D3D12_DISPLAYABLE_REJECT_NOT_TEXTURE2D);

   resource.ResourceType = D3D12DDI_RT_TEXTURE3D;
   verdict = d3d12_displayable_judge(&heap, &resource);
   CHECK(verdict.reason == D3D12_DISPLAYABLE_REJECT_NOT_TEXTURE2D);
}

/* 6. 四个档位与不认识的值。 */
static void
case_modes(void)
{
   struct d3d12_displayable_plan plan;
   struct d3d12_displayable_mode_choice choice;

   /* seg2（对照档）：AFBC、私有标志 0x21、不置分配的 PRIMARY。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.displayable == 1);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   CHECK(plan.priv_flags == 0x21u);
   CHECK(plan.allocation_primary == 0);
   CHECK(plan.vidpn_source_id == 0);

   /* plain：布局不变，私有标志一律 0。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_PLAIN);
   CHECK(plan.displayable == 1);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   CHECK(plan.priv_flags == 0u);
   CHECK(plan.allocation_primary == 0);

   /* linear：一律线性，行距 7680（1920 × 4），BindFlags 与 MiscFlags 与
    * 开发板实测的 0xa8、0x20002 相同。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_LINEAR);
   CHECK(plan.displayable == 1);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.surface.Modifier == RKG_SURF_MOD_LINEAR);
   CHECK(plan.pitch == 7680u);
   CHECK(plan.size == (uint64_t)7680u * 1080u);
   CHECK(plan.priv_flags == 0x21u);
   CHECK(plan.surface.BindFlags == 0xa8);
   CHECK(plan.surface.MiscFlags == 0x20002);
   check_validates(&plan, plan.size);

   /* primary（缺省档）：同 seg2，另置分配的 PRIMARY 与 VidPnSourceId。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_PRIMARY);
   CHECK(plan.displayable == 1);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   CHECK(plan.priv_flags == 0x21u);
   CHECK(plan.allocation_primary == 1);
   /* 没有有效源号时写 0（D3D 用户态驱动开发板实测：0xFFFFFFFF 的 Primary 分配被
    * dxgkrnl 返回 STATUS_INVALID_PARAMETER）。 */
   CHECK(plan.vidpn_source_id == 0u);

   /* R10G10B10A2 按线性建时换算格式不能扫描，私有标志为 0；按 AFBC 建时为
    * 0x21。R16G16B16A16_FLOAT 两种档位都按线性建、私有标志 0。 */
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_LINEAR);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.priv_flags == 0u);
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   CHECK(plan.priv_flags == 0x21u);
   plan = plan_for(D3D12_DISPLAYABLE_FORMAT_R16G16B16A16_FLOAT, 1920, 1080,
                   D3D12_DISPLAYABLE_MODE_PRIMARY);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.priv_flags == 0u);
   CHECK(plan.allocation_primary == 1);

   /* 档位的解析：四个名字与未设算认识，未设按缺省 primary；其余取值按缺省
    * primary 并令 known 为 0。 */
   choice = d3d12_displayable_mode_for(NULL);
   CHECK(choice.mode == D3D12_DISPLAYABLE_MODE_PRIMARY && choice.known == 1);
   choice = d3d12_displayable_mode_for("seg2");
   CHECK(choice.mode == D3D12_DISPLAYABLE_MODE_SEG2 && choice.known == 1);
   choice = d3d12_displayable_mode_for("plain");
   CHECK(choice.mode == D3D12_DISPLAYABLE_MODE_PLAIN && choice.known == 1);
   choice = d3d12_displayable_mode_for("linear");
   CHECK(choice.mode == D3D12_DISPLAYABLE_MODE_LINEAR && choice.known == 1);
   choice = d3d12_displayable_mode_for("primary");
   CHECK(choice.mode == D3D12_DISPLAYABLE_MODE_PRIMARY && choice.known == 1);
   choice = d3d12_displayable_mode_for("");
   CHECK(choice.mode == D3D12_DISPLAYABLE_MODE_PRIMARY && choice.known == 0);
   choice = d3d12_displayable_mode_for("SEG2");
   CHECK(choice.mode == D3D12_DISPLAYABLE_MODE_PRIMARY && choice.known == 0);
   choice = d3d12_displayable_mode_for("PRIMARY");
   CHECK(choice.mode == D3D12_DISPLAYABLE_MODE_PRIMARY && choice.known == 0);
   choice = d3d12_displayable_mode_for("displayable");
   CHECK(choice.mode == D3D12_DISPLAYABLE_MODE_PRIMARY && choice.known == 0);
   /* 缺省档的枚举值是 0：清零的计划与未设的开关同一档。 */
   CHECK((int)D3D12_DISPLAYABLE_MODE_PRIMARY == 0);

   CHECK(strcmp(d3d12_displayable_mode_name(D3D12_DISPLAYABLE_MODE_SEG2),
                "seg2") == 0);
   CHECK(strcmp(d3d12_displayable_mode_name(D3D12_DISPLAYABLE_MODE_PLAIN),
                "plain") == 0);
   CHECK(strcmp(d3d12_displayable_mode_name(D3D12_DISPLAYABLE_MODE_LINEAR),
                "linear") == 0);
   CHECK(strcmp(d3d12_displayable_mode_name(D3D12_DISPLAYABLE_MODE_PRIMARY),
                "primary") == 0);
   CHECK(strcmp(d3d12_displayable_layout_name(D3D12_DISPLAYABLE_LAYOUT_AFBC),
                "afbc") == 0);
   CHECK(strcmp(d3d12_displayable_layout_name(D3D12_DISPLAYABLE_LAYOUT_LINEAR),
                "linear") == 0);
}

/* 7. 每个收下的计划按最小分配大小与更大的分配大小各过一遍 RkgSurfValidate：
 * 计划的大小是下限，分配按 4 KiB 取整后更大时同样合格。 */
static void
case_validate(void)
{
   static const unsigned formats[] = {
      D3D12_DISPLAYABLE_FORMAT_R16G16B16A16_FLOAT,
      D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM,
      D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM,
      D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM_SRGB,
      D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM,
      D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM_SRGB,
   };
   static const unsigned sizes[] = {1u, 16u, 17u, 1366u, 1920u, 3840u, 16384u};
   static const enum d3d12_displayable_mode modes[] = {
      D3D12_DISPLAYABLE_MODE_SEG2,
      D3D12_DISPLAYABLE_MODE_LINEAR,
      D3D12_DISPLAYABLE_MODE_PLAIN,
      D3D12_DISPLAYABLE_MODE_PRIMARY,
   };
   struct d3d12_displayable_plan plan;
   unsigned i, j, k;
   uint64_t rounded;

   for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
      for (j = 0; j < sizeof(sizes) / sizeof(sizes[0]); j++) {
         for (k = 0; k < sizeof(modes) / sizeof(modes[0]); k++) {
            plan = plan_for(formats[i], sizes[j], sizes[j], modes[k]);
            CHECK(plan.displayable == 1);
            CHECK(plan.mode == modes[k]);
            check_validates(&plan, plan.size);
            /* 分配按 4 KiB 取整：内核按取整后的大小核。 */
            rounded = (plan.size + 4095u) & ~(uint64_t)4095u;
            check_validates(&plan, rounded);
         }
      }
   }
}

/* 主表面分配的源号：两个前端共用的规则（pan_wddm_display.h）。D3D12 的建堆 DDI
 * 不带主表面描述，计划按"没有源号"取得 0；D3D 用户态驱动按运行时给的源号取。
 * 无效值与 SDK 的 D3DDDI_ID_UNINITIALIZED 同值；有效源号 0、1 照抄。 */
static void
case_primary_source_id(void)
{
#ifdef D3DDDI_ID_UNINITIALIZED
   CHECK(PAN_WDDM_DDI_ID_UNINITIALIZED == (unsigned)D3DDDI_ID_UNINITIALIZED);
#endif
   CHECK(pan_wddm_display_primary_source_id(PAN_WDDM_DDI_ID_UNINITIALIZED) == 0u);
   CHECK(pan_wddm_display_primary_source_id(0u) == 0u);
   CHECK(pan_wddm_display_primary_source_id(1u) == 1u);
}

/* 内核 AFBC 回答的打包值（格式同 d3d12_adapter_afbc_qai：bit 40 应答可用，
 * bit 39..32 PayloadSize，bit 31..0 hw.flags）。D3D12 适配器按 168 字节载荷问，
 * 内核回到硬件事实为止，PayloadSize 是 168。
 *   - 不允许：开发板实测 dwm 的 D3D 用户态驱动日志 "afbc primary: off (kernel hw
 *     flags 0x7: a port's desktop window is not a cluster window)"（DeskCluster = 1，
 *     第二个口桌面在 ESMART0），hw.flags 0x7 = VALID | LUID | AFBC_KNOWN；
 *   - 允许：同一组位加 AFBC_SCANOUT，0xF（每个口的桌面窗口都是 Cluster）。 */
#define TEST_QAI(payload, flags)                                              \
   ((1ull << 40) | ((unsigned long long)(payload) << 32) |                     \
    (unsigned long long)(flags))
#define TEST_QAI_AFBC_ALLOWED TEST_QAI(168u, 0xFu)
#define TEST_QAI_AFBC_BOARD_FORBIDDEN TEST_QAI(168u, 0x7u)

/* 两个前端共用的内核一半判定（pan_wddm_display.h 的
 * pan_wddm_afbc_primary_kernel_allows）：输入取 D3D 用户态驱动 AfbcPrimaryWanted
 * 现有单测（AfbcPrimary_test.cpp）在环境变量开时的全部输入，期望逐值相同。 */
static void
case_afbc_kernel_rule(void)
{
   const char *why;

   CHECK(PAN_WDDM_ADAPTER_HW_F_AFBC_KNOWN == 0x4u);
   CHECK(PAN_WDDM_ADAPTER_HW_F_AFBC_SCANOUT == 0x8u);
   CHECK(PAN_WDDM_QAI_VERSION_BYTES_HW == 168u);

   /* 旧内核（开发板实测 flags=0x00000003，只有 VALID 与 LUID）：没有报告，真。 */
   why = (const char *)0x1;
   CHECK(pan_wddm_afbc_primary_kernel_allows(true, 176u, 0x3u, &why));
   CHECK(why == NULL);
   /* 有 KNOWN 没有 SCANOUT（开发板实测 0x7）：假，原因写内核。 */
   why = NULL;
   CHECK(!pan_wddm_afbc_primary_kernel_allows(true, 176u, 0x7u, &why));
   CHECK(why != NULL &&
         strcmp(why, "kernel: a port's desktop window is not a cluster window") == 0);
   why = NULL;
   CHECK(!pan_wddm_afbc_primary_kernel_allows(true, 168u, 0x7u, &why));
   CHECK(why != NULL);
   why = (const char *)0x1;
   CHECK(pan_wddm_afbc_primary_kernel_allows(true, 176u, 0xFu, &why));
   CHECK(why == NULL);
   CHECK(pan_wddm_afbc_primary_kernel_allows(false, 0u, 0u, &why));
   CHECK(why == NULL);
   CHECK(pan_wddm_afbc_primary_kernel_allows(true, 152u, 0xFu, &why));
   CHECK(pan_wddm_afbc_primary_kernel_allows(true, 167u, 0xFu, &why));
   CHECK(pan_wddm_afbc_primary_kernel_allows(true, 176u, 0x0u, &why));
   CHECK(pan_wddm_afbc_primary_kernel_allows(true, 176u, 0x8u, &why));
   CHECK(pan_wddm_afbc_primary_kernel_allows(true, 176u, 0xCu, &why));
   CHECK(!pan_wddm_afbc_primary_kernel_allows(true, 176u, 0x80000004u, &why));
   CHECK(why != NULL);
   CHECK(!pan_wddm_afbc_primary_kernel_allows(true, 176u, 0x7u, NULL));
}

/* 计划的 AFBC 输入：由打包值算出（d3d12_displayable_afbc_from_qai）。 */
static void
case_afbc_input(void)
{
   struct d3d12_displayable_afbc_input in;

   in = d3d12_displayable_afbc_from_qai(TEST_QAI_AFBC_ALLOWED);
   CHECK(in.allowed == 1 && in.kernel_read == 1);
   CHECK(in.hw_flags == 0xFu && in.why == NULL);

   in = d3d12_displayable_afbc_from_qai(TEST_QAI_AFBC_BOARD_FORBIDDEN);
   CHECK(in.allowed == 0 && in.kernel_read == 1);
   CHECK(in.hw_flags == 0x7u);
   CHECK(in.why != NULL &&
         strcmp(in.why, "kernel: a port's desktop window is not a cluster window") == 0);

   /* 取不到内核回答（没人打开过适配器、回调失败或魔数不对，打包值 bit 40 为 0）：
    * 与 D3D 用户态驱动不同，按不允许建线性，原因串非空。 */
   in = d3d12_displayable_afbc_from_qai(0ull);
   CHECK(in.allowed == 0 && in.kernel_read == 0);
   CHECK(in.why != NULL && in.why[0] != '\0');
   in = d3d12_displayable_afbc_from_qai((168ull << 32) | 0xFull);
   CHECK(in.allowed == 0 && in.kernel_read == 0 && in.why != NULL);

   /* 应答可用但旧内核：载荷只有 152 字节（没有硬件事实）或 flags 没有 KNOWN
    * （开发板实测 0x3）：内核没有报告这一项，按 AFBC。 */
   in = d3d12_displayable_afbc_from_qai(TEST_QAI(152u, 0u));
   CHECK(in.allowed == 1 && in.kernel_read == 1 && in.why == NULL);
   in = d3d12_displayable_afbc_from_qai(TEST_QAI(168u, 0x3u));
   CHECK(in.allowed == 1 && in.why == NULL);

   in = d3d12_displayable_afbc_allowed();
   CHECK(in.allowed == 1 && in.kernel_read == 1 && in.why == NULL);
   CHECK(in.hw_flags == (PAN_WDDM_ADAPTER_HW_F_AFBC_KNOWN |
                         PAN_WDDM_ADAPTER_HW_F_AFBC_SCANOUT |
                         PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_KNOWN |
                         PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_SCANOUT));
}

/* 应用可显示缓冲的内核一半（pan_wddm_afbc_app_kernel_allows）与计划的输入。D3D12
 * 没有 dwm 主表面，可显示资源全按这一判定。hw flags 0xF 是开发板实测（DeskCluster
 * 缺省 3，旧内核没有 OVL 两位）；0x25F 是新内核在同一块开发板上的回答：两个口的池按
 * 开发板实测（第一个口第一层叠加 CLUSTER3，第二个口 ESMART0），即
 * 0xF | OVL_KNOWN 0x10 | 口 1 << 6 | ESMART0（编号 2）<< 8。 */
static void
case_afbc_app_rule(void)
{
   struct d3d12_displayable_afbc_input in;
   const char *why;

   CHECK(PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_KNOWN == 0x10u);
   CHECK(PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_SCANOUT == 0x20u);
   CHECK(PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_SHIFT == 6u &&
         PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_MASK == 0x3u);
   CHECK(PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_SHIFT == 8u &&
         PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_MASK == 0xFu);
   /* 窗口名表与内核 RKG_DISP_WIN_* 的编号 */
   CHECK(strcmp(pan_wddm_display_window_name(0u), "CLUSTER0") == 0);
   CHECK(strcmp(pan_wddm_display_window_name(2u), "ESMART0") == 0);
   CHECK(strcmp(pan_wddm_display_window_name(7u), "CLUSTER3") == 0);
   CHECK(strcmp(pan_wddm_display_window_name(9u), "ESMART3") == 0);
   CHECK(strcmp(pan_wddm_display_window_name(4u), "unknown") == 0);

   /* 旧内核 0xF（开发板实测）：按现行一位许可。 */
   why = (const char *)0x1;
   CHECK(pan_wddm_afbc_app_kernel_allows(true, 168u, 0xFu, &why) && why == NULL);
   in = d3d12_displayable_afbc_from_qai(TEST_QAI(168u, 0xFu));
   CHECK(in.allowed == 1 && in.why == NULL);
   /* 旧内核桌面不满足（开发板实测 0x7）。 */
   in = d3d12_displayable_afbc_from_qai(TEST_QAI(168u, 0x7u));
   CHECK(in.allowed == 0 && in.why != NULL &&
         strcmp(in.why, "kernel: a port's desktop window is not a cluster window") == 0);

   /* 新"已知"位置、新许可位不置，现行两位都置：不许可，原因写口与窗口；dwm 主表面
    * 一侧（pan_wddm_afbc_primary_kernel_allows）仍许可。 */
   in = d3d12_displayable_afbc_from_qai(TEST_QAI(168u, 0x25Fu));
   CHECK(in.allowed == 0 && in.kernel_read == 1 && in.hw_flags == 0x25Fu);
   CHECK(in.why != NULL &&
         strcmp(in.why, "kernel: port 1 overlay window ESMART0 is not a cluster window") == 0);
   CHECK(pan_wddm_afbc_primary_kernel_allows(true, 168u, 0x25Fu, NULL));

   /* 两组位都置：许可。 */
   in = d3d12_displayable_afbc_from_qai(TEST_QAI(168u, 0x3Fu));
   CHECK(in.allowed == 1 && in.why == NULL);

   /* 桌面一件先判：0x37 = OVL_KNOWN | OVL_SCANOUT | KNOWN | LUID | VALID，没有 SCANOUT。 */
   why = NULL;
   CHECK(!pan_wddm_afbc_app_kernel_allows(true, 168u, 0x37u, &why));
   CHECK(why != NULL &&
         strcmp(why, "kernel: a port's desktop window is not a cluster window") == 0);
   /* 第一个口 ESMART3（编号 9）与表外编号 */
   why = NULL;
   CHECK(!pan_wddm_afbc_app_kernel_allows(true, 168u, 0x91Fu, &why));
   CHECK(why != NULL &&
         strcmp(why, "kernel: port 0 overlay window ESMART3 is not a cluster window") == 0);
   CHECK(!pan_wddm_afbc_app_kernel_allows(true, 168u, 0xF5Fu, &why));
   CHECK(why != NULL &&
         strcmp(why, "kernel: port 1 overlay window unknown is not a cluster window") == 0);
   /* 载荷不含 hw：没有报告，按 AFBC（与现行一位同）。 */
   CHECK(pan_wddm_afbc_app_kernel_allows(true, 167u, 0x25Fu, &why) && why == NULL);
   CHECK(!pan_wddm_afbc_app_kernel_allows(true, 168u, 0x25Fu, NULL));
}

/* 按打包的内核回答与档位算 1920×1080 的计划，堆与资源取开发板实测的描述。 */
static struct d3d12_displayable_plan
plan_with_qai(unsigned format, unsigned width, unsigned height,
              enum d3d12_displayable_mode mode, unsigned long long packed)
{
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 resource;
   struct d3d12_displayable_afbc_input in =
      d3d12_displayable_afbc_from_qai(packed);

   board_heap_desc(&heap);
   board_resource_desc(&resource);
   resource.Width = width;
   resource.Height = height;
   resource.Format = (DXGI_FORMAT)format;
   return d3d12_displayable_plan_with_afbc(&heap, &resource, mode, &in);
}

/* 缺省档 primary 与内核 AFBC 回答（开发板实测的交换链缓冲：d3d12probe -dflip，
 * 1920×1080、B8G8R8A8_UNORM（87）、PRIMARY 堆，布局 AFBC、行距 7680、
 * 大小 8486400、私有标志 0x00000021、分配 PRIMARY、源号 0）。 */
static void
case_default_primary(void)
{
   const enum d3d12_displayable_mode unset = d3d12_displayable_mode_for(NULL).mode;
   struct d3d12_displayable_plan plan;
   const char *reason = NULL;

   /* 档位未设、内核允许 AFBC：开发板实测 primary 档的那一行。 */
   plan = plan_with_qai(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                        unset, TEST_QAI_AFBC_ALLOWED);
   CHECK(plan.displayable == 1);
   CHECK(plan.mode == D3D12_DISPLAYABLE_MODE_PRIMARY);
   CHECK(plan.allocation_primary == 1);
   CHECK(plan.vidpn_source_id == 0u);
   CHECK(plan.priv_flags == 0x21u);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   CHECK(plan.surface.Modifier == RKG_SURF_MOD_AFBC);
   CHECK(plan.pitch == 7680u);
   CHECK(plan.size == 8486400u);
   CHECK(d3d12_displayable_direct_flip_class(&plan, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE);
   check_validates(&plan, plan.size);

   /* 内核 flags 0x7（开发板的桌面窗口不在集群窗口里，AFBC 关闭）：线性、行距 7680、
     * 私有标志 0x21、PRIMARY 照置，仍是直接翻转的候选（dwm 的主表面这时也是线性）。 */
   plan = plan_with_qai(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                        unset, TEST_QAI_AFBC_BOARD_FORBIDDEN);
   CHECK(plan.displayable == 1);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.surface.Modifier == RKG_SURF_MOD_LINEAR);
   CHECK(plan.pitch == 7680u);
   CHECK(plan.size == (uint64_t)7680u * 1080u);
   CHECK(plan.priv_flags == 0x21u);
   CHECK(plan.allocation_primary == 1);
   CHECK(plan.vidpn_source_id == 0u);
   CHECK(plan.afbc_input.hw_flags == 0x7u);
   CHECK(plan.afbc_input.why != NULL);
   CHECK(d3d12_displayable_direct_flip_class(&plan, &reason) ==
         D3D12_DISPLAYABLE_FLIP_CLASS_DISPLAYABLE);
   check_validates(&plan, plan.size);

   /* 同一描述，RK_D3D12_DISPLAYABLE=seg2：不置 PRIMARY，其余同第一条。 */
   plan = plan_with_qai(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                        d3d12_displayable_mode_for("seg2").mode,
                        TEST_QAI_AFBC_ALLOWED);
   CHECK(plan.mode == D3D12_DISPLAYABLE_MODE_SEG2);
   CHECK(plan.allocation_primary == 0);
   CHECK(plan.vidpn_source_id == 0u);
   CHECK(plan.priv_flags == 0x21u);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   CHECK(plan.pitch == 7680u);
   CHECK(plan.size == 8486400u);

   /* 256×256、R8G8B8A8_UNORM（28，开发板实测 -present 的缓冲），档位未设。 */
   plan = plan_with_qai(D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM, 256, 256,
                        unset, TEST_QAI_AFBC_ALLOWED);
   CHECK(plan.displayable == 1);
   CHECK(plan.allocation_primary == 1);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC);
   CHECK(plan.pitch == 1024u);

   /* R16G16B16A16_FLOAT，档位未设：线性、私有标志 0（现有行为不变）。 */
   plan = plan_with_qai(D3D12_DISPLAYABLE_FORMAT_R16G16B16A16_FLOAT, 1920, 1080,
                        unset, TEST_QAI_AFBC_ALLOWED);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.priv_flags == 0u);
   CHECK(plan.pitch == 15360u);

   /* 取不到内核回答：线性，原因串非空；NULL 输入同样按取不到处理。 */
   plan = plan_with_qai(D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1920, 1080,
                        unset, 0ull);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.afbc_input.kernel_read == 0);
   CHECK(plan.afbc_input.why != NULL && plan.afbc_input.why[0] != '\0');
   CHECK(plan.allocation_primary == 1);
   {
      D3D12DDIARG_CREATEHEAP_0001 heap;
      D3D12DDIARG_CREATERESOURCE_0109 resource;

      board_heap_desc(&heap);
      board_resource_desc(&resource);
      plan = d3d12_displayable_plan_with_afbc(&heap, &resource, unset, NULL);
      CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
      CHECK(plan.afbc_input.why != NULL && plan.afbc_input.why[0] != '\0');
   }

   /* 10 位：内核不允许 AFBC 时按线性建，换算格式不能扫描，私有标志 0。 */
   plan = plan_with_qai(D3D12_DISPLAYABLE_FORMAT_R10G10B10A2_UNORM, 1920, 1080,
                        unset, TEST_QAI_AFBC_BOARD_FORBIDDEN);
   CHECK(plan.layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
   CHECK(plan.priv_flags == 0u);
   CHECK(plan.allocation_primary == 1);
}

/* 8. 计划到建图像参数的换算：查询与建立两次都用这一份。AFBC 路线的掩码是可显示
 * 的 AFBC 掩码、行距填 0（由修饰符与格式决定，这个字段不被读）；线性路线是可
 * 显示的线性掩码、行距填计划的行距。描述里的采样数 0 是"未指定"，换算成 1（内核
 * 按 SampleCount 1 核对）。 */
static void
case_image_params(void)
{
   static const struct {
      enum d3d12_displayable_mode mode;
      unsigned mask;
      unsigned pitch;
   } cases[] = {
      {D3D12_DISPLAYABLE_MODE_SEG2, D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC,
       0u},
      {D3D12_DISPLAYABLE_MODE_LINEAR,
       D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR, 7680u},
   };
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 resource;
   struct d3d12_displayable_plan plan;
   struct d3d12_image_params params;
   unsigned i;

   board_heap_desc(&heap);
   board_resource_desc(&resource);
   /* 1920×1080 的 B8G8R8A8：两种布局的行距都是 7680（AFBC 为 ⌈1920 ÷ 16⌉ × 64，
    * 线性为 1920 × 4）。采样数按描述原样交（判定只收 1）。 */
   resource.Width = 1920;
   resource.Height = 1080;
   resource.Format = (DXGI_FORMAT)D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM;
   resource.SampleDesc.Count = 1;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      plan = d3d12_displayable_plan(&heap, &resource, cases[i].mode);
      CHECK(plan.displayable == 1);
      memset(&params, 0xcd, sizeof(params));
      d3d12_displayable_image_params(&plan, &resource, &params);
      CHECK(params.layout_mask == cases[i].mask);
      CHECK(params.row_pitch == cases[i].pitch);
      CHECK(params.sample_count == 1);
      CHECK(params.width == 1920u && params.height == 1080u);
      CHECK(params.type == D3D12DDI_RT_TEXTURE2D);
   }
   /* 线性路线的行距就是计划写进 RKG_SURF_PRIV.Pitch 的那一个值：开发板实测的
    * 1920 宽按 256 字节对齐是 7680。 */
   CHECK(plan.pitch == cases[1].pitch);
   CHECK(plan.surface.Pitch == cases[1].pitch);
}

/* ---- 对象路径：建堆与建图像的接线 ----------------------------------------- */

/* 日志收集器：拒绝行、建成行与 `displayable resource:` 行的原文按次序留在
 * sink_buf 里，用例按子串核对，并按次数核对"同一原因只写第一次"。 */
static char sink_buf[128 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 一个子串在日志里出现的次数。 */
static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += strlen(sub);
   }
   return n;
}

static struct d3d12_fake_rt rt;
static struct d3d12_device dev_mem;
static D3D12DDI_DEVICE_FUNCS_CORE_0109 core_table;
static struct d3d12_ddi_tables tables;

static UINT baseline_allocations;

/* 运行时给的堆与资源私有内存。可显示资源的建法加了一份计划在资源对象里，因此
 * 两个对象的私有内存都给足并核对够用。 */
static uint64_t heap_mem[64];
static uint64_t resource_mem[96];

static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev_mem;
   return hDevice;
}

static void
create_device(void)
{
   D3D12DDIARG_CREATEDEVICE_0109 args;
   D3D12DDI_HADAPTER hAdapter;
   struct d3d12_device_live_counts live;

   d3d12_fake_rt_init(&rt);
   d3d12_fake_backend_install();
   /* 日志行交给收集器：拒绝行、建成行与 `displayable resource:` 行按子串核对。 */
   d3d12_log_set_sink(sink_collect, NULL);

   memset(&dev_mem, 0, sizeof(dev_mem));
   memset(&hAdapter, 0, sizeof(hAdapter));
   hAdapter.pDrvPrivate = (void *)0x55667788;

   memset(&args, 0, sizeof(args));
   args.hRTDevice.handle = &rt;
   /* 开发板实测的 Interface 与 Version（模块文档 loading/device/）。 */
   args.Interface = 0x000C0050;
   args.Version = 0x006E0000;
   args.pKTCallbacks = &rt.kt_cbs;
   args.hDrvDevice.pDrvPrivate = &dev_mem;
   args.p12UMCallbacks_0062 = &rt.um_cbs;
   args.Flags = D3D12DDI_CREATE_DEVICE_FLAG_NONE;
   if (FAILED(d3d12_device_create(hAdapter, &args))) {
      fprintf(stderr, "FAIL: cannot create the test device\n");
      fails++;
   }
   d3d12_device_live_objects(&dev_mem, &live);
   baseline_allocations = live.allocations;
}

static void
destroy_device(void)
{
   D3D12DDI_HDEVICE hDevice = make_device();

   d3d12_device_destroy(hDevice);
}

static void
setup_table(void)
{
   struct d3d12_ddi_tables table_list;

   memset(&core_table, 0, sizeof(core_table));
   memset(&table_list, 0, sizeof(table_list));
   table_list.device_core = &core_table;
   d3d12_ddi_area_memory(&table_list);
   tables = table_list;
}

/* ---- pfnAllocateCb 的记录包装 -------------------------------------------- */

/* 假运行时在成功路径上把 VidPnSourceId、Flags 与 Priority 改写成零值（它按自己
 * 的交回值语义写），用例要核对的是驱动交下的值，因此在调用假运行时之前把入参整
 * 份抄下来。两级的私有数据各按长度抄一份：资源级是共享描述（头部 56 字节加描述
 * 块 152 字节），分配级是 RKG_ALLOC_PRIV2。 */
#define REC_PRIVATE_MAX 256

struct recorded_allocate {
   int called;
   HANDLE resource;
   UINT private_size;
   unsigned char private_data[REC_PRIVATE_MAX];
   UINT num_allocations;
   UINT info_private_size;
   D3D12DDI_ALLOCATION_INFO_0022 info; /* 第 0 条的字段，私有数据指针置空 */
   unsigned char info_private_data[REC_PRIVATE_MAX];
};

static struct recorded_allocate rec_alloc;
static PFND3D12DDI_ALLOCATE_CB_0022 real_allocate_cb;

static HRESULT APIENTRY CALLBACK
record_allocate_cb(D3D12DDI_HRTDEVICE hRTDevice, D3D12DDICB_ALLOCATE_0022 *args)
{
   memset(&rec_alloc, 0, sizeof(rec_alloc));
   rec_alloc.called = 1;
   if (args != NULL) {
      rec_alloc.resource = args->hResource;
      rec_alloc.private_size = args->PrivateDriverDataSize;
      if (args->pPrivateDriverData != NULL &&
          rec_alloc.private_size <= sizeof(rec_alloc.private_data))
         memcpy(rec_alloc.private_data, args->pPrivateDriverData,
                rec_alloc.private_size);
      rec_alloc.num_allocations = args->NumAllocations;
      if (args->NumAllocations > 0 && args->pAllocationInfo != NULL) {
         rec_alloc.info = args->pAllocationInfo[0];
         rec_alloc.info.pPrivateDriverData = NULL;
         rec_alloc.info_private_size = args->pAllocationInfo[0].PrivateDriverDataSize;
         if (args->pAllocationInfo[0].pPrivateDriverData != NULL &&
             rec_alloc.info_private_size <= sizeof(rec_alloc.info_private_data))
            memcpy(rec_alloc.info_private_data,
                   args->pAllocationInfo[0].pPrivateDriverData,
                   rec_alloc.info_private_size);
      }
   }
   return real_allocate_cb(hRTDevice, args);
}
/* 装记录包装：假运行时的回调留着，驱动经设备对象里那张表调到包装。 */
static void
install_allocate_recorder(void)
{
   real_allocate_cb = dev_mem.um_callbacks.pfnAllocateCb;
   dev_mem.um_callbacks.pfnAllocateCb = record_allocate_cb;
}

/* ---- 描述与调用辅助 -------------------------------------------------------- */

/* 运行时堆资源句柄与假运行时交回的分配句柄：与堆、缓冲用例同一组开发板实测形状。 */
#define TEST_RT_RESOURCE 0x40000741u
#define TEST_HALLOCATION 0x40000740u

static const D3D12DDI_CLEAR_VALUES board_clear_values = {
   .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
   .Color = { 1.0f, 2.0f, 3.0f, 4.0f },
};

static void
prepare_records(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_rt_reset_records(&rt);
   d3d12_fake_rt_set_core_alloc_hr(&rt, S_OK);
   d3d12_fake_rt_set_core_deallocate_hr(&rt, S_OK);
   d3d12_fake_backend_fail_memory_import(S_OK);
   d3d12_fake_backend_fail_image_create(S_OK);
   /* 单测不经 OpenAdapter12 打开适配器：内核回答按"允许 AFBC"覆盖，各用例按需
    * 改写。 */
   d3d12_displayable_set_test_afbc_qai(true, TEST_QAI_AFBC_ALLOWED);
   memset(&rec_alloc, 0, sizeof(rec_alloc));
   sink_reset();
}

static void
prepare(void)
{
   prepare_records();
   memset(heap_mem, 0, sizeof(heap_mem));
   memset(resource_mem, 0, sizeof(resource_mem));
}

/* 经设备核心表调 pfnCreateHeapAndResource。heap_desc 非空时先建堆再建资源。 */
static HRESULT
create_heap_and_resource(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                         const D3D12DDIARG_CREATERESOURCE_0109 *resource_desc,
                         void *heap_private, void *resource_private)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE hRTHeap;
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hRTHeap, 0, sizeof(hRTHeap));
   memset(&session, 0, sizeof(session));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hRTHeap.handle = (void *)TEST_RT_RESOURCE;
   hResource.pDrvPrivate = resource_private;

   return core_table.pfnCreateHeapAndResource(
      make_device(), heap_desc, hHeap, hRTHeap, resource_desc,
      &board_clear_values, session, hResource);
}

static void
destroy_heap_and_resource(void *heap_private, void *resource_private)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   hResource.pDrvPrivate = resource_private;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 只拆堆、不拆资源：可显示资源挂在堆的资源链上，堆的拆除入口先把它拆掉（后端
 * 的图像销毁行），随后收回分配。运行时正常拆交换链时先拆资源，这一支是堆的
 * 拆除入口自己收资源的那条路。 */
static void
destroy_heap_only(void *heap_private)
{
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRESOURCE hResource;

   memset(&hHeap, 0, sizeof(hHeap));
   memset(&hResource, 0, sizeof(hResource));
   hHeap.pDrvPrivate = heap_private;
   core_table.pfnDestroyHeapAndResource(make_device(), hHeap, hResource);
}

/* 建拆的配平：成功的核心层分配条数等于拆分配条数加后端释放的内存对象条数。 */
static void
check_allocations_balanced(void)
{
   int n = d3d12_fake_rt_allocation_count(&rt);
   int i;
   int allocated = 0;
   int deallocated = 0;
   int freed = 0;

   for (i = 0; i < n; i++) {
      const struct d3d12_fake_rt_allocation *rec =
         d3d12_fake_rt_allocation(&rt, i);

      if (rec == NULL)
         continue;
      if (strcmp(rec->name, "pfnAllocateCb") == 0 && rec->hr == S_OK)
         allocated++;
      if (strcmp(rec->name, "pfnDeallocateCb") == 0)
         deallocated++;
   }
   for (i = 0; i < d3d12_fake_backend_memory_call_count(); i++) {
      const struct d3d12_fake_backend_memory_call *rec =
         d3d12_fake_backend_memory_call(i);

      if (rec != NULL && strcmp(rec->name, "memory:free") == 0)
         freed++;
   }
   if (allocated != deallocated + freed)
      fprintf(stderr, "balance: allocated=%d deallocated=%d freed=%d\n",
              allocated, deallocated, freed);
   CHECK(allocated == deallocated + freed);
}

/* 三类对象里的分配计数回到建设备之后的值。 */
static void
check_allocations_count(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&dev_mem, &live);
   CHECK(live.allocations == baseline_allocations);
}

/* 一次 `image:*` 调用的条数与第 i 条记录里名为 name 的那一条；没有时返回 NULL。 */
static const struct d3d12_fake_backend_image_call *
image_call_named(const char *name)
{
   int i;

   for (i = 0; i < d3d12_fake_backend_image_call_count(); i++) {
      const struct d3d12_fake_backend_image_call *rec =
         d3d12_fake_backend_image_call(i);

      if (rec != NULL && strcmp(rec->name, name) == 0)
         return rec;
   }
   return NULL;
}

/* 交换链缓冲的堆描述：开发板实测的形状，尺寸与标志取调用方的。 */
static D3D12DDIARG_CREATEHEAP_0001
board_sw_heap(uint64_t size)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   board_heap_desc(&desc);
   desc.ByteSize = size;
   return desc;
}

/* 交换链缓冲的描述：开发板实测的形状，宽高与标志取调用方的。 */
static D3D12DDIARG_CREATERESOURCE_0109
board_sw_resource(unsigned width, unsigned height, unsigned format,
                  unsigned mips, D3D12DDI_RESOURCE_TYPE type)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   board_resource_desc(&desc);
   desc.ResourceType = type;
   desc.Width = width;
   desc.Height = height;
   desc.Format = (DXGI_FORMAT)format;
   desc.MipLevels = (UINT16)mips;
   return desc;
}

/* 分配私有数据 RKG_ALLOC_PRIV2 按可显示计划核对：魔数、版本、私有标志、大小、
 * 对齐与保留字段逐字段相等。expected_flags 与 expected_size 由用例给。 */
static void
check_priv2(unsigned expected_flags, uint64_t expected_size)
{
   RKG_ALLOC_PRIV2 priv;

   CHECK(rec_alloc.info_private_size == sizeof(RKG_ALLOC_PRIV2));
   if (rec_alloc.info_private_size != sizeof(RKG_ALLOC_PRIV2))
      return;
   memcpy(&priv, rec_alloc.info_private_data, sizeof(priv));
   CHECK(priv.Base.Magic == RKG_ALLOC_PRIV_MAGIC);
   CHECK(priv.Base.Version == RKG_ALLOC_PRIV_VERSION_2);
   CHECK(priv.Base.Flags == (uint16_t)expected_flags);
   CHECK(priv.Base.BoFlags == 0);
   CHECK(priv.Base.ExclusiveVmSeq == 0);
   CHECK(priv.Base.Label == 0);
   CHECK(priv.Size == expected_size);
   CHECK(priv.Alignment == 0);
   CHECK(priv.Reserved == 0);
}

/* 9. 开发板实测的交换链缓冲描述按四个档位各建一次：pfnAllocateCb 收到的两级私有
 * 数据逐字节等于计划，分配的 PRIMARY 位与显示源号按档位。假后端交回的子资源行距
 * 是 256，计划的行距是 1024，因此每次都在建成后的核对处失败：那一组走第 12 条的
 * "核对不符"，分配照样先建出，两级私有数据因此可核。 */
static void
case_committed_allocation(void)
{
   static const struct {
      const char *name;
      enum d3d12_displayable_mode mode;
      unsigned query_layout;
      unsigned expected_priv_flags;
   } modes[] = {
      {"seg2", D3D12_DISPLAYABLE_MODE_SEG2, D3D12_IMAGE_LAYOUT_AFBC, 0x21u},
      {"plain", D3D12_DISPLAYABLE_MODE_PLAIN, D3D12_IMAGE_LAYOUT_AFBC, 0u},
      {"linear", D3D12_DISPLAYABLE_MODE_LINEAR, D3D12_IMAGE_LAYOUT_LINEAR,
       0x21u},
      {"primary", D3D12_DISPLAYABLE_MODE_PRIMARY, D3D12_IMAGE_LAYOUT_AFBC,
       0x21u},
   };
   unsigned i;

   for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_sw_heap(327680);
      D3D12DDIARG_CREATERESOURCE_0109 resource_desc =
         board_sw_resource(256, 256, D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM,
                           1, D3D12DDI_RT_TEXTURE2D);
      struct d3d12_displayable_plan plan;
      RKG_SURF_PRIV surface;
      HRESULT hr;

      prepare();
      d3d12_displayable_set_test_mode(modes[i].name);
      d3d12_fake_backend_set_image_query_result(266240, 4096,
                                                modes[i].query_layout, 1);

      hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                    resource_mem);
      /* 核对不符（假后端的行距 256 与计划的 1024）：资源没有建出，分配已收回。 */
      CHECK(hr == E_FAIL);

      plan = d3d12_displayable_plan(&heap_desc, &resource_desc, modes[i].mode);
      CHECK(plan.displayable == 1);

      /* 资源一级私有数据的前 56 字节逐字节等于计划的 RKG_SURF_PRIV，之后接共享
       * 描述块。 */
      CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
      CHECK(rec_alloc.resource == (HANDLE)TEST_RT_RESOURCE);
      CHECK(rec_alloc.num_allocations == 1);
      memcpy(&surface, rec_alloc.private_data, sizeof(surface));
      CHECK(memcmp(&surface, &plan.surface, sizeof(surface)) == 0);
      CHECK(surface.Pitch == 1024u);
      CHECK(surface.Modifier ==
            (plan.layout == D3D12_DISPLAYABLE_LAYOUT_AFBC
                ? RKG_SURF_MOD_AFBC
                : RKG_SURF_MOD_LINEAR));

      /* 每条分配：私有标志按档位，大小取 64 KiB 取整后的 ByteSize 与计划的
       * 大者（327680）。 */
      check_priv2((unsigned)RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE |
                     modes[i].expected_priv_flags,
                  327680u);

      /* 分配的 PRIMARY 位按档位；显示源号各档都是 0（primary 档没有有效源号时
       * 写 0）。 */
      CHECK((unsigned)rec_alloc.info.Flags ==
            (modes[i].mode == D3D12_DISPLAYABLE_MODE_PRIMARY
                ? (unsigned)D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY
                : 0u));
      CHECK(rec_alloc.info.VidPnSourceId == 0u);
      CHECK(rec_alloc.info.Priority == 0);

      /* 导入的大小就是分配的私有数据里的大小。 */
      {
         const struct d3d12_fake_backend_memory_call *imp =
            d3d12_fake_backend_memory_call(0);

         CHECK(imp != NULL);
         if (imp != NULL)
            CHECK(imp->size == 327680u);
      }

      /* 核对不符的原因只写一次；图像已拆、堆已拆。 */
      CHECK(sink_count("has row pitch") == 1);
      CHECK(sink_contains("the plan asks 1024"));
      CHECK(!sink_contains("displayable resource:"));
      CHECK(image_call_named("image:destroy") != NULL);
      check_allocations_balanced();
      check_allocations_count();
      destroy_heap_and_resource(heap_mem, resource_mem);
   }
}

/* 10. 接受的一条：64×64 的 B8G8R8A8，两种布局的计划行距都是 256，与假后端交回
 * 的子资源行距相同。核对建图像的掩码、`displayable resource:` 行、纹理对象记下
 * 的计划与建拆的分配计数，以及只拆堆时链上的纹理由堆的拆除入口拆掉。
 *
 * 资源的大小是后端交回的图像字节数按放置对齐向上取整：带 RENDER_TARGET 的纹理
 * 取默认的 64 KiB，16640 与 16384 两种布局都取整成 65536（分配大小同是这个值，
 * 堆按 64 KiB 取整后也是它）。 */
static void
case_committed_accept(void)
{
   static const struct {
      const char *name;
      enum d3d12_displayable_mode mode;
      unsigned query_layout;
      unsigned mask;
      uint64_t query_size;
      uint64_t resource_size;
      const char *layout_name;
      /* 实际交给内核的 RKG_ALLOC_PRIV2.Base.Flags 与日志行里的写法：plain 档的
       * 计划位为 0，堆按 CPU 页属性 NOT_AVAILABLE 写的 0x1 仍在。 */
      unsigned priv_flags;
      const char *priv_line;
   } cases[] = {
      {"seg2", D3D12_DISPLAYABLE_MODE_SEG2, D3D12_IMAGE_LAYOUT_AFBC,
       D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC, 16640u, 65536u, "layout afbc",
       0x21u, "priv flags=0x00000021"},
      {"linear", D3D12_DISPLAYABLE_MODE_LINEAR, D3D12_IMAGE_LAYOUT_LINEAR,
       D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR, 16384u, 65536u,
       "layout linear", 0x21u, "priv flags=0x00000021"},
      {"plain", D3D12_DISPLAYABLE_MODE_PLAIN, D3D12_IMAGE_LAYOUT_AFBC,
       D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC, 16640u, 65536u, "layout afbc",
       (unsigned)RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE, "priv flags=0x00000001"},
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_sw_heap(65536);
      D3D12DDIARG_CREATERESOURCE_0109 resource_desc =
         board_sw_resource(64, 64, D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                           D3D12DDI_RT_TEXTURE2D);
      struct d3d12_resource *resource =
         (struct d3d12_resource *)resource_mem;
      const struct d3d12_displayable_plan *plan;
      const struct d3d12_fake_backend_image_call *create;
      HRESULT hr;

      prepare();
      d3d12_displayable_set_test_mode(cases[i].name);
      d3d12_fake_backend_set_image_query_result(cases[i].query_size, 4096,
                                                cases[i].query_layout, 1);

      hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                    resource_mem);
      CHECK(hr == S_OK);
      if (FAILED(hr)) {
         destroy_heap_and_resource(heap_mem, resource_mem);
         continue;
      }

      /* 计划的列状与行距（AFBC：⌈64 ÷ 16⌉ × 64 = 256；线性：64 × 4 = 256）。 */
      plan = d3d12_texture_displayable_plan(resource);
      CHECK(plan != NULL);
      if (plan != NULL) {
         CHECK(plan->displayable == 1);
         CHECK(plan->pitch == 256u);
         CHECK(plan->width == 64u && plan->height == 64u);
         CHECK(plan->surface.Pitch == 256u);
         CHECK(plan->surface.BindFlags == 0xa8u);
         CHECK(plan->surface.MiscFlags == 0x20002u);
         CHECK(strcmp(d3d12_displayable_mode_name(plan->mode),
                      cases[i].name) == 0);
      }
      /* 资源的分配大小按放置对齐取整，分配按计划的层状放得下。 */
      CHECK(d3d12_resource_size(resource) == cases[i].resource_size);

      /* 查询与建立两次都用同一个可显示掩码；线性路线的行距交给 PanVK。 */
      CHECK(image_call_named("image:query") != NULL);
      if (image_call_named("image:query") != NULL)
         CHECK(image_call_named("image:query")->layout_mask == cases[i].mask);
      create = image_call_named("image:create");
      CHECK(create != NULL);
      if (create != NULL) {
         CHECK(create->layout_mask == cases[i].mask);
         CHECK(create->offset == 0);
         CHECK(create->memory != NULL);
      }

      /* 两级私有数据与档位。 */
      check_priv2(cases[i].priv_flags, 65536u);

      /* `displayable resource:` 行：一行，写出布局、行距、私有标志、分配句柄
       * 与档位。 */
      CHECK(sink_count("displayable resource:") == 1);
      CHECK(sink_contains(cases[i].layout_name));
      CHECK(sink_contains("pitch=256"));
      CHECK(sink_contains(cases[i].priv_line));
      CHECK(sink_contains("hAllocation=0x40000740"));

      /* 只拆堆：这张纹理挂在堆的资源链上，堆的拆除入口先拆掉图像（后端的销毁
       * 记录），随后收回分配。 */
      destroy_heap_only(heap_mem);
      CHECK(image_call_named("image:destroy") != NULL);
      check_allocations_balanced();
      check_allocations_count();
   }
}

/* 10b. 缺省档与内核的 AFBC 回答经建立与分配信息两个入口：档位未设（缺省
 * primary），内核回答取开发板实测的 hw.flags 0x7（不允许 AFBC）。64×64 的
 * B8G8R8A8 按线性建，行距 256 与假后端交回的子资源行距相同。pfnAllocateCb 收到
 * PRIMARY 位与显示源号 0；日志写出 AFBC 降级行与布局的来源；分配信息入口按同一个
 * 回答取线性。之后内核回答改为读不到：同一描述按线性、写出原因。 */
static void
case_committed_default_primary(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc = board_sw_heap(65536);
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc =
      board_sw_resource(64, 64, D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                        D3D12DDI_RT_TEXTURE2D);
   struct d3d12_resource *resource = (struct d3d12_resource *)resource_mem;
   const struct d3d12_displayable_plan *plan;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_HDEVICE hDevice = make_device();
   HRESULT hr;

   prepare();
   d3d12_displayable_set_test_mode(NULL);
   d3d12_displayable_set_test_afbc_qai(true, TEST_QAI_AFBC_BOARD_FORBIDDEN);
   d3d12_fake_backend_set_image_query_result(16384, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   if (SUCCEEDED(hr)) {
      plan = d3d12_texture_displayable_plan(resource);
      CHECK(plan != NULL);
      if (plan != NULL) {
         CHECK(plan->mode == D3D12_DISPLAYABLE_MODE_PRIMARY);
         CHECK(plan->layout == D3D12_DISPLAYABLE_LAYOUT_LINEAR);
         CHECK(plan->allocation_primary == 1);
         CHECK(plan->pitch == 256u);
      }
      CHECK(image_call_named("image:create") != NULL);
      if (image_call_named("image:create") != NULL)
         CHECK(image_call_named("image:create")->layout_mask ==
               D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR);
      /* 分配的 PRIMARY 位与显示源号 0；私有标志 0x21。 */
      CHECK((unsigned)rec_alloc.info.Flags ==
            (unsigned)D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY);
      CHECK(rec_alloc.info.VidPnSourceId == 0u);
      check_priv2(0x21u, 65536u);
      CHECK(sink_count("displayable afbc: not allowed") == 1);
      CHECK(sink_contains("hw flags 0x7: kernel: a port's desktop window is not "
                          "a cluster window"));
      CHECK(sink_contains("layout linear (afbc source: mode primary, kernel "
                          "forbids AFBC, hw flags 0x7"));
      CHECK(sink_contains("allocation PRIMARY=yes VidPnSourceId=0"));
      CHECK(sink_contains("mode=primary, direct flip=displayable allocation"));
      destroy_heap_and_resource(heap_mem, resource_mem);
   } else {
      destroy_heap_and_resource(heap_mem, resource_mem);
   }
   check_allocations_balanced();
   check_allocations_count();

   /* 分配信息入口：同一个回答，线性，Layout 写 ROW_MAJOR。 */
   resource_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0;
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &resource_desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY, 4096,
      1, &info);
   CHECK(info.ResourceDataSize == 16384u);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);

   /* 读不到内核回答：线性，写一行原因（答案变化才写）。 */
   prepare();
   d3d12_displayable_set_test_mode(NULL);
   d3d12_displayable_set_test_afbc_qai(true, 0ull);
   d3d12_fake_backend_set_image_query_result(16384, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   resource_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x11;
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(sink_count("displayable afbc: not allowed") == 1);
   CHECK(sink_contains("the kernel AFBC report was not read"));
   CHECK(sink_contains("kernel not read"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
   check_allocations_count();

   /* 同一回答再建一次：不再写降级行。 */
   prepare();
   d3d12_displayable_set_test_mode(NULL);
   d3d12_displayable_set_test_afbc_qai(true, 0ull);
   d3d12_fake_backend_set_image_query_result(16384, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   CHECK(create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                  resource_mem) == S_OK);
   CHECK(sink_count("displayable afbc:") == 0);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
   check_allocations_count();
}

/* 11. 拒绝：PRIMARY 堆上的缓冲、多 mip 的纹理、一维纹理各一次；只有堆没有资源
 * 描述的可显示堆无法创建分配，拆除时写一行原因。 */
static void
case_rejects(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   HRESULT hr;

   /* 缓冲：PRIMARY 堆放不了缓冲（交换链缓冲是二维纹理）。 */
   prepare();
   d3d12_displayable_set_test_mode("seg2");
   heap_desc = board_sw_heap(327680);
   resource_desc = board_sw_resource(65536, 1, 0, 1, D3D12DDI_RT_BUFFER);
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("is D3D12DDI_RT_BUFFER, a buffer cannot be a swap "
                       "chain buffer"));
   CHECK(rec_alloc.called == 0);
   check_allocations_balanced();
   check_allocations_count();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 多 mip 的二维纹理。 */
   prepare();
   heap_desc = board_sw_heap(327680);
   resource_desc = board_sw_resource(256, 256,
                                     D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM, 2,
                                     D3D12DDI_RT_TEXTURE2D);
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("MipLevels=2 (is not 1)"));
   CHECK(rec_alloc.called == 0);
   check_allocations_balanced();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 一维纹理。 */
   prepare();
   heap_desc = board_sw_heap(327680);
   resource_desc = board_sw_resource(256, 1,
                                     D3D12_DISPLAYABLE_FORMAT_R8G8B8A8_UNORM, 1,
                                     D3D12DDI_RT_TEXTURE1D);
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("is not D3D12DDI_RT_TEXTURE2D"));
   CHECK(rec_alloc.called == 0);
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 判定通过、纹理规则不收的描述（SampleDesc.Quality=1，不是三个合法值之一）：
    * 在建内核分配之前按纹理模块的原因拒绝，分配一次也不建。 */
   prepare();
   heap_desc = board_sw_heap(327680);
   resource_desc = board_sw_resource(256, 256,
                                     D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                                     D3D12DDI_RT_TEXTURE2D);
   resource_desc.SampleDesc.Quality = 1;
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == E_INVALIDARG);
   CHECK(sink_contains("texture desc rejected: ResourceType=3, "
                       "SampleDesc.Quality=1"));
   CHECK(rec_alloc.called == 0);
   check_allocations_balanced();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 只有堆、没有资源描述（开发板实测的交换链堆描述 Flags=0x36）：按判定的
    * 同一条原因写一行、返回 E_INVALIDARG，堆不建，计数不变。 */
   prepare();
   heap_desc = board_sw_heap(327680);
   hr = create_heap_and_resource(&heap_desc, NULL, heap_mem, NULL);
   CHECK(hr == E_INVALIDARG);
   CHECK(rec_alloc.called == 0);
   CHECK(sink_contains("pResourceDesc=0 (a PRIMARY heap is created without a "
                       "resource description)"));
   CHECK(sink_contains("the heap is not created"));
   check_allocations_balanced();
   check_allocations_count();
   destroy_heap_and_resource(heap_mem, NULL);
   check_allocations_count();
}

/* 12. 三类失败各一次，分配各收回、原因各只写一次。
 *   1. 后端查询答不出（大小 0）：分配还没有建，建堆入口之后没有分配；
 *   2. 后端建图像失败：分配已建出，拆堆时收回；
 *   3. 建成后核对不符：图像已拆，拆堆时收回（第 9 组按四个档位各走一次，这里
 *      另核原因只写一次与图像销毁行）；查询交回的布局与计划不符也算查询失败。 */
static void
case_failure_paths(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   HRESULT hr;

   /* 1. 查询答不出。 */
   prepare();
   d3d12_displayable_set_test_mode("seg2");
   heap_desc = board_sw_heap(65536);
   resource_desc = board_sw_resource(64, 64,
                                     D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                                     D3D12DDI_RT_TEXTURE2D);
   d3d12_fake_backend_set_image_query_result(0, 0, 0, 0);
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == E_FAIL);
   CHECK(sink_contains("the backend returned size=0"));
   CHECK(rec_alloc.called == 0);
   check_allocations_balanced();
   check_allocations_count();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 1b. 查询交回的布局与计划不符（计划要 AFBC，后端答线性）。 */
   prepare();
   heap_desc = board_sw_heap(65536);
   resource_desc = board_sw_resource(64, 64,
                                     D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                                     D3D12DDI_RT_TEXTURE2D);
   d3d12_fake_backend_set_image_query_result(16640, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == E_FAIL);
   CHECK(sink_contains("the plan asks the layout 0x4"));
   CHECK(rec_alloc.called == 0);
   check_allocations_balanced();
   destroy_heap_and_resource(heap_mem, resource_mem);

   /* 2. 建图像失败：分配建出之后失败，拆堆收回。 */
   prepare();
   heap_desc = board_sw_heap(65536);
   resource_desc = board_sw_resource(64, 64,
                                     D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                                     D3D12DDI_RT_TEXTURE2D);
   d3d12_fake_backend_set_image_query_result(16640, 4096,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1);
   d3d12_fake_backend_fail_image_create(E_FAIL);
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == E_FAIL);
   CHECK(rec_alloc.called == 1);
   CHECK(sink_contains("creating a texture in heap"));
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
   check_allocations_count();

   /* 3. 核对不符：同一原因两次调用只写一次（图像已拆、分配已收回）。 */
   prepare();
   heap_desc = board_sw_heap(327680);
   resource_desc = board_sw_resource(256, 256,
                                     D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                                     D3D12DDI_RT_TEXTURE2D);
   d3d12_fake_backend_set_image_query_result(266240, 4096,
                                             D3D12_IMAGE_LAYOUT_AFBC, 1);
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == E_FAIL);
   destroy_heap_and_resource(heap_mem, resource_mem);
   {
      uint64_t heap_mem2[64];
      uint64_t resource_mem2[96];

      memset(heap_mem2, 0, sizeof(heap_mem2));
      memset(resource_mem2, 0, sizeof(resource_mem2));
      hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem2,
                                    resource_mem2);
      CHECK(hr == E_FAIL);
      CHECK(sink_count("has row pitch") == 1);
      destroy_heap_and_resource(heap_mem2, resource_mem2);
   }
   check_allocations_balanced();
   check_allocations_count();
}

/* 13. 不能显示资源的堆与纹理：两级私有数据的字节、标志与大小与不可显示
 * 资源的回答相同。 */
static void
case_non_displayable_unchanged(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   HRESULT hr;

   /* 提交的普通纹理：堆不带 PRIMARY，资源一级是共享描述（头部全 0 加描述块），
    * 私有标志是 NO_CPU_VISIBLE（CPU 不能映射的堆），大小是 64 KiB 取整后的
    * ByteSize。 */
   prepare();
   d3d12_displayable_set_test_mode("seg2");
   memset(&heap_desc, 0, sizeof(heap_desc));
   heap_desc.ByteSize = 65536;
   heap_desc.Alignment = 65536;
   heap_desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)0x26;
   heap_desc.CreationNodeMask = 1;
   heap_desc.VisibleNodeMask = 1;
   memset(&resource_desc, 0, sizeof(resource_desc));
   resource_desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   resource_desc.Width = 128;
   resource_desc.Height = 128;
   resource_desc.DepthOrArraySize = 1;
   resource_desc.MipLevels = 1;
   resource_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   resource_desc.SampleDesc.Count = 1;
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.called == 1);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   check_priv2((unsigned)RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE, 65536u);
   CHECK((unsigned)rec_alloc.info.Flags == 0);
   CHECK(rec_alloc.info.VidPnSourceId == 0);
   CHECK(!sink_contains("displayable resource:"));
   CHECK(d3d12_texture_displayable_plan((struct d3d12_resource *)resource_mem) ==
         NULL);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
   check_allocations_count();

   /* CPU 能映射的堆上的缓冲：私有标志为 0，Vulkan 属性位是设备本地、主机可见
    * 与主机一致三位。 */
   prepare();
   heap_desc.ByteSize = 65536;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)0x2e;
   resource_desc.ResourceType = D3D12DDI_RT_BUFFER;
   resource_desc.Width = 65536;
   resource_desc.Height = 1;
   resource_desc.Format = DXGI_FORMAT_UNKNOWN;
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   hr = create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                 resource_mem);
   CHECK(hr == S_OK);
   CHECK(rec_alloc.private_size == (UINT)PAN_WDDM_SHARED_PRIV_BYTES);
   check_priv2(0u, 65536u);
   {
      const struct d3d12_fake_backend_memory_call *imp =
         d3d12_fake_backend_memory_call(0);

      CHECK(imp != NULL);
      if (imp != NULL)
         CHECK(imp->vk_memory_properties == 0x7u);
   }
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
   check_allocations_count();
}

/* 14. 分配信息：优化标志带 PRIMARY 且描述可显示时按计划回答分配大小与对齐（与
 * 建成资源时相同）；没有这一位、带这一位而描述不可显示时回答与不可显示
 * 资源的回答逐字节相同。已建出的可显示资源按建立时记下的值回答。
 *
 * 开发板实测的交换链缓冲描述（256×256 B8G8R8A8、Layout=1）的分配信息行是
 * "-> size=327680, alignment=65536, layout=1"：计划的最小分配大小 266240 与后端
 * 查询大小的大者按 64 KiB 对齐正是这一组值。 */
static void
case_allocation_info(void)
{
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 plain;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc;
   D3D12DDIARG_CREATERESOURCE_0109 resource_desc;
   D3D12DDI_HDEVICE hDevice = make_device();
   D3D12DDI_HRESOURCE hResource;
   unsigned i;

   /* 1. 开发板实测的描述带 PRIMARY 优化标志：按 AFBC 计划回答，查询用可显示
    * 掩码，大小与对齐取开发板实测的值。 */
   prepare();
   d3d12_displayable_set_test_mode("seg2");
   d3d12_fake_backend_set_image_query_result(4096, 4096, D3D12_IMAGE_LAYOUT_AFBC,
                                             1);
   heap_desc = board_sw_heap(327680);
   resource_desc =
      board_sw_resource(256, 256, D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                        D3D12DDI_RT_TEXTURE2D);

   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &resource_desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY, 65536,
      1, &info);
   CHECK(info.ResourceDataSize == 327680u);
   CHECK(info.ResourceDataAlignment == 65536u);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(info.AdditionalDataSize == 0u);
   CHECK(info.AdditionalDataHeaderAlignment == 1u);
   CHECK(image_call_named("image:query") != NULL);
   if (image_call_named("image:query") != NULL)
      CHECK(image_call_named("image:query")->layout_mask ==
            D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC);
   /* 这一条按计划回答，不写"按布局规则回答"的原因行。 */
   CHECK(!sink_contains("the allocation info is answered by the placement "
                        "rules"));

   /* 2. 没有 PRIMARY 位：回答与加入可显示资源之前逐字节相同（仅线性掩码一次
    * 查询、按 64 KiB 对齐、Layout 取描述的行主序），与上一条不同。 */
   memset(&plain, 0xa5, sizeof(plain));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &resource_desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_NONE, 65536, 1,
      &plain);
   CHECK(plain.ResourceDataSize == D3D12_FAKE_BACKEND_IMAGE_SIZE);
   CHECK(plain.ResourceDataAlignment == 65536u);
   CHECK(plain.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(plain.ResourceDataSize != info.ResourceDataSize);

   /* 3. 优化标志其余各位逐个输入：单独出现时回答与第 2 条相同；与 PRIMARY
    * 一起出现时回答与第 1 条相同。 */
   {
      static const struct {
         unsigned flags;
         int displayable;
      } all[] = {
         {0x0u, 0},
         {(unsigned)D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_SHADER_RESOURCE, 0},
         {(unsigned)D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_UNORDERED_ACCESS, 0},
         {(unsigned)D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_DETERMINISTIC, 0},
         {0x3u, 0},
         {0xbu, 0},
         {(unsigned)D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY, 1},
         {0x5u, 1},
         {0x6u, 1},
         {0xcu, 1},
         {0xfu, 1},
      };

      for (i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
         D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 answer;

         memset(&answer, 0xa5, sizeof(answer));
         core_table.pfnCheckResourceAllocationInfo(
            hDevice, &resource_desc,
            (D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS)all[i].flags, 65536, 1,
            &answer);
         CHECK(answer.ResourceDataSize ==
               (all[i].displayable ? info.ResourceDataSize
                                   : plain.ResourceDataSize));
         CHECK(answer.ResourceDataAlignment ==
               (all[i].displayable ? info.ResourceDataAlignment
                                   : plain.ResourceDataAlignment));
         CHECK(answer.Layout == D3D12DDI_TL_ROW_MAJOR);
      }
   }

   /* 4. 带 PRIMARY 位而描述不可显示：写原因，回答与没有这一位时相同。
    *    4a. 多 mip 的二维纹理；4b. 缓冲。 */
   prepare();
   sink_reset();
   resource_desc =
      board_sw_resource(256, 256, D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 2,
                        D3D12DDI_RT_TEXTURE2D);
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &resource_desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY, 65536,
      1, &info);
   CHECK(info.ResourceDataSize == D3D12_FAKE_BACKEND_IMAGE_SIZE);
   CHECK(info.ResourceDataAlignment == 65536u);
   CHECK(sink_contains("MipLevels=2 (is not 1)"));
   CHECK(sink_contains("optimization flags=0x4"));
   CHECK(sink_contains("the allocation info is answered by the placement "
                       "rules"));
   /* 同一原因的第二次查询不再写行（不清日志的登记表）。 */
   CHECK(sink_count("displayable resource rejected:") == 1);
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &resource_desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY, 65536,
      1, &info);
   CHECK(sink_count("displayable resource rejected:") == 1);
   CHECK(info.ResourceDataSize == D3D12_FAKE_BACKEND_IMAGE_SIZE);

   prepare();
   resource_desc =
      board_sw_resource(65536, 1, 0, 1, D3D12DDI_RT_BUFFER);
   resource_desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &resource_desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY, 0, 1,
      &info);
   CHECK(info.ResourceDataSize == 65536u);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(sink_contains("is D3D12DDI_RT_BUFFER, a buffer cannot be a swap chain "
                       "buffer"));

   /* 5. 计划的最小分配大小大于后端查询大小：64×64 的 B8G8R8A8 按 AFBC 建是
    *    16640 字节（头 256 + 数据 16384），查询答 4096；描述不带渲染目标，对齐
    *    是小资源那一档的 4096，回答取计划并按 4096 向上取整。线性档的同一描述
    *    最小分配大小是 16384（行距 256 × 高 64），Layout 写 ROW_MAJOR。 */
   prepare();
   d3d12_displayable_set_test_mode("seg2");
   d3d12_fake_backend_set_image_query_result(4096, 4096, D3D12_IMAGE_LAYOUT_AFBC,
                                             1);
   resource_desc =
      board_sw_resource(64, 64, D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                        D3D12DDI_RT_TEXTURE2D);
   resource_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0;
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &resource_desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY, 4096,
      1, &info);
   CHECK(info.ResourceDataSize == 20480u);
   CHECK(info.ResourceDataAlignment == 4096u);

   d3d12_displayable_set_test_mode("linear");
   d3d12_fake_backend_set_image_query_result(4096, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   resource_desc.Layout = D3D12DDI_TL_UNDEFINED;
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckResourceAllocationInfo(
      hDevice, &resource_desc, D3D12DDI_RESOURCE_OPTIMIZATION_FLAG_PRIMARY, 4096,
      1, &info);
   CHECK(info.ResourceDataSize == 16384u);
   CHECK(info.ResourceDataAlignment == 4096u);
   CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);

   /* 6. 已建出的可显示资源：按建立时记下的值回答。64×64 的 B8G8R8A8 按 AFBC
    *    建成，资源大小是查询的 4096 按放置对齐取整（同一档 4096），比计划的
    *    16640 小；回答因此取计划并按建立时的对齐向上取整，与第 5 条的描述版
    *    查询相同。Layout 按图像实际的布局类别回答
    *    （d3d12_texture_check_existing_allocation_info）：AFBC 写 UNDEFINED。描述里
    *    的 ROW_MAJOR 是运行时按分配信息回答填回的（开发板实测交换链缓冲
    *    `Flags=0x11 Layout=1`，不带 pRowMajorLayout），不是图像的交错图案；答
    *    ROW_MAJOR 会让运行时按行主序 CPU 读写 AFBC 内存。 */
   prepare();
   d3d12_displayable_set_test_mode("seg2");
   d3d12_fake_backend_set_image_query_result(4096, 4096, D3D12_IMAGE_LAYOUT_AFBC,
                                             1);
   heap_desc = board_sw_heap(65536);
   resource_desc =
      board_sw_resource(64, 64, D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                        D3D12DDI_RT_TEXTURE2D);
   resource_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0;
   CHECK(create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                  resource_mem) == S_OK);
   memset(&hResource, 0, sizeof(hResource));
   hResource.pDrvPrivate = resource_mem;
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(hDevice, hResource, &info);
   CHECK(info.ResourceDataSize == 20480u);
   CHECK(info.ResourceDataAlignment == 4096u);
   CHECK(resource_desc.Layout == D3D12DDI_TL_ROW_MAJOR);
   CHECK(info.Layout == D3D12DDI_TL_UNDEFINED);
   CHECK(info.AdditionalDataSize == 0u);
   CHECK(info.AdditionalDataHeaderAlignment == 1u);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
   check_allocations_count();

   /* 7. 已建出的普通纹理：回答与加入可显示资源之前相同（按建立时记下的资源
    *    大小与对齐，取整不改变它）。 */
   prepare();
   heap_desc = board_sw_heap(65536);
   resource_desc =
      board_sw_resource(64, 64, D3D12_DISPLAYABLE_FORMAT_B8G8R8A8_UNORM, 1,
                        D3D12DDI_RT_TEXTURE2D);
   resource_desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0;
   d3d12_fake_backend_set_image_query_result(4096, 4096,
                                             D3D12_IMAGE_LAYOUT_LINEAR, 1);
   heap_desc.Flags = (D3D12DDI_HEAP_FLAGS)0x26;
   CHECK(create_heap_and_resource(&heap_desc, &resource_desc, heap_mem,
                                  resource_mem) == S_OK);
   memset(&info, 0xa5, sizeof(info));
   core_table.pfnCheckExistingResourceAllocationInfo(hDevice, hResource, &info);
   CHECK(info.ResourceDataSize == 4096u);
   CHECK(info.ResourceDataAlignment == 4096u);
   destroy_heap_and_resource(heap_mem, resource_mem);
   check_allocations_balanced();
   check_allocations_count();
}

int
main(void)
{
   case_board_fact();
   case_formats();
   case_sizes();
   case_mips_layers_samples();
   case_layouts();
   case_heap_flags();
   case_modes();
   case_validate();
   case_image_params();
   case_primary_source_id();
   case_afbc_kernel_rule();
   case_afbc_input();
   case_afbc_app_rule();
   case_default_primary();

   /* 对象路径：设备用假后端与假运行时建出，pfnAllocateCb 换成记录包装（要核对
    * 驱动交下的取值，假运行时会按自己的交回值语义改写它们）。 */
   create_device();
   install_allocate_recorder();
   setup_table();
   CHECK(d3d12_resource_private_size() <= sizeof(resource_mem));
   CHECK(d3d12_heap_private_size() <= sizeof(heap_mem));
   case_committed_allocation();
   case_committed_accept();
   case_committed_default_primary();
   case_rejects();
   case_failure_paths();
   case_non_displayable_unchanged();
   case_allocation_info();
   destroy_device();

   printf("d3d12_displayable_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
