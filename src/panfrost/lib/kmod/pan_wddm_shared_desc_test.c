/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 两个前端共用的共享描述块（pan_wddm_shared_desc.h）的纯逻辑单测（meson test，
 * 仅 x64 host）。头文件只含标准头，本测试另包含主仓库的契约头，把头部与
 * RKG_SURF_PRIV 的布局、两个魔数钉在一起。
 *
 * 覆盖：
 *   1. 打包：头部 56 字节与描述块逐字节落在资源级私有数据的两段里，共 208 字节；
 *      头部为空时那 56 字节全 0；输出缓冲不够时不写并回假。
 *   2. 标识：魔数 0 与 RKG_SURF_PRIV_MAGIC（0x544B4752）、版本 0、1 与 4、size
 *      少 1、VK_EXPORT 收下与 0x10 未知位、compat_flags 为 1、绑定位表外的位与高
 *      32 位、数据为空、长度不足；上一版（2）的块照旧收；开发板实测的第 1 版块
 *      按"版本不是 3 或 2"拒绝。
 *   3. 堆：ByteSize 为 0 与大于分配大小、Alignment 的四个取值、MemoryPool 与
 *      CPUPageProperty 的表外取值、heap_flags 的开发板原值（0xa6、0x26、0x2e）
 *      与未知位（0x1、0x100、最高位）；只建堆的描述块不读资源与布局字段（把它们
 *      写成越界值仍收下）。
 *   6. 开发板实测的两份 D3D12 建方描述块（提交纹理、默认堆连带的缓冲）原样通过。
 *   4. 资源：四种类型、format 0、宽高 16384 与 16385、层数 2048 与 2049、mip 15
 *      与 16、mip 超过完整链（64×64 的完整链是 7 级）、采样数 1/2/4/8 与 3/16、
 *      单采样时的质量值、Layout 的两个取值与表外值、资源标志的未知位、纹理的
 *      buffer_byte_size 非 0、缓冲的高度、字节数 0、大于堆、width 与截断值不符，
 *      4 GiB + 64 KiB 的缓冲。
 *   5. 布局：修饰符三种与表外值、平面数 1/2 与色度起点的两种不一致、布局类别四
 *      种与两次不一致（AFBC 类别配线性修饰符、u-interleaved 类别配 AFBC 修饰符、
 *      视频类别只给一个平面）、行距 0 与 262144 与不是 64 的倍数、图像大小 0 与
 *      大于堆、层距不是 64 的倍数、色度起点不在图像内。
 *   7. 布局类别 4（D3D12 之间按同一组建图参数重建的深度模板布局）：开发板 -share
 *      的输入按类别 4 打包出的 152 字节逐字节、四种格式的 bytes[44:96] 与多重采样
 *      一行的 bytes[16:96]（都取自 ds_expect 脚本的输出）；公共核对按布局一节
 *      的专门原因拒绝并写出类别 4，D3D12 核对收下；类别 4 的八条规则各改一处逐条
 *      拒绝；格式 0 与纹理布局 UNDEFINED 两个"未定"取值；只建堆与缓冲两种形状。
 *      类别 0～3 的每个用例同时过两种核对，结果不同即判失败。
 *   8. 头部与 RKG_SURF_PRIV 逐字段：14 个字段各写一个互不相同的值，整块拷进契约头的
 *      结构后逐字段读回（编译期另有 14 条偏移断言与魔数、版本、立体位三个同值断言）。
 *
 * 输入说明：合格值的尺寸取开发板实测的 dwm 共享面（1920×1080、B8G8R8A8_UNORM、
 * 行距 7680、图像大小 8294400）与可显示计划的交换链缓冲（0x20002）；数值上限取
 * d3d12umddi.h 与 D3D11 的能力值。
 * 文档：D12-SHR-RES
 */

#include "pan_wddm_shared_desc.h"

#include "rk3588gpu_wddm.h" /* RKG_SURF_PRIV / RKG_ALLOC_PRIV*：-I driver/ */

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 头部与契约头的 RKG_SURF_PRIV 逐字节同一布局（14 个字段的偏移逐个对照）；两个
 * 魔数、版本、立体位与两个修饰符同值。 */
_Static_assert(sizeof(struct pan_wddm_shared_head) == sizeof(RKG_SURF_PRIV),
               "the shared head is the RKG_SURF_PRIV layout");
_Static_assert(offsetof(struct pan_wddm_shared_head, magic) ==
                  offsetof(RKG_SURF_PRIV, Magic),
               "shared head magic at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, version) ==
                  offsetof(RKG_SURF_PRIV, Version),
               "shared head version at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, flags) ==
                  offsetof(RKG_SURF_PRIV, Flags),
               "shared head flags at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, width) ==
                  offsetof(RKG_SURF_PRIV, Width),
               "shared head width at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, height) ==
                  offsetof(RKG_SURF_PRIV, Height),
               "shared head height at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, pitch) ==
                  offsetof(RKG_SURF_PRIV, Pitch),
               "shared head pitch at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, format) ==
                  offsetof(RKG_SURF_PRIV, Format),
               "shared head format at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, bind_flags) ==
                  offsetof(RKG_SURF_PRIV, BindFlags),
               "shared head bind flags at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, misc_flags) ==
                  offsetof(RKG_SURF_PRIV, MiscFlags),
               "shared head misc flags at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, mip_levels) ==
                  offsetof(RKG_SURF_PRIV, MipLevels),
               "shared head mip levels at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, array_size) ==
                  offsetof(RKG_SURF_PRIV, ArraySize),
               "shared head array size at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, sample_count) ==
                  offsetof(RKG_SURF_PRIV, SampleCount),
               "shared head sample count at the RKG_SURF_PRIV offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, reserved) ==
                  offsetof(RKG_SURF_PRIV, RightOffset),
               "shared head reserved at the RKG_SURF_PRIV.RightOffset offset");
_Static_assert(offsetof(struct pan_wddm_shared_head, modifier) ==
                  offsetof(RKG_SURF_PRIV, Modifier),
               "shared head modifier at the RKG_SURF_PRIV offset");
_Static_assert(PAN_WDDM_SHARED_HEAD_MAGIC == 0x544B4752u,
               "'TKGR' multi-char value");
_Static_assert(PAN_WDDM_SHARED_HEAD_MAGIC == RKG_SURF_PRIV_MAGIC,
               "the head magic is RKG_SURF_PRIV_MAGIC");
_Static_assert(PAN_WDDM_SHARED_HEAD_VERSION == RKG_SURF_PRIV_VERSION,
               "the head version is RKG_SURF_PRIV_VERSION");
_Static_assert(PAN_WDDM_SHARED_HEAD_F_STEREO == RKG_SURF_PRIV_F_STEREO,
               "the head stereo flag is RKG_SURF_PRIV_F_STEREO");
_Static_assert(PAN_WDDM_SHARED_DESC_MAGIC == 0x44313253u,
               "'D12S' multi-char value");
_Static_assert(PAN_WDDM_SHARED_MOD_AFBC_0X51 == RKG_SURF_MOD_AFBC,
               "the AFBC modifier matches the contract header");
_Static_assert(PAN_WDDM_SHARED_MOD_U_INTERLEAVED == 0x0810000000000001ull,
               "the u-interleaved modifier is DRM_FORMAT_MOD_ARM_"
               "16X16_BLOCK_U_INTERLEAVED");
