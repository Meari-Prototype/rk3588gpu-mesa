/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 运行时私有数据（pan_wddm_rt_priv.h）的纯逻辑单测（meson test，仅 x64 host）。
 *
 * 覆盖：
 *   1. 打包：本驱动导出的三种分配各打一份——非专用的 256 KiB 默认堆内存（开发板
 *      实测 vk_export_to_d3d12 的分配大小 262144）、专用于 64x64 BC1 图像的
 *      4096 字节分配（开发板实测 vk_export_image_to_d3d12 的 bc1_unorm）、CPU
 *      可见的上传堆内存——逐字段核三块的长度、类型、堆与资源的 API 取值和两个
 *      内部标志。
 *   1a. 资源块 Alignment 的小资源判定：开发板实测 x_d3d12_mips_layers 的
 *      256x256 七级与 64x64 四层两项、第 0 级正好 64 KiB 与多 1 像素的边界、
 *      块压缩格式按块计、ROW_MAJOR 布局与块几何"未知"的格式；块几何函数的代表
 *      取值与"未知"的各类。
 *   2. 按 D3D12 运行时的读法（下面的 rt_reader，照 CDevice::QueryAndOpenSharedResource
 *      与 CDevice::OpenResourceAndHeapImpl 的判定次序写）读回：堆块存在、按资源块
 *      的内部标志打开成堆或资源，资源描述与打包时相同；没有运行时私有数据时落到
 *      "旧式二维纹理"一支（开发板上 OpenSharedHandle(ID3D12Heap) 回 E_NOINTERFACE
 *      的原因）。
 *   3. 取键控互斥：开发板实测的三份 D3D11 运行时私有数据原文（带键控互斥的 KMT
 *      纹理、不带键控互斥的 KMT 纹理、带键控互斥的 NT 纹理）、D3D9Ex 的 88 字节
 *      原文、本驱动打包的 280 字节；以及长度为 0 的块、长度越界的块、标了键控互斥
 *      而句柄为 0、不足 8 字节与空指针。
 *   4. 与 D3D12 自建对象的原文比对（pan_wddm_rt_priv_compare，规则在头文件）：遍历
 *      样本库 pan_wddm_rt_priv_samples.h（开发板 ARM64 与 x64 进程里 D3D12 自建的
 *      堆、提交缓冲与提交纹理各 280 字节），每行比对一致、比的个数合乎该类（缓冲类
 *      40、纹理类 39），每行"有意不同"的偏移逐项核本驱动的值、原文确实不同；同一
 *      运行时同一对象两个进程之间不同的双字都在不比的范围里；版本表的每一行都有
 *      缓冲类与纹理类两类比对一致的样本（版本门槛）。反例：改一个要比的双字比出
 *      不同（偏移与两边的值）、改不比的或有意不同的双字仍一致；长度 279、缺堆块头
 *      或资源块头、描述块带 VK_EXPORT、带渲染目标或多重采样的纹理、不带资源与空
 *      指针不可比。
 *   5. 版本的三档（开发板 ARM64X 10.0.26100.9457 核实；修订号差 1、开发板 x86
 *      9278 与电脑上的 9818 同族，ref 指 ARM64X 那一行；Agility 1.620.2.0、不同
 *      生成号 26200、0 与 ms/ls 对调表外）与精确匹配的原有断言；打开形态的核对
 *      （Vulkan 导出的纹理或整块内存、运行时没交资源私有内存）。
 * 文档：VK-DEV-W32X
 */
// 文档：VK-DEV-W32X

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_wddm_rt_priv.h"
#include "pan_wddm_rt_priv_samples.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- D3D12 运行时的读法 ---------------------------------------------------- */

enum rt_open_kind {
   RT_OPEN_LEGACY_TEXTURE = 0, /* 没有堆块：按旧式或 D3D11 描述建二维纹理 */
   RT_OPEN_HEAP = 1,
   RT_OPEN_RESOURCE = 2,
};

struct rt_read {
   enum rt_open_kind kind;
   uint32_t legacy_type;  /* 拷到偏移 0 的那一块的类型（旧式记 0） */
   unsigned char sk[PAN_WDDM_RT_PRIV_BYTES]; /* SKernelOwnedData */
};

/* 照 QueryAndOpenSharedResource 的分块拷贝：类型 4 且长度不小于 0x68 拷 0x68 到 0；
 * 类型 6、子类型 0 且长度不小于 0x48 拷 0x48 到 0x68；类型 6 的其余情形拷 0x68
 * 到 0xB0；其余类型且长度不小于 0x38 拷 0x38 到 0、类型记 0。剩余不足 8 字节停。
 * 运行时不核块长度是否越界、为 0；这里遇到这两种情形停（单测不输入它们）。
 * 再照 OpenResourceAndHeapImpl：堆块的长度非 0 时按堆块打开，资源块内部标志第 1
 * 位决定交回堆还是资源 */
static void
rt_reader(const void *data, uint32_t size, struct rt_read *out)
{
   const unsigned char *p = (const unsigned char *)data;
   uint32_t off = 0;

   memset(out, 0, sizeof(*out));
   while (p != NULL && size - off >= 8) {
      const uint32_t len = pan_wddm_rt_get32(p + off, 0);
      const uint32_t type = pan_wddm_rt_get32(p + off, 4);

      if (len < 8 || len > size - off)
         break;
      if (type == 4 && len >= 0x68) {
         memcpy(out->sk, p + off, 0x68);
         out->legacy_type = 4;
      } else if (type == 6 && len >= 0xC &&
                 pan_wddm_rt_get32(p + off, 8) == 0 && len >= 0x48) {
         memcpy(out->sk + 0x68, p + off, 0x48);
      } else if (type == 6 && len >= 0xC) {
         memcpy(out->sk + 0xB0, p + off, len < 0x68 ? len : 0x68);
      } else if (len >= 0x38) {
         memcpy(out->sk, p + off, 0x38);
         out->legacy_type = 0;
      }
      off += len;
   }

   if (pan_wddm_rt_get32(out->sk, 0x68) == 0)
      out->kind = RT_OPEN_LEGACY_TEXTURE;
   else if (pan_wddm_rt_get32(out->sk, 0x110) &
            PAN_WDDM_RT_RES_INTERNAL_OPEN_AS_HEAP)
      out->kind = RT_OPEN_HEAP;
   else
      out->kind = RT_OPEN_RESOURCE;
}

static uint64_t
get64(const unsigned char *p, uint32_t off)
{
   uint64_t v;

   memcpy(&v, p + off, sizeof(v));
   return v;
}

static uint16_t
get16(const unsigned char *p, uint32_t off)
{
   uint16_t v;

   memcpy(&v, p + off, sizeof(v));
   return v;
}

/* ---- 描述块 ---------------------------------------------------------------- */

static void
desc_base(struct pan_wddm_shared_desc *d, uint64_t size, uint32_t cpu_page,
          uint32_t heap_flags)
{
   memset(d, 0, sizeof(*d));
   d->magic = PAN_WDDM_SHARED_DESC_MAGIC;
   d->version = PAN_WDDM_SHARED_DESC_VERSION;
   d->size = (uint16_t)sizeof(*d);
   d->heap_byte_size = size;
   d->heap_alignment = 65536;
   d->heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   d->heap_cpu_page_property = cpu_page;
   d->heap_flags = heap_flags;
}

