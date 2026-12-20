/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲资源描述、放置与地址范围纯函数的单测（meson test，套件 d3d12，名称按
 * 被测模块的文档号；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_resource_rules.h（header-only，不链接 d3d12_resource.c）。
 * 用例与模块文档 docs/d3d12/memory/buffers/ 与 docs/d3d12/memory/gpu-va/ 的
 * design.md、reference.md 逐条对应：
 *   1. 缓冲描述的逐字段校验与每次拒绝的字段名、原值、原因短语：ResourceType、
 *      Width、Height、DepthOrArraySize、MipLevels、Format、SampleDesc、Layout、
 *      Flags（CreateAtVirtualAddress 不在这里判，见第 2 项）。
 *   2. 缓冲的取值逐项：Width 取 0、1、0xFFFF0000、0xFFFF0001、UINT32_MAX、
 *      UINT32_MAX + 1 与 64 位
 *      上限；每个字段各取一个非法值；CreateAtVirtualAddress 取 0 与三个非 0 取值
 *      （都不再由描述校验拒绝）；
 *      资源标志逐位取已知位（含 CROSS_ADAPTER 的 0x4、0x94 与紧密对齐的
 *      0x8000；SAMPLER_FEEDBACK 只对纹理，在拒绝组）；InitialBarrierLayout 取
 *      UNDEFINED 与已定的布局，都收下并回原值。
 *   3. 分配信息：不收紧时 Width 按 64 KiB 取整、对齐 64 KiB，附加数据全为 0；
 *      收紧时数据大小等于 Width、对齐取 max(AlignmentRestriction, 256)，
 *      AlignmentRestriction 不是 2 的幂时回"无法给出"。
 *   4. 放置偏移：0、65535、65536、恰好到堆尾、越过堆尾；堆的 Flags 取 NONE、
 *      只有 BUFFERS、只有纹理类别位与混合位，缓冲只用 BUFFERS 一位；收紧的
 *      缓冲按 256 字节对齐，分配大小 align(Width, 256)。
 *   5. 堆的类别位与资源类别：0x2、0x4、0x20 的八种组合对缓冲、普通纹理、带 RT
 *      的纹理、带 DS 的纹理各判一遍；表外的类别号写原因拒绝。
 *   6. 缓冲地址等于堆地址加偏移。
 *   7. 运行时预留范围的裁剪：整条在堆内、跨堆起点、跨堆终点、覆盖整个堆、
 *      在堆外、长度 0 与末尾回绕，地址堆用开发板实测的
 *      [0x102000000, 0x200000000)。
 *   8. 运行时预留范围的取整、裁剪、排序与合并：expect.txt 第 A 节的十三例逐例
 *      核对输出条数、每条的起点与终点、丢弃条数与第一条丢弃的原因（长度 0、
 *      取整前后的末尾回绕、落在地址堆外），另加 0 条输入。
 *
 * 输入说明：限制：缓冲在开发板走不到（建设备在内部计算着色器处失败），没有开发板的
 * 缓冲描述实测值。枚举按边界与"未定/未指定"取值输入；地址堆区间
 * [0x102000000, 0x200000000) 与整窗 [0x100000000, 0x200000000) 按开发板实测
 * 取值输入，第一次解除映射的 va=0x1FF400000 用于裁剪的堆尾一侧。
 * 文档：D12-MEM-BUF
 */

#include "d3d12_resource_rules.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 本头文件的常量与头文件里枚举的取值。数值不对时先在这里失败。 */
_Static_assert(D3D12_RESOURCE_SIZE_GRANULARITY == 65536,
               "the resource granularity is 64 KiB");
_Static_assert(D3D12_RESOURCE_PLACEMENT_ALIGNMENT == 65536,
               "the placement alignment is 64 KiB");
_Static_assert(D3D12_RESOURCE_MAX_WIDTH == 0xFFFF0000ull,
               "the buffer width limit is UINT32_MAX rounded down to 64 KiB");
_Static_assert((unsigned)D3D12DDI_RT_BUFFER == 1,
               "the buffer resource type is 1");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_NONE == 0,
               "the empty resource flag set is 0");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET == 0x1,
               "the first resource flag is 0x1");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS == 0x80,
               "the unordered access resource flag is 0x80");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK == 0x800,
               "the sampler feedback resource flag is 0x800");
_Static_assert(D3D12_RESOURCE_FLAGS_KNOWN == 0x3FFF,
               "the known resource flags are 0x3FFF");
_Static_assert(D3D12_RESOURCE_FLAGS_ACCEPTED == 0xBFFF,
               "the resource desc accepts the tight alignment flag too");
_Static_assert(D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT == 256,
               "the tight placement alignment is 256 bytes");
_Static_assert((unsigned)D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT ==
                  0x8000,
               "the tight alignment flag is 0x8000");
_Static_assert(offsetof(D3D12DDI_RESOURCE_ALLOCATION_INFO_0022,
                         ResourceDataSize) == 0,
               "ResourceDataSize is the first field");
_Static_assert(offsetof(D3D12DDI_RESOURCE_ALLOCATION_INFO_0022,
                         ResourceDataAlignment) == 24,
               "ResourceDataAlignment at offset 24");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 开发板实测的地址堆区间：整窗 [0x100000000, 0x200000000) 里可分配的一段。 */
#define BOARD_ADDRESS_HEAP_START 0x102000000ull
#define BOARD_ADDRESS_HEAP_SIZE 0xFE000000ull
#define BOARD_WINDOW_START 0x100000000ull
#define BOARD_WINDOW_SIZE 0x100000000ull

/* 构造一个全部字段都合法的缓冲描述，再按参数替换。 */
static D3D12DDIARG_CREATERESOURCE_0109
make_buffer_desc(uint64_t width)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = width;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Layout = D3D12DDI_TL_ROW_MAJOR;
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0003_NONE;
   desc.InitialBarrierLayout = D3D12DDI_BARRIER_LAYOUT_UNDEFINED;
   desc.CreateAtVirtualAddress = 0;
   return desc;
}

static void
check_accept(const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   struct d3d12_resource_rules_error err = {"unchanged", 0x1234, "unchanged"};

   CHECK(d3d12_resource_buffer_desc_valid(desc, &err) == 1);
   CHECK(strcmp(err.field, "unchanged") == 0);
   CHECK(err.value == 0x1234);
}

static void
check_reject(const D3D12DDIARG_CREATERESOURCE_0109 *desc, const char *field,
             unsigned long long value, const char *reason)
{
   struct d3d12_resource_rules_error err = {"", 0, ""};

   CHECK(d3d12_resource_buffer_desc_valid(desc, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, field) == 0);
   CHECK(err.value == value);
   CHECK(err.reason != NULL && strcmp(err.reason, reason) == 0);
}

/* 组 1：合法的取值逐项。Width 取探针要建的三种大小与上限；资源标志逐位取已知
 * 位（SAMPLER_FEEDBACK 只对纹理，不在本组）；InitialBarrierLayout 取 UNDEFINED
 * 与几个已定布局，校验都收下。 */