_Static_assert(PAN_WDDM_SHARED_PRIV_BYTES == 208,
               "the resource private data is 56 + 152 bytes");
_Static_assert(PAN_WDDM_SHARED_DESC_VERSION == 3, "description block version 3");
_Static_assert(PAN_WDDM_SHARED_DESC_VERSION_PREVIOUS == 2,
               "the reader still accepts version 2");
_Static_assert(PAN_WDDM_SHARED_DESC_F_VK_EXPORT == 0x8u, "VK_EXPORT is bit 3");
_Static_assert(offsetof(struct pan_wddm_shared_desc, buffer_byte_size) == 144,
               "buffer_byte_size at 144");

/* 三种不在可共享布局表里的修饰符，按 include/drm-uapi/drm_fourcc.h 的
 * DRM_FORMAT_MOD_ARM_AFBC 与 DRM_FORMAT_MOD_ARM_AFRC 算出（本单测不包含 DRM 头，
 * 数值由 pan_wddm_shared_layout_test 与宏逐个核成相同）：
 *   - AFBC 16x16 SPARSE（不带 YTR）；
 *   - AFBC 32x8 SPLIT SPARSE（BLOCK_SIZE_32x8 = 2、SPLIT = 0x20、SPARSE = 0x40）；
 *   - AFRC 编码单元 16 字节（ARM 类别 2，CU_SIZE_P0(CU_SIZE_16) = 1）。 */
#define TEST_MOD_AFBC_0X41 0x0800000000000041ull
#define TEST_MOD_AFBC_32X8_SPLIT 0x0800000000000062ull
#define TEST_MOD_AFRC_CU16 0x0820000000000001ull

/* 开发板实测的 dwm 共享面：1920×1080、B8G8R8A8_UNORM（87）、行距 7680、
 * 图像大小 8294400；分配按 4 KiB 取整后再留一些余量，取 8388608。 */
#define BOARD_WIDTH 1920u
#define BOARD_HEIGHT 1080u
#define BOARD_FORMAT 87u
#define BOARD_PITCH 7680u
#define BOARD_IMAGE_SIZE 8294400ull
#define BOARD_ALLOC_SIZE 8388608ull

/* 类别 4 的多重采样一例的堆（脚本第 2 节的 D32S8 4x）：堆与分配都是 131072
 * 字节。 */
#define BOARD_REBUILD_HEAP_SIZE 131072ull

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 一份全部字段都合格的纹理描述块，再按用例替换字段。 */
static struct pan_wddm_shared_desc
make_desc(void)
{
   struct pan_wddm_shared_desc desc;

   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = (uint16_t)sizeof(desc);
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   desc.compat_flags = 0;
   desc.heap_byte_size = BOARD_IMAGE_SIZE;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L1;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = 0x2u | 0x20u;
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   desc.format = BOARD_FORMAT;
   desc.width = BOARD_WIDTH;
   desc.height = BOARD_HEIGHT;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.sample_quality = 0;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.resource_flags = 0x1u | 0x10u;
   desc.plane_count = 1;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   desc.image_size = BOARD_IMAGE_SIZE;
   desc.row_pitch = BOARD_PITCH;
   desc.slice_pitch = 0;
   desc.plane1_offset = 0;
   desc.bind_flags = 0;
   return desc;
}

/* 运行一次核对，alloc_size 是这个分配的实际字节数；返回不合格的字段名（合格时为
 * NULL）。
 *
 * 同一块另交 D3D12 核对运行一次：类别 0～3 的描述块在两种核对里都走布局一节，结果必然
 * 相同（类别 4 的用例不看这一条，见第七节）。任何一处不同都说明两个核对的分岔写错
 * 了，这里一并报出来。 */
static const char *
check_desc_alloc(const struct pan_wddm_shared_desc *desc, uint64_t alloc_size,
                 const char **reason_out)
{
   const char *field = NULL;
   const char *reason = NULL;
   int common_ok;
   int d3d12_ok;

   common_ok = pan_wddm_shared_desc_check(desc, sizeof(*desc), alloc_size, &field,
                                          NULL, &reason);
   d3d12_ok = pan_wddm_shared_desc_check_d3d12(desc, sizeof(*desc), alloc_size,
                                               NULL, NULL, NULL);
   if ((common_ok != 0) != (d3d12_ok != 0)) {
      fprintf(stderr,
              "FAIL: the common check says %s while the D3D12 one says %s\n",
              common_ok ? "accepted" : "rejected",
              d3d12_ok ? "accepted" : "rejected");
      fails++;
   }
   if (!common_ok) {
      if (reason_out != NULL)
         *reason_out = reason;
      return field;
   }
   return NULL;
}

/* 开发板实测面的分配（8 MiB）上的核对：多数用例的堆与图像都放得进它。 */
static const char *
check_desc(const struct pan_wddm_shared_desc *desc, const char **reason_out)
{
   return check_desc_alloc(desc, BOARD_ALLOC_SIZE, reason_out);
}

/* 字段名对得上即视为这一条拒绝命中。 */
static int
rejected_at(const struct pan_wddm_shared_desc *desc, const char *field,
            const char *reason)
{
   struct pan_wddm_shared_desc copy = *desc;
   const char *got_field = NULL;
   const char *got_reason = NULL;

   got_field = check_desc(&copy, &got_reason);
   if (got_field == NULL || strcmp(got_field, field) != 0) {
      fprintf(stderr, "FAIL: expected field %s, got %s\n", field,
              got_field != NULL ? got_field : "(accepted)");
      fails++;
      return 0;
   }
   if (reason != NULL &&
       (got_reason == NULL || strcmp(got_reason, reason) != 0)) {
      fprintf(stderr, "FAIL: field %s reason \"%s\", expected \"%s\"\n", field,
              got_reason != NULL ? got_reason : "(none)", reason);
      fails++;
      return 0;
   }
   return 1;
}