/* 非专用内存：覆盖整个堆的缓冲，资源标志 0x90（SHADER_RESOURCE | UNORDERED_ACCESS） */
static void
desc_buffer(struct pan_wddm_shared_desc *d, uint64_t size, uint32_t cpu_page,
            uint32_t heap_flags)
{
   desc_base(d, size, cpu_page, heap_flags);
   d->flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
              PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   d->resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   d->width = pan_wddm_shared_buffer_width(size);
   d->buffer_byte_size = size;
   d->height = 1;
   d->depth_or_array_size = 1;
   d->mip_levels = 1;
   d->sample_count = 1;
   d->layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   d->resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                       PAN_WDDM_SHARED_RF_UNORDERED_ACCESS;
   d->plane_count = 1;
}

/* ---- 1、2. 打包与运行时的读法 ---------------------------------------------- */

static void
test_pack_heap(void)
{
   struct pan_wddm_shared_desc d;
   unsigned char rt[PAN_WDDM_RT_PRIV_BYTES];
   struct rt_read r;

   /* 开发板实测：vk_export_to_d3d12 的分配 262144 字节，默认堆 0x26 */
   desc_buffer(&d, 262144, PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
               PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL);
   CHECK(pan_wddm_shared_desc_check(&d, sizeof(d), 262144, NULL, NULL, NULL));
   CHECK(!pan_wddm_rt_priv_desc_is_texture(&d));

   CHECK(!pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt) - 1));
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));

   /* 三块的长度与类型 */
   CHECK(pan_wddm_rt_get32(rt, 0x00) == 0x68 && pan_wddm_rt_get32(rt, 0x04) == 0);
   /* 0x28 为 1、0x30 为 0（开发板实测 D3D12 自建的共享对象都是这两个值） */
   CHECK(pan_wddm_rt_get32(rt, 0x28) == 1 && pan_wddm_rt_get32(rt, 0x30) == 0);
   CHECK(pan_wddm_rt_get32(rt, 0x1C) == 0); /* 不带键控互斥 */
   CHECK(pan_wddm_rt_get32(rt, 0x68) == 0x48 && pan_wddm_rt_get32(rt, 0x6C) == 6 &&
         pan_wddm_rt_get32(rt, 0x70) == 0);
   CHECK(pan_wddm_rt_get32(rt, 0xB0) == 0x68 && pan_wddm_rt_get32(rt, 0xB4) == 6 &&
         pan_wddm_rt_get32(rt, 0xB8) == 1);

   /* 堆：SizeInBytes、默认堆、节点掩码 1、对齐 65536、只带 SHARED、内部标志 0 */
   CHECK(get64(rt, 0x78) == 262144);
   CHECK(pan_wddm_rt_get32(rt, 0x80) == PAN_WDDM_RT_HEAP_TYPE_DEFAULT);
   CHECK(pan_wddm_rt_get32(rt, 0x84) == PAN_WDDM_RT_CPU_PAGE_UNKNOWN);
   CHECK(pan_wddm_rt_get32(rt, 0x88) == PAN_WDDM_RT_POOL_UNKNOWN);
   CHECK(pan_wddm_rt_get32(rt, 0x8C) == 1 && pan_wddm_rt_get32(rt, 0x90) == 1);
   CHECK(get64(rt, 0x98) == 65536);
   CHECK(pan_wddm_rt_get32(rt, 0xA0) == PAN_WDDM_RT_HEAP_FLAG_SHARED);
   CHECK(pan_wddm_rt_get32(rt, 0xA8) == 0);

   /* 资源：覆盖整个堆的缓冲、ROW_MAJOR、资源标志 0（与 OpenExistingHeapFromAddressImpl
    * 的缓冲相同）、按堆打开 */
   CHECK(pan_wddm_rt_get32(rt, 0xC0) == PAN_WDDM_RT_DIMENSION_BUFFER);
   CHECK(get64(rt, 0xC8) == 65536);
   CHECK(get64(rt, 0xD0) == 262144);
   CHECK(pan_wddm_rt_get32(rt, 0xD8) == 1);
   CHECK(get16(rt, 0xDC) == 1 && get16(rt, 0xDE) == 1);
   CHECK(pan_wddm_rt_get32(rt, 0xE0) == 0); /* DXGI_FORMAT_UNKNOWN */
   CHECK(pan_wddm_rt_get32(rt, 0xE4) == 1 && pan_wddm_rt_get32(rt, 0xE8) == 0);
   CHECK(pan_wddm_rt_get32(rt, 0xEC) == PAN_WDDM_RT_LAYOUT_ROW_MAJOR);
   CHECK(pan_wddm_rt_get32(rt, 0xF0) == 0);
   CHECK(pan_wddm_rt_get32(rt, 0x110) == PAN_WDDM_RT_RES_INTERNAL_OPEN_AS_HEAP);
   /* 非纹理时旧式描述块是类型 0，不写 D3D11 描述 */
   CHECK(pan_wddm_rt_get32(rt, 0x38) == 0 && pan_wddm_rt_get32(rt, 0x3C) == 0);

   rt_reader(rt, sizeof(rt), &r);
   CHECK(r.kind == RT_OPEN_HEAP);
   CHECK(r.legacy_type == 0);
   CHECK(memcmp(r.sk + 0x68, rt + 0x68, 0x48) == 0);
   CHECK(memcmp(r.sk + 0xB0, rt + 0xB0, 0x68) == 0);

   /* 没有运行时私有数据（导出不带这份数据，开发板实测 rt_priv_bytes=0）：运行时落到
    * 旧式二维纹理，OpenSharedHandle(ID3D12Heap) 的 QueryInterface 回 E_NOINTERFACE */
   rt_reader(NULL, 0, &r);
   CHECK(r.kind == RT_OPEN_LEGACY_TEXTURE);

   /* 描述块没有资源（只建堆的描述块）：不写（D3D12 用户态驱动按"描述块不带资源"
    * 拒绝，写了也打不开） */
   desc_base(&d, 262144, PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
             PAN_WDDM_SHARED_HEAP_FLAG_NON_RT_DS_TEXTURES |
                PAN_WDDM_SHARED_HEAP_FLAG_RT_DS_TEXTURES);
   CHECK(!pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));

   /* 不允许缓冲与非渲染目标纹理的堆：API 堆标志带两个"不允许"位；内部堆标志与
    * 0x28 不随堆标志变（开发板实测 D3D12 自建的堆不论堆标志都写 0x28 = 1，内部
    * 堆标志也不按"不允许"位换算） */
   desc_buffer(&d, 262144, PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
               PAN_WDDM_SHARED_HEAP_FLAG_RT_DS_TEXTURES);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(pan_wddm_rt_get32(rt, 0xA0) ==
         (PAN_WDDM_RT_HEAP_FLAG_SHARED | PAN_WDDM_RT_HEAP_FLAG_DENY_BUFFERS |
          PAN_WDDM_RT_HEAP_FLAG_DENY_NON_RT_DS_TEXTURES));
   CHECK(pan_wddm_rt_get32(rt, 0xA8) == 0);
   CHECK(pan_wddm_rt_get32(rt, 0x28) == 1);
   rt_reader(rt, sizeof(rt), &r);
   CHECK(r.kind == RT_OPEN_HEAP);

   /* 4 GiB + 64 KiB 的导出（4295032832 字节，按导出大小的算式）：描述块带覆盖整个
    * 堆的缓冲，width 记 0xFFFFFFFF、buffer_byte_size 记真实大小，核对通过；运行时
    * 私有数据照写，堆块与资源块的字节数都是 4295032832。 */
   desc_buffer(&d, 4295032832ull, PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
               PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL);
   CHECK(d.width == 0xFFFFFFFFu);
   CHECK(pan_wddm_shared_desc_check(&d, sizeof(d), 4295032832ull, NULL, NULL,
                                    NULL));
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(get64(rt, 0x78) == 4295032832ull);
   CHECK(get64(rt, 0xD0) == 4295032832ull);
   CHECK(pan_wddm_rt_get32(rt, 0xA0) == PAN_WDDM_RT_HEAP_FLAG_SHARED);
   rt_reader(rt, sizeof(rt), &r);
   CHECK(r.kind == RT_OPEN_HEAP);
}