static void
case_desc_accept(void)
{
   static const uint64_t widths[] = {
      1, 2, 65535, 65536, 65537, 0xFFFF0000ull,
   };
   static const unsigned flags[] = {
      D3D12DDI_RESOURCE_FLAG_0003_NONE,
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
      D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
      D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER,
      /* 0x94：CROSS_ADAPTER | SHADER_RESOURCE | UNORDERED_ACCESS。跨适配器堆上的
       * 缓冲按共享堆上的普通缓冲收下。事实第 1 条的带 ALLOW_CROSS_ADAPTER 的缓冲
       * 在开发板上于运行时一侧失败（hr=0x80004005），未到 DDI；DDI 的跨适配器位
       * 是 0x4，0x10 是 SHADER_RESOURCE。 */
      D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER |
         D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE |
         D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
      D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS,
      D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE,
      D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY,  /* 0x20 */
      D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION,           /* 0x40 */
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
      D3D12DDI_RESOURCE_FLAG_0041_ONLY_NON_RT_DS_TEXTURE_PLACEMENT, /* 0x100 */
      D3D12DDI_RESOURCE_FLAG_0041_ONLY_RT_DS_TEXTURE_PLACEMENT,     /* 0x200 */
      D3D12DDI_RESOURCE_FLAG_0041_4MB_ALIGNED,                      /* 0x400 */
      D3D12DDI_RESOURCE_FLAG_0080_VIDEO_ENCODE_REFERENCE_ONLY,  /* 0x1000 */
      D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE,
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT,          /* 0x8000 */
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
         D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER,
   };
   static const unsigned barriers[] = {
      D3D12DDI_BARRIER_LAYOUT_UNDEFINED,
      D3D12DDI_BARRIER_LAYOUT_COMMON,
      D3D12DDI_BARRIER_LAYOUT_GENERIC_READ,
      D3D12DDI_BARRIER_LAYOUT_COPY_SOURCE,
      D3D12DDI_BARRIER_LAYOUT_UNORDERED_ACCESS,
   };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   unsigned i;

   for (i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
      desc = make_buffer_desc(widths[i]);
      check_accept(&desc);
   }

   for (i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
      desc = make_buffer_desc(65536);
      desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)flags[i];
      check_accept(&desc);
   }

   /* 屏障布局不是 UNDEFINED 时只记取值，不拒绝；回给调用方的就是原值。 */
   for (i = 0; i < sizeof(barriers) / sizeof(barriers[0]); i++) {
      desc = make_buffer_desc(65536);
      desc.InitialBarrierLayout = (D3D12DDI_BARRIER_LAYOUT)barriers[i];
      check_accept(&desc);
      CHECK(d3d12_resource_initial_barrier_layout(&desc) == barriers[i]);
      (void)0;

   /* 可转换格式表：缓冲的表只收 DXGI_FORMAT_UNKNOWN，一项与两项都收下（运行时
    * 允许给缓冲交一份没有意义的表）。 */
   {
      static const DXGI_FORMAT unknown_only[] = {DXGI_FORMAT_UNKNOWN};
      static const DXGI_FORMAT unknown_pair[] = {DXGI_FORMAT_UNKNOWN,
                                                 DXGI_FORMAT_UNKNOWN};

      desc = make_buffer_desc(256);
      desc.pCastableFormats = unknown_only;
      desc.NumCastableFormats = 1;
      check_accept(&desc);
      desc.pCastableFormats = unknown_pair;
      desc.NumCastableFormats = 2;
      check_accept(&desc);
   }
   }
}