static void
case_pack(void)
{
   struct pan_wddm_shared_head head;
   struct pan_wddm_shared_desc desc = make_desc();
   unsigned char out[PAN_WDDM_SHARED_PRIV_BYTES + 8];
   unsigned char head_bytes[PAN_WDDM_SHARED_HEAD_BYTES];
   unsigned i;

   memset(&head, 0, sizeof(head));
   head.magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   head.version = PAN_WDDM_SHARED_HEAD_VERSION;
   head.width = BOARD_WIDTH;
   head.height = BOARD_HEIGHT;
   head.pitch = BOARD_PITCH;
   head.format = BOARD_FORMAT;
   head.bind_flags = PAN_WDDM_SHARED_BIND_SHADER_RESOURCE |
                     PAN_WDDM_SHARED_BIND_RENDER_TARGET |
                     PAN_WDDM_SHARED_BIND_PRESENT;
   head.misc_flags = PAN_WDDM_SHARED_MISC_SHARED |
                     PAN_WDDM_SHARED_MISC_DISPLAYABLE_SURFACE;
   head.mip_levels = 1;
   head.array_size = 1;
   head.sample_count = 1;
   head.modifier = PAN_WDDM_SHARED_MOD_LINEAR;

   /* 头部 56 字节原样在前，描述块 152 字节原样在后。 */
   memset(out, 0xCD, sizeof(out));
   CHECK(pan_wddm_shared_priv_pack(&head, &desc, out, sizeof(out)) == 1);
   memcpy(head_bytes, out, sizeof(head_bytes));
   CHECK(memcmp(head_bytes, &head, sizeof(head_bytes)) == 0);
   CHECK(memcmp(out + PAN_WDDM_SHARED_HEAD_BYTES, &desc, sizeof(desc)) == 0);
   /* 缓冲比私有数据长时只写到 208 字节，后面不动。 */
   CHECK(out[PAN_WDDM_SHARED_PRIV_BYTES] == 0xCD);
   CHECK(PAN_WDDM_SHARED_PRIV_BYTES == 208);

   /* 头部为空：前 56 字节全 0，描述块照写。 */
   memset(out, 0xCD, sizeof(out));
   CHECK(pan_wddm_shared_priv_pack(NULL, &desc, out, sizeof(out)) == 1);
   for (i = 0; i < PAN_WDDM_SHARED_HEAD_BYTES; i++)
      CHECK(out[i] == 0);
   CHECK(memcmp(out + PAN_WDDM_SHARED_HEAD_BYTES, &desc, sizeof(desc)) == 0);

   /* 两段都为空：整段全 0。 */
   memset(out, 0xCD, sizeof(out));
   CHECK(pan_wddm_shared_priv_pack(NULL, NULL, out, sizeof(out)) == 1);
   for (i = 0; i < PAN_WDDM_SHARED_PRIV_BYTES; i++)
      CHECK(out[i] == 0);

   /* 输出缓冲不够、输出为空：不写并回假。 */
   CHECK(pan_wddm_shared_priv_pack(&head, &desc, out,
                                   PAN_WDDM_SHARED_PRIV_BYTES - 1) == 0);
   CHECK(pan_wddm_shared_priv_pack(&head, &desc, NULL, sizeof(out)) == 0);
}

/* 头部 14 个字段各写一个互不相同的值（每个值的各字节也互不相同），按字节拷进
 * 契约头的 RKG_SURF_PRIV 后逐字段读回：编译期断言之外再按运行时的读法确认同宽
 * 字段没有换位，偏移 44 的格子按新名 RightOffset 与旧名 Reserved 读都是同一个值。 */
static void
case_head_mirror(void)
{
   struct pan_wddm_shared_head head;
   RKG_SURF_PRIV surf;

   memset(&head, 0, sizeof(head));
   head.magic = 0x01020304u;
   head.version = 0x0506u;
   head.flags = 0x0708u;
   head.width = 0x090A0B0Cu;
   head.height = 0x0D0E0F10u;
   head.pitch = 0x11121314u;
   head.format = 0x15161718u;
   head.bind_flags = 0x191A1B1Cu;
   head.misc_flags = 0x1D1E1F20u;
   head.mip_levels = 0x21222324u;
   head.array_size = 0x25262728u;
   head.sample_count = 0x292A2B2Cu;
   head.reserved = 0x2D2E2F30u;
   head.modifier = 0x3132333435363738ull;

   memset(&surf, 0xA5, sizeof(surf));
   memcpy(&surf, &head, sizeof(surf));
   CHECK(surf.Magic == head.magic);
   CHECK(surf.Version == head.version);
   CHECK(surf.Flags == head.flags);
   CHECK(surf.Width == head.width);
   CHECK(surf.Height == head.height);
   CHECK(surf.Pitch == head.pitch);
   CHECK(surf.Format == head.format);
   CHECK(surf.BindFlags == head.bind_flags);
   CHECK(surf.MiscFlags == head.misc_flags);
   CHECK(surf.MipLevels == head.mip_levels);
   CHECK(surf.ArraySize == head.array_size);
   CHECK(surf.SampleCount == head.sample_count);
   CHECK(surf.RightOffset == head.reserved);
   CHECK(surf.Reserved == head.reserved);
   CHECK(surf.Modifier == head.modifier);
}

static void
case_identity(void)
{
   struct pan_wddm_shared_desc desc = make_desc();

   /* 合格值先过一遍，后面的用例都以它为基线。 */
   CHECK(check_desc(&desc, NULL) == NULL);

   desc.magic = 0;
   rejected_at(&desc, "magic", NULL);
   desc.magic = RKG_SURF_PRIV_MAGIC;
   rejected_at(&desc, "magic", NULL);
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;

   desc.version = 0;
   rejected_at(&desc, "version", "is not 3 or 2");
   desc.version = 1;
   rejected_at(&desc, "version", "is not 3 or 2");
   desc.version = 4;
   rejected_at(&desc, "version", "is not 3 or 2");
   /* 上一版（2）照旧收：这一版的块里绑定位恒 0。 */
   desc.version = PAN_WDDM_SHARED_DESC_VERSION_PREVIOUS;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;

   desc.size = (uint16_t)(sizeof(desc) - 1);
   rejected_at(&desc, "size", NULL);
   desc.size = (uint16_t)sizeof(desc);

   /* VK_EXPORT（0x8）是已知位；0x10 起仍是未知位。 */
   desc.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.flags |= 0x10u;
   rejected_at(&desc, "flags", "has unknown bits");
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_HEAD_VALID;

   desc.compat_flags = 1;
   rejected_at(&desc, "compat_flags", "is not 0");
   desc.compat_flags = 0;

   /* 绑定位：表内的一位收下；表外的位与高 32 位非 0 都拒。 */
   desc.bind_flags = PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.bind_flags = 1ull << 32;
   rejected_at(&desc, "bind_flags",
               "has bits above the 32-bit bind flag set");
   desc.bind_flags = 0x8000000000000000ull;
   rejected_at(&desc, "bind_flags",
               "has bits above the 32-bit bind flag set");
   desc.bind_flags = 0x80000000u;
   rejected_at(&desc, "bind_flags", "has an unknown bind flag bit");
   desc.bind_flags = 0;

   /* 数据为空、长度不足：字段名分别是调用方给的指针与长度。 */
   {
      const char *field = NULL;
      CHECK(pan_wddm_shared_desc_check(NULL, sizeof(desc), BOARD_ALLOC_SIZE,
                                       &field, NULL, NULL) == 0);
      CHECK(field != NULL && strcmp(field, "pPrivateDriverData") == 0);
      CHECK(pan_wddm_shared_desc_check(&desc, sizeof(desc) - 1,
                                       BOARD_ALLOC_SIZE, &field, NULL,
                                       NULL) == 0);
      CHECK(field != NULL && strcmp(field, "PrivateDriverDataSize") == 0);
   }
}

