/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 共享资源的纯函数单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_shared_rules.h（header-only，不建设备、不调 Vulkan）。用例与
 * 模块文档 docs/d3d12/sharing/shared-resources/ 逐条对应：
 *   1. 资源标志与 D3D10 DDI 绑定位的两个方向（数值按 WDK 头里两组位定义逐项
 *      换算；交换链缓冲的 0xa8 是开发板实测）。
 *   2. 跨 API 格式集合的四档（数值取 dxgiformat.h 的枚举值）。
 *   3. 头部计划：线性单 mip 单层的四种尺寸（行距 = align(宽 × 每像素字节数,
 *      256)，1920×1080 的 7680 与 1366 宽的 5504 是开发板实测）、AFBC 0x51 的
 *      三种尺寸（WSI 行距 = ⌈宽 ÷ 16⌉ × 64）、
 *      u-interleaved 与 AFBC 带 TILED 位写不出头部、线性 7 级 mip 的头部带 7 级。
 *   4. D3D11 可共享形状：UmdPolicy.h 的 SharedRejectFor 与 SharedAllocShapeOk 的
 *      每一条（深度模板、多重采样、可映射用法、受保护内容、mip 与层数上限）各
 *      输入一次，原因串逐条核；D3D12 没有立方标志与 RESOURCE_CLAMP，这两条在
 *      D3D12 一侧没有对应项（用例写明并核一个 6 层纹理照收）。
 *   5. 打开的还原：开发板实测的 dwm 共享面头部（1920×1080、87、BindFlags=0xa8、
 *      MiscFlags=0x2、行距 7680、线性）还原为 Flags=0x19 与显式线性行距；应用的
 *      翻页模型缓冲（MiscFlags=0x20002）同一结果；AFBC 0x51 1366×768 还原为 AFBC
 *      路线；描述块来源的堆（带资源与只建堆两种）；头部长度 55、魔数错、
 *      NumAllocations 为 2、RKG_ALLOC_PRIV2 长度 47 各拒绝一次，字段与原因串逐个核。
 *   6. 开发板事实第 1 条取回的建堆参数与私有数据原样输入（堆 ByteSize=262144、
 *      Alignment=65536、MemoryPool=0、CPUPageProperty=0、Flags=0x26，资源
 *      ResourceType=1、Width=262144、Flags=0x90、Layout=1）；事实第 2 条的
 *      D3D12 建资源私有数据长度为 0（D3D 用户态驱动日志 privSize=0 need 56）与
 *      分配句柄 0xc0001040 原样输入。
 *   7. 头文件里"未定""未指定"一类取值各输入一遍（HEAP_FLAG_NONE、MEMORY_POOL_L0、
 *      NOT_AVAILABLE、TL_UNDEFINED、RESOURCE_FLAG_NONE、SampleDesc.Quality 0）。
 *   8. 深度模板的描述块：布局类别 4（开发板 -share 的深度纹理形状）还原为
 *      D3D12_SHARED_ROUTE_SAME_PARAMS 路线，资源与布局字段取描述块；头部非 0、
 *      D3D12 核对的每条规则、`DXGI_FORMAT_UNKNOWN` 与类别不是 4 的深度模板描述块
 *      各拒绝一次。打开的每条拒绝回 E_OUTOFMEMORY（运行时只放过这一个失败码而不
 *      移除设备）。
 *   9. 跨适配器堆：资源级私有数据 0 字节、分配私有数据是内核驱动的
 *      RKG_STD_ALLOC_PRIV（按内核的 RkgStdPlan 造出）。开发板实测输入 65536 字节、
 *      GDI 子类型 7、格式 0 还原为 65536 字节的线性缓冲堆；子类型 8 与 4 KiB 照收；
 *      普通 GDI 表面、带格式的跨适配器表面、高 2、行距、宽、Size 不符、
 *      NO_CPU_VISIBLE 各拒绝一次；标准分配魔数不对、长度 87、长度 48 照原有一条
 *      拒绝；资源级私有数据非 0 时不走这一路。
 *   10. 同一路打开的 131072 字节来源（开发板实测的三种已有内存）：宽、行距与
 *      RKG_ALLOC_PRIV2.Size 都是 131072，私有标志 0x4；还原为 131072 字节、内存池
 *      L0、CPU 页属性写回的线性缓冲堆，标志只有 BUFFERS。另把 CPU 不可见
 *      （CPUPageProperty 为 NOT_AVAILABLE 时内核写的私有标志）再输入一次，
 *      打开按字段与取值拒绝。
 *  11. 内核模式驱动接口层的 DXGI 块几何（pan_wddm_shared_desc.h）与本前端的资源
 *      代表逐个 DXGI 取值（0～255）比块宽、块高与每块字节。
 * 文档：D12-SHR-RES
 */

#include "d3d12_shared_rules.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 期望拒绝：expr 的调用方把原因写进本文件的 `why`（d3d12_shared_d3d11_shape
 * 自己先把 why 清空），原因串含 text 即视为这一条命中。 */
#define CHECK_REASON(expr, text)                                             \
   do {                                                                      \
      const int ok_ = (expr);                                                \
      if (ok_ != 0 || why == NULL || strstr(why, (text)) == NULL) {           \
         fprintf(stderr, "FAIL %d: %s -> %s\n", __LINE__, #expr,              \
                 why != NULL ? why : "(accepted)");                          \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 构造入参 ------------------------------------------------------------ */

/* 合法的堆描述：全部字段取缺省的内存池 L1、CPU 不可访问、非 RT/DS 纹理堆。 */
static D3D12DDIARG_CREATEHEAP_0001
make_heap(uint64_t byte_size, unsigned flags, D3D12DDI_CPU_PAGE_PROPERTY page)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = byte_size;
   desc.Alignment = 0;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L1;
   desc.CPUPageProperty = page;
   desc.Flags = (D3D12DDI_HEAP_FLAGS)flags;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;
   return desc;
}

/* 合法的二维纹理描述。 */
static D3D12DDIARG_CREATERESOURCE_0109
make_texture(unsigned format, uint64_t width, unsigned height, unsigned mips,
             unsigned layers, unsigned flags)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   desc.Width = width;
   desc.Height = height;
   desc.DepthOrArraySize = (UINT16)layers;
   desc.MipLevels = (UINT16)mips;
   desc.Format = (DXGI_FORMAT)format;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flags;
   return desc;
}

static struct d3d12_shared_layout_facts
make_facts(uint64_t modifier, uint64_t image_size, uint64_t row_pitch,
           unsigned plane_count, uint64_t plane1_offset, unsigned layout_class)
{
   struct d3d12_shared_layout_facts facts;

   memset(&facts, 0, sizeof(facts));
   facts.modifier = modifier;
   facts.image_size = image_size;
   facts.row_pitch = row_pitch;
   facts.plane_count = plane_count;
   facts.plane1_offset = plane1_offset;
   facts.layout_class = layout_class;
   return facts;
}

/* 一份全部字段都合格的描述块（1920×1080 B8G8R8A8_UNORM 线性，开发板实测的
 * dwm 共享面取值）。 */
static struct pan_wddm_shared_desc
make_shared_desc(void)
{
   struct pan_wddm_shared_desc desc;

   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = (uint16_t)sizeof(desc);
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   desc.heap_byte_size = 8294400;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L1;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = 0x2u | 0x20u;
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   desc.format = 87u;
   desc.width = 1920;
   desc.height = 1080;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.resource_flags = 0x1u | 0x10u;
   desc.plane_count = 1;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   desc.image_size = 8294400;
   desc.row_pitch = 7680;
   desc.slice_pitch = 0;
   desc.plane1_offset = 0;
   return desc;
}

/* 合法的分配级私有数据 RKG_ALLOC_PRIV2：Size 取这个值、Alignment 0。 */
static RKG_ALLOC_PRIV2
make_alloc_priv(uint64_t size)
{
   RKG_ALLOC_PRIV2 priv;

   memset(&priv, 0, sizeof(priv));
   priv.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv.Base.Version = RKG_ALLOC_PRIV_VERSION_2;
   priv.Base.Flags = 0;
   priv.Size = size;
   priv.Alignment = 0;
   return priv;
}

/* 开发板实测的 dwm 共享面的头部：1920×1080 B8G8R8A8_UNORM、BindFlags=0xa8、
 * MiscFlags=0x2、行距 7680、线性、单 mip 单层单采样。 */
static struct pan_wddm_shared_head
make_board_head(void)
{
   struct pan_wddm_shared_head head;

   memset(&head, 0, sizeof(head));
   head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   head.version = PAN_WDDM_SHARED_HEAD_VERSION;
   head.width = 1920;
   head.height = 1080;
   head.pitch = 7680;
   head.format = 87u;
   head.bind_flags = 0xa8u;
   head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   head.mip_levels = 1;
   head.array_size = 1;
   head.sample_count = 1;
   head.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   return head;
}

/* ---- 一、标志换算 -------------------------------------------------------- */

static void
case_bind_flags(void)
{
   /* 正向：数值按两个 DDI 头的位定义逐项换算（D3D12DDI_RESOURCE_FLAG_* →
    * D3D10_DDI_BIND_*）。 */
   static const struct {
      unsigned flags;
      unsigned bind;
   } forward[] = {
      { 0x0u, 0x0u },   { 0x10u, 0x8u },  { 0x11u, 0x28u }, { 0x90u, 0x108u },
      { 0x91u, 0x128u }, { 0x81u, 0x120u }, { 0x1u, 0x20u }, { 0x19u, 0x28u },
      /* 带 ALLOW_DEPTH_STENCIL（0x2）：另加 D3D10_DDI_BIND_DEPTH_STENCIL（0x40）。 */
      { 0x2u, 0x40u },  { 0x12u, 0x48u }, { 0x13u, 0x68u },
   };
   unsigned i;

   for (i = 0; i < sizeof(forward) / sizeof(forward[0]); i++)
      CHECK(d3d12_shared_bind_flags(forward[i].flags, 0) == forward[i].bind);
   /* 交换链缓冲另加 PRESENT：0x11 得 0xa8（开发板实测的应用翻页模型缓冲）。 */
   CHECK(d3d12_shared_bind_flags(0x11u, 1) == 0xa8u);

   /* 正向不写缓冲的四位与 DECODER/VIDEO_ENCODER：全位都带、可显示时结果仍只有
    * SR | RT | UOA | DS | PRESENT（理由见规则头的正向说明）。 */
   CHECK(d3d12_shared_bind_flags(0xFFFFFFFFu, 1) ==
         (PAN_WDDM_SHARED_BIND_SHADER_RESOURCE | PAN_WDDM_SHARED_BIND_RENDER_TARGET |
          PAN_WDDM_SHARED_BIND_DEPTH_STENCIL | PAN_WDDM_SHARED_BIND_PRESENT |
          PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS));
   /* 打开方接受整张表：缓冲四位与 VIDEO_ENCODER 都在表内，表外的 0x800
    * （D3D11_1DDI_BIND_VIDEO_CAPTURE）不在。 */
   CHECK((D3D12_SHARED_BIND_POSSIBLE & D3D12_SHARED_BIND_VERTEX_BUFFER) != 0);
   CHECK((D3D12_SHARED_BIND_POSSIBLE & D3D12_SHARED_BIND_INDEX_BUFFER) != 0);
   CHECK((D3D12_SHARED_BIND_POSSIBLE & D3D12_SHARED_BIND_CONSTANT_BUFFER) != 0);
   CHECK((D3D12_SHARED_BIND_POSSIBLE & D3D12_SHARED_BIND_STREAM_OUTPUT) != 0);
   CHECK((D3D12_SHARED_BIND_POSSIBLE & D3D12_SHARED_BIND_VIDEO_ENCODER) != 0);
   CHECK((D3D12_SHARED_BIND_POSSIBLE & 0x800u) == 0);

   /* 反向：三位换回并加 SIMULTANEOUS_ACCESS（0x8）。 */
   static const struct {
      unsigned bind;
      unsigned flags;
   } backward[] = {
      { 0xa8u, 0x19u }, { 0xa0u, 0x9u }, { 0x28u, 0x19u },
      { 0x8u, 0x18u },  { 0x20u, 0x9u }, { 0x0u, 0x8u },
   };
   for (i = 0; i < sizeof(backward) / sizeof(backward[0]); i++)
      CHECK(d3d12_shared_resource_flags(backward[i].bind) ==
            backward[i].flags);
   /* DECODER 与 PRESENT 不进资源标志。 */
   CHECK(d3d12_shared_resource_flags(0x2a8u) == 0x19u);
}