/* 组 2：每次拒绝的字段名、原值与原因。 */
static void
case_desc_reject(void)
{
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   /* 描述指针为空。 */
   CHECK(d3d12_resource_buffer_desc_valid(NULL, NULL) == 0);
   {
      struct d3d12_resource_rules_error err = {"", 0, ""};
      CHECK(d3d12_resource_buffer_desc_valid(NULL, &err) == 0);
      CHECK(strcmp(err.field, "desc") == 0);
      CHECK(err.value == 0);
      CHECK(strcmp(err.reason, "is NULL") == 0);
   }

   /* ResourceType 只收 D3D12DDI_RT_BUFFER；纹理类别与头文件外的 0 都拒绝。 */
   desc = make_buffer_desc(65536);
   desc.ResourceType = D3D12DDI_RT_TEXTURE1D;
   check_reject(&desc, "ResourceType", D3D12DDI_RT_TEXTURE1D,
                "is not D3D12DDI_RT_BUFFER");
   desc.ResourceType = D3D12DDI_RT_TEXTURE2D;
   check_reject(&desc, "ResourceType", D3D12DDI_RT_TEXTURE2D,
                "is not D3D12DDI_RT_BUFFER");
   desc.ResourceType = D3D12DDI_RT_TEXTURE3D;
   check_reject(&desc, "ResourceType", D3D12DDI_RT_TEXTURE3D,
                "is not D3D12DDI_RT_BUFFER");
   desc.ResourceType = (D3D12DDI_RESOURCE_TYPE)0;
   check_reject(&desc, "ResourceType", 0, "is not D3D12DDI_RT_BUFFER");

   /* Width 在 1..0xFFFF0000：0xFFFF0001 与 UINT32_MAX 取整后要 4 GiB，放不进一个
    * VkBuffer。 */
#define WIDTH_REASON                                                              \
   "is not in 1..0xFFFF0000 (UINT32_MAX, the single VkBuffer limit, rounded " \
   "down to 64 KiB)"
   desc = make_buffer_desc(0);
   check_reject(&desc, "Width", 0, WIDTH_REASON);
   desc = make_buffer_desc(0xFFFF0001ull);
   check_reject(&desc, "Width", 0xFFFF0001ull, WIDTH_REASON);
   desc = make_buffer_desc(0xFFFFFFFFull);
   check_reject(&desc, "Width", 0xFFFFFFFFull, WIDTH_REASON);
   desc = make_buffer_desc(0x100000000ull);
   check_reject(&desc, "Width", 0x100000000ull, WIDTH_REASON);
   desc = make_buffer_desc(~(uint64_t)0);
   check_reject(&desc, "Width", ~(uint64_t)0, WIDTH_REASON);
#undef WIDTH_REASON

   /* Height、DepthOrArraySize、MipLevels 都只为 1。 */
   desc = make_buffer_desc(65536);
   desc.Height = 0;
   check_reject(&desc, "Height", 0, "is not 1");
   desc.Height = 2;
   check_reject(&desc, "Height", 2, "is not 1");
   desc.Height = 0xFFFFFFFFu;
   check_reject(&desc, "Height", 0xFFFFFFFFu, "is not 1");

   desc = make_buffer_desc(65536);
   desc.DepthOrArraySize = 0;
   check_reject(&desc, "DepthOrArraySize", 0, "is not 1");
   desc.DepthOrArraySize = 2;
   check_reject(&desc, "DepthOrArraySize", 2, "is not 1");
   desc.DepthOrArraySize = 0xFFFFu;
   check_reject(&desc, "DepthOrArraySize", 0xFFFFu, "is not 1");

   desc = make_buffer_desc(65536);
   desc.MipLevels = 0;
   check_reject(&desc, "MipLevels", 0, "is not 1");
   desc.MipLevels = 2;
   check_reject(&desc, "MipLevels", 2, "is not 1");
   desc.MipLevels = 0xFFFFu;
   check_reject(&desc, "MipLevels", 0xFFFFu, "is not 1");

   /* Format 只为 DXGI_FORMAT_UNKNOWN。 */
   desc = make_buffer_desc(65536);
   desc.Format = (DXGI_FORMAT)1;
   check_reject(&desc, "Format", 1, "is not DXGI_FORMAT_UNKNOWN");
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   check_reject(&desc, "Format", DXGI_FORMAT_R8G8B8A8_UNORM,
                "is not DXGI_FORMAT_UNKNOWN");

   /* SampleDesc 为 1/0。 */
   desc = make_buffer_desc(65536);
   desc.SampleDesc.Count = 0;
   check_reject(&desc, "SampleDesc.Count", 0, "is not 1");
   desc.SampleDesc.Count = 2;
   check_reject(&desc, "SampleDesc.Count", 2, "is not 1");
   desc.SampleDesc.Count = 0xFFFFFFFFu;
   check_reject(&desc, "SampleDesc.Count", 0xFFFFFFFFu, "is not 1");
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 1;
   check_reject(&desc, "SampleDesc.Quality", 1, "is not 0");
   desc.SampleDesc.Quality = 0xFFFFFFFFu;
   check_reject(&desc, "SampleDesc.Quality", 0xFFFFFFFFu, "is not 0");

   /* Layout 只为 D3D12DDI_TL_ROW_MAJOR；未定、平铺与设备相关都不收。 */
   desc = make_buffer_desc(65536);
   desc.Layout = D3D12DDI_TL_UNDEFINED;
   check_reject(&desc, "Layout", D3D12DDI_TL_UNDEFINED,
                "is not D3D12DDI_TL_ROW_MAJOR");
   desc.Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
   check_reject(&desc, "Layout", D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE,
                "is not D3D12DDI_TL_ROW_MAJOR");
   desc.Layout = D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0;
   check_reject(&desc, "Layout", D3D12DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,
                "is not D3D12DDI_TL_ROW_MAJOR");

   /* Flags 只收头文件里定义过的位与紧密对齐一位：其余位拒绝。 */
   desc = make_buffer_desc(65536);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x4000;
   check_reject(&desc, "Flags", 0x4000, "has unknown bits");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x20000;
   check_reject(&desc, "Flags", 0x20000, "has unknown bits");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x40000;
   check_reject(&desc, "Flags", 0x40000, "has unknown bits");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x10000;
   check_reject(&desc, "Flags", 0x10000, "has unknown bits");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x80000000u;
   check_reject(&desc, "Flags", 0x80000000u, "has unknown bits");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
       D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT | 0x10000);
   check_reject(&desc, "Flags", 0x18000, "has unknown bits");

   /* SAMPLER_FEEDBACK（0x800）只对纹理：缓冲带这一位拒绝，原值是整份标志值；
    * 与其它已知位一起出现时同样拒绝。 */
   desc = make_buffer_desc(65536);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK;
   check_reject(&desc, "Flags", 0x800,
                "has the sampler feedback bit, which only textures have");
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
      D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS |
      D3D12DDI_RESOURCE_FLAG_0073_SAMPLER_FEEDBACK);
   check_reject(&desc, "Flags", 0x881,
                "has the sampler feedback bit, which only textures have");

   /* CreateAtVirtualAddress 不由描述校验判：缓冲可以在给定的 GPU 地址上建
    * （能力 1087 报 TIER_1），地址的对齐与地址堆范围由建堆入口判，放置缓冲的
    * 地址由资源入口核对堆与偏移。取 0 与几个非 0 取值都收下。 */
   desc = make_buffer_desc(65536);
   desc.CreateAtVirtualAddress = 1;
   check_accept(&desc);
   desc.CreateAtVirtualAddress = BOARD_WINDOW_START;
   check_accept(&desc);
   desc.CreateAtVirtualAddress = ~(uint64_t)0;
   check_accept(&desc);
   desc.CreateAtVirtualAddress = 0;
   check_accept(&desc);

   /* 可转换格式表：表非空而指针为空、表里的非 UNKNOWN 取值（下标写进字段名）。 */
   desc = make_buffer_desc(256);
   desc.NumCastableFormats = 1;
   desc.pCastableFormats = NULL;
   check_reject(&desc, "pCastableFormats", 0,
                "is NULL while NumCastableFormats is not 0");
   {
      static const DXGI_FORMAT r32_uint[] = {DXGI_FORMAT_R32_UINT};
      static const DXGI_FORMAT unknown_then_uint[] = {DXGI_FORMAT_UNKNOWN,
                                                      DXGI_FORMAT_R32_UINT};

      desc.pCastableFormats = r32_uint;
      check_reject(&desc, "pCastableFormats[0]", DXGI_FORMAT_R32_UINT,
                   "is not DXGI_FORMAT_UNKNOWN: a buffer's castable format "
                   "list may only contain DXGI_FORMAT_UNKNOWN");
      desc.pCastableFormats = unknown_then_uint;
      desc.NumCastableFormats = 2;
      check_reject(&desc, "pCastableFormats[1]", DXGI_FORMAT_R32_UINT,
                   "is not DXGI_FORMAT_UNKNOWN: a buffer's castable format "
                   "list may only contain DXGI_FORMAT_UNKNOWN");
   }
}

/* 组 3：分配信息的取整与逐字段填法。 */
static void
case_allocation_info(void)
{
   /* 开发板实测：探针 mem_alloc_info 的三种宽度 1、65536、65537；运行时建堆时
    * 附带的缓冲描述的三种宽度 65536、4194304、67108864。其余是边界取值。 */
   static const uint64_t widths[] = {
      0, 1, 65535, 65536, 65537, 4194304, 67108864, 0xFE000001ull,
      0xFFFFFFFFull,
   };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   uint64_t alignment;
   unsigned i;

   CHECK(d3d12_resource_size_rounded(0) == 0);
   CHECK(d3d12_resource_size_rounded(1) == 65536);
   CHECK(d3d12_resource_size_rounded(65535) == 65536);
   CHECK(d3d12_resource_size_rounded(65536) == 65536);
   CHECK(d3d12_resource_size_rounded(65537) == 131072);
   CHECK(d3d12_resource_size_rounded(0xFE000001ull) == 0xFE010000ull);
   CHECK(d3d12_resource_size_rounded(0xFFFFFFFFull) == 0x100000000ull);

   for (i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
      desc = make_buffer_desc(widths[i]);
      memset(&info, 0xA5, sizeof(info));
      d3d12_resource_allocation_info(&desc, D3D12_RESOURCE_PLACEMENT_ALIGNMENT,
                                    &info);
      CHECK(info.ResourceDataSize == d3d12_resource_size_rounded(widths[i]));
      CHECK(info.ResourceDataAlignment == D3D12_RESOURCE_PLACEMENT_ALIGNMENT);
      CHECK(info.AdditionalDataHeaderSize == 0);
      CHECK(info.AdditionalDataSize == 0);
      CHECK(info.AdditionalDataHeaderAlignment == 1);
      CHECK(info.AdditionalDataAlignment == 1);
      CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
      CHECK(memcmp(info.MipLevelSwizzleTransition, "\0\0\0\0\0", 5) == 0);
      CHECK(memcmp(info.PlaneSliceSwizzleTransition, "\0\0", 2) == 0);

      /* 运行时照这份回答合成出的大小等于取整后的数据大小，对齐 64 KiB；
       * 调用方给的对齐下限不超过 64 KiB 时结果相同。 */
      alignment = 0;
      CHECK(d3d12_resource_allocation_info_api_size(&info, 0, &alignment) ==
            d3d12_resource_size_rounded(widths[i]));
      CHECK(alignment == 65536);
      CHECK(d3d12_resource_allocation_info_api_size(&info, 65536, NULL) ==
            d3d12_resource_size_rounded(widths[i]));
   }

   /* 开发板实测：mem_alloc_info 的三种宽度按原值再核一遍，应用看到的大小
    * 依次是 65536、65536、131072。 */
   desc = make_buffer_desc(1);
   d3d12_resource_allocation_info(&desc, D3D12_RESOURCE_PLACEMENT_ALIGNMENT,
                                 &info);
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == 65536);
   desc = make_buffer_desc(65536);
   d3d12_resource_allocation_info(&desc, D3D12_RESOURCE_PLACEMENT_ALIGNMENT,
                                 &info);
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == 65536);
   desc = make_buffer_desc(65537);
   d3d12_resource_allocation_info(&desc, D3D12_RESOURCE_PLACEMENT_ALIGNMENT,
                                 &info);
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == 131072);
}