static void
case_heap(void)
{
   struct pan_wddm_shared_desc desc = make_desc();

   desc.heap_byte_size = 0;
   rejected_at(&desc, "heap_byte_size", "is zero");
   desc.heap_byte_size = BOARD_ALLOC_SIZE + 1;
   rejected_at(&desc, "heap_byte_size", "is larger than the allocation");
   desc.heap_byte_size = BOARD_IMAGE_SIZE;

   desc.heap_alignment = 4096;
   rejected_at(&desc, "heap_alignment", NULL);
   desc.heap_alignment = 4194304;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.heap_alignment = 0;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.heap_alignment = 65536;

   desc.heap_memory_pool = 2;
   rejected_at(&desc, "heap_memory_pool", NULL);
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L1;

   desc.heap_cpu_page_property = 3;
   rejected_at(&desc, "heap_cpu_page_property", NULL);
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_WRITE_BACK;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;

   /* 堆标志：开发板实测运行时交给 D3D12 用户态驱动的三种原值都收下——提交纹理
    * 的隐含堆 0xa6（带 0115_IMPLICIT 0x80）、应用建的默认堆 0x26、上传堆 0x2e；
    * 0x80 单独一位也收下（DDI 0115 起的已知位）。DDI 没有定义的位仍按未知位
    * 拒绝：0x1、0x100 与最高位。 */
   desc.heap_flags = 0xa6u;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.heap_flags = 0x26u;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.heap_flags = 0x2eu;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.heap_flags = 0x80u;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.heap_flags = 0xFEu; /* 七个已知位全置 */
   CHECK(check_desc(&desc, NULL) == NULL);
   CHECK(PAN_WDDM_SHARED_HEAP_FLAGS_KNOWN == 0xFEu);
   CHECK(PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL == 0x26u);
   desc.heap_flags = 0x1u;
   rejected_at(&desc, "heap_flags", "has unknown bits");
   desc.heap_flags = 0x100u;
   rejected_at(&desc, "heap_flags", "has unknown bits");
   desc.heap_flags = 0x80000000u;
   rejected_at(&desc, "heap_flags", "has unknown bits");
   desc.heap_flags = 0xa6u | 0x100u;
   rejected_at(&desc, "heap_flags", "has unknown bits");
   desc.heap_flags = 0x2u | 0x20u;

   /* 只建堆：资源与布局字段不读，越界值也收下。 */
   desc.flags = PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   desc.resource_type = 99;
   desc.format = 0;
   desc.width = 0;
   desc.mip_levels = 0xFFFFu;
   desc.modifier = 0xDEADBEEFull;
   desc.image_size = 0;
   CHECK(check_desc(&desc, NULL) == NULL);
}

static void
case_resource(void)
{
   struct pan_wddm_shared_desc desc = make_desc();

   desc.resource_type = 0;
   rejected_at(&desc, "resource_type", NULL);
   desc.resource_type = 5;
   rejected_at(&desc, "resource_type", NULL);
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE1D;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;

   desc.format = 0;
   rejected_at(&desc, "format", "is DXGI_FORMAT_UNKNOWN");
   desc.format = BOARD_FORMAT;

   desc.width = 0;
   rejected_at(&desc, "width", NULL);
   desc.width = PAN_WDDM_SHARED_MAX_TEXTURE_DIMENSION + 1;
   rejected_at(&desc, "width", "texture width is 0 or above 16384");
   desc.width = PAN_WDDM_SHARED_MAX_TEXTURE_DIMENSION;
   /* 16384 宽的 4 字节格式要 67.5 MiB 的分配；这份堆与图像按它自己的字节数核，
    * 不按开发板实测面的 8 MiB 分配核。 */
   desc.image_size = (uint64_t)16384 * 4 * BOARD_HEIGHT;
   desc.heap_byte_size = desc.image_size;
   desc.row_pitch = (uint64_t)16384 * 4;
   CHECK(check_desc_alloc(&desc, desc.heap_byte_size, NULL) == NULL);
   desc = make_desc();

   desc.height = 0;
   rejected_at(&desc, "height", NULL);
   desc.height = PAN_WDDM_SHARED_MAX_TEXTURE_DIMENSION + 1;
   rejected_at(&desc, "height", "texture height is 0 or above 16384");
   desc = make_desc();

   desc.depth_or_array_size = 0;
   rejected_at(&desc, "depth_or_array_size", NULL);
   desc.depth_or_array_size = PAN_WDDM_SHARED_MAX_ARRAY_SIZE + 1;
   rejected_at(&desc, "depth_or_array_size",
               "depth or array size is 0 or above 2048");
   desc.depth_or_array_size = PAN_WDDM_SHARED_MAX_ARRAY_SIZE;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc = make_desc();

   desc.mip_levels = 0;
   rejected_at(&desc, "mip_levels", "mip levels is 0 or above 15");
   desc.mip_levels = 16;
   rejected_at(&desc, "mip_levels", "mip levels is 0 or above 15");
   /* 1920×1080 的完整链是 11 级：11 级收下，12 级拒。 */
   desc.mip_levels = 12;
   rejected_at(&desc, "mip_levels", "is more than the full mip chain");
   desc.mip_levels = 11;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc = make_desc();

   /* 64×64 的完整链是 7 级：7 级收下，8 级拒。 */
   desc.width = 64;
   desc.height = 64;
   desc.row_pitch = 256;
   desc.image_size = desc.heap_byte_size = 64 * 64 * 4;
   desc.mip_levels = 7;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.mip_levels = 8;
   rejected_at(&desc, "mip_levels", "is more than the full mip chain");
   desc = make_desc();

   desc.sample_count = 0;
   rejected_at(&desc, "sample_count", NULL);
   desc.sample_count = 3;
   rejected_at(&desc, "sample_count", "is not 1, 2, 4 or 8");
   desc.sample_count = 16;
   rejected_at(&desc, "sample_count", "is not 1, 2, 4 or 8");
   desc.sample_count = 2;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.sample_count = 4;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.sample_count = 8;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.sample_count = 1;

   desc.sample_quality = 0xFFFFFFFFu;
   rejected_at(&desc, "sample_quality", "is not 0 for one sample");
   desc.sample_quality = 0;

   desc.layout = 2;
   rejected_at(&desc, "layout", NULL);
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;

   desc.resource_flags |= 0x4000u;
   rejected_at(&desc, "resource_flags", "has unknown bits");
   desc = make_desc();

   /* 纹理的 buffer_byte_size 恒 0。 */
   desc.buffer_byte_size = 4096;
   rejected_at(&desc, "buffer_byte_size", "is not 0 for a texture");
   desc = make_desc();

   /* 缓冲：真实字节数在 buffer_byte_size，width 是它截到 32 位的值；高、mip、采样
    * 恒 1/1/1，格式可以是 UNKNOWN，字节数不超过堆。 */
   desc.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   desc.format = 0;
   desc.buffer_byte_size = 65536;
   desc.width = 65536;
   desc.height = 1;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.heap_byte_size = 131072;
   desc.image_size = 0;
   desc.row_pitch = 0;
   desc.plane_count = 0;
   desc.layout_class = 0;
   desc.modifier = 0;
   CHECK(check_desc(&desc, NULL) == NULL);

   desc.buffer_byte_size = 0;
   desc.width = 0;
   rejected_at(&desc, "buffer_byte_size", "buffer size is 0");
   desc.buffer_byte_size = 131073;
   desc.width = 131073;
   rejected_at(&desc, "buffer_byte_size", "buffer size is larger than the heap");
   desc.buffer_byte_size = 65536;
   desc.width = 65535;
   rejected_at(&desc, "width", "is not the buffer size clamped to 4294967295");
   desc.width = 65536;
   desc.height = 2;
   rejected_at(&desc, "height", NULL);
   desc.height = 1;

   /* 4 GiB + 64 KiB 的缓冲（4295032832 字节，calc_expect.txt）：width 记
    * 0xFFFFFFFF，buffer_byte_size 记真实大小，堆与分配同大时通过；width 写真实
    * 大小的低 32 位（65536）时拒。 */
   desc.heap_byte_size = 4295032832ull;
   desc.buffer_byte_size = 4295032832ull;
   desc.width = 0xFFFFFFFFu;
   CHECK(pan_wddm_shared_buffer_width(4295032832ull) == 0xFFFFFFFFu);
   CHECK(pan_wddm_shared_buffer_width(0xFFFFFFFFull) == 0xFFFFFFFFu);
   CHECK(pan_wddm_shared_buffer_width(262144) == 262144u);
   CHECK(check_desc_alloc(&desc, 4295032832ull, NULL) == NULL);
   desc.width = 65536;
   {
      const char *reason = NULL;
      CHECK(check_desc_alloc(&desc, 4295032832ull, &reason) != NULL &&
            reason != NULL &&
            strcmp(reason, "is not the buffer size clamped to 4294967295") == 0);
   }
}