/* 十一位绑定位的通道：写的一侧按形状写、打开的一侧收整张表。这一段按位核五件事
 * ——写侧写出的位（缓冲四位、可显示纹理的解码与编码两位、资源标志换出的几位）；
 * 写出的位进描述块的绑定位字段后，共用的取值函数读回的与原值逐位相同；头部的每
 * 一位都能打开、且资源标志只由 SHADER_RESOURCE、RENDER_TARGET 与 UNORDERED_ACCESS
 * 换出；DECODER 在位时两平面视频格式的色度起点按对齐高度 64 算；同时访问两路来源
 * （头部恒加 0x8，描述块按创建方记下的资源标志）。 */
static void
case_bind_flags_channel(void)
{
   static const unsigned possible[] = {
      D3D12_SHARED_BIND_VERTEX_BUFFER, D3D12_SHARED_BIND_INDEX_BUFFER,
      D3D12_SHARED_BIND_CONSTANT_BUFFER, D3D12_SHARED_BIND_STREAM_OUTPUT,
      PAN_WDDM_SHARED_BIND_DECODER, D3D12_SHARED_BIND_VIDEO_ENCODER,
   };
   struct pan_wddm_shared_head head = make_board_head();
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;
   unsigned i;

   /* 写的一侧：缓冲四位、可显示纹理的两位、非可显示纹理的几位。 */
   {
      D3D12DDIARG_CREATEHEAP_0001 heap;
      D3D12DDIARG_CREATERESOURCE_0109 res;
      struct d3d12_shared_layout_facts facts;
      struct pan_wddm_shared_desc desc;

      /* 缓冲（资源标志 0x90 = SHADER_RESOURCE | UNORDERED_ACCESS）：四个槽位加
       * 换出的两位，一位不多一位不少。 */
      heap = make_heap(262144, 0x2u, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
      res = make_texture(0, 262144, 1, 1, 1, 0x90u);
      res.ResourceType = D3D12DDI_RT_BUFFER;
      CHECK(d3d12_shared_bind_flags_possible(&heap, &res, NULL) == 0x11Fu);

      /* 非可显示的二维纹理：只有资源标志换出的三位。 */
      heap = make_heap(65536, 0x2u, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
      res = make_texture(28u, 64, 64, 1, 1, 0x11u);
      facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 65536, 256, 1, 0,
                         PAN_WDDM_SHARED_LAYOUT_LINEAR);
      CHECK(d3d12_shared_bind_flags_possible(&heap, &res, &facts) == 0x28u);

      /* 可显示的二维纹理（堆带 PRIMARY）：另加 DECODER 与 VIDEO_ENCODER。 */
      heap = make_heap(8294400, 0x2u | 0x10u,
                       D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
      res = make_texture(87u, 1920, 1080, 1, 1, 0x11u);
      facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 8294400, 7680, 1, 0,
                         PAN_WDDM_SHARED_LAYOUT_LINEAR);
      CHECK(d3d12_shared_bind_flags_possible(&heap, &res, &facts) == 0x6a8u);

      /* NV12 可显示：创建方的布局正是解码对齐的那一份（色度起点 2048 × 1088）
       * 时写两位；色度起点不对（2048 × 1080）时不写，免得打开方算出的色度起点
       * 与分配对不上。 */
      res = make_texture(103u, 1920, 1080, 1, 1, 0x10u);
      facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 3342336ull, 2048, 2,
                         2048ull * 1088ull, PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR);
      CHECK(d3d12_shared_bind_flags_possible(&heap, &res, &facts) == 0x688u);
      facts.plane1_offset = 2048ull * 1080ull;
      CHECK(d3d12_shared_bind_flags_possible(&heap, &res, &facts) == 0x88u);

      /* 写出的位进描述块：版本 3 的字段读回与原值逐位相同；版本 2 的块没有这一
       * 项，按资源标志换出三位（旧块的行为）。 */
      desc = make_shared_desc();
      for (i = 0; i < sizeof(possible) / sizeof(possible[0]); i++) {
         desc.bind_flags = 0xa8u | possible[i];
         CHECK(pan_wddm_shared_desc_bind_flags(&desc) == (0xa8u | possible[i]));
      }
      desc.bind_flags = 0x6a8u;
      CHECK(pan_wddm_shared_desc_bind_flags(&desc) == 0x6a8u);
      desc.version = PAN_WDDM_SHARED_DESC_VERSION_PREVIOUS;
      desc.bind_flags = 0;
      desc.resource_flags = 0x1u | 0x10u | 0x80u;
      CHECK(pan_wddm_shared_desc_bind_flags(&desc) == 0x128u);
   }

   /* 打开的一侧：头部的这六位每一位都收，资源标志仍是 0x19（SHADER_RESOURCE |
    * RENDER_TARGET | SIMULTANEOUS_ACCESS），头部原样留在计划里。 */
   for (i = 0; i < sizeof(possible) / sizeof(possible[0]); i++) {
      head = make_board_head();
      head.bind_flags = 0xa8u | possible[i];
      memset(&plan, 0, sizeof(plan));
      memset(&err, 0, sizeof(err));
      CHECK(d3d12_shared_head_open(&head, 8294400ull, &plan, &err) == 1);
      CHECK(plan.resource.flags == 0x19u);
      CHECK((plan.head.bind_flags & possible[i]) != 0);
   }

   /* DECODER 的下文：NV12 1080 行的色度起点，不带这一位是行距 × 1080；带这一位，
    * 高度按 64 对齐成 1088，色度起点与打开计划的平面 1 起点都乘 1088。 */
   head = make_board_head();
   head.format = 103u;
   head.width = 1920;
   head.height = 1080;
   head.pitch = 2048;
   head.bind_flags = PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   memset(&plan, 0, sizeof(plan));
   CHECK(d3d12_shared_head_open(&head, 8388608ull, &plan, &err) == 1);
   CHECK(plan.surface.ChromaOffset == 2048ull * 1080ull);
   CHECK(plan.layout.plane1_offset == 2048ull * 1080ull);
   head.bind_flags |= PAN_WDDM_SHARED_BIND_DECODER;
   memset(&plan, 0, sizeof(plan));
   CHECK(d3d12_shared_head_open(&head, 8388608ull, &plan, &err) == 1);
   CHECK(plan.surface.ChromaOffset == 2048ull * 1088ull);
   CHECK(plan.layout.plane1_offset == 2048ull * 1088ull);

   /* 同时访问：描述块一路按创建方记下的资源标志（带这一位时打开后的资源标志含
    * 0x8，不带时不含）；头部一路恒加（上面的循环与 0xa8 的用例都落在 0x19 上）。 */
   {
      struct pan_wddm_shared_desc desc = make_shared_desc();
      RKG_ALLOC_PRIV2 alloc_priv = make_alloc_priv(8388608ull);
      unsigned char priv[PAN_WDDM_SHARED_PRIV_BYTES];
      struct pan_wddm_shared_head zero_head;
      struct d3d12_shared_open_input in;

      memset(&zero_head, 0, sizeof(zero_head));
      memset(&in, 0, sizeof(in));
      in.num_allocations = 1;
      in.allocation_info_present = true;
      in.first_allocation = 0x40000741ull;
      in.priv = priv;
      in.priv_size = sizeof(priv);
      in.alloc_priv = &alloc_priv;
      in.alloc_priv_size = sizeof(alloc_priv);

      desc.resource_flags = 0x1u | 0x10u | 0x8u;
      CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
      memset(&plan, 0, sizeof(plan));
      memset(&err, 0, sizeof(err));
      CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
      CHECK((plan.resource.flags & PAN_WDDM_SHARED_RF_SIMULTANEOUS_ACCESS) != 0);
      CHECK(plan.resource.flags == 0x19u);

      desc.resource_flags = 0x1u | 0x10u;
      CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
      memset(&plan, 0, sizeof(plan));
      memset(&err, 0, sizeof(err));
      CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
      CHECK(plan.resource.flags == 0x11u);
   }
}

/* ---- 二、格式档 ---------------------------------------------------------- */

static void
case_format_tier(void)
{
   /* 每档的成员（数值取 dxgiformat.h 的枚举值）。 */
   static const unsigned tier0[] = { 28u, 29u, 87u, 91u, 88u, 93u, 24u, 10u };
   static const unsigned tier1[] = { 9u, 23u, 27u, 33u, 48u, 39u, 53u, 60u };
   unsigned i;

   for (i = 0; i < sizeof(tier0) / sizeof(tier0[0]); i++)
      CHECK(d3d12_shared_tier_of_format(tier0[i]) == 0);
   for (i = 0; i < sizeof(tier1) / sizeof(tier1[0]); i++)
      CHECK(d3d12_shared_tier_of_format(tier1[i]) == 1);
   CHECK(d3d12_shared_tier_of_format(103u) == 2); /* NV12 */
   CHECK(d3d12_shared_tier_of_format(26u) == 3);  /* R11G11B10_FLOAT */
   /* 表外：UNKNOWN 与 BC1_UNORM。 */
   CHECK(d3d12_shared_tier_of_format(0u) == -1);
   CHECK(d3d12_shared_tier_of_format(71u) == -1);

   /* 能交给 D3D 用户态驱动打开的集合：四档加上三个 8 位无类型与两个视频格式。 */
   CHECK(d3d12_shared_format_d3d11_openable(90u));
   CHECK(d3d12_shared_format_d3d11_openable(92u));
   CHECK(d3d12_shared_format_d3d11_openable(103u));
   CHECK(d3d12_shared_format_d3d11_openable(104u));
   CHECK(!d3d12_shared_format_d3d11_openable(71u));
   CHECK(!d3d12_shared_format_d3d11_openable(0u));
}

/* ---- 三、头部计划 -------------------------------------------------------- */

/* 头部有效时核字段，并按内核口径（RkgSurfValidate）再核一遍表面描述。 */
static void
check_head(const struct pan_wddm_shared_head *head, unsigned format,
           unsigned width, unsigned height, unsigned mips, unsigned layers,
           uint64_t pitch, uint64_t modifier, uint64_t image_size)
{
   RKG_SURF_DESC surface;
   const char *why = NULL;

   CHECK(head->magic == PAN_WDDM_SHARED_HEAD_MAGIC);
   CHECK(head->version == PAN_WDDM_SHARED_HEAD_VERSION);
   CHECK(head->width == width);
   CHECK(head->height == height);
   CHECK(head->pitch == pitch);
   CHECK(head->format == format);
   CHECK(head->mip_levels == mips);
   CHECK(head->array_size == layers);
   CHECK(head->sample_count == 1);
   CHECK(head->modifier == modifier);
   CHECK(RkgSurfValidate((const RKG_SURF_PRIV *)head, image_size, &surface,
                         &why) == 1);
}