static void
test_pack_texture(void)
{
   struct pan_wddm_shared_desc d;
   unsigned char rt[PAN_WDDM_RT_PRIV_BYTES];
   struct rt_read r;

   /* 开发板实测：vk_export_image_to_d3d12 的 bc1_unorm，描述块 desc_flags=0x3、
    * resource_type 3、format 71、64x64、mips 1、resource_flags 0x10、
    * image_size 4096、row_pitch 128，分配 4096 字节 */
   desc_base(&d, 4096, PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
             PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL);
   d.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE | PAN_WDDM_SHARED_DESC_F_CROSS_API;
   d.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   d.format = 71;
   d.width = 64;
   d.height = 64;
   d.depth_or_array_size = 1;
   d.mip_levels = 1;
   d.sample_count = 1;
   d.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   d.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE;
   d.plane_count = 1;
   d.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   d.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   d.image_size = 4096;
   d.row_pitch = 128;
   CHECK(pan_wddm_rt_priv_desc_is_texture(&d));
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));

   CHECK(pan_wddm_rt_get32(rt, 0xA8) == PAN_WDDM_RT_HEAP_INTERNAL_IMPLICIT);
   CHECK(pan_wddm_rt_get32(rt, 0xC0) == PAN_WDDM_RT_DIMENSION_TEXTURE2D);
   CHECK(get64(rt, 0xC8) == 4096); /* 只采样的单采样纹理按 4 KiB 小资源对齐 */
   CHECK(get64(rt, 0xD0) == 64 && pan_wddm_rt_get32(rt, 0xD8) == 64);
   CHECK(get16(rt, 0xDC) == 1 && get16(rt, 0xDE) == 1);
   CHECK(pan_wddm_rt_get32(rt, 0xE0) == 71);
   CHECK(pan_wddm_rt_get32(rt, 0xE4) == 1 && pan_wddm_rt_get32(rt, 0xE8) == 0);
   CHECK(pan_wddm_rt_get32(rt, 0xEC) == PAN_WDDM_RT_LAYOUT_UNKNOWN);
   /* 只采样：API 不置任何位（DENY_SHADER_RESOURCE 只与深度模板同给） */
   CHECK(pan_wddm_rt_get32(rt, 0xF0) == 0);
   CHECK(pan_wddm_rt_get32(rt, 0x110) == 0);

   /* 旧式描述块按 D3D11 描述写（类型 4）：排法与开发板实测 D3D11 建的共享纹理
    * 相同（0x38 起 3、宽、高、级数、层数、格式、采样、质量、Usage、BindFlags、
    * CPUAccessFlags、MiscFlags）；按 NT 共享时 MiscFlags 为 SHARED | SHARED_NTHANDLE */
   CHECK(pan_wddm_rt_get32(rt, 0x04) == PAN_WDDM_RT_TYPE_D3D11);
   CHECK(pan_wddm_rt_get32(rt, 0x08) == 64 && pan_wddm_rt_get32(rt, 0x0C) == 64 &&
         pan_wddm_rt_get32(rt, 0x10) == 71 && pan_wddm_rt_get32(rt, 0x14) == 1);
   CHECK(pan_wddm_rt_get32(rt, 0x1C) == 0 && pan_wddm_rt_get32(rt, 0x28) == 1 &&
         pan_wddm_rt_get32(rt, 0x30) == 0);
   {
      static const uint32_t want[] = {3, 64, 64, 1, 1, 71, 1, 0, 0, 0x8, 0, 0x802};

      for (unsigned i = 0; i < sizeof(want) / sizeof(want[0]); i++)
         CHECK(pan_wddm_rt_get32(rt, 0x38 + 4 * i) == want[i]);
   }

   rt_reader(rt, sizeof(rt), &r);
   CHECK(r.kind == RT_OPEN_RESOURCE);
   CHECK(r.legacy_type == 4);
   CHECK(pan_wddm_rt_get32(r.sk, 0xE0) == 71);

   /* KMT 共享：MiscFlags 只有 SHARED（开发板实测 KMT 纹理的 MiscFlags 是 2） */
   CHECK(pan_wddm_rt_priv_pack(&d, 0, rt, sizeof(rt)));
   CHECK(pan_wddm_rt_get32(rt, 0x64) == 0x2);

   /* 多重采样：资源块记采样数，Alignment 为 0（D3D12 按 4 MiB 缺省对齐），
    * 旧式描述块退回类型 0（D3D11 不共享多重采样纹理） */
   d.sample_count = 4;
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(pan_wddm_rt_get32(rt, 0xE4) == 4 && get64(rt, 0xC8) == 0);
   CHECK(pan_wddm_rt_get32(rt, 0x04) == PAN_WDDM_RT_TYPE_LEGACY &&
         pan_wddm_rt_get32(rt, 0x38) == 0);
   d.sample_count = 1;
   /* 带渲染目标：Alignment 写 0（缺省 64 KiB） */
   d.resource_flags |= PAN_WDDM_SHARED_RF_RENDER_TARGET;
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(get64(rt, 0xC8) == 0);
   d.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE;

   /* 资源标志的换算：颜色附件、存储、同时访问；深度模板不带采样时另置 DENY */
   CHECK(pan_wddm_rt_api_resource_flags(PAN_WDDM_SHARED_RF_RENDER_TARGET |
                                        PAN_WDDM_SHARED_RF_UNORDERED_ACCESS |
                                        PAN_WDDM_SHARED_RF_SHADER_RESOURCE) ==
         (PAN_WDDM_RT_RF_ALLOW_RENDER_TARGET | PAN_WDDM_RT_RF_ALLOW_UNORDERED_ACCESS));
   CHECK(pan_wddm_rt_api_resource_flags(PAN_WDDM_SHARED_RF_DEPTH_STENCIL) ==
         (PAN_WDDM_RT_RF_ALLOW_DEPTH_STENCIL | PAN_WDDM_RT_RF_DENY_SHADER_RESOURCE));
   CHECK(pan_wddm_rt_api_resource_flags(PAN_WDDM_SHARED_RF_DEPTH_STENCIL |
                                        PAN_WDDM_SHARED_RF_SHADER_RESOURCE) ==
         PAN_WDDM_RT_RF_ALLOW_DEPTH_STENCIL);
   CHECK(pan_wddm_rt_api_resource_flags(PAN_WDDM_SHARED_RF_SIMULTANEOUS_ACCESS) ==
         PAN_WDDM_RT_RF_ALLOW_SIMULTANEOUS_ACCESS);
   CHECK(pan_wddm_rt_api_resource_flags(0) == 0);

   /* 三维纹理（描述块的资源不是二维纹理）：按堆打开 */
   d.resource_type = PAN_WDDM_SHARED_RT_TEXTURE3D;
   CHECK(!pan_wddm_rt_priv_desc_is_texture(&d));
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   rt_reader(rt, sizeof(rt), &r);
   CHECK(r.kind == RT_OPEN_HEAP);
   CHECK(pan_wddm_rt_get32(rt, 0xA8) == 0);
}