/* 开发板实测的第 1 版描述块（第 15 包 vki-arm64-d3d12.txt 的 priv 行）："test=
 * d3d12_heap ... alloc_size=262144 ... desc_version=1 desc_flags=0x1"（D3D12 建
 * 的堆连带的缓冲）与 "test=vk_export_image_to_d3d12 ... alloc_size=4096 ...
 * desc_version=1 desc_flags=0x3 desc_modifier=0x0"（PanVK 导出的 BC1 64×64，行距
 * 128、总长 4096）。按这些字段构造块，版本写 1：第 2 版的核对按"版本不是 2"拒。 */
static void
case_board_v1(void)
{
   struct pan_wddm_shared_desc desc;
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;

   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = 1;
   desc.size = (uint16_t)sizeof(desc);
   desc.flags = 0x1u;
   desc.heap_byte_size = 262144;
   desc.heap_alignment = 65536;
   desc.heap_flags = 0x26u;
   desc.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   desc.width = 262144;
   desc.height = 1;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.resource_flags = 0x90u;
   CHECK(pan_wddm_shared_desc_check(&desc, sizeof(desc), 262144, &field,
                                    &value, &reason) == 0);
   CHECK(field != NULL && strcmp(field, "version") == 0 && value == 1 &&
         reason != NULL && strcmp(reason, "is not 3 or 2") == 0);

   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = 1;
   desc.size = (uint16_t)sizeof(desc);
   desc.flags = 0x3u;
   desc.heap_byte_size = 4096;
   desc.heap_alignment = 65536;
   desc.heap_flags = 0x26u;
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   desc.format = 71;
   desc.width = 64;
   desc.height = 64;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.resource_flags = 0x10u;
   desc.plane_count = 1;
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   desc.image_size = 4096;
   desc.row_pitch = 128;
   desc.bind_flags = 1; /* 第 1 版 PanVK 把导出标记写在偏移 136 的第 0 位 */
   CHECK(pan_wddm_shared_desc_check(&desc, sizeof(desc), 4096, &field, &value,
                                    &reason) == 0);
   CHECK(field != NULL && strcmp(field, "version") == 0 && value == 1 &&
         reason != NULL && strcmp(reason, "is not 3 or 2") == 0);

   /* 同一块按当前版本写（当前版本、VK_EXPORT、绑定位 0）则通过。 */
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.flags = 0x3u | PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   desc.bind_flags = 0;
   CHECK(pan_wddm_shared_desc_check(&desc, sizeof(desc), 4096, &field, &value,
                                    &reason) == 1);
}

static void
case_layout(void)
{
   struct pan_wddm_shared_desc desc = make_desc();

   desc.modifier = 0x0800000000000101ull; /* AFBC 带 TILED 位 */
   rejected_at(&desc, "modifier", "is not in the shareable layout table");
   /* 修饰符在表内而类别不是表里那一行的：线性类别配 16x16 交错 */
   desc.modifier = PAN_WDDM_SHARED_MOD_U_INTERLEAVED;
   rejected_at(&desc, "modifier",
               "does not match the layout class in the shareable layout table");
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;

   desc.plane_count = 0;
   rejected_at(&desc, "plane_count", NULL);
   desc.plane_count = 3;
   rejected_at(&desc, "plane_count", "is not 1 or 2");
   desc.plane_count = 2;
   rejected_at(&desc, "plane1_offset", "is 0 for a two-plane layout");
   desc.plane1_offset = BOARD_PITCH * (BOARD_HEIGHT - 1);
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR;
   desc.format = 103u; /* NV12 */
   CHECK(check_desc(&desc, NULL) == NULL);
   desc = make_desc();
   desc.plane1_offset = 4096;
   rejected_at(&desc, "plane1_offset", "is not 0 for a one-plane layout");
   desc = make_desc();

   desc.layout_class = 4;
   rejected_at(&desc, "layout_class", NULL);
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   rejected_at(&desc, "modifier",
               "does not match the layout class in the shareable layout table");
   desc.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED;
   rejected_at(&desc, "modifier",
               "does not match the layout class in the shareable layout table");
   desc.modifier = PAN_WDDM_SHARED_MOD_U_INTERLEAVED;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR;
   rejected_at(&desc, "layout_class", NULL);
   desc = make_desc();

   desc.row_pitch = 0;
   rejected_at(&desc, "row_pitch", "is 0 or above 262144");
   desc.row_pitch = PAN_WDDM_SHARED_MAX_PITCH + 1;
   rejected_at(&desc, "row_pitch", "is 0 or above 262144");
   desc.row_pitch = BOARD_PITCH + 4;
   rejected_at(&desc, "row_pitch",
               "is not a multiple of the row pitch alignment of its modifier");
   desc.row_pitch = BOARD_PITCH;

   /* 对齐按表里修饰符那一行：16x16 交错为 4（宽 100 的 R8 交错行距 112），
    * AFBC 0x51 为 16（宽 100 的 R8G8B8 为 336）；线性仍是 64。 */
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED;
   desc.modifier = PAN_WDDM_SHARED_MOD_U_INTERLEAVED;
   desc.row_pitch = 112;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.row_pitch = 114;
   rejected_at(&desc, "row_pitch",
               "is not a multiple of the row pitch alignment of its modifier");
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   desc.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
   desc.row_pitch = 336;
   CHECK(check_desc(&desc, NULL) == NULL);
   desc.row_pitch = 340;
   rejected_at(&desc, "row_pitch",
               "is not a multiple of the row pitch alignment of its modifier");
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   desc.row_pitch = 112;
   rejected_at(&desc, "row_pitch",
               "is not a multiple of the row pitch alignment of its modifier");
   desc.row_pitch = BOARD_PITCH;

   desc.image_size = 0;
   rejected_at(&desc, "image_size", "is zero");
   desc.image_size = desc.heap_byte_size + 1;
   rejected_at(&desc, "image_size", "is larger than the heap");
   desc.image_size = BOARD_IMAGE_SIZE;

   desc.slice_pitch = BOARD_IMAGE_SIZE + 8;
   rejected_at(&desc, "slice_pitch", "is not a multiple of 64");
   desc.slice_pitch = 0;

   desc.plane_count = 2;
   desc.plane1_offset = desc.image_size;
   rejected_at(&desc, "plane1_offset", "is not inside the image");
}

/* 开发板实测的两份 D3D12 建方原值（RK_D3D12=1、RK_D3D12_LEVEL=11_0 下
 * vkinterop -ext d3d12 的 D3D12 用户态驱动日志 pfnCreateHeapAndResource 参数行）：
 *   - 提交纹理：堆 ByteSize=327680 Alignment=65536 MemoryPool=0 CPUPageProperty=0
 *     Flags=0xa6；资源 ResourceType=3、256x256、R8G8B8A8_UNORM（28）、Flags=0x11、
 *     Layout=1，线性单 mip，行距 1024、布局总长 262144；分配 327680 字节；
 *   - 应用建的默认堆连带的缓冲：堆 ByteSize=262144 Flags=0x26；资源
 *     ResourceType=1 Width=262144 Flags=0x90 Layout=1；分配 262144 字节。
 * 两份都要原样通过核对：建方收下的堆标志，三个前端的开方都要认得。 */