static void
case_head_plan(void)
{
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 res;
   struct d3d12_shared_layout_facts facts;
   struct pan_wddm_shared_head head;
   RKG_SURF_DESC surface;
   const char *why = NULL;

   /* 线性单 mip 单层，行距 = align(宽 × 每像素字节数, 256)（1920×1080 的 7680
    * 与 1366 宽的 5632 是开发板实测，与同一算式相符）。 */
   static const struct {
      unsigned format;
      unsigned width;
      unsigned height;
      uint64_t pitch;
      unsigned bpp;
   } linear[] = {
      { 87u, 1920u, 1080u, 7680u, 4u },
      { 87u, 1366u, 768u, 5632u, 4u },
      { 28u, 64u, 64u, 256u, 4u },
      { 10u, 1920u, 1080u, 15360u, 8u },
   };
   unsigned i;
   uint64_t size;

   for (i = 0; i < sizeof(linear) / sizeof(linear[0]); i++) {
      size = linear[i].pitch * linear[i].height;
      heap = make_heap(size, 0x2u, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
      res = make_texture(linear[i].format, linear[i].width, linear[i].height,
                         1, 1, 0x1u | 0x10u);
      facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, size, linear[i].pitch, 1,
                         0, PAN_WDDM_SHARED_LAYOUT_LINEAR);
      memset(&head, 0xCD, sizeof(head));
      CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 1);
      check_head(&head, linear[i].format, linear[i].width, linear[i].height, 1,
                 1, linear[i].pitch, PAN_WDDM_SHARED_MOD_LINEAR, size);
      /* 绑定：RENDER_TARGET | SHADER_RESOURCE → 0x28；非交换链缓冲的杂项位只有
       * MISC_SHARED。 */
      CHECK(head.bind_flags == 0x28u);
      CHECK(head.misc_flags == PAN_WDDM_SHARED_MISC_SHARED);
   }

   /* 交换链缓冲的堆（PRIMARY）另加 PRESENT、MISC_DISPLAYABLE_SURFACE 与解码、
    * 编码两位（RENDER_TARGET | SHADER_RESOURCE | PRESENT | DECODER |
    * VIDEO_ENCODER = 0x6a8）：可显示的二维纹理按参考实现的条件写整张表。 */
   heap = make_heap(8294400, 0x2u | 0x10u,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
   res = make_texture(87u, 1920, 1080, 1, 1, 0x11u);
   facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 8294400, 7680, 1, 0,
                      PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 1);
   CHECK(head.bind_flags == 0x6a8u);
   CHECK(head.misc_flags == (PAN_WDDM_SHARED_MISC_SHARED |
                             PAN_WDDM_SHARED_MISC_DISPLAYABLE_SURFACE));
   CHECK(head.misc_flags == 0x20002u);

   /* 带 ALLOW_DEPTH_STENCIL（0x2）的二维纹理：头部另写 DEPTH_STENCIL，打开方按
    * "深度模板不能与 D3D11 共享"拒（上一条用例的拒法与这里写出的位对上）。 */
   heap = make_heap(65536, 0x2u, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
   res = make_texture(28u, 64, 64, 1, 1, 0x12u);
   facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 65536, 256, 1, 0,
                      PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 1);
   CHECK(head.bind_flags ==
         (PAN_WDDM_SHARED_BIND_SHADER_RESOURCE | PAN_WDDM_SHARED_BIND_DEPTH_STENCIL));

   /* AFBC 0x51 的三种尺寸：WSI 行距 = ⌈宽 ÷ 16⌉ × 64，总长按 RkgSurfAfbcSize。 */
   static const struct {
      unsigned width;
      unsigned height;
      uint64_t pitch;
      uint64_t total;
   } afbc[] = {
      { 1366u, 768u, 5504u, 4293120ull },
      { 1920u, 1080u, 7680u, 8486400ull },
      { 3840u, 2160u, 15360u, 33696000ull },
   };

   for (i = 0; i < sizeof(afbc) / sizeof(afbc[0]); i++) {
      heap = make_heap(afbc[i].total, 0x20u,
                       D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
      res = make_texture(87u, afbc[i].width, afbc[i].height, 1, 1, 0x11u);
      facts = make_facts(PAN_WDDM_SHARED_MOD_AFBC_0X51, afbc[i].total,
                         afbc[i].pitch, 1, 0, PAN_WDDM_SHARED_LAYOUT_AFBC);
      CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 1);
      check_head(&head, 87u, afbc[i].width, afbc[i].height, 1, 1,
                 afbc[i].pitch, PAN_WDDM_SHARED_MOD_AFBC_0X51, afbc[i].total);
      /* 内核口径的表面描述按头部再核一遍（写完再读，不用未初始化的表面）。 */
      CHECK(RkgSurfValidate((const RKG_SURF_PRIV *)&head, afbc[i].total,
                            &surface, &why) == 1);
      CHECK(surface.Layout == 1);
   }

   /* u-interleaved 与 AFBC 带 TILED 位的修饰符：头部写不出来，56 字节全 0。 */
   heap = make_heap(8294400, 0x20u, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
   res = make_texture(28u, 1920, 1080, 1, 1, 0x90u);
   facts = make_facts(PAN_WDDM_SHARED_MOD_U_INTERLEAVED, 8294400, 1920,
                      1, 0, PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED);
   memset(&head, 0xCD, sizeof(head));
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);
   CHECK(head.magic == 0 && head.pitch == 0 && head.modifier == 0);

   facts.modifier = 0x0800000000000151ull; /* AFBC | TILED */
   facts.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);
   CHECK(head.magic == 0);

   /* 线性 7 级 mip：头部有效且 MipLevels=7；内核只描述单 mip，因此 RkgSurfValidate
    * 对它回假（头部照样按 D3D 用户态驱动的隐式布局口径写实际级数）。 */
   heap = make_heap(65536, 0x2u, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
   res = make_texture(28u, 64, 64, 7, 1, 0x10u);
   facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 65536, 256, 1, 0,
                      PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 1);
   CHECK(head.mip_levels == 7);
   CHECK(head.array_size == 1);
   CHECK(RkgSurfValidate((const RKG_SURF_PRIV *)&head, 65536, &surface,
                         &why) == 0);

   /* 写不出头部的情形：CPU 可访问的堆、缓冲、多重采样、三维纹理、AFBC 多 mip、
    * 空的行距与总长。 */
   heap = make_heap(8294400, 0x2u, D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE);
   facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 8294400, 7680, 1, 0,
                      PAN_WDDM_SHARED_LAYOUT_LINEAR);
   res = make_texture(87u, 1920, 1080, 1, 1, 0x11u);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);

   heap = make_heap(262144, 0x2u | 0x4u,
                    D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
   memset(&res, 0, sizeof(res));
   res.ResourceType = D3D12DDI_RT_BUFFER;
   res.Width = 262144;
   res.Height = 1;
   res.DepthOrArraySize = 1;
   res.MipLevels = 1;
   res.SampleDesc.Count = 1;
   res.Layout = D3D12DDI_TL_ROW_MAJOR;
   facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 262144, 0, 1, 0,
                      PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);

   heap = make_heap(8294400, 0x20u, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
   res = make_texture(87u, 1920, 1080, 1, 1, 0x11u);
   res.SampleDesc.Count = 4;
   facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 8294400, 7680, 1, 0,
                      PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);

   res = make_texture(87u, 1920, 1080, 1, 1, 0x11u);
   res.ResourceType = D3D12DDI_RT_TEXTURE3D;
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);

   res = make_texture(87u, 1920, 1080, 2, 1, 0x11u);
   facts = make_facts(PAN_WDDM_SHARED_MOD_AFBC_0X51, 8486400, 7680, 1, 0,
                      PAN_WDDM_SHARED_LAYOUT_AFBC);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);

   res = make_texture(87u, 1920, 1080, 1, 1, 0x11u);
   facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 0, 7680, 1, 0,
                      PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);
   facts.image_size = 8294400;
   facts.row_pitch = 0;
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);

   /* 头部的线性单 mip 表面要过内核的 Pitch × Height ≤ 分配大小：行距够但分配
    * 短一页时头部写不出来。 */
   facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 8294400 - 4096, 7680, 1, 0,
                      PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);
   CHECK(head.magic == 0);

   /* 输入为空。 */
   CHECK(d3d12_shared_head_plan(NULL, &res, &facts, &head) == 0);
   CHECK(d3d12_shared_head_plan(&heap, NULL, &facts, &head) == 0);
   CHECK(d3d12_shared_head_plan(&heap, &res, NULL, &head) == 0);
}

/* ---- 四、D3D11 可共享形状 ------------------------------------------------ */

static struct pan_wddm_shared_desc
make_texture_desc(unsigned flags)
{
   struct pan_wddm_shared_desc desc = make_shared_desc();

   desc.resource_flags = flags;
   return desc;
}

static void
case_d3d11_shape(void)
{
   struct pan_wddm_shared_desc desc = make_shared_desc();
   const char *why = NULL;

   /* 开发板实测的 dwm 共享面（资源标志 0x11）是 D3D11 可共享形状。 */
   CHECK(d3d12_shared_d3d11_shape(&desc, &why) == 1);
   CHECK(why == NULL);

   /* 深度模板、多重采样、可映射用法、受保护内容、mip 与层数上限：原因串照
    * UmdPolicy.h 的 SharedRejectText。 */
   desc = make_texture_desc(0x13u); /* RENDER_TARGET | DEPTH_STENCIL | SR */
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "DEPTH_STENCIL");
   desc = make_texture_desc(0x11u);
   desc.sample_count = 4;
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "multisample");
   desc = make_texture_desc(0x11u);
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_WRITE_BACK;
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "mappable");
   desc = make_texture_desc(0x51u); /* 加 CONTENT_PROTECTION（0x40） */
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "protected");
   desc = make_texture_desc(0x11u);
   desc.mip_levels = 0;
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "MipLevels");
   desc.mip_levels = 16;
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "MipLevels");
   desc = make_texture_desc(0x11u);
   desc.mip_levels = 15;
   desc.depth_or_array_size = 1;
   /* 15 级 mip 在 1920×1080 上超过完整链，形状判定不判完整链（那是资源描述的
    * 校验），所以收下。 */
   CHECK(d3d12_shared_d3d11_shape(&desc, &why) == 1);
   desc = make_texture_desc(0x11u);
   desc.depth_or_array_size = 0;
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "array size");
   desc.depth_or_array_size = 2049;
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "array size");

   /* 带 CROSS_ADAPTER：单适配器上不支持跨适配器纹理。 */
   desc = make_texture_desc(0x15u); /* RENDER_TARGET | CROSS_ADAPTER | SR */
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "CROSS_ADAPTER");

   /* 格式不在跨 API 集合里。 */
   desc = make_texture_desc(0x11u);
   desc.format = 71u; /* BC1_UNORM */
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "cross-API set");

   /* 缓冲与不带资源描述的块都不是可共享纹理形状。 */
   desc = make_texture_desc(0x11u);
   desc.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "not a 2D texture");
   desc = make_texture_desc(0x11u);
   desc.flags = PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   CHECK_REASON(d3d12_shared_d3d11_shape(&desc, &why), "carries no resource");
   CHECK(d3d12_shared_d3d11_shape(NULL, &why) == 0);

   /* UmdPolicy.h 的 TEXTURECUBE 与 MISC_RESOURCE_CLAMP 两条在 D3D12 一侧没有对应
    * 项：D3D12 的资源没有立方标志（立方视图由应用在二维数组上建），也没有
    * RESOURCE_CLAMP。6 层二维纹理照收，D3D11 打开方按数组导入后应用可以建立方
    * 视图；这两条只由 D3D11 的 CreateResource 路径拒。 */
   desc = make_texture_desc(0x11u);
   desc.depth_or_array_size = 6;
   CHECK(d3d12_shared_d3d11_shape(&desc, &why) == 1);

   /* 视频两平面格式（NV12）也在可打开集合里。 */
   desc = make_texture_desc(0x10u);
   desc.format = 103u;
   desc.plane_count = 2;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR;
   desc.plane1_offset = 7680u * 1080u;
   desc.image_size = 7680u * 1080u * 3u / 2u;
   desc.heap_byte_size = desc.image_size;
   CHECK(d3d12_shared_d3d11_shape(&desc, &why) == 1);

   /* 头文件里的"未定""未指定"取值：HEAP_FLAG_NONE、MEMORY_POOL_L0、
    * NOT_AVAILABLE、TL_UNDEFINED、RESOURCE_FLAG_NONE。 */
   desc = make_shared_desc();
   desc.heap_flags = 0;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   desc.resource_flags = 0;
   CHECK(d3d12_shared_d3d11_shape(&desc, &why) == 1);
}

/* ---- 五、打开的还原 ------------------------------------------------------ */

/* 把一份头部与一份分配级私有数据拼成资源级私有数据，运行一次打开计划。 */
static int
open_with_head(const struct pan_wddm_shared_head *head,
               const RKG_ALLOC_PRIV2 *alloc_priv,
               struct d3d12_shared_open_plan *plan,
               struct d3d12_shared_error *err)
{
   struct d3d12_shared_open_input in;

   memset(&in, 0, sizeof(in));
   in.num_allocations = 1;
   in.allocation_info_present = true;
   in.first_allocation = 0x40000741ull;
   in.priv = head;
   in.priv_size = PAN_WDDM_SHARED_HEAD_BYTES;
   in.alloc_priv = alloc_priv;
   in.alloc_priv_size = sizeof(*alloc_priv);
   return d3d12_shared_open_plan(&in, plan, err);
}

static void
check_rejected(const struct d3d12_shared_open_input *in, const char *field,
               const char *reason_part)
{
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;

   memset(&plan, 0xCD, sizeof(plan));
   memset(&err, 0, sizeof(err));
   if (d3d12_shared_open_plan(in, &plan, &err) != 0) {
      fprintf(stderr, "FAIL: expected a rejection at %s\n", field);
      fails++;
      return;
   }
   if (err.field == NULL || strcmp(err.field, field) != 0) {
      fprintf(stderr, "FAIL: expected field %s, got %s\n", field,
              err.field != NULL ? err.field : "(none)");
      fails++;
      return;
   }
   if (reason_part != NULL &&
       (err.reason == NULL || strstr(err.reason, reason_part) == NULL)) {
      fprintf(stderr, "FAIL: field %s reason \"%s\", expected \"%s\"\n", field,
              err.reason != NULL ? err.reason : "(none)", reason_part);
      fails++;
      return;
   }
   /* 打开的拒绝一律回 E_OUTOFMEMORY。 */
   CHECK(err.hr == E_OUTOFMEMORY);
}