/* 只采样的二维纹理描述块：单采样、布局 UNDEFINED、AFBC 0x51（开发板实测导出的
 * 修饰符 0x0800000000000051） */
static void
desc_sampled_texture(struct pan_wddm_shared_desc *d, uint32_t format,
                     uint32_t width, uint32_t height, uint32_t array,
                     uint32_t mips, uint64_t alloc)
{
   desc_base(d, alloc, PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
             PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL);
   d->flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
              PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   d->resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   d->format = format;
   d->width = width;
   d->height = height;
   d->depth_or_array_size = array;
   d->mip_levels = mips;
   d->sample_count = 1;
   d->layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   d->resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE;
   d->plane_count = 1;
   d->layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   d->modifier = 0x0800000000000051ull;
   d->image_size = alloc;
   d->row_pitch = (uint64_t)width * 4;
}

/* 资源块 Alignment 的小资源判定（pan_wddm_rt_priv_small_texture）：第 0 级不超过
 * 64 KiB 才写 4096。期望值与电脑上 WARP 的 GetCopyableFootprints 读数一致：
 * 256x256x7 取 4096 时总数为 UINT64_MAX，64x64x4 与 128x128 取 4096 时有效 */
static void
test_small_alignment(void)
{
   struct pan_wddm_shared_desc d;
   unsigned char rt[PAN_WDDM_RT_PRIV_BYTES];
   struct pan_wddm_shared_dxgi_block block;

   /* 开发板实测（x_d3d12_mips_layers 的 r8g8b8a8_256_mips7）：256x256、7 级、
    * 1 层、格式 28，分配 360448。第 0 级 262144 字节，超过 64 KiB：写 0 */
   desc_sampled_texture(&d, 28, 256, 256, 1, 7, 360448);
   CHECK(pan_wddm_shared_desc_check(&d, sizeof(d), 360448, NULL, NULL, NULL));
   CHECK(pan_wddm_rt_priv_mip0_bytes(&d) == 262144);
   CHECK(!pan_wddm_rt_priv_small_texture(&d));
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(get64(rt, 0xC8) == 0);
   CHECK(get16(rt, 0xDE) == 7);

   /* 开发板实测的另一项 r8g8b8a8_64_layers4：64x64、1 级、4 层。第 0 级 16384
    * 字节（层数不计入）：写 4096 */
   desc_sampled_texture(&d, 28, 64, 64, 4, 1, 65536);
   CHECK(pan_wddm_rt_priv_mip0_bytes(&d) == 16384);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(get64(rt, 0xC8) == 4096);
   CHECK(get16(rt, 0xDC) == 4);

   /* 边界：128x128 单级的第 0 级正好 65536 字节，"不超过"取 4096 */
   desc_sampled_texture(&d, 28, 128, 128, 1, 1, 65536);
   CHECK(pan_wddm_rt_priv_mip0_bytes(&d) == 65536);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(get64(rt, 0xC8) == 4096);
   /* 宽多 1 像素（129x128，66048 字节）：写 0 */
   desc_sampled_texture(&d, 28, 129, 128, 1, 1, 131072);
   CHECK(pan_wddm_rt_priv_mip0_bytes(&d) == 66048);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(get64(rt, 0xC8) == 0);

   /* 块压缩按块计：256x256 BC1 是 64x64 个 8 字节的块，32768 字节，写 4096；
    * 512x512 BC3 是 128x128 个 16 字节的块，262144 字节，写 0；不足一块的边按
    * 整块算（6x6 BC1 是 2x2 块，32 字节） */
   desc_sampled_texture(&d, 71, 256, 256, 1, 1, 32768);
   CHECK(pan_wddm_rt_priv_mip0_bytes(&d) == 32768);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(get64(rt, 0xC8) == 4096);
   desc_sampled_texture(&d, 77, 512, 512, 1, 1, 262144);
   CHECK(pan_wddm_rt_priv_mip0_bytes(&d) == 262144);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(get64(rt, 0xC8) == 0);
   desc_sampled_texture(&d, 71, 6, 6, 1, 1, 4096);
   CHECK(pan_wddm_rt_priv_mip0_bytes(&d) == 32);

   /* 布局 ROW_MAJOR：文档只允许 UNKNOWN 布局取 4 KiB，写 0 */
   desc_sampled_texture(&d, 28, 64, 64, 1, 1, 16384);
   d.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   CHECK(!pan_wddm_rt_priv_small_texture(&d));
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(get64(rt, 0xC8) == 0);

   /* 块几何"未知"的格式：第 0 级字节数回 0，按不满足处理，写 0。NV12（103）是
    * 平面视频格式；表外取值 200 */
   desc_sampled_texture(&d, 103, 64, 64, 1, 1, 8192);
   CHECK(pan_wddm_rt_priv_mip0_bytes(&d) == 0);
   CHECK(!pan_wddm_rt_priv_small_texture(&d));
   desc_sampled_texture(&d, 200, 64, 64, 1, 1, 16384);
   CHECK(!pan_wddm_rt_priv_small_texture(&d));

   /* 打包把"块几何未知"交给调用方（调用方据此写原因行，格式值取 desc.format）：
    * NV12 与表外值都置 FORMAT_UNKNOWN、Alignment 写 0；块几何已知的格式不置；
    * 只因多重采样而写 0 时不置（原因不是格式） */
   desc_sampled_texture(&d, 103, 64, 64, 1, 1, 8192);
   {
      const int r = pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt));

      CHECK(r == (PAN_WDDM_RT_PRIV_PACKED | PAN_WDDM_RT_PRIV_PACK_FORMAT_UNKNOWN));
      CHECK(d.format == 103);
      CHECK(get64(rt, 0xC8) == 0);
   }
   desc_sampled_texture(&d, 200, 64, 64, 1, 1, 16384);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)) ==
         (PAN_WDDM_RT_PRIV_PACKED | PAN_WDDM_RT_PRIV_PACK_FORMAT_UNKNOWN));
   CHECK(get64(rt, 0xC8) == 0);
   desc_sampled_texture(&d, 28, 256, 256, 1, 7, 360448);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)) == PAN_WDDM_RT_PRIV_PACKED);
   desc_sampled_texture(&d, 200, 64, 64, 1, 1, 16384);
   d.sample_count = 4;
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)) == PAN_WDDM_RT_PRIV_PACKED);
   CHECK(get64(rt, 0xC8) == 0);

   /* 块几何本身：几个代表取值与"未知"的各类 */
   CHECK(pan_wddm_shared_dxgi_block_geometry(2, &block) && block.bytes == 16 &&
         block.width == 1 && block.height == 1);
   CHECK(pan_wddm_shared_dxgi_block_geometry(6, &block) && block.bytes == 12);
   CHECK(pan_wddm_shared_dxgi_block_geometry(19, &block) && block.bytes == 8);
   CHECK(pan_wddm_shared_dxgi_block_geometry(44, &block) && block.bytes == 4);
   CHECK(pan_wddm_shared_dxgi_block_geometry(85, &block) && block.bytes == 2);
   CHECK(pan_wddm_shared_dxgi_block_geometry(61, &block) && block.bytes == 1);
   CHECK(pan_wddm_shared_dxgi_block_geometry(80, &block) && block.bytes == 8 &&
         block.width == 4 && block.height == 4);
   CHECK(pan_wddm_shared_dxgi_block_geometry(98, &block) && block.bytes == 16 &&
         block.width == 4 && block.height == 4);
   {
      /* DXGI_FORMAT_UNKNOWN、四个深度格式、R1_UNORM、两个 2x1 打包格式、
       * YUY2、P8 与表外取值 */
      static const uint32_t unknown[] = {0, 20, 40, 45, 55, 66, 68, 69,
                                         107, 113, 200};

      for (unsigned i = 0; i < sizeof(unknown) / sizeof(unknown[0]); i++) {
         CHECK(!pan_wddm_shared_dxgi_block_geometry(unknown[i], &block));
         CHECK(block.bytes == 0 && block.width == 1 && block.height == 1);
      }
   }
   /* 块高由同一张表导出：块压缩 4，其余（含"未知"）1 */
   CHECK(pan_wddm_shared_dxgi_block_height(71) == 4);
   CHECK(pan_wddm_shared_dxgi_block_height(99) == 4);
   CHECK(pan_wddm_shared_dxgi_block_height(28) == 1);
   CHECK(pan_wddm_shared_dxgi_block_height(103) == 1);
}