/* 组 3c：紧密对齐的缓冲的分配信息与放置量。输入的宽度与 AlignmentRestriction
 * 取自规范给出的放置缓冲上限（256）与提交缓冲的 4096；期望值按运行时的四步
 * 合成算出。 */
static void
case_allocation_info_tight(void)
{
   static const struct {
      uint64_t width;
      unsigned restriction;
      uint64_t data_size;
      unsigned alignment;
      uint64_t runtime_size;
   } tight_cases[] = {
      { 1, 8, 1, 256, 256 },
      { 100, 8, 100, 256, 256 },
      { 256, 8, 256, 256, 256 },
      { 257, 8, 257, 256, 512 },
      { 4096, 8, 4096, 256, 4096 },
      { 65536, 8, 65536, 256, 65536 },
      { 65537, 8, 65537, 256, 65792 },
      { 100, 4096, 100, 4096, 4096 },
      { 5000, 4096, 5000, 4096, 8192 },
   };
   static const uint64_t placed_widths[] = { 1, 100, 256, 257, 65537 };
   static const uint64_t placed_sizes[] = { 256, 256, 256, 512, 65792 };
   static const unsigned bad_restrictions[] = { 0, 3, 4095, 65537 };
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   unsigned i;

   /* 三个条件各判一次：带标志、不带跨适配器、Layout 不是两种 64 KiB 平铺。 */
   desc = make_buffer_desc(65536);
   CHECK(d3d12_resource_rules_tight(&desc) == 0);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   CHECK(d3d12_resource_rules_tight(&desc) == 1);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
      D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER);
   CHECK(d3d12_resource_rules_tight(&desc) == 0);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   desc.Layout = D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
   CHECK(d3d12_resource_rules_tight(&desc) == 0);
   desc.Layout = D3D12DDI_TL_64KB_TILE_STANDARD_SWIZZLE;
   CHECK(d3d12_resource_rules_tight(&desc) == 0);

   for (i = 0; i < sizeof(tight_cases) / sizeof(tight_cases[0]); i++) {
      desc = make_buffer_desc(tight_cases[i].width);
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
      memset(&info, 0xA5, sizeof(info));
      d3d12_resource_allocation_info(&desc, tight_cases[i].restriction, &info);
      CHECK(info.ResourceDataSize == tight_cases[i].data_size);
      CHECK(info.ResourceDataAlignment == tight_cases[i].alignment);
      CHECK(info.AdditionalDataHeaderSize == 0);
      CHECK(info.AdditionalDataSize == 0);
      CHECK(info.AdditionalDataHeaderAlignment == 1);
      CHECK(info.AdditionalDataAlignment == 1);
      CHECK(info.Layout == D3D12DDI_TL_ROW_MAJOR);
      CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) ==
            tight_cases[i].runtime_size);
      CHECK(d3d12_resource_placement_size(&desc) ==
            ((tight_cases[i].width + 255) & ~(uint64_t)255));
      /* 放置偏移按 256 字节对齐，与分配信息的对齐（max(限制, 256)）无关。 */
      CHECK(d3d12_resource_placement_alignment(&desc) ==
            D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT);
   }

   /* 跨适配器：不收紧，按 64 KiB 的分配信息与 64 KiB 的放置量回答。 */
   desc = make_buffer_desc(100);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT |
      D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER);
   d3d12_resource_allocation_info(&desc, 8, &info);
   CHECK(info.ResourceDataSize == 65536);
   CHECK(info.ResourceDataAlignment == 65536);
   CHECK(d3d12_resource_placement_size(&desc) == 65536);
   CHECK(d3d12_resource_placement_alignment(&desc) == 65536);

   /* 不紧密：与起点相同，AlignmentRestriction 不影响回答。 */
   desc = make_buffer_desc(100);
   d3d12_resource_allocation_info(&desc, 65536, &info);
   CHECK(info.ResourceDataSize == 65536);
   CHECK(info.ResourceDataAlignment == 65536);
   desc = make_buffer_desc(65537);
   d3d12_resource_allocation_info(&desc, 65536, &info);
   CHECK(info.ResourceDataSize == 131072);
   CHECK(info.ResourceDataAlignment == 65536);
   CHECK(d3d12_resource_placement_size(&desc) == 131072);
   CHECK(d3d12_resource_placement_alignment(&desc) == 65536);

   /* 限制不是 2 的幂：回"无法给出"，两个附加数据对齐仍是 1。0、2 的幂减 1 与
    * 2 的幂加 1 各取一次。 */
   desc = make_buffer_desc(100);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   for (i = 0; i < sizeof(bad_restrictions) / sizeof(bad_restrictions[0]); i++) {
      memset(&info, 0xA5, sizeof(info));
      d3d12_resource_allocation_info(&desc, bad_restrictions[i], &info);
      CHECK(info.ResourceDataSize == D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED);
      CHECK(info.AdditionalDataHeaderAlignment == 1);
      CHECK(info.AdditionalDataAlignment == 1);
      CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) ==
            D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED);
   }

   /* 放置的分配大小：align(Width, 256)。 */
   for (i = 0; i < sizeof(placed_widths) / sizeof(placed_widths[0]); i++) {
      desc = make_buffer_desc(placed_widths[i]);
      desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
      CHECK(d3d12_resource_placement_size(&desc) == placed_sizes[i]);
      CHECK(d3d12_resource_placement_alignment(&desc) == 256);
   }
}