static void
case_open_head(void)
{
   struct pan_wddm_shared_head head = make_board_head();
   RKG_ALLOC_PRIV2 alloc_priv = make_alloc_priv(8388608ull);
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;

   /* 开发板实测的 dwm 共享面：线性、显式行距 7680、Flags=0x19
   * （SHADER_RESOURCE | RENDER_TARGET | SIMULTANEOUS_ACCESS）。 */
   CHECK(open_with_head(&head, &alloc_priv, &plan, &err) == 1);
   CHECK(!plan.from_desc);
   CHECK(plan.has_resource);
   CHECK(plan.route == D3D12_SHARED_ROUTE_EXPLICIT_LINEAR);
   CHECK(plan.resource.type == PAN_WDDM_SHARED_RT_TEXTURE2D);
   CHECK(plan.resource.format == 87u);
   CHECK(plan.resource.width == 1920);
   CHECK(plan.resource.height == 1080);
   CHECK(plan.resource.mip_levels == 1);
   CHECK(plan.resource.depth_or_array_size == 1);
   CHECK(plan.resource.sample_count == 1);
   CHECK(plan.resource.flags == 0x19u);
   CHECK(plan.heap.byte_size == 8388608ull);
   CHECK(plan.heap.alignment == 0);
   CHECK(plan.heap.memory_pool == PAN_WDDM_SHARED_MEMORY_POOL_L0);
   CHECK(plan.heap.cpu_page_property == PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE);
   /* 头部来源的资源标志带渲染目标（0x19 含 0x1）：堆取运行时给提交资源的隐含堆
    * 0xa6（三类资源都允许 0x26 加 0115_IMPLICIT 0x80，开发板实测 D3D12 提交纹理的
    * 隐含堆 Flags=0xa6），不取只允许非 RT/DS 纹理的 0x2。 */
   CHECK(plan.heap.flags == 0xa6u);
   CHECK((plan.heap.flags & PAN_WDDM_SHARED_HEAP_FLAG_RT_DS_TEXTURES) != 0 &&
         (plan.resource.flags & PAN_WDDM_SHARED_RF_RENDER_TARGET) != 0);
   CHECK((plan.heap.flags & ~(unsigned)D3D12_HEAP_FLAGS_KNOWN) == 0);
   CHECK(plan.layout.row_pitch == 7680);
   CHECK(plan.layout.image_size == 8388608ull);
   CHECK(plan.layout.plane_count == 1);
   CHECK(plan.layout.layout_class == PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(plan.surface.Width == 1920 && plan.surface.Pitch == 7680);
   CHECK(plan.surface.Layout == 0);
   CHECK(plan.head.misc_flags == PAN_WDDM_SHARED_MISC_SHARED);

   /* 应用的翻页模型缓冲（MiscFlags=0x20002）：还原结果与上一条相同。 */
   head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED |
                     PAN_WDDM_SHARED_MISC_DISPLAYABLE_SURFACE;
   CHECK(open_with_head(&head, &alloc_priv, &plan, &err) == 1);
   CHECK(plan.resource.flags == 0x19u);
   CHECK(plan.route == D3D12_SHARED_ROUTE_EXPLICIT_LINEAR);
   head = make_board_head();

   /* AFBC 0x51 1366×768：AFBC 路线，行距 5504（开发板实测），总长 4293120。 */
   head.width = 1366;
   head.height = 768;
   head.pitch = 5504;
   head.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
   alloc_priv = make_alloc_priv(4293120ull);
   CHECK(open_with_head(&head, &alloc_priv, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_AFBC_0X51);
   CHECK(plan.layout.layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC);
   CHECK(plan.surface.Layout == 1);
   head = make_board_head();
   alloc_priv = make_alloc_priv(8388608ull);

   /* NV12 两平面：视频线性路线，色度起点 = 行距 × 高度（不带 BIND_DECODER）。 */
   head.format = 103u;
   head.pitch = 2048;
   head.bind_flags = PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   head.width = 1920;
   head.height = 1080;
   CHECK(open_with_head(&head, &alloc_priv, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_VIDEO_LINEAR);
   CHECK(plan.layout.plane_count == 2);
   CHECK(plan.layout.plane1_offset == 2048ull * 1080ull);
   head = make_board_head();

   /* 多 mip 与多层走隐式线性路线（D3D 用户态驱动的扩展资源共享）。 */
   head.mip_levels = 7;
   head.width = 64;
   head.height = 64;
   head.pitch = 256;
   CHECK(open_with_head(&head, &alloc_priv, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_IMPLICIT_LINEAR);
   head = make_board_head();
   head.array_size = 4;
   CHECK(open_with_head(&head, &alloc_priv, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_IMPLICIT_LINEAR);
   head = make_board_head();

   /* 头部的拒绝：长度 55、魔数错、NumAllocations 为 2、分配私有数据 47 字节、
    * 分配私有数据魔数错、深度模板绑定、采样数不为 1、修饰符不认识、行距不对齐、
    * 分配放不下这张表面。 */
   {
      struct d3d12_shared_open_input in;
      unsigned char priv[PAN_WDDM_SHARED_HEAD_BYTES];

      memset(&in, 0, sizeof(in));
      in.num_allocations = 1;
      in.allocation_info_present = true;
      in.first_allocation = 0x40000741ull;
      in.priv = priv;
      in.priv_size = 55;
      in.alloc_priv = &alloc_priv;
      in.alloc_priv_size = sizeof(alloc_priv);
      memset(priv, 0, sizeof(priv));
      check_rejected(&in, "pPrivateDriverData", "shorter than the 56-byte head");

      /* 事实第 2 条：D3D12 建的资源在 D3D 用户态驱动的 OpenResource 里
       * privSize=0（日志原文 "bad args (NumAllocations=1 hAlloc=0xc0001040
       * privSize=0 need 56)"）。 */
      in.first_allocation = 0xc0001040ull;
      in.priv_size = 0;
      check_rejected(&in, "pPrivateDriverData",
                     "shorter than the 56-byte head");

      in.num_allocations = 2;
      in.priv_size = sizeof(head);
      in.priv = &head;
      check_rejected(&in, "NumAllocations", "exactly one allocation");
      in.num_allocations = 1;

      in.allocation_info_present = false;
      check_rejected(&in, "pOpenAllocationInfo", "NULL");
      in.allocation_info_present = true;

      in.first_allocation = 0;
      check_rejected(&in, "pOpenAllocationInfo[0].hAllocation", "NULL");
      in.first_allocation = 0x40000741ull;

      in.alloc_priv_size = sizeof(alloc_priv) - 1;
      check_rejected(&in, "pPrivateDriverData (allocation)",
                     "shorter than 48 bytes");
      in.alloc_priv_size = sizeof(alloc_priv);

      {
         RKG_ALLOC_PRIV2 bad = alloc_priv;
         bad.Base.Magic = 0;
         in.alloc_priv = &bad;
         check_rejected(&in, "pPrivateDriverData (allocation)",
                        "RKG_ALLOC_PRIV2");
         bad = alloc_priv;
         bad.Size = 0;
         check_rejected(&in, "pPrivateDriverData (allocation)",
                        "Size is zero");
         bad = alloc_priv;
         bad.Alignment = 1024;
         check_rejected(&in, "pPrivateDriverData (allocation)", "Alignment");
         in.alloc_priv = &alloc_priv;
      }
   }

   /* 魔数错：既不是描述块也不是 RKG_SURF_PRIV。 */
   head = make_board_head();
   head.magic = 0;
   check_rejected(&(struct d3d12_shared_open_input){
                     .num_allocations = 1,
                     .allocation_info_present = true,
                     .first_allocation = 0x40000741ull,
                     .priv = &head,
                     .priv_size = sizeof(head),
                     .alloc_priv = &alloc_priv,
                     .alloc_priv_size = sizeof(alloc_priv),
                  },
                  "magic", "RKG_SURF_PRIV");

   head = make_board_head();
   head.bind_flags = 0xa8u | PAN_WDDM_SHARED_BIND_DEPTH_STENCIL;
   check_rejected(&(struct d3d12_shared_open_input){
                     .num_allocations = 1,
                     .allocation_info_present = true,
                     .first_allocation = 0x40000741ull,
                     .priv = &head,
                     .priv_size = sizeof(head),
                     .alloc_priv = &alloc_priv,
                     .alloc_priv_size = sizeof(alloc_priv),
                  },
                  "bind_flags", "depth-stencil");

   /* 头部带 D3D11 一侧的其余绑定位（缓冲的四位与编码位）：打开照样成，还原的资源
    * 标志只看 SHADER_RESOURCE、RENDER_TARGET 与 UNORDERED_ACCESS（0xa8 的那三位
    * 换回 0x19）。改前这五位落在"unknown BindFlags bit"上，整份分配打不开。 */
   {
      static const unsigned possible[] = {
         D3D12_SHARED_BIND_VERTEX_BUFFER, D3D12_SHARED_BIND_INDEX_BUFFER,
         D3D12_SHARED_BIND_CONSTANT_BUFFER, D3D12_SHARED_BIND_STREAM_OUTPUT,
         D3D12_SHARED_BIND_VIDEO_ENCODER,
      };
      unsigned k;

      for (k = 0; k < sizeof(possible) / sizeof(possible[0]); k++) {
         struct d3d12_shared_open_plan plan;
         struct d3d12_shared_error err;

         head = make_board_head();
         head.bind_flags = 0xa8u | possible[k];
         memset(&plan, 0, sizeof(plan));
         memset(&err, 0, sizeof(err));
         CHECK(d3d12_shared_head_open(&head, 8294400ull, &plan, &err) == 1);
         CHECK(plan.resource.flags == 0x19u);
      }
   }

   /* 表外的位仍按未知位拒：0x800 是 D3D11_1DDI 的 VIDEO_CAPTURE，本驱动两侧都不写
    * 也不收。 */
   head = make_board_head();
   head.bind_flags = 0xa8u | 0x800u;
   check_rejected(&(struct d3d12_shared_open_input){
                     .num_allocations = 1,
                     .allocation_info_present = true,
                     .first_allocation = 0x40000741ull,
                     .priv = &head,
                     .priv_size = sizeof(head),
                     .alloc_priv = &alloc_priv,
                     .alloc_priv_size = sizeof(alloc_priv),
                  },
                  "bind_flags", "unknown BindFlags bit");

   head = make_board_head();
   head.sample_count = 4;
   check_rejected(&(struct d3d12_shared_open_input){
                     .num_allocations = 1,
                     .allocation_info_present = true,
                     .first_allocation = 0x40000741ull,
                     .priv = &head,
                     .priv_size = sizeof(head),
                     .alloc_priv = &alloc_priv,
                     .alloc_priv_size = sizeof(alloc_priv),
                  },
                  "sample_count", "single-sample");

   head = make_board_head();
   head.modifier = PAN_WDDM_SHARED_MOD_U_INTERLEAVED;
   check_rejected(&(struct d3d12_shared_open_input){
                     .num_allocations = 1,
                     .allocation_info_present = true,
                     .first_allocation = 0x40000741ull,
                     .priv = &head,
                     .priv_size = sizeof(head),
                     .alloc_priv = &alloc_priv,
                     .alloc_priv_size = sizeof(alloc_priv),
                  },
                  "modifier", "linear nor AFBC");

   head = make_board_head();
   head.pitch = 7684;
   check_rejected(&(struct d3d12_shared_open_input){
                     .num_allocations = 1,
                     .allocation_info_present = true,
                     .first_allocation = 0x40000741ull,
                     .priv = &head,
                     .priv_size = sizeof(head),
                     .alloc_priv = &alloc_priv,
                     .alloc_priv_size = sizeof(alloc_priv),
                  },
                  "pitch", "not a multiple");

   /* 分配比 Pitch × Height 短一页：内核口径的表面核对拒绝。 */
   head = make_board_head();
   alloc_priv = make_alloc_priv(8294400ull - 4096ull);
   check_rejected(&(struct d3d12_shared_open_input){
                     .num_allocations = 1,
                     .allocation_info_present = true,
                     .first_allocation = 0x40000741ull,
                     .priv = &head,
                     .priv_size = sizeof(head),
                     .alloc_priv = &alloc_priv,
                     .alloc_priv_size = sizeof(alloc_priv),
                  },
                  "surface", "does not fit");
}

static void
case_open_desc(void)
{
   struct pan_wddm_shared_desc desc = make_shared_desc();
   RKG_ALLOC_PRIV2 alloc_priv = make_alloc_priv(8388608ull);
   unsigned char priv[PAN_WDDM_SHARED_PRIV_BYTES];
   struct pan_wddm_shared_head zero_head;
   struct d3d12_shared_open_input in;
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;

   /* 描述块来源：头部无效（全 0），一切从描述块还原。 */
   memset(&zero_head, 0, sizeof(zero_head));
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   memset(&in, 0, sizeof(in));
   in.num_allocations = 1;
   in.allocation_info_present = true;
   in.first_allocation = 0x40000741ull;
   in.priv = priv;
   in.priv_size = sizeof(priv);
   in.alloc_priv = &alloc_priv;
   in.alloc_priv_size = sizeof(alloc_priv);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.from_desc);
   CHECK(plan.has_resource);
   CHECK(plan.route == D3D12_SHARED_ROUTE_EXPLICIT_LINEAR);
   CHECK(plan.heap.byte_size == 8294400ull);
   CHECK(plan.heap.alignment == 65536);
   CHECK(plan.heap.memory_pool == PAN_WDDM_SHARED_MEMORY_POOL_L1);
   CHECK(plan.heap.flags == (0x2u | 0x20u));
   CHECK(plan.resource.type == PAN_WDDM_SHARED_RT_TEXTURE2D);
   CHECK(plan.resource.flags == (0x1u | 0x10u));
   CHECK(plan.layout.row_pitch == 7680);
   CHECK(plan.layout.image_size == 8294400ull);

   /* 只建堆：没有资源描述，资源字段为 0。 */
   desc.flags = PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.from_desc && !plan.has_resource);
   CHECK(plan.resource.type == 0);
   desc = make_shared_desc();

   /* 描述块与头部之间（长 100 字节）：一律拒绝。 */
   in.priv_size = 100;
   check_rejected(&in, "PrivateDriverDataSize", "complete description block");
   in.priv_size = sizeof(priv);

   /* 描述块本身的拒绝：魔数错与 CROSS_ADAPTER 纹理。 */
   desc.magic = 0;
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   check_rejected(&in, "magic", "D12S");
   desc = make_shared_desc();
   desc.resource_flags |= 0x4u; /* CROSS_ADAPTER */
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   check_rejected(&in, "resource_flags", "CROSS_ADAPTER");
   desc = make_shared_desc();
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE3D;
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   check_rejected(&in, "resource_type",
                  "only a D3D12 rebuild description block opens a 1D or 3D "
                  "texture");
   desc = make_shared_desc();
   desc.format = 200u; /* dxgiformat.h 里没有这一项，格式表里也没有 */
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   check_rejected(&in, "format", "no pipe format");

   /* 描述块的三种布局路线。 */
   desc = make_shared_desc();
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   desc.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
   desc.image_size = 8486400ull;
   desc.heap_byte_size = 8486400ull;
   desc.row_pitch = 7680;
   alloc_priv = make_alloc_priv(8486400ull);
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_AFBC_0X51);

   desc = make_shared_desc();
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED;
   desc.modifier = PAN_WDDM_SHARED_MOD_U_INTERLEAVED;
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_U_INTERLEAVED);

   desc = make_shared_desc();
   desc.mip_levels = 7;
   desc.width = 64;
   desc.height = 64;
   desc.row_pitch = 256;
   desc.image_size = 65536;
   desc.heap_byte_size = 65536;
   alloc_priv = make_alloc_priv(65536);
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_IMPLICIT_LINEAR);
}