static void
test_pack_cpu_visible(void)
{
   struct pan_wddm_shared_desc d;
   unsigned char rt[PAN_WDDM_RT_PRIV_BYTES];

   /* CPU 可见的内存：描述块按上传堆写（WRITE_COMBINE、0x2e） */
   desc_buffer(&d, 65536, PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE,
               PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL |
                  PAN_WDDM_SHARED_HEAP_FLAG_COHERENT_SYSTEMWIDE);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(pan_wddm_rt_get32(rt, 0x80) == PAN_WDDM_RT_HEAP_TYPE_CUSTOM);
   CHECK(pan_wddm_rt_get32(rt, 0x84) == PAN_WDDM_RT_CPU_PAGE_WRITE_COMBINE);
   CHECK(pan_wddm_rt_get32(rt, 0x88) == PAN_WDDM_RT_POOL_L0);
   CHECK(pan_wddm_rt_get32(rt, 0xA0) == PAN_WDDM_RT_HEAP_FLAG_SHARED);

   d.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_WRITE_BACK;
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(pan_wddm_rt_get32(rt, 0x84) == PAN_WDDM_RT_CPU_PAGE_WRITE_BACK);

   CHECK(!pan_wddm_rt_priv_pack(NULL, 1, rt, sizeof(rt)));
   CHECK(!pan_wddm_rt_priv_pack(&d, 1, NULL, sizeof(rt)));
}

/* ---- 3. 取键控互斥 ---------------------------------------------------------- */

/* 开发板实测：vkinterop km_kmt_fact 的三份 104 字节原文（D3D11 建的 256x256
 * B8G8R8A8_UNORM 共享纹理） */
static const uint32_t board_kmt_keyed[] = {
   0x00000068u, 0x00000004u, 0x00000100u, 0x00000100u, 0x00000057u, 0x00000001u,
   0x00000000u, 0x00000001u, 0x40000482u, 0x400004c2u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000003u, 0x00000100u, 0x00000100u, 0x00000001u,
   0x00000001u, 0x00000057u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000028u,
   0x00000000u, 0x00000100u,
};
static const uint32_t board_kmt_plain[] = {
   0x00000068u, 0x00000004u, 0x00000100u, 0x00000100u, 0x00000057u, 0x00000001u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000003u, 0x00000100u, 0x00000100u, 0x00000001u,
   0x00000001u, 0x00000057u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000028u,
   0x00000000u, 0x00000002u,
};
/* NT 句柄带键控互斥的纹理：0x1C 为 1，两个全局句柄为 0（NT 打开另由
 * D3DKMTOpenResourceFromNtHandle 交回两个对象，不走这条路） */
static const uint32_t board_nt_keyed[] = {
   0x00000068u, 0x00000004u, 0x00000100u, 0x00000100u, 0x00000057u, 0x00000001u,
   0x00000000u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000001u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000003u, 0x00000100u, 0x00000100u, 0x00000001u,
   0x00000001u, 0x00000057u, 0x00000001u, 0x00000000u, 0x00000000u, 0x00000028u,
   0x00000000u, 0x00000900u,
};
/* 开发板实测：D3D9Ex 建的 64x64 共享纹理（88 字节，类型 1） */
static const uint32_t board_d3d9ex[] = {
   0x00000058u, 0x00000001u, 0x00000040u, 0x00000040u, 0x00000057u, 0x00000001u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x00000000u, 0x00000000u, 0x00000015u, 0x00000003u, 0x08000001u, 0x00000000u,
   0x00000040u, 0x00000040u, 0x00000001u, 0x00000000u,
};

static void
test_keyed_mutex(void)
{
   uint32_t km, sync, bad;
   uint32_t words[32];
   unsigned char rt[PAN_WDDM_RT_PRIV_BYTES];
   struct pan_wddm_shared_desc d;

   CHECK(pan_wddm_rt_priv_keyed_mutex(board_kmt_keyed, sizeof(board_kmt_keyed),
                                      &km, &sync, &bad) == PAN_WDDM_RT_KEYED_FOUND);
   CHECK(km == 0x40000482u && sync == 0x400004c2u);
   CHECK(sizeof(board_kmt_keyed) == 104);

   CHECK(pan_wddm_rt_priv_keyed_mutex(board_kmt_plain, sizeof(board_kmt_plain),
                                      &km, &sync, &bad) == PAN_WDDM_RT_KEYED_NONE);
   CHECK(km == 0 && sync == 0);

   /* NT 纹理的原文标了键控互斥而两个全局句柄为 0：按不合格回（NT 句柄的导入不
    * 调这个函数，两个对象由打开入口交回） */
   CHECK(pan_wddm_rt_priv_keyed_mutex(board_nt_keyed, sizeof(board_nt_keyed),
                                      &km, &sync, &bad) == PAN_WDDM_RT_KEYED_MALFORMED);
   CHECK(bad == 0);

   CHECK(pan_wddm_rt_priv_keyed_mutex(board_d3d9ex, sizeof(board_d3d9ex), &km,
                                      &sync, &bad) == PAN_WDDM_RT_KEYED_NONE);

   /* 本驱动打包的 280 字节：不带键控互斥 */
   desc_buffer(&d, 262144, PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
               PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, rt, sizeof(rt)));
   CHECK(pan_wddm_rt_priv_keyed_mutex(rt, sizeof(rt), &km, &sync, &bad) ==
         PAN_WDDM_RT_KEYED_NONE);

   /* 长度为 0 的块：运行时会停在原处，这里按不合格回 */
   memset(words, 0, sizeof(words));
   CHECK(pan_wddm_rt_priv_keyed_mutex(words, 16, &km, &sync, &bad) ==
         PAN_WDDM_RT_KEYED_MALFORMED);
   CHECK(bad == 0);

   /* 第二块长度越界 */
   memcpy(words, board_kmt_plain, sizeof(board_kmt_plain));
   words[26] = 0x100u;
   words[27] = 6u;
   CHECK(pan_wddm_rt_priv_keyed_mutex(words, 112, &km, &sync, &bad) ==
         PAN_WDDM_RT_KEYED_MALFORMED);
   CHECK(bad == 104);

   /* 标了键控互斥、同步对象句柄为 0 */
   memcpy(words, board_kmt_keyed, sizeof(board_kmt_keyed));
   words[9] = 0;
   CHECK(pan_wddm_rt_priv_keyed_mutex(words, sizeof(board_kmt_keyed), &km, &sync,
                                      &bad) == PAN_WDDM_RT_KEYED_MALFORMED);

   /* 旧式描述不足 0x38 字节：不读键控互斥三项 */
   memcpy(words, board_kmt_keyed, sizeof(board_kmt_keyed));
   words[0] = 0x30u;
   CHECK(pan_wddm_rt_priv_keyed_mutex(words, 0x30, &km, &sync, &bad) ==
         PAN_WDDM_RT_KEYED_NONE);

   /* 不足 8 字节与空指针 */
   CHECK(pan_wddm_rt_priv_keyed_mutex(board_kmt_keyed, 7, &km, &sync, &bad) ==
         PAN_WDDM_RT_KEYED_NONE);
   CHECK(pan_wddm_rt_priv_keyed_mutex(NULL, 104, &km, &sync, &bad) ==
         PAN_WDDM_RT_KEYED_NONE);
}