/* 组 3b：分配信息的初值、无法给出的取值与运行时合成大小的各步。 */
static void
case_allocation_info_api_size(void)
{
   const uint64_t failed = ~(uint64_t)0;
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 info;
   uint64_t alignment;

   CHECK(D3D12_RESOURCE_ADDITIONAL_DATA_ALIGNMENT == 1);
   CHECK(D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED == failed);

   /* 初值：两个附加数据对齐是 1，其余全 0；合成大小 0，对齐 1。 */
   memset(&info, 0xA5, sizeof(info));
   d3d12_resource_allocation_info_init(&info);
   CHECK(info.ResourceDataSize == 0);
   CHECK(info.AdditionalDataHeaderSize == 0);
   CHECK(info.AdditionalDataSize == 0);
   CHECK(info.ResourceDataAlignment == 0);
   CHECK(info.AdditionalDataHeaderAlignment == 1);
   CHECK(info.AdditionalDataAlignment == 1);
   CHECK(info.Layout == D3D12DDI_TL_UNDEFINED);
   CHECK(memcmp(info.MipLevelSwizzleTransition, "\0\0\0\0\0", 5) == 0);
   CHECK(memcmp(info.PlaneSliceSwizzleTransition, "\0\0", 2) == 0);
   alignment = 99;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, &alignment) == 0);
   CHECK(alignment == 1);
   /* ResourceDataSize 为 0、数据对齐 64 KiB：合成大小仍是 0。 */
   info.ResourceDataAlignment = 65536;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, &alignment) == 0);
   CHECK(alignment == 65536);

   /* 无法给出：只有 ResourceDataSize 是 UINT64_MAX，两个附加数据对齐仍是 1。
    * 运行时合成出 UINT64_MAX：对齐下限为 64 KiB 时最后一步取整回绕；下限为
    * 0 时对齐是 1，取整不改变数值，结果同样是 UINT64_MAX。 */
   memset(&info, 0xA5, sizeof(info));
   d3d12_resource_allocation_info_unsupported(&info);
   CHECK(info.ResourceDataSize == failed);
   CHECK(info.AdditionalDataHeaderSize == 0);
   CHECK(info.AdditionalDataSize == 0);
   CHECK(info.ResourceDataAlignment == 0);
   CHECK(info.AdditionalDataHeaderAlignment == 1);
   CHECK(info.AdditionalDataAlignment == 1);
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, &alignment) ==
         failed);
   CHECK(alignment == 1);
   CHECK(d3d12_resource_allocation_info_api_size(&info, 65536, &alignment) ==
         failed);
   CHECK(alignment == 65536);

   /* 开发板实测：修前的回答。两个附加数据对齐为 0、ResourceDataSize 65536、
    * 数据对齐 65536、布局 ROW_MAJOR；运行时合成出 UINT64_MAX，建堆的 ByteSize
    * 是 18446744073709551615。三种宽度的回答都失败，与宽度无关。 */
   memset(&info, 0, sizeof(info));
   info.ResourceDataSize = 65536;
   info.ResourceDataAlignment = 65536;
   info.Layout = D3D12DDI_TL_ROW_MAJOR;
   alignment = 0;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, &alignment) ==
         18446744073709551615ull);
   CHECK(alignment == 65536);
   info.ResourceDataSize = 131072;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == failed);
   /* 只有一个附加数据对齐为 0 时同样失败：第 2 步与第 3 步各自判定。 */
   info.AdditionalDataHeaderAlignment = 1;
   info.AdditionalDataAlignment = 0;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == failed);
   info.AdditionalDataHeaderAlignment = 0;
   info.AdditionalDataAlignment = 1;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == failed);
   /* 对齐为 0 而 ResourceDataSize 也为 0 是唯一不失败的情况：结果是 0。 */
   memset(&info, 0, sizeof(info));
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, &alignment) == 0);
   CHECK(alignment == 0);

   /* 第 4 步的回绕：数据大小加对齐减 1 超出 64 位。 */
   d3d12_resource_allocation_info_init(&info);
   info.ResourceDataAlignment = 65536;
   info.ResourceDataSize = 0xFFFFFFFFFFFF0001ull;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == failed);
   info.ResourceDataSize = 0xFFFFFFFFFFFF0000ull;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) ==
         0xFFFFFFFFFFFF0000ull);

   /* 第 2 步的两处：按附加头对齐取整时回绕，加附加头大小时回绕。 */
   d3d12_resource_allocation_info_init(&info);
   info.ResourceDataSize = 0xFFFFFFFFFFFFFFF1ull;
   info.AdditionalDataHeaderAlignment = 16;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == failed);
   d3d12_resource_allocation_info_init(&info);
   info.ResourceDataSize = 0xFFFFFFFFFFFFFFF0ull;
   info.AdditionalDataHeaderSize = 16;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == failed);

   /* 第 3 步的两处：按附加数据对齐取整时回绕，加附加数据大小时回绕。 */
   d3d12_resource_allocation_info_init(&info);
   info.ResourceDataSize = 0xFFFFFFFFFFFFFFF1ull;
   info.AdditionalDataAlignment = 16;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == failed);
   d3d12_resource_allocation_info_init(&info);
   info.ResourceDataSize = 0xFFFFFFFFFFFFFFF0ull;
   info.AdditionalDataSize = 16;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, NULL) == failed);

   /* 带附加数据的合成：数据 100 字节，附加头按 16 对齐、32 字节，附加数据按
    * 64 对齐、10 字节，数据对齐 4096。100 → 112 + 32 = 144 → 192 + 10 = 202
    * → 按 4096 取整为 4096；对齐取四者最大。 */
   d3d12_resource_allocation_info_init(&info);
   info.ResourceDataSize = 100;
   info.ResourceDataAlignment = 4096;
   info.AdditionalDataHeaderAlignment = 16;
   info.AdditionalDataHeaderSize = 32;
   info.AdditionalDataAlignment = 64;
   info.AdditionalDataSize = 10;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, &alignment) == 4096);
   CHECK(alignment == 4096);
   /* 调用方的对齐下限更大时取下限。 */
   CHECK(d3d12_resource_allocation_info_api_size(&info, 65536, &alignment) ==
         65536);
   CHECK(alignment == 65536);
   /* 附加数据对齐最大时取它：144 → 8192 + 10 = 8202 → 按 8192 取整为 16384。 */
   info.AdditionalDataAlignment = 8192;
   CHECK(d3d12_resource_allocation_info_api_size(&info, 0, &alignment) ==
         16384);
   CHECK(alignment == 8192);
}