/* Vulkan 导出的 AFBC 0x51 纹理的描述块（开发板实测 vkinterop -ext d3d12 的
 * x_d3d12_mips_layers：desc_flags=0xb、修饰符 0x0800000000000051、R8G8B8A8_UNORM，
 * 256×256 7 级 1 层 alloc_size=360448；64×64 1 级 4 层 alloc_size=69632）。堆一段照
 * PanVK 导出的写法（L0、NOT_AVAILABLE、三类资源都允许、对齐 65536）；布局一段的
 * 行距取 WSI 口径（超级块列数 × 64），总长取分配大小，只需过描述块核对。 */
static struct pan_wddm_shared_desc
make_vk_afbc_desc(uint32_t width, uint32_t height, uint32_t mips,
                  uint32_t layers, uint64_t alloc_size)
{
   struct pan_wddm_shared_desc desc = make_shared_desc();

   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_CROSS_API |
                PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   CHECK(desc.flags == 0xbu);
   desc.heap_byte_size = alloc_size;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL;
   desc.format = 28u; /* DXGI_FORMAT_R8G8B8A8_UNORM */
   desc.width = width;
   desc.height = height;
   desc.depth_or_array_size = layers;
   desc.mip_levels = mips;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   desc.resource_flags = 0;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   desc.modifier = 0x0800000000000051ull;
   desc.image_size = alloc_size;
   desc.row_pitch = ((width + 15u) / 16u) * 64u;
   desc.slice_pitch = layers > 1 ? alloc_size / layers : 0;
   return desc;
}

/* 打开 AFBC 描述块的路线：只有满足可显示条件（单 mip、单层、单采样、内核的 AFBC
 * 格式、D3D11 可共享形状）的走可显示 AFBC，其余按描述块的修饰符显式打开。建侧选
 * 0x51 与开侧选路线是同一个函数，这里也直接核它的原因串。 */
static void
case_open_desc_afbc_routes(void)
{
   struct pan_wddm_shared_desc desc;
   RKG_ALLOC_PRIV2 alloc_priv;
   unsigned char priv[PAN_WDDM_SHARED_PRIV_BYTES];
   struct pan_wddm_shared_head zero_head;
   struct d3d12_shared_open_input in;
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;
   const char *why = NULL;
   static const uint32_t classes[] = {
      PAN_WDDM_SHARED_LAYOUT_LINEAR,
      PAN_WDDM_SHARED_LAYOUT_AFBC,
      PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED,
      PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR,
      PAN_WDDM_SHARED_LAYOUT_NONE,
   };
   unsigned i;

   memset(&zero_head, 0, sizeof(zero_head));
   memset(&in, 0, sizeof(in));
   in.num_allocations = 1;
   in.allocation_info_present = true;
   in.first_allocation = 0xc0000640ull; /* 开发板实测的 hAllocation */
   in.priv = priv;
   in.priv_size = sizeof(priv);
   in.alloc_priv = &alloc_priv;
   in.alloc_priv_size = sizeof(alloc_priv);

   /* 开发板实测：256×256 7 级 1 层。走可显示 AFBC，PanVK 以"a displayable
    * image has 1 mip level"拒绝。 */
   desc = make_vk_afbc_desc(256, 256, 7, 1, 360448ull);
   alloc_priv = make_alloc_priv(360448ull);
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_AFBC_EXPLICIT);
   CHECK(plan.layout.modifier == 0x0800000000000051ull);
   CHECK(plan.resource.mip_levels == 7u);
   CHECK(plan.resource.depth_or_array_size == 1u);
   CHECK(plan.alloc_size == 360448ull);
   CHECK(d3d12_shared_afbc_displayable(&desc, &why) == 0);
   CHECK(why != NULL && strstr(why, "1 mip level") != NULL);

   /* 开发板实测：64×64 1 级 4 层。 */
   desc = make_vk_afbc_desc(64, 64, 1, 4, 69632ull);
   alloc_priv = make_alloc_priv(69632ull);
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_AFBC_EXPLICIT);
   CHECK(plan.resource.mip_levels == 1u);
   CHECK(plan.resource.depth_or_array_size == 4u);
   CHECK(d3d12_shared_afbc_displayable(&desc, &why) == 0);
   CHECK(why != NULL && strstr(why, "1 array layer") != NULL);

   /* 同类单级单层单采样的描述块：仍走可显示 AFBC。 */
   desc = make_vk_afbc_desc(256, 256, 1, 1, 327680ull);
   alloc_priv = make_alloc_priv(327680ull);
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_AFBC_0X51);
   CHECK(d3d12_shared_afbc_displayable(&desc, &why) == 1);
   CHECK(why == NULL);

   /* 单级单层但格式不在内核的 AFBC 七种里（R16G16B16A16_FLOAT = 10）：显式。 */
   desc = make_vk_afbc_desc(256, 256, 1, 1, 327680ull);
   desc.format = 10u;
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_AFBC_EXPLICIT);
   CHECK(d3d12_shared_afbc_displayable(&desc, &why) == 0);
   CHECK(why != NULL && strstr(why, "8-bit and 10-bit RGB") != NULL);

   /* 单级单层但堆可被 CPU 访问（不是 D3D11 可共享形状）：显式，原因取形状函数。 */
   desc = make_vk_afbc_desc(256, 256, 1, 1, 327680ull);
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE;
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.route == D3D12_SHARED_ROUTE_AFBC_EXPLICIT);
   CHECK(d3d12_shared_afbc_displayable(&desc, &why) == 0);
   CHECK(why != NULL && strstr(why, "mappable") != NULL);

   /* 采样数不是 1 的描述块：判定函数本身拒绝（打开计划之前已由描述块核对或形状
    * 拒绝，这里只核判定次序）。 */
   desc = make_vk_afbc_desc(256, 256, 1, 1, 327680ull);
   desc.sample_count = 4;
   CHECK(d3d12_shared_afbc_displayable(&desc, &why) == 0);
   CHECK(why != NULL && strstr(why, "single-sampled") != NULL);
   CHECK(d3d12_shared_afbc_displayable(NULL, &why) == 0);

   /* 描述块类别字段的各个枚举值（含表外的 NONE）各输入一遍：多级的线性与
    * u-interleaved 照旧保留级数，视频两平面另有平面数要求，NONE 由描述块核对拒绝；
    * 只有 AFBC 一类按本函数分路。 */
   for (i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
      desc = make_shared_desc();
      desc.mip_levels = 7;
      desc.width = 64;
      desc.height = 64;
      desc.row_pitch = 256;
      desc.image_size = 65536;
      desc.heap_byte_size = 65536;
      desc.layout_class = classes[i];
      switch (classes[i]) {
      case PAN_WDDM_SHARED_LAYOUT_AFBC:
         desc.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
         break;
      case PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED:
         desc.modifier = PAN_WDDM_SHARED_MOD_U_INTERLEAVED;
         break;
      default:
         desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
         break;
      }
      alloc_priv = make_alloc_priv(65536);
      CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) ==
            1);
      switch (classes[i]) {
      case PAN_WDDM_SHARED_LAYOUT_LINEAR:
         CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
         CHECK(plan.route == D3D12_SHARED_ROUTE_IMPLICIT_LINEAR);
         CHECK(plan.resource.mip_levels == 7u);
         break;
      case PAN_WDDM_SHARED_LAYOUT_AFBC:
         CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
         CHECK(plan.route == D3D12_SHARED_ROUTE_AFBC_EXPLICIT);
         CHECK(plan.resource.mip_levels == 7u);
         break;
      case PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED:
         CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
         CHECK(plan.route == D3D12_SHARED_ROUTE_U_INTERLEAVED);
         CHECK(plan.resource.mip_levels == 7u);
         break;
      case PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR:
         /* 一个平面的视频类别：描述块核对拒绝。 */
         check_rejected(&in, "layout_class", "video layout");
         break;
      default:
         check_rejected(&in, "layout_class", "is not linear, AFBC");
         break;
      }
   }
}

/* 深度模板的颜色描述块（开发板 -share 的深度纹理形状：堆 ByteSize=65536
 * Flags=0xa6，资源 64×64 Flags=0x12）。布局类别不是 4 的这种块不是本驱动写的
 * （本驱动的创建方给深度模板一律写类别 4）：16x16 交错、线性与 AFBC 三种记法都按
 * 形状拒绝，字段 resource_flags，返回码 E_OUTOFMEMORY。 */
static struct pan_wddm_shared_desc
make_ds_desc(uint32_t dxgi, uint32_t plane_count, uint64_t plane1_offset,
             uint64_t image_size)
{
   struct pan_wddm_shared_desc desc = make_shared_desc();

   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
   desc.heap_byte_size = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_flags = 0xa6u;
   desc.format = dxgi;
   desc.width = 64;
   desc.height = 64;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   desc.resource_flags = 0x12u;
   desc.plane_count = plane_count;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED;
   desc.modifier = PAN_WDDM_SHARED_MOD_U_INTERLEAVED;
   desc.image_size = image_size;
   desc.row_pitch = 256;
   desc.plane1_offset = plane1_offset;
   return desc;
}

static void
check_ds_rejected(const struct d3d12_shared_open_input *in)
{
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_shared_open_plan(in, &plan, &err) == 0);
   CHECK(err.hr == E_OUTOFMEMORY);
   CHECK(err.value == 0x12u);
   check_rejected(in, "resource_flags",
                  "a depth-stencil description block is not the D3D12 rebuild "
                  "layout");
}

static void
case_open_desc_depth_stencil(void)
{
   struct pan_wddm_shared_desc desc =
      make_ds_desc(45u /* D24_UNORM_S8_UINT */, 2, 16384, 20480);
   RKG_ALLOC_PRIV2 alloc_priv = make_alloc_priv(65536ull);
   unsigned char priv[PAN_WDDM_SHARED_PRIV_BYTES];
   struct pan_wddm_shared_head zero_head;
   struct d3d12_shared_open_input in;

   memset(&zero_head, 0, sizeof(zero_head));
   memset(&in, 0, sizeof(in));
   in.num_allocations = 1;
   in.allocation_info_present = true;
   in.first_allocation = 0x40001780ull;
   in.priv = priv;
   in.priv_size = sizeof(priv);
   in.alloc_priv = &alloc_priv;
   in.alloc_priv_size = sizeof(alloc_priv);

   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   check_ds_rejected(&in);

   desc = make_ds_desc(40u /* D32_FLOAT */, 1, 0, 16384);
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   check_ds_rejected(&in);
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   check_ds_rejected(&in);
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   desc.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   check_ds_rejected(&in);
}