/* ---- 4. 与 D3D12 自建对象的原文比对（样本库） --------------------------------- */

/* 每类可比对象按现有规则比的双字个数：70 个双字里旧式描述块不比 21 个、填充不比
 * 7 个，余 42 个；再去掉该类有意不同的（缓冲类 3 个、纹理类 4 个） */
static uint32_t
expected_compared(enum pan_wddm_rt_cmp_class cls)
{
   return cls == PAN_WDDM_RT_CMP_BUFFER    ? 42u - 3u
          : cls == PAN_WDDM_RT_CMP_TEXTURE ? 42u - 4u
                                           : 0u;
}

/* 样本里有意不同的一项：本样本列了 off 时交回那一项，没列时回 NULL */
static const struct pan_wddm_rt_sample_own *
sample_own(const struct pan_wddm_rt_sample *s, uint32_t off)
{
   for (unsigned k = 0; k < PAN_WDDM_RT_SAMPLE_OWN_MAX && s->own[k].off != 0; k++) {
      if (s->own[k].off == off)
         return &s->own[k];
   }
   return NULL;
}

/* 一行样本：按头文件的规则比对一致、比的个数合乎该类；"有意不同"逐项严格核：
 * 本驱动的值等于表里写的、原文确实不同、表里不留多余的行（每一项都在头文件的
 * 有意不同表里），该类有意不同而本样本没列的偏移两边必须相同 */
static void
test_sample_row(const struct pan_wddm_rt_sample *s)
{
   struct pan_wddm_shared_desc d;
   struct pan_wddm_rt_cmp cmp;
   unsigned char mine[PAN_WDDM_RT_PRIV_BYTES];
   enum pan_wddm_rt_cmp_result r;

   s->desc(&d);
   r = pan_wddm_rt_priv_compare(&d, s->dwords, PAN_WDDM_RT_PRIV_BYTES, &cmp);
   if (r != PAN_WDDM_RT_CMP_EQUAL ||
       cmp.compared != expected_compared(cmp.cls)) {
      fprintf(stderr, "FAIL sample %s %s %s: result=%d compared=%u (expected "
              "equal, %u) why_not=%s first different 0x%03x mine=0x%08x "
              "runtime=0x%08x\n", s->runtime, s->process, s->object, (int)r,
              (unsigned)cmp.compared, (unsigned)expected_compared(cmp.cls),
              cmp.why_not ? cmp.why_not : "-", (unsigned)cmp.bad_off,
              (unsigned)cmp.mine, (unsigned)cmp.theirs);
      fails++;
   }
   CHECK(cmp.cls != PAN_WDDM_RT_CMP_NONE);
   CHECK(pan_wddm_rt_priv_pack(&d, 1, mine, sizeof(mine)));

   for (unsigned k = 0; k < PAN_WDDM_RT_SAMPLE_OWN_MAX && s->own[k].off != 0; k++) {
      const uint32_t off = s->own[k].off;
      const uint32_t m = pan_wddm_rt_get32(mine, off);
      const uint32_t t = s->dwords[off / 4u];
      const char *why = NULL;

      if (!pan_wddm_rt_priv_cmp_own(cmp.cls, off, &why) || m != s->own[k].mine ||
          t == s->own[k].mine) {
         fprintf(stderr, "FAIL sample %s %s %s: own 0x%03x mine=0x%08x "
                 "runtime=0x%08x, expected mine=0x%08x different from the "
                 "runtime (%s)\n", s->runtime, s->process, s->object,
                 (unsigned)off, (unsigned)m, (unsigned)t,
                 (unsigned)s->own[k].mine, why ? why : "not in the rule table");
         fails++;
      }
   }
   for (uint32_t off = 0; off < PAN_WDDM_RT_PRIV_BYTES; off += 4u) {
      if (pan_wddm_rt_priv_cmp_own(cmp.cls, off, NULL) && !sample_own(s, off) &&
          pan_wddm_rt_get32(mine, off) != s->dwords[off / 4u]) {
         fprintf(stderr, "FAIL sample %s %s %s: 0x%03x differs (mine=0x%08x "
                 "runtime=0x%08x) but the sample does not list it\n",
                 s->runtime, s->process, s->object, (unsigned)off,
                 (unsigned)pan_wddm_rt_get32(mine, off),
                 (unsigned)s->dwords[off / 4u]);
         fails++;
      }
   }
}