/* 组 4：放置偏移与堆的标志。 */
static void
case_placement(void)
{
   struct d3d12_resource_rules_error err = {"", 0, ""};
   const D3D12DDI_HEAP_FLAGS buffers = D3D12DDI_HEAP_FLAG_BUFFERS;
   const D3D12DDI_HEAP_FLAGS textures =
      D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES;
   const D3D12DDI_HEAP_FLAGS rt_ds = D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES;
   D3D12DDIARG_CREATERESOURCE_0109 desc;

#define PLACEMENT(offset, size, category, flags, heap)                        \
   d3d12_resource_placement_valid((offset), (size),                           \
                                 D3D12_RESOURCE_PLACEMENT_ALIGNMENT,           \
                                 (category), (flags), (heap), &err)
#define TIGHT_PLACEMENT(offset, size, category, flags, heap)                  \
   d3d12_resource_placement_valid((offset), (size),                           \
                                 D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT,     \
                                 (category), (flags), (heap), &err)

   /* 偏移 0 与 64 KiB 对齐的偏移收下，65535 不是 64 KiB 的倍数。 */
   CHECK(PLACEMENT(0, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                   131072) == 1);
   CHECK(PLACEMENT(65536, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                   131072) == 1);
   CHECK(PLACEMENT(65535, 1, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                   131072) == 0);
   CHECK(strcmp(err.field, "ReuseBufferGPUVA.BaseAddress.UMD.Offset") == 0);
   CHECK(err.value == 65535);
   CHECK(strcmp(err.reason, "is not 64 KiB aligned") == 0);

   /* 偏移加大小恰好到堆尾收下；再多一个字节越过堆尾；偏移本身越过堆尾。 */
   CHECK(PLACEMENT(65536, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                   131072) == 1);
   CHECK(PLACEMENT(65536, 131072, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                   131072) == 0);
   CHECK(strcmp(err.reason, "offset plus size exceeds the heap") == 0);
   CHECK(PLACEMENT(131072, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                   131072) == 0);
   CHECK(PLACEMENT(0, 131072 + 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                   buffers, 131072) == 0);

   /* 开发板实测的堆大小 0xFE000000 下，偏移可以到堆尾前的最后一个 64 KiB。 */
   CHECK(PLACEMENT(0xFE000000ull - 65536, 65536,
                   D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                   0xFE000000ull) == 1);
   CHECK(PLACEMENT(0xFE000000ull, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                   buffers, 0xFE000000ull) == 0);

   /* 堆的类别位（层级 2）：只有 BUFFERS 收下；NONE 缺 BUFFERS；只有两种纹理
    * 类别位各自缺 BUFFERS；BUFFERS 与另两位混合都收下（同一个堆放三类资源）。 */
   CHECK(PLACEMENT(0, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                   D3D12DDI_HEAP_FLAG_NONE, 131072) == 0);
   CHECK(strcmp(err.field, "heap Flags") == 0);
   CHECK(strcmp(err.reason,
                "does not have D3D12DDI_HEAP_FLAG_BUFFERS") == 0);
   CHECK(PLACEMENT(0, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, textures,
                   131072) == 0);
   CHECK(strcmp(err.reason,
                "does not have D3D12DDI_HEAP_FLAG_BUFFERS") == 0);
   CHECK(PLACEMENT(0, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, rt_ds,
                   131072) == 0);
   CHECK(PLACEMENT(0, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                   (D3D12DDI_HEAP_FLAGS)(D3D12DDI_HEAP_FLAG_BUFFERS | textures),
                   131072) == 1);
   CHECK(PLACEMENT(0, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                   (D3D12DDI_HEAP_FLAGS)(D3D12DDI_HEAP_FLAG_BUFFERS | rt_ds),
                   131072) == 1);
   CHECK(PLACEMENT(0, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                   (D3D12DDI_HEAP_FLAGS)(D3D12DDI_HEAP_FLAG_BUFFERS | textures |
                                         rt_ds),
                   131072) == 1);
   CHECK(PLACEMENT(0, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                   (D3D12DDI_HEAP_FLAGS)(D3D12DDI_HEAP_FLAG_BUFFERS |
                                         D3D12DDI_HEAP_FLAG_0041_DENY_L0_DEMOTION),
                   131072) == 1);

   /* 校验次序：先对齐，再越界，最后堆标志。 */
   CHECK(PLACEMENT(65535, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                   D3D12DDI_HEAP_FLAG_NONE, 65536) == 0);
   CHECK(strcmp(err.reason, "is not 64 KiB aligned") == 0);
   CHECK(PLACEMENT(0, 131072, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                   D3D12DDI_HEAP_FLAG_NONE, 65536) == 0);
   CHECK(strcmp(err.reason, "offset plus size exceeds the heap") == 0);

   /* 紧密缓冲：偏移按 256 字节对齐。两个 100 字节的紧密缓冲各占 256 字节，
    * 64 KiB 的堆上最后一个放置偏移是 65280，它加 256 恰好到堆尾。 */
   desc = make_buffer_desc(100);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   CHECK(d3d12_resource_placement_size(&desc) == 256);
   CHECK(TIGHT_PLACEMENT(0, 256, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                         65536) == 1);
   CHECK(TIGHT_PLACEMENT(256, 256, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                         65536) == 1);
   CHECK(TIGHT_PLACEMENT(65280, 256, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                         buffers, 65536) == 1);
   CHECK(TIGHT_PLACEMENT(65536, 256, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                         buffers, 65536) == 0);
   CHECK(strcmp(err.reason, "offset plus size exceeds the heap") == 0);
   CHECK(TIGHT_PLACEMENT(128, 256, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                         65536) == 0);
   CHECK(strcmp(err.reason, "is not 256 B aligned") == 0);
   CHECK(err.value == 128);

   /* 257 字节的紧密缓冲占 512 字节，偏移 65280 加 512 越过堆尾。 */
   desc = make_buffer_desc(257);
   desc.Flags = D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT;
   CHECK(d3d12_resource_placement_size(&desc) == 512);
   CHECK(TIGHT_PLACEMENT(65280, 512, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
                         buffers, 65536) == 0);
   CHECK(strcmp(err.reason, "offset plus size exceeds the heap") == 0);

   /* 不带紧密标志的描述仍按 64 KiB：偏移 256 被拒。 */
   desc = make_buffer_desc(100);
   CHECK(PLACEMENT(256, 65536, D3D12_RESOURCE_HEAP_CATEGORY_BUFFER, buffers,
                   65536) == 0);
   CHECK(strcmp(err.reason, "is not 64 KiB aligned") == 0);

#undef PLACEMENT
#undef TIGHT_PLACEMENT
}

/* 组 5：堆的标志与资源类别。类别位 0x2、0x4、0x20 的八种组合对缓冲、普通纹理、
 * 带 RT 的纹理、带 DS 的纹理各判一遍：需要的位在组合里就收下，不在就拒绝，并写
 * 出整份标志值与缺的那一位。描述归哪一类由 d3d12_resource_placement_category
 * 回答，四个描述各核一次。 */