static void
case_board(void)
{
   struct pan_wddm_shared_desc desc;
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;

   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = (uint16_t)sizeof(desc);
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_CROSS_API |
                PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   desc.heap_byte_size = 327680;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.heap_flags = 0xa6u;
   desc.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   desc.format = 28;
   desc.width = 256;
   desc.height = 256;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.resource_flags = 0x11u;
   desc.plane_count = 1;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   desc.image_size = 262144;
   desc.row_pitch = 1024;
   CHECK(pan_wddm_shared_desc_check(&desc, sizeof(desc), 327680, &field,
                                    &value, &reason) == 1);
   CHECK(field == NULL && reason == NULL);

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
   desc.height = 1;
   desc.depth_or_array_size = 1;
   desc.mip_levels = 1;
   desc.sample_count = 1;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
   desc.resource_flags = 0x90u;
   desc.buffer_byte_size = 262144;
   CHECK(pan_wddm_shared_desc_check(&desc, sizeof(desc), 262144, &field,
                                    &value, &reason) == 1);
   CHECK(field == NULL && reason == NULL);
}

/* 可共享布局表：三行依次是线性、16x16 交错、AFBC 0x51，类别与描述块的类别常量
 * 一一对应；表外的修饰符查不到，类别回 PAN_WDDM_SHARED_LAYOUT_NONE。 */
static void
case_table(void)
{
   unsigned count = 0;
   const struct pan_wddm_shared_mod_row *rows = pan_wddm_shared_mod_table(&count);

   CHECK(count == 3);
   CHECK(rows[0].modifier == PAN_WDDM_SHARED_MOD_LINEAR);
   CHECK(rows[0].layout_class == PAN_WDDM_SHARED_LAYOUT_LINEAR);
   CHECK(rows[1].modifier == PAN_WDDM_SHARED_MOD_U_INTERLEAVED);
   CHECK(rows[1].layout_class == PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED);
   CHECK(rows[2].modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51);
   CHECK(rows[2].layout_class == PAN_WDDM_SHARED_LAYOUT_AFBC);
   CHECK(rows[0].pitch_align == PAN_WDDM_SHARED_PITCH_ALIGN);
   CHECK(rows[1].pitch_align == 4u);
   CHECK(rows[2].pitch_align == 16u);
   for (unsigned i = 0; i < count; i++) {
      CHECK(rows[i].name != NULL && rows[i].pitch_rule != NULL);
      CHECK(pan_wddm_shared_mod_find(rows[i].modifier) == &rows[i]);
      CHECK(pan_wddm_shared_layout_class_of(rows[i].modifier) ==
            rows[i].layout_class);
   }
   CHECK(pan_wddm_shared_mod_find(TEST_MOD_AFBC_0X41) == NULL);
   CHECK(pan_wddm_shared_layout_class_of(TEST_MOD_AFBC_0X41) ==
         PAN_WDDM_SHARED_LAYOUT_NONE);
   CHECK(pan_wddm_shared_layout_class_of(TEST_MOD_AFBC_32X8_SPLIT) ==
         PAN_WDDM_SHARED_LAYOUT_NONE);
   CHECK(pan_wddm_shared_layout_class_of(TEST_MOD_AFRC_CU16) ==
         PAN_WDDM_SHARED_LAYOUT_NONE);
}

/* 表外修饰符的描述块按"不在可共享布局表内"拒绝，交回的原值就是修饰符本身。
 * 三种表外修饰符：AFBC 16x16 SPARSE（无 YTR，0x41）、AFBC 32x8 SPLIT SPARSE、
 * AFRC 一种；类别分别取 AFBC、AFBC、线性（写者可能按 drm_is_afbc 归类）。 */
static void
check_out_of_table(uint64_t modifier, uint32_t layout_class)
{
   struct pan_wddm_shared_desc desc = make_desc();
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;

   desc.modifier = modifier;
   desc.layout_class = layout_class;
   CHECK(pan_wddm_shared_desc_check(&desc, sizeof(desc), BOARD_ALLOC_SIZE,
                                    &field, &value, &reason) == 0);
   CHECK(field != NULL && strcmp(field, "modifier") == 0);
   CHECK(value == modifier);
   CHECK(reason != NULL &&
         strcmp(reason, "is not in the shareable layout table") == 0);
}

static void
case_out_of_table(void)
{
   check_out_of_table(TEST_MOD_AFBC_0X41, PAN_WDDM_SHARED_LAYOUT_AFBC);
   check_out_of_table(TEST_MOD_AFBC_32X8_SPLIT, PAN_WDDM_SHARED_LAYOUT_AFBC);
   check_out_of_table(TEST_MOD_AFRC_CU16, PAN_WDDM_SHARED_LAYOUT_LINEAR);
}

/* 开发板实测的两个 PanVK 导出纹理（第 15 包 vki-arm64-d3d12.txt 的
 * vk_export_image_to_d3d12 desc 行）："item=bc1_unorm ... format=71 width=64
 * height=64 mips=1 resource_flags=0x10 modifier=0x0 image_size=4096
 * row_pitch=128"，分配 alloc_size=4096；"item=r8g8b8a8_srgb ... format=29
 * modifier=0x800000000000051 image_size=20480 row_pitch=256"，分配
 * alloc_size=20480。两块都是表内修饰符，按表核对通过。 */
static void
case_board_export(void)
{
   struct pan_wddm_shared_desc desc = make_desc();

   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_CROSS_API;
   desc.heap_byte_size = 4096;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_flags = 0x26u;
   desc.format = 71;
   desc.width = 64;
   desc.height = 64;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   desc.resource_flags = 0x10u;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   desc.image_size = 4096;
   desc.row_pitch = 128;
   CHECK(check_desc_alloc(&desc, 4096, NULL) == NULL);

   desc.heap_byte_size = 20480;
   desc.format = 29;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   desc.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
   desc.image_size = 20480;
   desc.row_pitch = 256;
   CHECK(check_desc_alloc(&desc, 20480, NULL) == NULL);
}

/* ---- 七、布局类别 4：D3D12 之间按同一组建图参数重建的深度模板布局 -------- */

/* 开发板实测的 -share 输入按类别 4 打包出来的 152 字节（ds_expect 脚本的第 2 节与
 * 第 4 节）：堆 ByteSize=65536 Alignment=65536 Flags=0xa6（提交纹理的隐含堆）、
 * 资源 64x64 Flags=0x12（SHADER_RESOURCE | DEPTH_STENCIL）、类别 4，假后端回答
 * 的修饰符 0x0800000000000041（AFBC 16x16 SPARSE）与整幅大小 65536。宿主机是
 * 小端，结构体的内存就是脚本按小端打包的结果：逐字节比，不逐字段推演。版本字节
 * 取当前写者（偏移 4 的 uint16），其余字节为开发板实测。 */