static void
test_samples(void)
{
   const struct pan_wddm_rt_known_runtime *row;

   CHECK(PAN_WDDM_RT_SAMPLE_COUNT == 6);
   for (size_t i = 0; i < PAN_WDDM_RT_SAMPLE_COUNT; i++)
      test_sample_row(&pan_wddm_rt_samples[i]);

   /* 同一运行时同一对象的两个进程：不同的双字必须都在不比的范围里（运行时用的
    * 字段与进程无关） */
   for (size_t i = 0; i < PAN_WDDM_RT_SAMPLE_COUNT; i++) {
      for (size_t j = i + 1; j < PAN_WDDM_RT_SAMPLE_COUNT; j++) {
         const struct pan_wddm_rt_sample *a = &pan_wddm_rt_samples[i];
         const struct pan_wddm_rt_sample *b = &pan_wddm_rt_samples[j];

         if (a->ms != b->ms || a->ls != b->ls || strcmp(a->object, b->object) != 0)
            continue;
         for (uint32_t w = 0; w < PAN_WDDM_RT_PRIV_DWORDS; w++) {
            if (a->dwords[w] != b->dwords[w] && !pan_wddm_rt_priv_cmp_skip(w * 4u)) {
               fprintf(stderr, "FAIL sample %s %s: dword at 0x%03x differs "
                       "between %s and %s (0x%08x, 0x%08x) but is compared\n",
                       a->runtime, a->object, (unsigned)(w * 4u), a->process,
                       b->process, (unsigned)a->dwords[w],
                       (unsigned)b->dwords[w]);
               fails++;
            }
         }
      }
   }

   /* 版本门槛：版本表的每一行在样本库里都有同 ms/ls 的缓冲类与纹理类原文，且都
    * 比对一致。在表里加行而不贴样本时这里失败 */
   for (size_t i = 0; (row = pan_wddm_rt_priv_runtime_row(i)) != NULL; i++) {
      unsigned have[3] = { 0, 0, 0 };

      for (size_t k = 0; k < PAN_WDDM_RT_SAMPLE_COUNT; k++) {
         const struct pan_wddm_rt_sample *s = &pan_wddm_rt_samples[k];
         struct pan_wddm_shared_desc d;
         struct pan_wddm_rt_cmp cmp;

         if (s->ms != row->ms || s->ls != row->ls)
            continue;
         s->desc(&d);
         if (pan_wddm_rt_priv_compare(&d, s->dwords, PAN_WDDM_RT_PRIV_BYTES,
                                      &cmp) == PAN_WDDM_RT_CMP_EQUAL)
            have[cmp.cls]++;
      }
      if (have[PAN_WDDM_RT_CMP_BUFFER] == 0 || have[PAN_WDDM_RT_CMP_TEXTURE] == 0) {
         fprintf(stderr, "FAIL version table row %s (ms=0x%08x ls=0x%08x): the "
                 "sample library has %s%s%s compared equal\n", row->name,
                 (unsigned)row->ms, (unsigned)row->ls,
                 have[PAN_WDDM_RT_CMP_BUFFER] ? "" : "no buffer-class sample",
                 !have[PAN_WDDM_RT_CMP_BUFFER] && !have[PAN_WDDM_RT_CMP_TEXTURE]
                    ? " and "
                    : "",
                 have[PAN_WDDM_RT_CMP_TEXTURE] ? "" : "no texture-class sample");
         fails++;
      }
   }
}

/* 取样本库里第一份 obj 的原文与描述块 */
static const struct pan_wddm_rt_sample *
sample_find(const char *obj)
{
   for (size_t i = 0; i < PAN_WDDM_RT_SAMPLE_COUNT; i++) {
      if (strcmp(pan_wddm_rt_samples[i].object, obj) == 0)
         return &pan_wddm_rt_samples[i];
   }
   return NULL;
}