/* 布局类别 4 的描述块：开发板实测的 -share 深度纹理，堆 ByteSize=65536
 * Alignment=65536 Flags=0xa6、资源 64×64 D32_FLOAT Flags=0x12、修饰符 AFBC 16x16
 * SPARSE 0x0800000000000041、平面数 1、整幅 65536。取值取自脚本 ds_expect.py 第 2
 * 节的输出，不手工推演。 */
static struct pan_wddm_shared_desc
make_rebuild_desc(void)
{
   struct pan_wddm_shared_desc desc;

   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = (uint16_t)sizeof(desc);
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
   desc.heap_byte_size = 65536;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = 0xa6u;
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   desc.format = 40u; /* DXGI_FORMAT_D32_FLOAT */
   desc.width = 64;
   desc.height = 64;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   /* 开发板实测的资源标志 0x12：SHADER_RESOURCE | DEPTH_STENCIL。 */
   desc.resource_flags =
      PAN_WDDM_SHARED_RF_SHADER_RESOURCE | PAN_WDDM_SHARED_RF_DEPTH_STENCIL;
   desc.plane_count = 1;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD;
   desc.modifier = 0x0800000000000041ull; /* AFBC 16x16 SPARSE */
   desc.image_size = 65536;
   return desc;
}

/* 类别 4 在 D3D12 核对里的一条规则：字段、原值与原因，返回码 E_OUTOFMEMORY。 */
static void
check_rebuild_rule(struct d3d12_shared_open_input *in,
                   const struct pan_wddm_shared_desc *desc, const char *field,
                   uint64_t value, const char *reason)
{
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;
   unsigned char *priv = (unsigned char *)in->priv;
   struct pan_wddm_shared_head zero_head;

   memset(&zero_head, 0, sizeof(zero_head));
   CHECK(pan_wddm_shared_priv_pack(&zero_head, desc, priv,
                                   PAN_WDDM_SHARED_PRIV_BYTES) == 1);
   memset(&plan, 0xCD, sizeof(plan));
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_shared_open_plan(in, &plan, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, field) == 0);
   CHECK(err.value == value);
   CHECK(err.reason != NULL && strcmp(err.reason, reason) == 0);
   CHECK(err.hr == E_OUTOFMEMORY);
}

/* 8b. 打开的类别 4（D3D12 之间按同一组建图参数重建的深度模板、一维、三维与多采样
 *     纹理）：开发板实测的 208 字节资源级私有数据（头部 56 字节全 0 加描述块 152
 *     字节）与 48 字节分配级私有数据（Size 65536）原样还原为 SAME_PARAMS 路线，资源
 *     与布局字段取描述块，三项与脚本的输出一致；头部非 0、D3D12 核对的三条规则与
 *     `DXGI_FORMAT_UNKNOWN` 各拒绝一次；一维、三维与多采样的描述块都还原成同一路线；
 *     类别不是 4 的一维、三维与深度模板描述块按形状拒绝。 */
static void
case_open_desc_rebuild(void)
{
   struct pan_wddm_shared_desc desc = make_rebuild_desc();
   RKG_ALLOC_PRIV2 alloc_priv = make_alloc_priv(65536ull);
   unsigned char priv[PAN_WDDM_SHARED_PRIV_BYTES];
   struct pan_wddm_shared_head zero_head;
   struct d3d12_shared_open_input in;
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;

   memset(&zero_head, 0, sizeof(zero_head));
   memset(&in, 0, sizeof(in));
   in.num_allocations = 1;
   in.allocation_info_present = true;
   in.first_allocation = 0x40000741ull;
   in.priv = priv;
   in.priv_size = sizeof(priv);
   in.alloc_priv = &alloc_priv;
   in.alloc_priv_size = sizeof(alloc_priv);
   CHECK(in.priv_size == 208u);

   /* 原样：计划成功，路线按同一组参数重建。 */
   CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv, sizeof(priv)) == 1);
   memset(&plan, 0xCD, sizeof(plan));
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.from_desc);
   CHECK(!plan.xa_heap);
   CHECK(plan.has_resource);
   CHECK(plan.route == D3D12_SHARED_ROUTE_SAME_PARAMS);
   CHECK(plan.alloc_size == 65536ull);
   CHECK(plan.heap.byte_size == 65536ull);
   CHECK(plan.heap.alignment == 65536ull);
   CHECK(plan.heap.memory_pool == PAN_WDDM_SHARED_MEMORY_POOL_L0);
   CHECK(plan.heap.cpu_page_property == PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE);
   CHECK(plan.heap.flags == 0xa6u);
   CHECK(plan.resource.type == PAN_WDDM_SHARED_RT_TEXTURE2D);
   CHECK(plan.resource.format == 40u);
   CHECK(plan.resource.width == 64u);
   CHECK(plan.resource.height == 64u);
   CHECK(plan.resource.depth_or_array_size == 1u);
   CHECK(plan.resource.mip_levels == 1u);
   CHECK(plan.resource.sample_count == 1u);
   CHECK(plan.resource.layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED);
   CHECK(plan.resource.flags == 0x12u);
   CHECK(plan.layout.layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(plan.layout.modifier == 0x0800000000000041ull);
   CHECK(plan.layout.plane_count == 1u);
   CHECK(plan.layout.image_size == 65536ull);
   CHECK(plan.layout.row_pitch == 0ull);
   CHECK(plan.layout.slice_pitch == 0ull);
   CHECK(plan.layout.plane1_offset == 0ull);

   /* 原样字节：开发板 -share 的 D32_FLOAT 64x64 资源级私有数据（头部 56 字节全 0
    * 加脚本 ds_expect.py 第 2 节算出的 152 字节描述块）不经过结构体、直接按字节交给
    * 打开计划，结果与上面按字段写出来的一致。D3D9 一侧的 d3d10umd_d9shared::PlanOf
    * 用同一份字节判拒绝（D3D9SharedDesc_test.cpp 的布局类别 4 一例）。 */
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

      CHECK(sizeof(priv) == PAN_WDDM_SHARED_HEAD_BYTES + sizeof ds_block_d32_float);
      memset(priv, 0, sizeof(priv));
      memcpy(priv + PAN_WDDM_SHARED_HEAD_BYTES, ds_block_d32_float,
             sizeof ds_block_d32_float);
      memset(&plan, 0xCD, sizeof(plan));
      memset(&err, 0, sizeof(err));
      CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
      CHECK(plan.from_desc);
      CHECK(plan.route == D3D12_SHARED_ROUTE_SAME_PARAMS);
      CHECK(plan.alloc_size == 65536ull);
      CHECK(plan.heap.byte_size == 65536ull);
      CHECK(plan.heap.flags == 0xa6u);
      CHECK(plan.resource.type == PAN_WDDM_SHARED_RT_TEXTURE2D);
      CHECK(plan.resource.format == 40u);
      CHECK(plan.resource.width == 64u);
      CHECK(plan.resource.height == 64u);
      CHECK(plan.resource.flags == 0x12u);
      CHECK(plan.layout.layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
      CHECK(plan.layout.modifier == 0x0800000000000041ull);
      CHECK(plan.layout.image_size == 65536ull);
   }

   /* 头部非 0：类别 4 不写头部，原值是第一个非 0 字节的偏移。头部魔数在偏移 0。 */
   {
      struct pan_wddm_shared_head head;

      memset(&head, 0, sizeof(head));
      head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
      CHECK(pan_wddm_shared_priv_pack(&head, &desc, priv, sizeof(priv)) == 1);
      memset(&plan, 0xCD, sizeof(plan));
      memset(&err, 0, sizeof(err));
      CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 0);
      CHECK(err.field != NULL && strcmp(err.field, "pPrivateDriverData") == 0);
      CHECK(err.value == 0ull);
      CHECK(err.reason != NULL &&
            strcmp(err.reason,
                   "the head of a D3D12 rebuild description is not all zero") ==
               0);
      CHECK(err.hr == E_OUTOFMEMORY);
   }

   /* D3D12 核对的四条规则（第一处不合格即返回）。 */
   desc = make_rebuild_desc();
   desc.flags =
      PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE | PAN_WDDM_SHARED_DESC_F_CROSS_API;
   check_rebuild_rule(&in, &desc, "flags", 0x3u,
                      "a D3D12 rebuild layout carries no cross-API, head or "
                      "Vulkan export bit");

   desc = make_rebuild_desc();
   desc.row_pitch = 256;
   check_rebuild_rule(&in, &desc, "row_pitch", 256u,
                      "is not 0 for a D3D12 rebuild layout");

   desc = make_rebuild_desc();
   desc.modifier = 0x0100000000000001ull;
   check_rebuild_rule(&in, &desc, "modifier", 0x0100000000000001ull,
                      "is not linear or an ARM modifier");

   desc = make_rebuild_desc();
   desc.image_size = 131072;
   check_rebuild_rule(&in, &desc, "image_size", 131072u,
                      "is larger than the heap");

   /* 四种无类型格式（R32、R24G8、R32G8X24、R16 四族的母格式）：格式按资源标志取
    * 深度模板一侧的代表，计划成功。 */
   {
      static const uint32_t formats[] = { 39u, 44u, 19u, 53u };
      unsigned i;

      for (i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
         desc = make_rebuild_desc();
         desc.format = formats[i];
         CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv,
                                         sizeof(priv)) == 1);
         memset(&plan, 0xCD, sizeof(plan));
         memset(&err, 0, sizeof(err));
         CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
         CHECK(plan.route == D3D12_SHARED_ROUTE_SAME_PARAMS);
         CHECK(plan.resource.format == formats[i]);
      }
   }

   /* 一维、三维与多采样：与二维同一路线，资源类型、层数与采样数取描述块。一维
    * 64×1（层数 1）、三维 16×16×4、多采样 64×64 4 采样各一例。 */
   {
      static const struct {
         unsigned type;
         unsigned width;
         unsigned height;
         unsigned depth_or_array_size;
         unsigned sample_count;
         unsigned flags;
      } shapes[] = {
         { PAN_WDDM_SHARED_RT_TEXTURE1D, 64u, 1u, 1u, 1u,
           PAN_WDDM_SHARED_RF_SHADER_RESOURCE },
         { PAN_WDDM_SHARED_RT_TEXTURE3D, 16u, 16u, 4u, 1u,
           PAN_WDDM_SHARED_RF_SHADER_RESOURCE },
         { PAN_WDDM_SHARED_RT_TEXTURE2D, 64u, 64u, 1u, 4u,
           PAN_WDDM_SHARED_RF_RENDER_TARGET },
      };
      unsigned i;

      for (i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
         desc = make_rebuild_desc();
         desc.resource_type = shapes[i].type;
         desc.width = shapes[i].width;
         desc.height = shapes[i].height;
         desc.depth_or_array_size = shapes[i].depth_or_array_size;
         desc.sample_count = shapes[i].sample_count;
         desc.resource_flags = shapes[i].flags;
         desc.format = 28u; /* DXGI_FORMAT_R8G8B8A8_UNORM */
         desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
         CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv,
                                         sizeof(priv)) == 1);
         memset(&plan, 0xCD, sizeof(plan));
         memset(&err, 0, sizeof(err));
         CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
         CHECK(plan.route == D3D12_SHARED_ROUTE_SAME_PARAMS);
         CHECK(plan.resource.type == shapes[i].type);
         CHECK(plan.resource.sample_count == shapes[i].sample_count);
         CHECK(plan.resource.depth_or_array_size ==
               shapes[i].depth_or_array_size);
      }
   }

   /* 行主序的一维、三维与二维（开发板实测：ResourceType=2 Width=256 Flags=0x10
    * Layout=1，ResourceType=4 32x32x4 Flags=0x10 Layout=1；D12-SHR-RES:share-ds 的
    * share_tex_fmt r8 是 ResourceType=3 64x64 R8_UNORM Flags=0x10 Layout=1、修饰符
    * 0x0800000000000041）：同一路线，还原的布局是 ROW_MAJOR。二维这一例
    * 按"二维类别 4 没有行主序"拒绝。 */
   {
      static const struct {
         unsigned type;
         unsigned width;
         unsigned height;
         unsigned depth_or_array_size;
         unsigned format;
         uint64_t modifier;
      } row_major[] = {
         { PAN_WDDM_SHARED_RT_TEXTURE1D, 256u, 1u, 1u, 28u,
           PAN_WDDM_SHARED_MOD_LINEAR },
         { PAN_WDDM_SHARED_RT_TEXTURE3D, 32u, 32u, 4u, 28u,
           PAN_WDDM_SHARED_MOD_LINEAR },
         /* DXGI_FORMAT_R8_UNORM */
         { PAN_WDDM_SHARED_RT_TEXTURE2D, 64u, 64u, 1u, 61u,
           0x0800000000000041ull },
      };
      unsigned i;

      for (i = 0; i < sizeof(row_major) / sizeof(row_major[0]); i++) {
         desc = make_rebuild_desc();
         desc.resource_type = row_major[i].type;
         desc.width = row_major[i].width;
         desc.height = row_major[i].height;
         desc.depth_or_array_size = row_major[i].depth_or_array_size;
         desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
         desc.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE;
         desc.format = row_major[i].format;
         desc.modifier = row_major[i].modifier;
         CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv,
                                         sizeof(priv)) == 1);
         memset(&plan, 0xCD, sizeof(plan));
         memset(&err, 0, sizeof(err));
         CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
         CHECK(plan.route == D3D12_SHARED_ROUTE_SAME_PARAMS);
         CHECK(plan.resource.type == row_major[i].type);
         CHECK(plan.resource.layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR);
      }
   }

   /* 一维与三维只在类别 4 上打开：布局类别为线性、描述块带资源时按形状拒绝。 */
   {
      static const unsigned types[] = { PAN_WDDM_SHARED_RT_TEXTURE1D,
                                        PAN_WDDM_SHARED_RT_TEXTURE3D };
      unsigned i;

      for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
         desc = make_rebuild_desc();
         desc.resource_type = types[i];
         desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
         desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
         desc.row_pitch = 256;
         CHECK(pan_wddm_shared_priv_pack(&zero_head, &desc, priv,
                                         sizeof(priv)) == 1);
         memset(&plan, 0xCD, sizeof(plan));
         memset(&err, 0, sizeof(err));
         CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 0);
         CHECK(err.field != NULL && strcmp(err.field, "resource_type") == 0);
         CHECK(err.value == types[i]);
         CHECK(err.reason != NULL &&
               strcmp(err.reason, "only a D3D12 rebuild description block "
                                  "opens a 1D or 3D texture") == 0);
         CHECK(err.hr == E_OUTOFMEMORY);
      }
   }

   /* 未定取值：格式 UNKNOWN 在描述块的通用三节就拒绝。 */
   desc = make_rebuild_desc();
   desc.format = 0;
   check_rebuild_rule(&in, &desc, "format", 0u, "is DXGI_FORMAT_UNKNOWN");

   /* 类别不是 4 的深度模板描述块（颜色纹理的描述块把资源标志改为 0x12）：按形状
    * 拒绝，原因不再是旧的"不按布局共享"一句。 */
   {
      struct pan_wddm_shared_desc color = make_shared_desc();
      RKG_ALLOC_PRIV2 color_priv = make_alloc_priv(8388608ull);

      color.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
      color.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
      color.row_pitch = 256;
      color.resource_flags = 0x12u;
      CHECK(pan_wddm_shared_priv_pack(&zero_head, &color, priv,
                                      sizeof(priv)) == 1);
      in.alloc_priv = &color_priv;
      check_ds_rejected(&in);
      in.alloc_priv = &alloc_priv;
   }
}