static const unsigned char board_rebuild_block[152] = {
   0x53, 0x32, 0x31, 0x44, 0x03, 0x00, 0x98, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xa6, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   0x28, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x12, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static const unsigned char board_rebuild_d32_float_res[52] = {
   0x03, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00,
};

static const unsigned char board_rebuild_d16_unorm_res[52] = {
   0x03, 0x00, 0x00, 0x00, 0x37, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00,
};

static const unsigned char board_rebuild_d24_unorm_s8_uint_res[52] = {
   0x03, 0x00, 0x00, 0x00, 0x2d, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00,
};

static const unsigned char board_rebuild_d32_float_s8x24_uint_res[52] = {
   0x03, 0x00, 0x00, 0x00, 0x14, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x12, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00,
};

static const unsigned char board_rebuild_d32s8_4x[80] = {
   0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
   0x14, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* 同一组输入的字段值，逐条改一处的用例以它为基线。 */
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
   desc.sample_quality = 0;
   desc.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   /* 开发板实测的资源标志 0x12：SHADER_RESOURCE | DEPTH_STENCIL */
   desc.resource_flags =
      PAN_WDDM_SHARED_RF_SHADER_RESOURCE | PAN_WDDM_SHARED_RF_DEPTH_STENCIL;
   desc.plane_count = 1;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD;
   desc.modifier = 0x0800000000000041ull; /* AFBC 16x16 SPARSE */
   desc.image_size = 65536;
   return desc;
}

/* 类别 4 在公共核对里的专门拒绝：字段 layout_class、原值 4、原因在布局一节的开头。
 * 它排在查可共享布局表之前，修饰符不在表内时也不会走到取表项那一行。 */
static void
rebuild_rejected_by_common(const struct pan_wddm_shared_desc *desc,
                           uint64_t alloc_size)
{
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;

   CHECK(pan_wddm_shared_desc_check(desc, sizeof(*desc), alloc_size, &field,
                                    &value, &reason) == 0);
   CHECK(field != NULL && strcmp(field, "layout_class") == 0);
   CHECK(value == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD);
   CHECK(reason != NULL &&
         strcmp(reason, "is the D3D12 rebuild layout, only the "
                        "D3D12 driver opens it") == 0);
}

/* 类别 4 按 D3D12 核对的一条规则拒绝；同一块在公共核对里仍按类别 4 拒绝。 */
static void
rebuild_rejected(const struct pan_wddm_shared_desc *desc, const char *field,
                 uint64_t value, const char *reason)
{
   const char *got_field = NULL;
   const char *got_reason = NULL;
   uint64_t got_value = 0;

   rebuild_rejected_by_common(desc, BOARD_REBUILD_HEAP_SIZE);
   CHECK(pan_wddm_shared_desc_check_d3d12(desc, sizeof(*desc),
                                         BOARD_REBUILD_HEAP_SIZE, &got_field,
                                         &got_value, &got_reason) == 0);
   CHECK(got_field != NULL && strcmp(got_field, field) == 0);
   CHECK(got_value == value);
   CHECK(got_reason != NULL && strcmp(got_reason, reason) == 0);
   if (got_field == NULL || strcmp(got_field, field) != 0 || got_reason == NULL ||
       strcmp(got_reason, reason) != 0)
      fprintf(stderr, "FAIL: rebuild rule %s expected \"%s\", got \"%s\"\n", field,
              reason, got_reason != NULL ? got_reason : "(none)");
}

static void
case_rebuild(void)
{
   struct pan_wddm_shared_desc desc = make_rebuild_desc();
   struct pan_wddm_shared_desc copy;
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;

   /* 开发板实测的输入原样：字节与脚本逐字节相同，公共核对拒，D3D12 核对收。 */
   CHECK(sizeof(desc) == 152);
   CHECK(memcmp(&desc, board_rebuild_block, sizeof(desc)) == 0);
   rebuild_rejected_by_common(&desc, 65536);
   CHECK(pan_wddm_shared_desc_check_d3d12(&desc, sizeof(desc), 65536, &field,
                                          &value, &reason) == 1);
   CHECK(field == NULL && reason == NULL);

   /* 四种格式（脚本第 2 节的四行与第 4 节的 bytes[44:96]）：D32_FLOAT 与 D16_UNORM
    * 单平面，两种带模板的两平面。 */
   {
      static const struct {
         uint32_t format;
         uint32_t plane_count;
         const unsigned char *bytes; /* 描述块 44 起的 52 字节 */
      } cases[] = {
         { 40u, 1u, board_rebuild_d32_float_res },
         { 55u, 1u, board_rebuild_d16_unorm_res },
         { 45u, 2u, board_rebuild_d24_unorm_s8_uint_res },
         { 20u, 2u, board_rebuild_d32_float_s8x24_uint_res },
      };

      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         copy = make_rebuild_desc();
         copy.format = cases[i].format;
         copy.plane_count = cases[i].plane_count;
         CHECK(memcmp((const unsigned char *)&copy + 44, cases[i].bytes, 52) == 0);
         rebuild_rejected_by_common(&copy, 65536);
         field = NULL;
         value = 0;
         reason = NULL;
         CHECK(pan_wddm_shared_desc_check_d3d12(&copy, sizeof(copy), 65536, &field,
                                                &value, &reason) == 1);
         CHECK(field == NULL && reason == NULL);
      }
   }

   /* 多重采样（脚本第 2、4 节的 D32S8 4x 一行：堆 131072 Flags=0x20、采样数 4、
    * 资源标志 0x2、平面数 2）：分配按堆大小给。 */
   copy = make_rebuild_desc();
   copy.heap_byte_size = 131072;
   copy.heap_flags = PAN_WDDM_SHARED_HEAP_FLAG_RT_DS_TEXTURES;
   copy.format = 20u;
   copy.sample_count = 4;
   copy.resource_flags = PAN_WDDM_SHARED_RF_DEPTH_STENCIL;
   copy.plane_count = 2;
   CHECK(memcmp((const unsigned char *)&copy + 16, board_rebuild_d32s8_4x, 80) ==
         0);
   rebuild_rejected_by_common(&copy, BOARD_REBUILD_HEAP_SIZE);
   CHECK(pan_wddm_shared_desc_check_d3d12(&copy, sizeof(copy),
                                          BOARD_REBUILD_HEAP_SIZE, &field, &value,
                                          &reason) == 1);

   /* 一维、三维与颜色纹理都收：类别 4 收可共享布局表表达不了的四类形状（深度模板、
    * 一维、三维与多采样），资源类型与资源标志不再另核。 */
   {
      static const struct {
         uint32_t type;
         uint32_t flags;
         uint32_t samples;
         uint32_t width;
         uint32_t height;
         uint32_t depth_or_array_size;
      } shapes[] = {
         { PAN_WDDM_SHARED_RT_TEXTURE1D, PAN_WDDM_SHARED_RF_SHADER_RESOURCE, 1u,
           64u, 1u, 1u },
         { PAN_WDDM_SHARED_RT_TEXTURE3D, PAN_WDDM_SHARED_RF_RENDER_TARGET, 1u,
           32u, 32u, 4u },
         { PAN_WDDM_SHARED_RT_TEXTURE2D, PAN_WDDM_SHARED_RF_RENDER_TARGET, 4u,
           64u, 64u, 1u },
      };

      for (unsigned i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
         copy = make_rebuild_desc();
         copy.resource_type = shapes[i].type;
         copy.resource_flags = shapes[i].flags;
         copy.sample_count = shapes[i].samples;
         copy.width = shapes[i].width;
         copy.height = shapes[i].height;
         copy.depth_or_array_size = shapes[i].depth_or_array_size;
         copy.format = 28u; /* DXGI_FORMAT_R8G8B8A8_UNORM */
         copy.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
         rebuild_rejected_by_common(&copy, BOARD_REBUILD_HEAP_SIZE);
         field = NULL;
         value = 0;
         reason = NULL;
         CHECK(pan_wddm_shared_desc_check_d3d12(&copy, sizeof(copy),
                                                BOARD_REBUILD_HEAP_SIZE, &field,
                                                &value, &reason) == 1);
         CHECK(field == NULL && reason == NULL);
      }
   }

   /* 行主序的一维、三维与二维收下：运行时把分配信息回答的布局填进建立入口，这三种
    * 颜色纹理以 ROW_MAJOR 到达（开发板实测：ResourceType=2 Width=256 Flags=0x10
    * Layout=1，ResourceType=4 32x32x4 Flags=0x10 Layout=1，堆 65536 字节 Flags=0xa6；
    * D12-SHR-RES:share-ds 的 share_tex_fmt r8 是 ResourceType=3 64x64 R8_UNORM
    * Flags=0x10 Layout=1，PanVK 选 AFBC 16x16 SPARSE 0x0800000000000041，
    * 30.0.1207.313）。二维这一例改前按"二维类别 4 没有行主序"拒绝，描述块因此
    * 不带资源，D3D12 打开方回 E_OUTOFMEMORY。 */
   {
      static const struct {
         uint32_t type;
         uint32_t width;
         uint32_t height;
         uint32_t depth_or_array_size;
         uint32_t format;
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

      for (unsigned i = 0; i < sizeof(row_major) / sizeof(row_major[0]); i++) {
         copy = make_rebuild_desc();
         copy.resource_type = row_major[i].type;
         copy.width = row_major[i].width;
         copy.height = row_major[i].height;
         copy.depth_or_array_size = row_major[i].depth_or_array_size;
         copy.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR;
         copy.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE;
         copy.format = row_major[i].format;
         copy.modifier = row_major[i].modifier;
         field = NULL;
         value = 0;
         reason = NULL;
         CHECK(pan_wddm_shared_desc_check_d3d12(&copy, sizeof(copy),
                                                BOARD_REBUILD_HEAP_SIZE, &field,
                                                &value, &reason) == 1);
         CHECK(field == NULL && reason == NULL);
      }
   }

   /* 三个不属于这种描述块的标记位各试一次：跨 API、头部有效、PanVK 导出。 */
   {
      static const uint32_t extra[] = {
         PAN_WDDM_SHARED_DESC_F_CROSS_API,
         PAN_WDDM_SHARED_DESC_F_HEAD_VALID,
         PAN_WDDM_SHARED_DESC_F_VK_EXPORT,
      };

      for (unsigned i = 0; i < sizeof(extra) / sizeof(extra[0]); i++) {
         copy = make_rebuild_desc();
         copy.flags |= extra[i];
         rebuild_rejected(&copy, "flags", copy.flags,
                          "a D3D12 rebuild layout carries no cross-API, head or "
                          "Vulkan export bit");
      }
   }

   /* 修饰符既不是线性、厂商号也不是 ARM 的 0x08。 */
   copy = make_rebuild_desc();
   copy.modifier = 0x0100000000000001ull;
   rebuild_rejected(&copy, "modifier", 0x0100000000000001ull,
                    "is not linear or an ARM modifier");

   copy = make_rebuild_desc();
   copy.plane_count = 3;
   rebuild_rejected(&copy, "plane_count", 3, "is not 1 or 2");

   /* 三个按参数重建时没有意义的字段必须是 0。 */
   copy = make_rebuild_desc();
   copy.row_pitch = 256;
   rebuild_rejected(&copy, "row_pitch", 256,
                    "is not 0 for a D3D12 rebuild layout");

   copy = make_rebuild_desc();
   copy.slice_pitch = 4096;
   rebuild_rejected(&copy, "slice_pitch", 4096,
                    "is not 0 for a D3D12 rebuild layout");

   copy = make_rebuild_desc();
   copy.plane1_offset = 4096;
   rebuild_rejected(&copy, "plane1_offset", 4096,
                    "is not 0 for a D3D12 rebuild layout");

   /* 整幅大小：0 与比堆大（堆不大于分配已由通用三节核过）。 */
   copy = make_rebuild_desc();
   copy.image_size = 0;
   rebuild_rejected(&copy, "image_size", 0, "is zero");

   copy = make_rebuild_desc();
   copy.image_size = 131072;
   rebuild_rejected(&copy, "image_size", 131072, "is larger than the heap");

   /* "未定"取值：DXGI_FORMAT_UNKNOWN（0）两种核对都按格式拒绝；纹理布局 UNDEFINED
    * （0）是这种描述块的合格值。 */
   copy = make_rebuild_desc();
   copy.format = 0;
   field = NULL;
   value = 0;
   reason = NULL;
   CHECK(pan_wddm_shared_desc_check(&copy, sizeof(copy), 65536, &field, &value,
                                    &reason) == 0);
   CHECK(field != NULL && strcmp(field, "format") == 0 && value == 0);
   CHECK(reason != NULL && strcmp(reason, "is DXGI_FORMAT_UNKNOWN") == 0);
   field = NULL;
   value = 0;
   reason = NULL;
   CHECK(pan_wddm_shared_desc_check_d3d12(&copy, sizeof(copy), 65536, &field,
                                          &value, &reason) == 0);
   CHECK(field != NULL && strcmp(field, "format") == 0 && value == 0);
   CHECK(reason != NULL && strcmp(reason, "is DXGI_FORMAT_UNKNOWN") == 0);

   copy = make_rebuild_desc();
   copy.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   CHECK(pan_wddm_shared_desc_check_d3d12(&copy, sizeof(copy), 65536, NULL, NULL,
                                          NULL) == 1);

   /* 只建堆的描述块：两种核对都合格，资源与布局字段不读（越界值也收下）。 */
   copy = make_rebuild_desc();
   copy.flags = 0;
   copy.layout_class = 0xDEADBEEFu;
   copy.modifier = 0xDEADBEEFull;
   copy.row_pitch = 0xDEADBEEFull;
   CHECK(pan_wddm_shared_desc_check(&copy, sizeof(copy), 65536, NULL, NULL,
                                    NULL) == 1);
   CHECK(pan_wddm_shared_desc_check_d3d12(&copy, sizeof(copy), 65536, NULL, NULL,
                                          NULL) == 1);

   /* 缓冲不按布局共享：布局一节不看缓冲，类别 4 一样，两种核对都合格。 */
   copy = make_rebuild_desc();
   copy.resource_type = PAN_WDDM_SHARED_RT_BUFFER;
   copy.format = 0;
   copy.width = 65536;
   copy.height = 1;
   copy.buffer_byte_size = 65536;
   copy.plane_count = 0;
   copy.layout_class = PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD;
   copy.modifier = 0;
   copy.image_size = 0;
   CHECK(pan_wddm_shared_desc_check(&copy, sizeof(copy), 65536, NULL, NULL,
                                    NULL) == 1);
   CHECK(pan_wddm_shared_desc_check_d3d12(&copy, sizeof(copy), 65536, NULL, NULL,
                                          NULL) == 1);
}

int
main(void)
{
   case_pack();
   case_head_mirror();
   case_identity();
   case_heap();
   case_resource();
   case_layout();
   case_board();
   case_board_v1();
   case_table();
   case_out_of_table();
   case_board_export();
   case_rebuild();

   printf("pan_wddm_shared_desc_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