/* 比对的反例：每类各取一份样本 */
static void
test_compare_negative(void)
{
   static const char *const objects[] = { "buffer", "tex_plain64" };

   for (unsigned n = 0; n < 2; n++) {
      const struct pan_wddm_rt_sample *s = sample_find(objects[n]);
      uint32_t rt[PAN_WDDM_RT_PRIV_DWORDS];
      struct pan_wddm_shared_desc d;
      struct pan_wddm_rt_cmp cmp;
      const uint32_t width = 0xB0u + PAN_WDDM_RT_RES_OFF_WIDTH;
      const uint32_t own = 0xA0u;

      CHECK(s != NULL);
      if (s == NULL)
         continue;
      s->desc(&d);

      /* 改一个要比的双字（资源块 Width）：比出不同，偏移与两边的值对 */
      memcpy(rt, s->dwords, sizeof(rt));
      rt[width / 4u] += 1u;
      CHECK(pan_wddm_rt_priv_compare(&d, rt, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_DIFFERENT);
      CHECK(cmp.bad_off == width);
      CHECK(cmp.theirs == s->dwords[width / 4u] + 1u);
      CHECK(cmp.mine == s->dwords[width / 4u]);
      CHECK(cmp.compared == expected_compared(cmp.cls));

      /* 改一个不比的双字（旧式块 0x08，进程地址）：仍然一致 */
      memcpy(rt, s->dwords, sizeof(rt));
      CHECK(pan_wddm_rt_priv_cmp_skip(0x08));
      rt[0x08 / 4u] ^= 0x5a5a5a5au;
      CHECK(pan_wddm_rt_priv_compare(&d, rt, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_EQUAL);

      /* 堆块 0x3C（绝对 0xA4，D3D12_HEAP_DESC 的尾部填充）是运行时没清的填充：
       * 电脑 10.0.26100.9818 同建法的堆与缓冲读到 1（x64）与 0x00ffffff（x86），
       * 两个值都要仍然一致 */
      CHECK(pan_wddm_rt_priv_cmp_skip(0xA4));
      memcpy(rt, s->dwords, sizeof(rt));
      rt[0xA4 / 4u] = 1u;
      CHECK(pan_wddm_rt_priv_compare(&d, rt, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_EQUAL);
      rt[0xA4 / 4u] = 0x00ffffffu;
      CHECK(pan_wddm_rt_priv_compare(&d, rt, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_EQUAL);

      /* 改一个有意不同的双字（堆块 Flags）：仍然一致 */
      memcpy(rt, s->dwords, sizeof(rt));
      CHECK(pan_wddm_rt_priv_cmp_own(cmp.cls, own, NULL));
      rt[own / 4u] = 0x12345678u;
      CHECK(pan_wddm_rt_priv_compare(&d, rt, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_EQUAL);

      /* 长度 279：不可比 */
      memcpy(rt, s->dwords, sizeof(rt));
      CHECK(pan_wddm_rt_priv_compare(&d, rt, PAN_WDDM_RT_PRIV_BYTES - 1u, &cmp) ==
            PAN_WDDM_RT_CMP_NOT_COMPARABLE);
      CHECK(cmp.why_not != NULL);

      /* 缺堆块头、缺资源块头：不可比 */
      rt[0x68u / 4u] = 0;
      CHECK(pan_wddm_rt_priv_compare(&d, rt, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_NOT_COMPARABLE);
      CHECK(cmp.why_not != NULL && strstr(cmp.why_not, "heap") != NULL);
      memcpy(rt, s->dwords, sizeof(rt));
      rt[0xB4u / 4u] = 4u;
      CHECK(pan_wddm_rt_priv_compare(&d, rt, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_NOT_COMPARABLE);
      CHECK(cmp.why_not != NULL && strstr(cmp.why_not, "resource") != NULL);

      /* 描述块带 VK_EXPORT（Vulkan 导出的，不是 D3D12 自建）：不可比 */
      memcpy(rt, s->dwords, sizeof(rt));
      d.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
      CHECK(pan_wddm_rt_priv_compare(&d, rt, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_NOT_COMPARABLE);
      CHECK(cmp.why_not != NULL && strstr(cmp.why_not, "Vulkan") != NULL);
      s->desc(&d);

      /* 空指针 */
      CHECK(pan_wddm_rt_priv_compare(NULL, rt, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_NOT_COMPARABLE);
      CHECK(cmp.why_not != NULL);
      CHECK(pan_wddm_rt_priv_compare(&d, NULL, sizeof(rt), &cmp) ==
            PAN_WDDM_RT_CMP_NOT_COMPARABLE);
      CHECK(cmp.why_not != NULL);
      /* out 可以为空 */
      CHECK(pan_wddm_rt_priv_compare(&d, rt, sizeof(rt), NULL) ==
            PAN_WDDM_RT_CMP_EQUAL);
   }

   /* 纹理类之外的纹理：带渲染目标、多重采样、布局 UNDEFINED（PanVK 导出的那种）
    * 都不可比；不带资源的描述块不可比 */
   {
      const struct pan_wddm_rt_sample *s = sample_find("tex_plain64");
      struct pan_wddm_shared_desc d;
      struct pan_wddm_rt_cmp cmp;

      CHECK(s != NULL);
      if (s != NULL) {
         s->desc(&d);
         d.resource_flags |= PAN_WDDM_SHARED_RF_RENDER_TARGET;
         CHECK(pan_wddm_rt_priv_cmp_class(&d) == PAN_WDDM_RT_CMP_NONE);
         CHECK(pan_wddm_rt_priv_compare(&d, s->dwords, PAN_WDDM_RT_PRIV_BYTES,
                                        &cmp) == PAN_WDDM_RT_CMP_NOT_COMPARABLE);
         CHECK(cmp.why_not != NULL);
         s->desc(&d);
         d.sample_count = 4;
         CHECK(pan_wddm_rt_priv_compare(&d, s->dwords, PAN_WDDM_RT_PRIV_BYTES,
                                        &cmp) == PAN_WDDM_RT_CMP_NOT_COMPARABLE);
         CHECK(cmp.why_not != NULL);
         s->desc(&d);
         d.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
         CHECK(pan_wddm_rt_priv_cmp_class(&d) == PAN_WDDM_RT_CMP_NONE);
         s->desc(&d);
         d.flags = 0;
         CHECK(pan_wddm_rt_priv_compare(&d, s->dwords, PAN_WDDM_RT_PRIV_BYTES,
                                        &cmp) == PAN_WDDM_RT_CMP_NOT_COMPARABLE);
         CHECK(cmp.why_not != NULL);
      }
   }
}

/* ---- 5. 版本表与打开形态 ------------------------------------------------------ */

static void
test_runtime_known(void)
{
   const struct pan_wddm_rt_known_runtime *k, *ref;
   static const struct {
      uint32_t ms, ls;
      enum pan_wddm_rt_runtime_class cls;
   } cases[] = {
      /* 开发板 System32\D3D12Core.dll 10.0.26100.9457 */
      { 0x000A0000u, 0x65F424F1u, PAN_WDDM_RT_RUNTIME_VERIFIED },
      /* 修订号差 1 */
      { 0x000A0000u, 0x65F424F2u, PAN_WDDM_RT_RUNTIME_SAME_FAMILY },
      /* 开发板 SysWOW64\D3D12Core.dll 10.0.26100.9278 */
      { 0x000A0000u, 0x65F4243Eu, PAN_WDDM_RT_RUNTIME_SAME_FAMILY },
      /* 电脑上的 System32\D3D12Core.dll 10.0.26100.9818 */
      { 0x000A0000u, 0x65F4265Au, PAN_WDDM_RT_RUNTIME_SAME_FAMILY },
      /* 驱动包里的 Agility 运行时 1.620.2.0 */
      { 0x0001026Cu, 0x00020000u, PAN_WDDM_RT_RUNTIME_UNKNOWN },
      /* 不同生成号 10.0.26200.1 */
      { 0x000A0000u, 0x66580001u, PAN_WDDM_RT_RUNTIME_UNKNOWN },
      { 0u, 0u, PAN_WDDM_RT_RUNTIME_UNKNOWN },
      /* ms 与 ls 对调 */
      { 0x65F424F1u, 0x000A0000u, PAN_WDDM_RT_RUNTIME_UNKNOWN },
   };

   /* 精确匹配的原有断言 */
   k = pan_wddm_rt_priv_runtime_known(0x000A0000u, 0x65F424F1u);
   CHECK(k != NULL && strcmp(k->name, "ARM64X 10.0.26100.9457") == 0);
   CHECK(pan_wddm_rt_priv_runtime_known(0x000A0000u, 0x65F424F2u) == NULL);
   CHECK(pan_wddm_rt_priv_runtime_known(0x000A0000u, 0x65F4243Eu) == NULL);
   CHECK(pan_wddm_rt_priv_runtime_known(0x0001026Cu, 0x00020000u) == NULL);
   CHECK(pan_wddm_rt_priv_runtime_known(0, 0) == NULL);
   CHECK(pan_wddm_rt_priv_runtime_known(0x65F424F1u, 0x000A0000u) == NULL);
   CHECK(pan_wddm_rt_priv_runtime_row(0) == k);
   CHECK(pan_wddm_rt_priv_runtime_row(1) == NULL);

   /* 三档：同族与核实时 ref 指 ARM64X 那一行，表外时为 NULL；ref 可以为空 */
   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      ref = (const struct pan_wddm_rt_known_runtime *)&cases;
      if (pan_wddm_rt_priv_runtime_class(cases[i].ms, cases[i].ls, &ref) !=
             cases[i].cls ||
          (cases[i].cls == PAN_WDDM_RT_RUNTIME_UNKNOWN ? ref != NULL : ref != k)) {
         fprintf(stderr, "FAIL runtime class ms=0x%08x ls=0x%08x: expected %d\n",
                 (unsigned)cases[i].ms, (unsigned)cases[i].ls, (int)cases[i].cls);
         fails++;
      }
      CHECK(pan_wddm_rt_priv_runtime_class(cases[i].ms, cases[i].ls, NULL) ==
            cases[i].cls);
   }
}

static void
test_open_shape(void)
{
   struct pan_wddm_shared_desc d;
   const char *field = "x";
   const char *why;

   /* Vulkan 导出的二维纹理（开发板实测 bc1_unorm 的描述块），运行时没交资源 */
   desc_base(&d, 4096, PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
             PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL);
   d.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
             PAN_WDDM_SHARED_DESC_F_CROSS_API | PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   d.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   d.format = 71;
   d.width = 64;
   d.height = 64;
   d.depth_or_array_size = 1;
   d.mip_levels = 1;
   d.sample_count = 1;
   why = pan_wddm_rt_priv_open_shape_mismatch(&d, 0, &field);
   CHECK(why != NULL && strstr(why, "2D texture") != NULL);
   CHECK(field != NULL && strcmp(field, "resource_type") == 0);
   /* 交了资源：相符 */
   CHECK(pan_wddm_rt_priv_open_shape_mismatch(&d, 1, &field) == NULL);
   CHECK(field == NULL);

   /* Vulkan 导出的整块内存（堆加覆盖缓冲），运行时没交缓冲 */
   desc_buffer(&d, 262144, PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
               PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL);
   why = pan_wddm_rt_priv_open_shape_mismatch(&d, 0, NULL);
   CHECK(why != NULL && strstr(why, "buffer") != NULL);
   CHECK(pan_wddm_rt_priv_open_shape_mismatch(&d, 1, &field) == NULL);

   /* 不是 Vulkan 导出（D3D12 自建）、描述块不带资源、空指针：不核 */
   d.flags &= ~PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   CHECK(pan_wddm_rt_priv_open_shape_mismatch(&d, 0, &field) == NULL);
   d.flags = PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   CHECK(pan_wddm_rt_priv_open_shape_mismatch(&d, 0, &field) == NULL);
   CHECK(pan_wddm_rt_priv_open_shape_mismatch(NULL, 0, &field) == NULL);
}

int
main(void)
{
   test_pack_heap();
   test_pack_texture();
   test_small_alignment();
   test_pack_cpu_visible();
   test_keyed_mutex();
   test_samples();
   test_compare_negative();
   test_runtime_known();
   test_open_shape();

   printf("pan_wddm_rt_priv_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