/* 打开的拒绝码：运行时只把 E_OUTOFMEMORY 原样交回应用而不移除设备
 * （D3D12Core.dll 的 CDevice::ProcessDriverErrors 第 1 类），每条拒绝都回它。 */
static void
case_reject_code(void)
{
   struct d3d12_shared_error err;

   memset(&err, 0, sizeof(err));
   err.hr = E_INVALIDARG;
   d3d12_shared_reject(&err, "row_pitch", 320u, "test reason");
   CHECK(err.hr == E_OUTOFMEMORY);
   CHECK(err.value == 320u);
   CHECK(strcmp(err.field, "row_pitch") == 0);
   d3d12_shared_reject(NULL, "row_pitch", 0u, "no error object");
}

/* ---- 六、开发板事实第 1 条 ----------------------------------------------- */

static void
case_board_fact_1(void)
{
   /* 事实第 1 条：父进程带 D3D12_HEAP_FLAG_SHARED 的默认堆在 DDI 上是
    * heap desc ByteSize=262144 Alignment=65536 MemoryPool=0 CPUPageProperty=0
    * Flags=0x26 CreationNodeMask=1 VisibleNodeMask=1，资源 desc
    * ResourceType=1 Width=262144 Flags=0x90 Layout=1。堆与资源描述原样输入。 */
   D3D12DDIARG_CREATEHEAP_0001 heap;
   D3D12DDIARG_CREATERESOURCE_0109 res;
   struct pan_wddm_shared_desc desc;
   struct d3d12_shared_layout_facts facts;
   struct pan_wddm_shared_head head;
   RKG_ALLOC_PRIV2 alloc_priv = make_alloc_priv(262144ull);
   unsigned char priv[PAN_WDDM_SHARED_PRIV_BYTES];
   struct d3d12_shared_open_input in;
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;
   const char *field = NULL;
   const char *why = NULL;

   heap = make_heap(262144, 0x26u, D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
   heap.Alignment = 65536;
   heap.MemoryPool = D3D12DDI_MEMORY_POOL_L0;

   memset(&res, 0, sizeof(res));
   res.ResourceType = D3D12DDI_RT_BUFFER;
   res.Width = 262144;
   res.Height = 1;
   res.DepthOrArraySize = 1;
   res.MipLevels = 1;
   res.SampleDesc.Count = 1;
   res.Layout = D3D12DDI_TL_ROW_MAJOR;
   res.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(0x90u);

   desc = make_shared_desc();
   desc.heap_byte_size = heap.ByteSize;
   desc.heap_alignment = heap.Alignment;
   desc.heap_memory_pool = (unsigned)heap.MemoryPool;
   desc.heap_cpu_page_property = (unsigned)heap.CPUPageProperty;
   desc.heap_flags = (unsigned)heap.Flags;
   desc.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   desc.format = 0;
   desc.width = (uint32_t)res.Width;
   desc.buffer_byte_size = res.Width;
   desc.height = res.Height;
   desc.depth_or_array_size = res.DepthOrArraySize;
   desc.mip_levels = res.MipLevels;
   desc.sample_count = res.SampleDesc.Count;
   desc.layout = (unsigned)res.Layout;
   desc.resource_flags = (unsigned)res.Flags;
   desc.plane_count = 0;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   desc.modifier = 0;
   desc.image_size = 0;
   desc.row_pitch = 0;
   desc.slice_pitch = 0;
   desc.plane1_offset = 0;

   CHECK(pan_wddm_shared_desc_check(&desc, sizeof(desc), 262144ull, &field,
                                    NULL, &why) == 1);
   CHECK(field == NULL);

   /* 缓冲没有内核口径的表面描述：头部写不出来，56 字节全 0。 */
   facts = make_facts(PAN_WDDM_SHARED_MOD_LINEAR, 0, 0, 0, 0,
                      PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(d3d12_shared_head_plan(&heap, &res, &facts, &head) == 0);
   CHECK(head.magic == 0);

   /* 整段私有数据交给打开方：堆与缓冲都还原。 */
   memset(&head, 0, sizeof(head));
   CHECK(pan_wddm_shared_priv_pack(&head, &desc, priv, sizeof(priv)) == 1);
   memset(&in, 0, sizeof(in));
   in.num_allocations = 1;
   in.allocation_info_present = true;
   in.first_allocation = 0x40000741ull;
   in.priv = priv;
   in.priv_size = sizeof(priv);
   in.alloc_priv = &alloc_priv;
   in.alloc_priv_size = sizeof(alloc_priv);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.from_desc);
   CHECK(plan.resource.type == PAN_WDDM_SHARED_RT_BUFFER);
   CHECK(plan.resource.width == 262144);
   CHECK(plan.resource.flags == 0x90u);
   CHECK(plan.heap.byte_size == 262144);
   CHECK(plan.heap.alignment == 65536);
   CHECK(plan.heap.memory_pool == PAN_WDDM_SHARED_MEMORY_POOL_L0);
}

/* 开发板实测的另两份描述块经打开计划还原：
 *   - D3D12 提交纹理：隐含堆 Flags=0xa6（带 0115_IMPLICIT 0x80）、ByteSize=327680，
 *     256x256 R8G8B8A8_UNORM、资源 Flags=0x11、线性单 mip、行距 1024、布局总长
 *     262144，desc_flags=0x5，分配 327680 字节；
 *   - PanVK 导出的 256 KiB 非专用内存：堆 Flags=0x26、带覆盖整个堆的缓冲
 *     （Width=262144、Flags=0x90、ROW_MAJOR）、desc_flags=0x1、reserved 第 0 位是
 *     PanVK 的导出标记，分配 262144 字节、分配私有标志 0x0。 */
static void
case_board_panvk_export_and_implicit(void)
{
   RKG_ALLOC_PRIV2 alloc_priv;
   unsigned char priv[PAN_WDDM_SHARED_PRIV_BYTES];
   struct pan_wddm_shared_desc desc;
   struct d3d12_shared_open_input in;
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;

   desc = make_shared_desc();
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   desc.heap_byte_size = 327680;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_flags = 0xa6u;
   desc.format = 28u;
   desc.width = 256;
   desc.height = 256;
   desc.resource_flags = 0x11u;
   desc.image_size = 262144;
   desc.row_pitch = 1024;
   alloc_priv = make_alloc_priv(327680ull);
   CHECK(pan_wddm_shared_priv_pack(NULL, &desc, priv, sizeof(priv)) == 1);
   memset(&in, 0, sizeof(in));
   in.num_allocations = 1;
   in.allocation_info_present = true;
   in.first_allocation = 0x40000741ull;
   in.priv = priv;
   in.priv_size = sizeof(priv);
   in.alloc_priv = &alloc_priv;
   in.alloc_priv_size = sizeof(alloc_priv);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.has_resource);
   CHECK(plan.heap.flags == 0xa6u);
   CHECK(plan.resource.type == PAN_WDDM_SHARED_RT_TEXTURE2D);
   CHECK(plan.resource.flags == 0x11u);
   CHECK(plan.route == D3D12_SHARED_ROUTE_EXPLICIT_LINEAR);

   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = (uint16_t)sizeof(desc);
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
   desc.heap_byte_size = 262144;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = 0x26u;
   desc.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   desc.width = 262144;
   desc.buffer_byte_size = 262144;
   desc.height = 1;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.resource_flags = 0x90u;
   desc.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   alloc_priv = make_alloc_priv(262144ull);
   CHECK(pan_wddm_shared_priv_pack(NULL, &desc, priv, sizeof(priv)) == 1);
   in.alloc_priv = &alloc_priv;
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.from_desc);
   CHECK(plan.has_resource);
   CHECK(plan.heap.flags == 0x26u);
   CHECK(plan.heap.byte_size == 262144);
   CHECK(plan.resource.type == PAN_WDDM_SHARED_RT_BUFFER);
   CHECK(plan.resource.width == 262144);
   CHECK(plan.resource.flags == 0x90u);
   CHECK(plan.alloc_size == 262144);

   /* 只有堆的描述块（flags 只带 VK_EXPORT、heap_flags=0）：计划合格但不带资源，
    * 打开入口在运行时给了资源私有内存时据此拒绝（d3d12_shared_test 核那一条）。 */
   memset(&desc.resource_type, 0,
          sizeof(desc) - offsetof(struct pan_wddm_shared_desc, resource_type));
   desc.flags = PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   desc.heap_flags = 0;
   CHECK(pan_wddm_shared_priv_pack(NULL, &desc, priv, sizeof(priv)) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(!plan.has_resource);
}

/* 跨适配器堆的分配私有数据：按内核驱动 GetStandardAllocationDriverData 的同一
 * 判定与同一填法（stdalloc.h 的 RkgStdPlan 与 RkgStdFillPriv）造出 88 字节。
 * 入参是 dxgkrnl 交给内核驱动的 GDI 表面描述。判定不受理时回 0。 */
static int
make_std_priv(uint32_t width, uint32_t height, uint32_t format,
              uint32_t gdi_type, RKG_STD_ALLOC_PRIV *out)
{
   RKG_STD_IN in;
   RKG_STD_PLAN p;

   memset(&in, 0, sizeof(in));
   in.StdType = RKG_STD_TYPE_GDI;
   in.Width = width;
   in.Height = height;
   in.Format = format;
   in.GdiType = gdi_type;
   in.Bpp = format == 21u ? 4u : 0u; /* D3DDDIFMT_A8R8G8B8 */
   memset(out, 0, sizeof(*out));
   if (RkgStdPlan(&in, &p) != 1 || p.Result != RKG_STD_OK)
      return 0;
   RkgStdFillPriv(&in, &p, out);
   return 1;
}

/* 8. 跨适配器堆（OpenExistingHeapFromAddress 与自动面包屑缓冲）：资源级私有数据
 *    0 字节，第一项分配私有数据是内核驱动在标准分配查询里写的 88 字节。
 *    开发板实测输入：bytes=65536，内核收到 type 4 65536x1 fmt 0 gdi type 7。 */