static void
case_heap_categories(void)
{
   static const struct {
      D3D12DDI_RESOURCE_TYPE type;
      unsigned flags;
      enum d3d12_resource_heap_category category;
      unsigned needed;
      const char *reason;
   } kinds[] = {
      { D3D12DDI_RT_BUFFER, (unsigned)D3D12DDI_RESOURCE_FLAG_0003_NONE,
        D3D12_RESOURCE_HEAP_CATEGORY_BUFFER,
        (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS,
        "does not have D3D12DDI_HEAP_FLAG_BUFFERS" },
      { D3D12DDI_RT_TEXTURE2D, (unsigned)D3D12DDI_RESOURCE_FLAG_0003_NONE,
        D3D12_RESOURCE_HEAP_CATEGORY_NON_RT_DS_TEXTURE,
        (unsigned)D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES,
        "does not have D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES" },
      { D3D12DDI_RT_TEXTURE2D,
        (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET,
        D3D12_RESOURCE_HEAP_CATEGORY_RT_DS_TEXTURE,
        (unsigned)D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES,
        "does not have D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES" },
      { D3D12DDI_RT_TEXTURE2D,
        (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL,
        D3D12_RESOURCE_HEAP_CATEGORY_RT_DS_TEXTURE,
        (unsigned)D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES,
        "does not have D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES" },
   };
   struct d3d12_resource_rules_error err;
   unsigned combo, k;

   for (combo = 0; combo < 8; combo++) {
      unsigned flags =
         ((combo & 1) ? (unsigned)D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES : 0) |
         ((combo & 2) ? (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS : 0) |
         ((combo & 4) ? (unsigned)D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES : 0);

      for (k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
         D3D12DDIARG_CREATERESOURCE_0109 desc = make_buffer_desc(1);
         enum d3d12_resource_heap_category category;
         int accepted = (flags & kinds[k].needed) != 0;

         desc.ResourceType = kinds[k].type;
         desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)kinds[k].flags;
         category = d3d12_resource_placement_category(&desc);
         CHECK(category == kinds[k].category);
         err.field = NULL;
         err.value = 0;
         err.reason = NULL;
         CHECK(d3d12_resource_heap_allows_category(
                  (D3D12DDI_HEAP_FLAGS)flags, category, &err) == accepted);
         if (!accepted) {
            CHECK(err.field != NULL && strcmp(err.field, "heap Flags") == 0);
            CHECK(err.value == flags);
            CHECK(err.reason != NULL &&
                  strcmp(err.reason, kinds[k].reason) == 0);
         } else {
            CHECK(err.field == NULL);
         }
      }
   }

   /* 表外的类别号：写原因并拒绝，不当作某一类收下。 */
   CHECK(d3d12_resource_heap_allows_category(
             D3D12DDI_HEAP_FLAG_BUFFERS,
             (enum d3d12_resource_heap_category)3, &err) == 0);
   CHECK(strcmp(err.field, "heap category") == 0);
   CHECK(err.value == 3);
   CHECK(strcmp(err.reason, "is not a known heap category") == 0);
}

/* 组 6：缓冲地址等于堆地址加偏移。 */
static void
case_gpu_va(void)
{
   CHECK(d3d12_resource_gpu_va(0, 0) == 0);
   CHECK(d3d12_resource_gpu_va(BOARD_ADDRESS_HEAP_START, 0) ==
         BOARD_ADDRESS_HEAP_START);
   CHECK(d3d12_resource_gpu_va(BOARD_ADDRESS_HEAP_START, 65536) ==
         BOARD_ADDRESS_HEAP_START + 65536);
   CHECK(d3d12_resource_gpu_va(0x1FF400000ull, 0x1000000ull) == 0x200400000ull);
}

/* 组 7：运行时预留范围按地址堆 [起点, 终点) 裁剪。 */
static void
case_clip(void)
{
   struct d3d12_resource_va_range out;

   /* 1. 整条在堆内：原样返回。 */
   CHECK(d3d12_resource_clip_reserved_range(
            0x110000000ull, 0x100000ull, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 1);
   CHECK(out.start == 0x110000000ull);
   CHECK(out.end == 0x110100000ull);

   /* 2. 跨堆起点：从堆起点开始。 */
   CHECK(d3d12_resource_clip_reserved_range(
            0x101000000ull, 0x2000000ull, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 1);
   CHECK(out.start == BOARD_ADDRESS_HEAP_START);
   CHECK(out.end == 0x103000000ull);

   /* 3. 跨堆终点：到堆终点为止。 */
   CHECK(d3d12_resource_clip_reserved_range(
            0x1FF000000ull, 0x2000000ull, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 1);
   CHECK(out.start == 0x1FF000000ull);
   CHECK(out.end == 0x200000000ull);

   /* 4. 覆盖整个堆：返回整个堆。 */
   CHECK(d3d12_resource_clip_reserved_range(
            BOARD_WINDOW_START, BOARD_WINDOW_SIZE, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 1);
   CHECK(out.start == BOARD_ADDRESS_HEAP_START);
   CHECK(out.end == 0x200000000ull);

   /* 5. 在堆外、恰好贴住堆的起点或终点：返回空。 */
   CHECK(d3d12_resource_clip_reserved_range(
            0x300000000ull, 0x100000ull, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 0);
   CHECK(out.start == 0 && out.end == 0);
   CHECK(d3d12_resource_clip_reserved_range(
            BOARD_WINDOW_START, 0x2000000ull, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 0);
   CHECK(d3d12_resource_clip_reserved_range(
            0x200000000ull, 0x100000ull, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 0);

   /* 6. 长度为 0：返回空。 */
   CHECK(d3d12_resource_clip_reserved_range(
            0x110000000ull, 0, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 0);
   CHECK(out.start == 0 && out.end == 0);

   /* 7. 末尾回绕：范围或堆的终点跨过 2^64 时按空处理。 */
   CHECK(d3d12_resource_clip_reserved_range(
            ~(uint64_t)0 - 0xFFFull, 0x2000ull, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 0);
   CHECK(out.start == 0 && out.end == 0);
   CHECK(d3d12_resource_clip_reserved_range(
            0x110000000ull, 0x100000ull, ~(uint64_t)0 - 0xFFFull, 0x2000ull,
            &out) == 0);

   /* 开发板实测的第一次解除映射 va=0x1FF400000 到堆尾：恰好 16 MiB 原样返回，
    * 多一个字节裁到堆尾。 */
   CHECK(d3d12_resource_clip_reserved_range(
            0x1FF400000ull, 0x1000000ull, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 1);
   CHECK(out.start == 0x1FF400000ull);
   CHECK(out.end == 0x200000000ull);
   CHECK(d3d12_resource_clip_reserved_range(
            0x1FF400000ull, 0x1000001ull, BOARD_ADDRESS_HEAP_START,
            BOARD_ADDRESS_HEAP_SIZE, &out) == 1);
   CHECK(out.start == 0x1FF400000ull);
   CHECK(out.end == 0x200000000ull);
}

/* 组 8：运行时预留范围的取整、裁剪、排序与合并。输入取 expect.txt 第 A 节的
 * 十三例，逐例核对输出条数、每条的起点与终点、丢弃条数与第一条丢弃的原因。 */
static void
check_merge(const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE *in, uint32_t n,
            const struct d3d12_resource_va_range *want, uint32_t want_n,
            uint32_t want_dropped, uint32_t want_first,
            const char *want_reason)
{
   struct d3d12_resource_va_range out[16];
   struct d3d12_resource_merge_drop drop;
   uint32_t out_n = 0xFFFFFFFFu;
   uint32_t dropped = 0xFFFFFFFFu;
   uint32_t i;

   d3d12_resource_merge_reserved_ranges(in, n, BOARD_ADDRESS_HEAP_START,
                                        BOARD_ADDRESS_HEAP_SIZE, out, &out_n,
                                        &drop, &dropped);
   CHECK(out_n == want_n);
   CHECK(dropped == want_dropped);
   if (want_dropped == 0) {
      CHECK(drop.index == n);
      CHECK(drop.reason == NULL);
   } else {
      CHECK(drop.index == want_first);
      CHECK(drop.reason != NULL && strcmp(drop.reason, want_reason) == 0);
   }
   for (i = 0; i < want_n && i < out_n; i++) {
      CHECK(out[i].start == want[i].start);
      CHECK(out[i].end == want[i].end);
   }
}

static void
case_merge(void)
{
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a1[] = {
      { 0x110000000ull, 0x10000ull },
   };
   static const struct d3d12_resource_va_range w1[] = {
      { 0x110000000ull, 0x110010000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a2[] = {
      { 0x110001234ull, 0x100ull },
   };
   static const struct d3d12_resource_va_range w2[] = {
      { 0x110000000ull, 0x110010000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a3[] = {
      { 0x110000000ull, 0x20000ull }, { 0x110010000ull, 0x20000ull },
   };
   static const struct d3d12_resource_va_range w3[] = {
      { 0x110000000ull, 0x110030000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a4[] = {
      { 0x110000000ull, 0x10000ull }, { 0x110010000ull, 0x10000ull },
   };
   static const struct d3d12_resource_va_range w4[] = {
      { 0x110000000ull, 0x110020000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a5[] = {
      { 0x120000000ull, 0x10000ull }, { 0x110000000ull, 0x10000ull },
   };
   static const struct d3d12_resource_va_range w5[] = {
      { 0x110000000ull, 0x110010000ull },
      { 0x120000000ull, 0x120010000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a6[] = {
      { 0x101FF0000ull, 0x20000ull },
   };
   static const struct d3d12_resource_va_range w6[] = {
      { 0x102000000ull, 0x102010000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a7[] = {
      { 0x1FFFF0000ull, 0x20000ull },
   };
   static const struct d3d12_resource_va_range w7[] = {
      { 0x1FFFF0000ull, 0x200000000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a8[] = {
      { 0x300000000ull, 0x10000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a9[] = {
      { 0x110000000ull, 0ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a10[] = {
      { 0xFFFFFFFFFFFF0000ull, 0x20000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a11[] = {
      { BOARD_WINDOW_START, BOARD_WINDOW_SIZE },
   };
   static const struct d3d12_resource_va_range w11[] = {
      { BOARD_ADDRESS_HEAP_START, 0x200000000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a12[] = {
      { 0x110000000ull, 0x10000ull }, { 0x110000000ull, 0x10000ull },
   };
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a13[] = {
      { 0x1FFFF0000ull, 0x10000ull },
   };
   static const struct d3d12_resource_va_range w13[] = {
      { 0x1FFFF0000ull, 0x200000000ull },
   };
   /* 终点向上取整到 64 KiB 时跨过 2^64：取整前不跨，丢弃原因是取整后回绕。 */
   static const D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE a14[] = {
      { 0xFFFFFFFFFFFF0000ull, 0xF000ull },
   };
   struct d3d12_resource_va_range out[16];
   struct d3d12_resource_merge_drop drop;
   uint32_t out_n;
   uint32_t dropped;

   check_merge(a1, 1, w1, 1, 0, 1, NULL);
   check_merge(a2, 1, w2, 1, 0, 1, NULL);
   check_merge(a3, 2, w3, 1, 0, 2, NULL);
   check_merge(a4, 2, w4, 1, 0, 2, NULL);
   check_merge(a5, 2, w5, 2, 0, 2, NULL);
   check_merge(a6, 1, w6, 1, 0, 1, NULL);
   check_merge(a7, 1, w7, 1, 0, 1, NULL);
   check_merge(a8, 1, NULL, 0, 1, 0,
               "no part inside the GPU address heap");
   check_merge(a9, 1, NULL, 0, 1, 0, "size 0");
   check_merge(a10, 1, NULL, 0, 1, 0, "end wraps past 2^64");
   check_merge(a11, 1, w11, 1, 0, 1, NULL);
   check_merge(a12, 2, w1, 1, 0, 2, NULL);
   check_merge(a13, 1, w13, 1, 0, 1, NULL);
   check_merge(a14, 1, NULL, 0, 1, 0,
               "end wraps past 2^64 after alignment");

   /* 0 条输入：输出 0 条，两个输出计数为 0，第一条丢弃的序号为输入的条数。 */
   out_n = 0xFFFFFFFFu;
   dropped = 0xFFFFFFFFu;
   d3d12_resource_merge_reserved_ranges(NULL, 0, BOARD_ADDRESS_HEAP_START,
                                        BOARD_ADDRESS_HEAP_SIZE, out, &out_n,
                                        &drop, &dropped);
   CHECK(out_n == 0);
   CHECK(dropped == 0);
   CHECK(drop.index == 0 && drop.reason == NULL);
}

/* 加速结构缓冲：CreateCommittedResource3 仅带 RAYTRACING_ACCELERATION_STRUCTURE
 * 标志到达驱动时默认堆上应接受（返回 E_INVALIDARG 会被系统 D3D12Core 转为移除设
 * 备），CPU 可见的上传堆、回读堆仍拒绝。默认堆按 CPUPageProperty 认，不按
 * MemoryPool：UMA 上默认堆在 L0。最后一例是开发板实测的原值（vkd3d-proton
 * test_raytracing_acceleration_structure_validation，Flags=0x2090，默认堆）。 */
static void
case_rtas_buffer_flags(void)
{
   struct d3d12_resource_rules_error err;
   D3D12DDIARG_CREATERESOURCE_0109 desc;

   desc = make_buffer_desc(65536);
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)
      D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE;
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_resource_rtas_buffer_valid(
            &desc, (unsigned)D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, &err) == 1);

   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)(
      (unsigned)D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE |
      (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS);
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_resource_rtas_buffer_valid(
            &desc, (unsigned)D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, &err) == 1);

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_resource_rtas_buffer_valid(
            &desc, (unsigned)D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK, &err) == 0);
   CHECK(strcmp(err.field, "CPUPageProperty") == 0);
   CHECK(err.value == (unsigned)D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK);

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_resource_rtas_buffer_valid(
            &desc, (unsigned)D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE, &err) == 0);
   CHECK(strcmp(err.field, "CPUPageProperty") == 0);

   /* 开发板原值：Flags=0x2090（加速结构位 0x2000 | UAV 0x80 | 着色器资源 0x10），
    * 默认堆。按调用顺序推断，CreateCommittedResource3 只给加速结构位的那次调用
    * 到达驱动时也是这个值，驱动分不出应用给没给 UAV。 */
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)0x2090u;
   CHECK(((unsigned)desc.Flags &
          (unsigned)D3D12DDI_RESOURCE_FLAG_0088_RAYTRACING_ACCELERATION_STRUCTURE) != 0);
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_resource_rtas_buffer_valid(
            &desc, (unsigned)D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE, &err) == 1);
}

int
main(void)
{
   case_desc_accept();
   case_desc_reject();
   case_allocation_info();
   case_allocation_info_tight();
   case_allocation_info_api_size();
   case_placement();
   case_heap_categories();
   case_gpu_va();
   case_clip();
   case_merge();
   case_rtas_buffer_flags();

   printf("d3d12_resource_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