static void
case_open_xa_heap(void)
{
   struct d3d12_shared_open_input in;
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;
   RKG_STD_ALLOC_PRIV std;
   RKG_STD_ALLOC_PRIV bad;
   unsigned char zero_priv[4] = {0};

   CHECK(sizeof(RKG_STD_ALLOC_PRIV) == 88u);
   CHECK(make_std_priv(65536u, 1u, 0u, 7u, &std) == 1);
   /* 内核驱动的回答：行距 = 大小 = 宽，GPU 侧不经缓存。 */
   CHECK(std.Pitch == 65536u);
   CHECK(std.Priv2.Size == 65536u);
   CHECK(std.Priv2.Base.Flags == RKG_ALLOC_PRIV_F_UNCACHED);

   memset(&in, 0, sizeof(in));
   in.num_allocations = 1;
   in.allocation_info_present = true;
   in.first_allocation = 0x40000740ull;
   in.priv = NULL;
   in.priv_size = 0;
   in.alloc_priv = &std;
   in.alloc_priv_size = sizeof(std);

   memset(&plan, 0xCD, sizeof(plan));
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.xa_heap);
   CHECK(!plan.from_desc);
   CHECK(plan.has_resource);
   CHECK(strcmp(d3d12_shared_open_source_name(&plan), "cross-adapter heap") ==
         0);
   CHECK(plan.alloc_size == 65536u);
   CHECK(plan.heap.byte_size == 65536u);
   CHECK(plan.heap.alignment == 65536u);
   CHECK(plan.heap.memory_pool == (unsigned)D3D12DDI_MEMORY_POOL_L0);
   CHECK(plan.heap.cpu_page_property ==
         (unsigned)D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
   CHECK(plan.heap.flags == (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS);
   CHECK(plan.resource.type == (unsigned)D3D12DDI_RT_BUFFER);
   CHECK(plan.resource.width == 65536u);
   CHECK(plan.resource.height == 1u);
   CHECK(plan.resource.layout == (unsigned)D3D12DDI_TL_ROW_MAJOR);
   CHECK(plan.resource.flags ==
         (unsigned)D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER);
   CHECK(plan.head.magic == 0u);

   /* 资源级私有数据指针非空、长度 0：同一结果。 */
   in.priv = zero_priv;
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1 && plan.xa_heap);

   /* 系统保留的子类型 8（CPU 可见的跨适配器）按同一族受理。 */
   CHECK(make_std_priv(65536u, 1u, 0u, 8u, &bad) == 1);
   in.alloc_priv = &bad;
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1 && plan.xa_heap);

   /* 最小的尺寸：4 KiB 的一页。 */
   CHECK(make_std_priv(4096u, 1u, 0u, 7u, &bad) == 1);
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.heap.byte_size == 4096u && plan.resource.width == 4096u);

   /* 普通 GDI 表面（子类型 1、1920×1080、A8R8G8B8）不是跨适配器堆。 */
   CHECK(make_std_priv(1920u, 1080u, 21u, 1u, &bad) == 1);
   check_rejected(&in, "RKG_STD_ALLOC_PRIV.GdiType",
                  "not a cross-adapter GDI surface");

   /* 带格式的跨适配器表面（子类型 7、64×64、A8R8G8B8）不是堆。 */
   CHECK(make_std_priv(64u, 64u, 21u, 7u, &bad) == 1);
   check_rejected(&in, "RKG_STD_ALLOC_PRIV.Format", "is not a heap");

   /* 逐字段改坏开发板实测的那一份。 */
   bad = std;
   bad.Height = 2u;
   check_rejected(&in, "RKG_STD_ALLOC_PRIV.Height", "by 1 row");
   bad = std;
   bad.Pitch = 65536u + 128u;
   check_rejected(&in, "RKG_STD_ALLOC_PRIV.Width", "Pitch");
   bad = std;
   bad.Width = 65536u + 64u;
   check_rejected(&in, "RKG_STD_ALLOC_PRIV.Width", "multiple of 4 KiB");
   bad = std;
   bad.Priv2.Size = 131072u;
   check_rejected(&in, "RKG_STD_ALLOC_PRIV.Width", "RKG_ALLOC_PRIV2.Size");
   bad = std;
   bad.Priv2.Base.Flags |= RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE;
   check_rejected(&in, "RKG_ALLOC_PRIV2.Flags", "CPU visible");

   /* 不是标准分配的格式：照原有第 2 条拒绝。标准分配魔数不对、长度 87、长度 48 的
    * 普通 RKG_ALLOC_PRIV2。 */
   bad = std;
   bad.StdMagic = 0u;
   check_rejected(&in, "pPrivateDriverData", "shorter than the 56-byte head");
   in.alloc_priv = &std;
   in.alloc_priv_size = sizeof(std) - 1u;
   check_rejected(&in, "pPrivateDriverData", "shorter than the 56-byte head");
   in.alloc_priv_size = sizeof(RKG_ALLOC_PRIV2);
   check_rejected(&in, "pPrivateDriverData", "shorter than the 56-byte head");

   /* 资源级私有数据非 0 时不看标准分配：56 字节的头部走头部一路（这份头部
    * 1920×1080 放不进 65536 字节，按表面拒绝），不是跨适配器堆。 */
   {
      struct pan_wddm_shared_head head = make_board_head();

      in.alloc_priv = &std;
      in.alloc_priv_size = sizeof(std);
      in.priv = &head;
      in.priv_size = sizeof(head);
      memset(&plan, 0, sizeof(plan));
      CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 0);
      CHECK(!plan.xa_heap);
      CHECK(err.field != NULL && strcmp(err.field, "surface") == 0);
   }

   /* NumAllocations 为 2 时先于跨适配器堆的判定拒绝。 */
   in.priv = NULL;
   in.priv_size = 0;
   in.num_allocations = 2;
   check_rejected(&in, "NumAllocations", "exactly one allocation");
}

/* 9. 跨适配器堆的 131072 字节来源：开发板实测 11_0 下三种已有内存都通过的那一档。
 *    内核标准分配行 type 4 131072x1 fmt 0 gdi type 7；用户态驱动的打开行
 *    ByteSize=131072 Flags=0x00000004 MemoryPool=0 CPUPageProperty=2，资源级
 *    私有数据 0 字节、分配私有数据 88 字节。 */
static void
case_open_xa_heap_131072(void)
{
   struct d3d12_shared_open_input in;
   struct d3d12_shared_open_plan plan;
   struct d3d12_shared_error err;
   RKG_STD_ALLOC_PRIV std;
   RKG_STD_ALLOC_PRIV bad;
   unsigned char zero_priv[4] = {0};

   CHECK(sizeof(RKG_STD_ALLOC_PRIV) == 88u);
   CHECK(make_std_priv(131072u, 1u, 0u, 7u, &std) == 1);
   /* 内核驱动按 GDI 表面受理并写出的原始字段。行距 = 宽 = 大小，GPU 侧不经
    * 缓存（私有标志 0x4）；高 1、格式 UNKNOWN。 */
   CHECK(std.StdType == RKG_STD_TYPE_GDI);
   CHECK(std.GdiType == RKG_STD_GDI_XA);
   CHECK(std.Width == 131072u);
   CHECK(std.Height == 1u);
   CHECK(std.Format == 0u);
   CHECK(std.Pitch == 131072u);
   CHECK(std.Priv2.Size == 131072u);
   CHECK(std.Priv2.Alignment == 0u);
   CHECK(std.Priv2.Base.Flags == RKG_ALLOC_PRIV_F_UNCACHED);
   CHECK(std.Priv2.Base.Flags == 0x4u);

   memset(&in, 0, sizeof(in));
   in.num_allocations = 1;
   in.allocation_info_present = true;
   in.first_allocation = 0x800010c0ull;
   in.priv = NULL;
   in.priv_size = 0;
   in.alloc_priv = &std;
   in.alloc_priv_size = sizeof(std);

   memset(&plan, 0xCD, sizeof(plan));
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1);
   CHECK(plan.xa_heap);
   CHECK(!plan.from_desc);
   CHECK(plan.has_resource);
   CHECK(plan.alloc_size == 131072u);
   CHECK(plan.heap.byte_size == 131072u);
   CHECK(plan.heap.alignment == 65536u);
   CHECK(plan.heap.memory_pool == (unsigned)D3D12DDI_MEMORY_POOL_L0);
   CHECK(plan.heap.cpu_page_property ==
         (unsigned)D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);
   /* 只放缓冲：堆标志只有 BUFFERS，没有 NON_RT_DS_TEXTURES、RT_DS_TEXTURES、
    * COHERENT_SYSTEMWIDE 与其他位。 */
   CHECK(plan.heap.flags == (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS);
   CHECK(plan.heap.flags == 0x4u);
   CHECK(plan.resource.type == (unsigned)D3D12DDI_RT_BUFFER);
   CHECK(plan.resource.width == 131072u);
   CHECK(plan.resource.height == 1u);
   CHECK(plan.resource.depth_or_array_size == 1u);
   CHECK(plan.resource.mip_levels == 1u);
   CHECK(plan.resource.format == 0u);
   CHECK(plan.resource.layout == (unsigned)D3D12DDI_TL_ROW_MAJOR);
   CHECK(plan.resource.flags ==
         (unsigned)D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER);
   CHECK(plan.layout.image_size == 131072u);
   CHECK(plan.route == D3D12_SHARED_ROUTE_EXPLICIT_LINEAR);
   CHECK(plan.head.magic == 0u);

   /* 资源级私有数据指针非空、长度 0：同一结果。 */
   in.priv = zero_priv;
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 1 && plan.xa_heap);

   /* CPUPageProperty 为 NOT_AVAILABLE 的分配，内核在私有数据里写
    * RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE。跨适配器堆是应用的系统内存，必须 CPU
    * 可见：打开按字段与取值拒绝。 */
   bad = std;
   bad.Priv2.Base.Flags |= RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE;
   in.priv = NULL;
   in.priv_size = 0;
   in.alloc_priv = &bad;
   in.alloc_priv_size = sizeof(bad);
   memset(&plan, 0xCD, sizeof(plan));
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_shared_open_plan(&in, &plan, &err) == 0);
   CHECK(!plan.xa_heap);
   CHECK(err.field != NULL && strcmp(err.field, "RKG_ALLOC_PRIV2.Flags") == 0);
   CHECK(err.value ==
         (unsigned long long)(RKG_ALLOC_PRIV_F_UNCACHED |
                              RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE));
   CHECK(err.reason != NULL && strstr(err.reason, "CPU visible") != NULL);
   /* 打开的拒绝一律回 E_OUTOFMEMORY。 */
   CHECK(err.hr == E_OUTOFMEMORY);
}

/* 内核模式驱动接口层写运行时私有数据时自己按 DXGI 格式求块几何
 * （pan_wddm_shared_dxgi_block_geometry），口径必须与本前端的资源代表
 * （d3d12_texture_rules_block_geometry，不带深度模板标志）相同：逐个 DXGI 取值
 * 比块宽、块高与每块字节。kmod 回答"未知"的取值跳过并计数，其中前端答得出
 * 字节数的逐个写出（视频格式等），便于核对它们不会由 PanVK 导出写进描述块。 */
static void
case_kmod_block_geometry(void)
{
   unsigned compared = 0, skipped = 0;

   for (uint32_t f = 0; f < 256; f++) {
      struct pan_wddm_shared_dxgi_block k;
      struct d3d12_texture_rules_block fe;
      const int known = pan_wddm_shared_dxgi_block_geometry(f, &k);

      d3d12_texture_rules_block_geometry((DXGI_FORMAT)f, false, &fe);
      if (!known) {
         skipped++;
         if (fe.bytes != 0)
            printf("kmod block geometry unknown, front end %ux%u %u bytes: "
                   "format %u\n", fe.width, fe.height, fe.bytes, (unsigned)f);
         continue;
      }
      compared++;
      if (k.width != fe.width || k.height != fe.height || k.bytes != fe.bytes) {
         fprintf(stderr, "FAIL format %u: kmod %ux%u %u bytes, front end %ux%u "
                 "%u bytes\n", (unsigned)f, k.width, k.height, k.bytes,
                 fe.width, fe.height, fe.bytes);
         fails++;
      }
   }
   printf("kmod block geometry: %u format(s) compared, %u unknown skipped\n",
          compared, skipped);
}

int
main(void)
{
   case_bind_flags();
   case_bind_flags_channel();
   case_format_tier();
   case_head_plan();
   case_d3d11_shape();
   case_open_head();
   case_open_desc();
   case_open_desc_afbc_routes();
   case_open_desc_depth_stencil();
   case_open_desc_rebuild();
   case_reject_code();
   case_board_fact_1();
   case_board_panvk_export_and_implicit();
   case_open_xa_heap();
   case_open_xa_heap_131072();
   case_kmod_block_geometry();

   printf("d3d12_shared_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
