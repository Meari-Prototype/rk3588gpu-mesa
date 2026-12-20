/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VK_KHR_external_memory_win32 判定与属性的主机单测。
 *
 * 主机上无法创建 panvk 设备（要 WDDM 分配），所以这里只测纯判定函数，输入用 SDK
 * 头文件里的真常量：
 *   - VkExternalMemoryHandleTypeFlagBits 的 Win32 各值与名字表逐个比对；
 *   - 六种 Win32 句柄的属性表：缓冲与图像各一行（D3D11 的两种句柄只用于图像），
 *     fd 类型与多位组合回落到现有规则；
 *   - 格式族：带类型 DXGI 格式要求 pipe 格式相同，无类型母格式接受族内成员；
 *     开发板实测的每种 DXGI 值与探针导入用的 VkFormat 各一组；
 *   - 查句柄属性收的类型：不透明句柄拒绝，D3D11 与 D3D12 的四种通过；
 *   - 采样数：D3D11 的两种与 D3D12_RESOURCE 句柄的图像只报 1 个采样点，
 *     基础查询报 1|4 时只留 1（开发板事实：D3D 建的共享纹理只有单采样布局）；
 *   - 判定入口：族表每个格式、两种深度格式、一种多平面格式与一维、三维图像 ×
 *     四组用途 × 两种平铺 × 六种句柄 × 建图标志 {0、多采样渲染到单采样、
 *     可变格式}，查询报可导出的组合建图与选定任一修饰符后的专用导出都不回
 *     不支持、打包成功并被本驱动的不透明句柄导入认得，查询报可导入的 D3D 纹理
 *     句柄组合建图与绑定都回可导入；只写堆的降级（多平面、深度、三维、多采样、
 *     表外修饰符、描述块核对不过）各写出字段；开发板实测的 BC1 与 RGBA8 sRGB
 *     导出仍写成资源；
 *   - 线性可用格式表（导出写头部用）：表内 8 种两侧对得上，表外格式取不到；
 *   - 行距：64 的倍数通过，不是 64 的倍数、0、装不下一行像素各拒绝一组；
 *   - allocationSize 与共享分配：按页取整后比。开发板实测 1920x1061 交换链图像的原值
 *     （PanVK 要 8151040、私有数据里请求 8148480）要通过，多 1 字节、多 1 页、
 *     1920x1080 装进 1920x1061 的分配都要拒绝；D3D11 的两种纹理句柄与
 *     D3D12_RESOURCE 不看 allocationSize（开发板实测 360448 对 352256、266240 对
 *     262144 都通过，内存对象大小取共享分配），其余三种照旧拒绝；
 *   - 导入的六种句柄：都收（关闭、多位、fd 类型与表外位拒绝），两种 KMT 类型按
 *     全局共享句柄打开；句柄与名字互斥、都不给、KMT 带名字三种拒绝；
 *   - 来源判定：开发板实测的 D3D11 纹理头部（256x256、行距 1024、BGRA8、单 mip）
 *     与 7 级 mip 的头部（256x256、行距 1024、RGBA8、alloc_size 352256）、
 *     交换链头部（1920x1061、行距 7680）、D3D12 共享堆的描述块（flags 0x1）与
 *     纹理描述块（flags 0x7）；AFBC 0x51、7 级 mip、2 层一组是合成输入，开发板
 *     未实测这一种；本驱动导出的非专用内存（1 MiB）。句柄类型与来源对不上、
 *     描述块不合格、两段私有数据都无效时各组拒绝并写出出错的字段与原值；
 *     D3D11 纹理句柄带开发板实测的纹理描述块（flags 0x7）按描述块收下，清掉
 *     CROSS_API、带深度模板资源标志、堆描述块各按第一处字段拒绝；头部 MipLevels
 *     或 ArraySize 为 0 写"is 0"拒绝；布局类别 4（D3D12 之间按同一组建图参数重建
 *     的深度模板布局）的描述块按两种 D3D12 句柄都拒绝，字段 layout_class、原值 4；
 *   - 导入内存的内存类型：开发板实测的 D3D12 默认堆（alloc_flags=0x1）不报主机
 *     可见的类型、上传堆报；本平台的类型表（设备不 IO 一致，类型 1 为 0x7）上，
 *     本驱动在类型 1 上导出、按类型 1 以不透明句柄导入成功；带主机缓存的类型在
 *     IO 一致的设备上同时主机一致，不因导入 BO 缺 WB_MMAP 剔除（同样的导出与
 *     导入成功），设备不 IO 一致时按 BO 标志剔除，memoryTypeIndex 的核对写出字段；缓冲与图像的专用分配要求与查询的 DEDICATED_ONLY 逐句柄一致；
 *     导出资源标志按 DXGI 格式去掉做不到的用途（R8G8B8A8_SRGB 不带 UAV、块压缩
 *     不带 RT 与 UAV）。
 *
 *   - 导入图像：带纹理句柄（D3D11 的两种与 D3D12_RESOURCE）只收二维、单采样、
 *     OPTIMAL 与 LINEAR，堆与不透明句柄不限；绑定判定的宽高、mip、层数、采样数、
 *     格式族与行距按开发板实测的纹理头部与描述块各输入一组（fmt_sweep
 *     的 9 种 64×64 头部各自的行距也逐个判可绑）；布局按描述用共用布局函数重算
 *     （单级单层给显式行距，多级多层不给），重算后的修饰符、mip 0 行距与布局
 *     总长按的两组总长（8151040 要重算、8148480 通过）与开发板实测 7 级 mip
 *     的 352256 核对；绑定偏移只收 0；同一基础格式
 *     的 SRGB 与 UNORM 配对按交换链的 WSI 放行（87 的纹理建 SRGB 图像），族内 UINT、
 *     SINT、SNORM 等仍拒绝；专用分配的句柄类型只含 D3D11 的两种与 D3D12_RESOURCE；
 *
 *   - 导出：类型只收恰好一位 OPAQUE_WIN32 或 OPAQUE_WIN32_KMT（两位同时给、fd、
 *     D3D 的句柄与表外位拒绝）；打包的头部与描述块逐字段核（非专用的 1 MiB、
 *     专用的 256×256 线性与 u-interleaved、CPU 可见的图像、7 级 mip 的图像），
 *     打包结果过 pan_wddm_shared_desc_check、带本驱动导出的标记位、来源判定判为
 *     本驱动导出（标记位清掉时拒绝）；
 *
 *   - 建图选修饰符：可导出成资源的图像（不透明句柄，判定入口在修饰符未定时报
 *     EXPORT_RESOURCE）候选限为可共享布局表三种；族表每个格式 × 用途 × 建图标志
 *     × 两种平铺 × PANVK_DEBUG 三档按模拟的选修饰符循环选出的修饰符都在表内；
 *     pan_format.h 候选表每一项作修饰符输入；第 15 包导出给 D3D12 的 BC1 与
 *     RGBA8 sRGB 选出开发板的 0x0 与 0x51；
 *   - 不透明句柄导入：描述块 0x51、导入方选线性（PANVK_DEBUG=linear）按修饰符
 *     拒绝，行距与总长不同各拒绝，只写堆的导出不核；
 *   - D3D 纹理句柄的 LINEAR 图像建图行距：D3D11 两种按 256 对齐（开发板实测的
 *     头部行距），D3D12_RESOURCE 按 64 对齐（开发板实测的行主序纹理），其余不给；
 *   - 判定入口的交叉核对另按一级一层、7 级、6 层、7 级 6 层四种形状核导出打包与
 *     D3D 纹理句柄的绑定判定（查询对 Win32 句柄不把级数、层数压成 1）；
 *   - 行距不对齐的原因短语写出修饰符实际的对齐（线性 64、交错 4、AFBC 16）；
 *   - 多采样渲染到单采样：驱动内部的多采样子图像绑定时不按导入描述块核，应用
 *     图像按来源核（本驱动导出、D3D12 堆、按描述重算）。
 *
 *   - 驱动 UUID 两侧一致：Vulkan 一侧（driverUUID）与 OpenCL 一侧都对同一组
 *     （版本号、提交号）调 pan_driver_uuid，要求串与 16 字节逐字节相同、串里不含
 *     编译时刻与驱动文件名（pan_driver_uuid.h）。
 *
 * 表里的数字与 SDK 常量的对应关系在 test_sdk_constants() 里逐条比对，SDK 改了
 * 取值这里会先失败。
 */
// 文档：VK-DEV-W32X

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* VK_USE_PLATFORM_WIN32_KHR 由 meson 的 c_args 传进来（与驱动同一口径） */
#include <vulkan/vulkan_core.h>

#include "panvk_ext_mem_win32.h"
#include "panvk_image_mod_rules.h"

/* 绑定时核导入描述的纯函数（三个打开方共用，链 libpanfrost） */
#include "lib/pan_wddm_shared_layout.h"

/* 驱动 UUID 的串与取法（Vulkan 一侧与 OpenCL 一侧共用那一份） */
#include "lib/pan_driver_uuid.h"

/* 独立的摘要入口（_mesa_sha1_compute）：与 pan_driver_uuid.h 里的
 * SHA1Init/SHA1Update/SHA1Final 是同一套 BLAKE3，用来核对两侧取法相同 */
#include "util/mesa-sha1.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 绑定时核导入描述的走法，与 panvk_image.c 的 panvk_image_check_imported_layout
 * 相同：描述块来源（has_block）交 pan_wddm_shared_layout_check，头部来源交
 * pan_wddm_shared_layout_check_head（分配取导入描述的 size）。图像一侧的事实由用例
 * 给修饰符、第 0 级行距与总长；单层单平面的层距与平面 1 起点为 0。回第一处差异的
 * 项，diff 写字段、两侧的值与原因 */
static enum pan_wddm_shared_diff_item
import_layout_check(const struct panvk_ext_mem_win32_import_desc *d,
                    uint64_t modifier, uint64_t row_pitch, uint64_t image_size,
                    struct pan_wddm_shared_diff *diff)
{
   const struct pan_wddm_shared_layout_facts facts = {
      .modifier = modifier,
      .plane_count = 1,
      .row_pitch = row_pitch,
      .image_size = image_size,
   };

   if (d->has_block)
      (void)pan_wddm_shared_layout_check(&d->block, &facts, diff);
   else
      (void)pan_wddm_shared_layout_check_head(d->modifier, d->pitch, d->size,
                                              &facts, diff);
   return diff->item;
}

/* 表里的取值必须与 SDK 的枚举一致：不一致说明本文件的常量抄错了 */
static void
test_sdk_constants(void)
{
   CHECK(PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT ==
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
         "OPAQUE_WIN32_BIT 0x%x != SDK 0x%x", PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_BIT,
         (unsigned)VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT ==
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
         "OPAQUE_WIN32_KMT_BIT 0x%x != SDK 0x%x",
         PANVK_EXT_MEM_WIN32_OPAQUE_WIN32_KMT_BIT,
         (unsigned)VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT);
   CHECK(PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT ==
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
         "D3D11_TEXTURE_BIT 0x%x != SDK 0x%x",
         PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT,
         (unsigned)VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT);
   CHECK(PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT ==
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
         "D3D11_TEXTURE_KMT_BIT 0x%x != SDK 0x%x",
         PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT,
         (unsigned)VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT);
   CHECK(PANVK_EXT_MEM_WIN32_D3D12_HEAP_BIT ==
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
         "D3D12_HEAP_BIT 0x%x != SDK 0x%x", PANVK_EXT_MEM_WIN32_D3D12_HEAP_BIT,
         (unsigned)VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT);
   CHECK(PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT ==
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
         "D3D12_RESOURCE_BIT 0x%x != SDK 0x%x",
         PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT,
         (unsigned)VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT);

   /* 表里的 VkFormat 与 DXGI_FORMAT 对得上 */
   const struct {
      uint32_t vk, dxgi, bpp;
   } table[] = {
      { VK_FORMAT_B8G8R8A8_UNORM, 87, 4 },
      { VK_FORMAT_B8G8R8A8_SRGB, 91, 4 },
      { VK_FORMAT_R8G8B8A8_UNORM, 28, 4 },
      { VK_FORMAT_R8G8B8A8_SRGB, 29, 4 },
      { VK_FORMAT_A2B10G10R10_UNORM_PACK32, 24, 4 },
      { VK_FORMAT_R16G16B16A16_SFLOAT, 10, 8 },
      { VK_FORMAT_B5G6R5_UNORM_PACK16, 85, 2 },
      { VK_FORMAT_B5G5R5A1_UNORM_PACK16, 86, 2 },
   };

   uint32_t count;
   panvk_ext_mem_win32_formats(&count);
   CHECK(count == sizeof(table) / sizeof(table[0]),
         "the linear table has %u rows, expected %u", count,
         (unsigned)(sizeof(table) / sizeof(table[0])));

   for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      const struct panvk_ext_mem_win32_format *by_dxgi =
         panvk_ext_mem_win32_format_from_dxgi(table[i].dxgi);

      CHECK(by_dxgi != NULL, "DXGI_FORMAT %u missing from the table",
            table[i].dxgi);
      if (by_dxgi)
         CHECK(by_dxgi->vk_format == table[i].vk && by_dxgi->bpp == table[i].bpp,
               "DXGI_FORMAT %u maps to VkFormat %u bpp %u, expected %u/%u",
               table[i].dxgi, by_dxgi->vk_format, by_dxgi->bpp, table[i].vk,
               table[i].bpp);
   }

   /* 导入内存类型判定用的三个内存属性位 */
   CHECK(PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_VISIBLE ==
               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT &&
            PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_COHERENT ==
               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT &&
            PANVK_EXT_MEM_VK_MEMORY_PROPERTY_HOST_CACHED ==
               VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
         "memory property constants differ from the SDK");
}

/* 句柄类型的名字表：日志里写名字（六种句柄的收与拒见 test_import_handle_types） */
static void
test_handle_types(void)
{
   /* 名字表覆盖 6 个 Win32 值 */
   CHECK(strcmp(panvk_ext_mem_win32_handle_type_name(
                   VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT),
                "D3D11_TEXTURE_BIT") == 0,
         "D3D11_TEXTURE_BIT name is %s",
         panvk_ext_mem_win32_handle_type_name(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT));
   CHECK(strstr(panvk_ext_mem_win32_handle_type_name(0x40000000u), "unknown") !=
            NULL,
         "unknown handle type has no name");
}

/* 线性可用表（导出写头部用）之外的 DXGI 格式取不到：0（UNKNOWN）、
 * 2（R32G32B32A32_FLOAT）、31（R8G8B8A8_SNORM）、45（D24S8）、103（NV12） */
static void
test_formats(void)
{
   const uint32_t rejected_dxgi[] = { 0, 2, 31, 45, 103 };

   for (unsigned i = 0; i < sizeof(rejected_dxgi) / sizeof(rejected_dxgi[0]);
        i++)
      CHECK(panvk_ext_mem_win32_format_from_dxgi(rejected_dxgi[i]) == NULL,
            "DXGI_FORMAT %u should not be in the linear table",
            rejected_dxgi[i]);
}

/* 行距：64 的倍数通过；不是 64 的倍数、0、装不下一行像素各一组 */
static void
test_pitch(void)
{
   /* 1920 宽的 BGRA8：一行 7680 字节，正好 120 × 64 */
   CHECK(panvk_ext_mem_win32_check_pitch(7680, 1920, 4) == PANVK_EXT_MEM_WIN32_OK,
         "7680 should be accepted for 1920x4");
   /* 按 256 字节对齐的常见行距试一组上限（7680 向上对齐到 7936） */
   CHECK(panvk_ext_mem_win32_check_pitch(7936, 1920, 4) == PANVK_EXT_MEM_WIN32_OK,
         "7936 (256-aligned) should be accepted");
   /* 最小的 64 */
   CHECK(panvk_ext_mem_win32_check_pitch(64, 16, 4) == PANVK_EXT_MEM_WIN32_OK,
         "64 should be accepted for 16 pixels of BGRA8");

   /* 不是 64 的倍数 */
   CHECK(panvk_ext_mem_win32_check_pitch(7681, 1920, 4) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
         "7681 is not a multiple of 64");
   CHECK(panvk_ext_mem_win32_check_pitch(1008, 250, 4) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
         "1008 is not a multiple of 64");
   /* 0 与空宽度 */
   CHECK(panvk_ext_mem_win32_check_pitch(0, 1920, 4) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
         "pitch 0 must be rejected");
   CHECK(panvk_ext_mem_win32_check_pitch(0, 0, 4) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
         "pitch 0 with width 0 must be rejected");
   /* 装不下一行：1920 × 4 = 7680 > 7616（119 × 64） */
   CHECK(panvk_ext_mem_win32_check_pitch(7616, 1920, 4) ==
            PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL,
         "7616 is too small for 1920 pixels of BGRA8");
   CHECK(panvk_ext_mem_win32_check_pitch(64, 32, 4) ==
            PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL,
         "64 is too small for 32 pixels of BGRA8");

   /* 每个状态（OK 与计数项之外）都有一句原因文字，日志里不写"unknown" */
   for (int st = PANVK_EXT_MEM_WIN32_OK + 1; st < PANVK_EXT_MEM_WIN32_STATUS_COUNT;
        st++)
      CHECK(strcmp(panvk_ext_mem_win32_status_name(
                      (enum panvk_ext_mem_win32_status)st),
                   "unknown") != 0,
            "status %d has no reason text", st);
}

/* PanVK 的线性单平面图像内存需求：行距按 64 字节对齐，整块按 4 KiB 取整
 * （pan_mod.c 的 pan_mod_linear_init_slice_layout 与 pan_layout.c 的
 * data_size_B）。只为了在这里按驱动的算法算出 WSI 给的 allocationSize */
static uint64_t
panvk_linear_size(uint32_t width, uint32_t height, uint32_t bpp)
{
   const uint64_t row = ((uint64_t)width * bpp + 63) & ~(uint64_t)63;

   return (row * height + 4095) & ~(uint64_t)4095;
}

/* allocationSize 与共享分配：按页取整后比 */
static void
test_size(void)
{
   /* 开发板原值：交换链图像 1920x1061、行距 7680、私有数据里的请求字节数
    * 8148480，WSI 按图像的内存需求给的 allocationSize 被拒
    *；
    * KMD 建的分配是 0x7C6000 = 8151040
    *  */
   const uint64_t board_shared = 8148480;
   const uint64_t board_wanted = panvk_linear_size(1920, 1061, 4);

   CHECK(board_shared == 7680ull * 1061, "board shared size %" PRIu64,
         board_shared);
   CHECK(board_wanted == 8151040, "PanVK wants %" PRIu64 " for 1920x1061",
         board_wanted);
   CHECK(panvk_ext_mem_win32_shared_capacity(board_shared) == 0x7C6000,
         "capacity of %" PRIu64 " is %" PRIu64, board_shared,
         panvk_ext_mem_win32_shared_capacity(board_shared));
   CHECK(panvk_ext_mem_win32_check_size(board_wanted, board_shared) ==
            PANVK_EXT_MEM_WIN32_OK,
         "1920x1061: %" PRIu64 " bytes should fit the shared allocation",
         board_wanted);
   /* 不取整的比法正是开发板的拒绝 */
   CHECK(board_wanted > board_shared, "the board rejection needs wanted > requested");

   /* 真正装不下的仍拒绝：多 1 字节就跨进下一页 */
   CHECK(panvk_ext_mem_win32_check_size(board_wanted + 1, board_shared) ==
            PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL,
         "one byte past the last page must be rejected");
   CHECK(panvk_ext_mem_win32_check_size(board_wanted + 4096, board_shared) ==
            PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL,
         "one page past the allocation must be rejected");
   /* 别的纹理导进来：1920x1080 的分配给 1920x1061 用够，反过来不够 */
   CHECK(panvk_ext_mem_win32_check_size(panvk_linear_size(1920, 1061, 4),
                                        7680ull * 1080) == PANVK_EXT_MEM_WIN32_OK,
         "1920x1061 fits a 1920x1080 allocation");
   CHECK(panvk_ext_mem_win32_check_size(panvk_linear_size(1920, 1080, 4),
                                        board_shared) ==
            PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL,
         "1920x1080 must not fit the 1920x1061 allocation");

   /* 开发板原值：vkinterop 的 256x256，请求字节数本来就是整页
    *  */
   CHECK(panvk_ext_mem_win32_check_size(panvk_linear_size(256, 256, 4), 262144) ==
            PANVK_EXT_MEM_WIN32_OK,
         "256x256 should fit 262144 bytes");
   /* 开发板原值：dwm 建的 1920x1080 主表面，8294400 字节也是整页
    *  */
   CHECK(panvk_ext_mem_win32_check_size(panvk_linear_size(1920, 1080, 4),
                                        8294400) == PANVK_EXT_MEM_WIN32_OK,
         "1920x1080 should fit 8294400 bytes");

   /* D3D 侧行距按 256 字节对齐、PanVK 按 64：宽度不是 64 像素倍数时 D3D 的分配
    * 更大，PanVK 要的总能放下。1000 宽：PanVK 行距 4032、D3D 4096 */
   CHECK(panvk_ext_mem_win32_check_size(panvk_linear_size(1000, 777, 4),
                                        4096ull * 777) == PANVK_EXT_MEM_WIN32_OK,
         "1000x777 should fit a 4096-pitch allocation");

   /* 取整的边界：0、1、正好一页、一页加 1 */
   CHECK(panvk_ext_mem_win32_shared_capacity(0) == 0, "capacity of 0");
   CHECK(panvk_ext_mem_win32_shared_capacity(1) == 4096, "capacity of 1");
   CHECK(panvk_ext_mem_win32_shared_capacity(4096) == 4096, "capacity of 4096");
   CHECK(panvk_ext_mem_win32_shared_capacity(4097) == 8192, "capacity of 4097");
   CHECK(panvk_ext_mem_win32_check_size(0, 0) == PANVK_EXT_MEM_WIN32_OK,
         "0 bytes fit 0 bytes");
   CHECK(panvk_ext_mem_win32_check_size(1, 0) == PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL,
         "1 byte does not fit an empty allocation");
}

/* 导入的大小：D3D11 的两种纹理句柄与 D3D12_RESOURCE 不看 allocationSize，内存对象
 * 大小取共享分配；其余三种照旧核 allocationSize。
 *
 * 开发板实测（vkinterop -ext d3d11）：7 级 mip 的最优排布
 * 图像，应用照 vkGetImageMemoryRequirements 填 allocationSize 360448，D3D11 一侧
 * alloc_size 352256，不取整时被拒（"360448 bytes wanted ... 352256 bytes
 * requested"）；四项 1 级的 256x256 纹理 alloc_size 262144，PanVK 要的大小大于
 * 它（按 AFBC 的隐式布局，pan_wddm_shared_layout_test 打出的 INFO 行）。 */
static void
test_import_size(void)
{
   static const struct {
      uint32_t handle_type;
      uint64_t allocation_size;
      uint64_t shared_size;
      enum panvk_ext_mem_win32_status status;
      uint64_t size;
      const char *what;
   } cases[] = {
      /* 开发板实测的两组：按最优排布的图像要的比共享分配大，照样通过 */
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, 360448, 352256,
        PANVK_EXT_MEM_WIN32_OK, 352256, "board 7-mip D3D11_TEXTURE" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, 266240, 262144,
        PANVK_EXT_MEM_WIN32_OK, 262144, "board 1-mip D3D11_TEXTURE" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT, 266240, 262144,
        PANVK_EXT_MEM_WIN32_OK, 262144, "board 1-mip D3D11_TEXTURE_KMT" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, 360448, 352256,
        PANVK_EXT_MEM_WIN32_OK, 352256, "7-mip D3D12_RESOURCE" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, 266240, 262144,
        PANVK_EXT_MEM_WIN32_OK, 262144, "1-mip D3D12_RESOURCE" },
      /* allocationSize 被忽略：0、比分配小、远大于分配都取共享分配的大小；
       * 请求字节数不是整页时取按页取整后的大小（与 BO 同一口径） */
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, 0, 352256,
        PANVK_EXT_MEM_WIN32_OK, 352256, "allocationSize 0 is ignored" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, 4096, 8148480,
        PANVK_EXT_MEM_WIN32_OK, 8151040, "a small allocationSize is ignored" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT, UINT64_MAX, 8148480,
        PANVK_EXT_MEM_WIN32_OK, 8151040, "UINT64_MAX is ignored" },
      /* 其余三种照旧：大于共享分配拒绝，原因不变 */
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, 266240, 262144,
        PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL, 0, "OPAQUE_WIN32 too large" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT, 266240, 262144,
        PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL, 0, "OPAQUE_WIN32_KMT too large" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, 266240, 262144,
        PANVK_EXT_MEM_WIN32_SIZE_TOO_SMALL, 0, "D3D12_HEAP too large" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, 262144, 262144,
        PANVK_EXT_MEM_WIN32_OK, 262144, "OPAQUE_WIN32 equal" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, 65536, 1048576,
        PANVK_EXT_MEM_WIN32_OK, 65536, "D3D12_HEAP smaller keeps allocationSize" },
      /* 页内取整同 check_size：交换链的 1920x1061 */
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, 8151040, 8148480,
        PANVK_EXT_MEM_WIN32_OK, 8151040, "OPAQUE_WIN32 within the last page" },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint64_t size = 0xdeadbeef;
      const enum panvk_ext_mem_win32_status status =
         panvk_ext_mem_win32_import_size(cases[i].handle_type,
                                         cases[i].allocation_size,
                                         cases[i].shared_size, &size);

      CHECK(status == cases[i].status, "%s: status %s, want %s", cases[i].what,
            panvk_ext_mem_win32_status_name(status),
            panvk_ext_mem_win32_status_name(cases[i].status));
      if (cases[i].status == PANVK_EXT_MEM_WIN32_OK) {
         CHECK(size == cases[i].size, "%s: size %" PRIu64 ", want %" PRIu64,
               cases[i].what, size, cases[i].size);
      } else {
         CHECK(size == 0xdeadbeef, "%s: a rejection must not write the size",
               cases[i].what);
         CHECK(strcmp(panvk_ext_mem_win32_status_name(status),
                      "allocationSize is larger than the shared allocation") == 0,
               "%s: the size reason string must stay", cases[i].what);
      }
   }

   /* 规范列的三种句柄之外不取系统的大小（含 0、多位与表外位） */
   CHECK(panvk_ext_mem_win32_size_from_os(VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT) &&
            panvk_ext_mem_win32_size_from_os(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT) &&
            panvk_ext_mem_win32_size_from_os(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT),
         "the three texture handle types take the size from the OS");
   CHECK(!panvk_ext_mem_win32_size_from_os(0) &&
            !panvk_ext_mem_win32_size_from_os(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT) &&
            !panvk_ext_mem_win32_size_from_os(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT) &&
            !panvk_ext_mem_win32_size_from_os(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT) &&
            !panvk_ext_mem_win32_size_from_os(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT |
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT) &&
            !panvk_ext_mem_win32_size_from_os(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT),
         "other handle types keep allocationSize");
}

/* 设备查询侧：Windows 上不报 fd 句柄类型，与创建侧一致。
 *
 * 开发板实测：dEQP-VK.drm_format_modifiers.bound_to_dma_buf.* 按
 * handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT（0x200）查
 * vkGetPhysicalDeviceImageFormatProperties2，查到可导出位之后 vkCreateImage 回
 * VK_ERROR_INVALID_EXTERNAL_HANDLE。查询侧在 Windows 上对 0x200 必须不可支持 */
static void
test_query_side(void)
{
   const uint32_t fd_types = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT |
                             VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

   /* 头文件里查询侧的常量与 SDK 的枚举一致 */
   CHECK(PANVK_EXT_MEM_OPAQUE_FD_BIT ==
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
         "OPAQUE_FD_BIT 0x%x != SDK", PANVK_EXT_MEM_OPAQUE_FD_BIT);
   CHECK(PANVK_EXT_MEM_DMA_BUF_BIT ==
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT &&
            PANVK_EXT_MEM_DMA_BUF_BIT == 0x200,
         "DMA_BUF_BIT 0x%x != SDK / board value 0x200", PANVK_EXT_MEM_DMA_BUF_BIT);
   CHECK(PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT ==
            VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT,
         "FEATURE_EXPORTABLE_BIT 0x%x != SDK",
         PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT);
   CHECK(PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT ==
            VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT,
         "FEATURE_IMPORTABLE_BIT 0x%x != SDK",
         PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT);

   /* 图像查询用的可支持 fd 类型：Windows 上为空，其它平台是上游的两位 */
   CHECK(panvk_ext_mem_query_fd_handle_types(true) == 0,
         "Windows reports fd handle types 0x%x on the query side",
         panvk_ext_mem_query_fd_handle_types(true));
   CHECK(panvk_ext_mem_query_fd_handle_types(false) == fd_types,
         "non-Windows fd handle types are 0x%x, expected 0x%x",
         panvk_ext_mem_query_fd_handle_types(false), fd_types);
   /* Windows 上查询侧报的 fd 类型为空：创建侧（vkAllocateMemory）拒绝 fd 导入
    * 与导出，六种 Win32 句柄另交判定入口（test_plan_cross 交叉核对） */
   for (uint32_t bit = 1; bit != 0; bit <<= 1)
      CHECK((panvk_ext_mem_query_fd_handle_types(true) & bit) == 0,
            "Windows reports fd handle type 0x%x on the query side", bit);

   /* 缓冲查询里属性表以外的类型，Windows：三个字段都是 0、0、请求的类型（六种
    * Win32 句柄不走这条，D3D11_TEXTURE_BIT 一行只核作为最后的处理规则不报可导入） */
   const struct {
      uint32_t handle_type;
      const char *name;
      uint32_t features;
   } win_cases[] = {
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, "OPAQUE_FD_BIT", 0 },
      /* 开发板用例传的值 */
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, "DMA_BUF_BIT (0x200)", 0 },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, "D3D11_TEXTURE_BIT", 0 },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, "OPAQUE_WIN32_BIT", 0 },
      { 0, "handleType 0", 0 },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT |
           VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
        "DMA_BUF_BIT|D3D11_TEXTURE_BIT", 0 },
   };

   for (unsigned i = 0; i < sizeof(win_cases) / sizeof(win_cases[0]); i++) {
      const struct panvk_ext_mem_query_props p =
         panvk_ext_mem_query_buffer(win_cases[i].handle_type, true);

      CHECK(p.features == win_cases[i].features,
            "Windows buffer query %s: features 0x%x, expected 0x%x",
            win_cases[i].name, p.features, win_cases[i].features);
      CHECK(p.export_from_imported == 0,
            "Windows buffer query %s: exportFromImportedHandleTypes 0x%x, "
            "expected 0", win_cases[i].name, p.export_from_imported);
      CHECK(p.compatible == win_cases[i].handle_type,
            "Windows buffer query %s: compatibleHandleTypes 0x%x, expected 0x%x",
            win_cases[i].name, p.compatible, win_cases[i].handle_type);
   }

   /* 缓冲查询，其它平台：fd 类型照上游报可导出与可导入，两位互相兼容；
    * Win32 的句柄类型不报 */
   const uint32_t fd_each[] = {
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
   };
   for (unsigned i = 0; i < sizeof(fd_each) / sizeof(fd_each[0]); i++) {
      const struct panvk_ext_mem_query_props p =
         panvk_ext_mem_query_buffer(fd_each[i], false);

      CHECK(p.features == (VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT |
                           VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) &&
               p.export_from_imported == fd_types && p.compatible == fd_types,
            "non-Windows buffer query 0x%x: features 0x%x export 0x%x "
            "compatible 0x%x", fd_each[i], p.features, p.export_from_imported,
            p.compatible);
   }

   const struct panvk_ext_mem_query_props d3d =
      panvk_ext_mem_query_buffer(VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
                                 false);
   CHECK(d3d.features == 0 &&
            d3d.compatible == VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
         "non-Windows buffer query D3D11_TEXTURE_BIT: features 0x%x compatible "
         "0x%x", d3d.features, d3d.compatible);
}

/* 六种 Win32 句柄的属性表：缓冲与图像各一行。数值照设计定下的表：
 *   OPAQUE_WIN32、OPAQUE_WIN32_KMT：可导出、可导入（0x6），兼容的只有自身；
 *   D3D11_TEXTURE、D3D11_TEXTURE_KMT：只用于图像，可导入且只能专用分配（0x5）；
 *   D3D12_HEAP：可导入（0x4）；D3D12_RESOURCE：可导入且只能专用分配（0x5）。
 * 导入的内存不再导出，exportFromImportedHandleTypes 一律为 0。 */
static void
test_handle_properties(void)
{
   CHECK(PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT ==
            VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT,
         "DEDICATED_ONLY_BIT 0x%x != SDK 0x%x",
         PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT,
         (unsigned)VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT);
   CHECK(PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT == 0x8 &&
            PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT == 0x10 &&
            PANVK_EXT_MEM_WIN32_D3D12_HEAP_BIT == 0x20 &&
            PANVK_EXT_MEM_WIN32_D3D12_RESOURCE_BIT == 0x40,
         "Win32 handle type values differ from the board readings");

   const uint32_t importable = VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
   const uint32_t exportable_importable =
      VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT |
      VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
   const uint32_t dedicated_importable =
      VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT |
      VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;

   const struct {
      uint32_t handle_type;
      enum panvk_ext_mem_win32_kind kind;
      const char *name;
      uint32_t features;
   } cases[] = {
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
        PANVK_EXT_MEM_WIN32_BUFFER, "OPAQUE_WIN32_BIT buffer",
        exportable_importable },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
        PANVK_EXT_MEM_WIN32_IMAGE, "OPAQUE_WIN32_BIT image",
        exportable_importable },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
        PANVK_EXT_MEM_WIN32_BUFFER, "OPAQUE_WIN32_KMT_BIT buffer",
        exportable_importable },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
        PANVK_EXT_MEM_WIN32_IMAGE, "OPAQUE_WIN32_KMT_BIT image",
        exportable_importable },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
        PANVK_EXT_MEM_WIN32_IMAGE, "D3D11_TEXTURE_BIT image",
        dedicated_importable },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
        PANVK_EXT_MEM_WIN32_BUFFER, "D3D11_TEXTURE_BIT buffer", 0 },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
        PANVK_EXT_MEM_WIN32_IMAGE, "D3D11_TEXTURE_KMT_BIT image",
        dedicated_importable },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
        PANVK_EXT_MEM_WIN32_BUFFER, "D3D11_TEXTURE_KMT_BIT buffer", 0 },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
        PANVK_EXT_MEM_WIN32_BUFFER, "D3D12_HEAP_BIT buffer", importable },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
        PANVK_EXT_MEM_WIN32_IMAGE, "D3D12_HEAP_BIT image", importable },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
        PANVK_EXT_MEM_WIN32_BUFFER, "D3D12_RESOURCE_BIT buffer",
        dedicated_importable },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
        PANVK_EXT_MEM_WIN32_IMAGE, "D3D12_RESOURCE_BIT image",
        dedicated_importable },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct panvk_ext_mem_query_props p;
      const bool handled =
         panvk_ext_mem_win32_props(cases[i].kind, cases[i].handle_type, &p);

      CHECK(handled, "%s: not handled by the property table", cases[i].name);
      if (!handled)
         continue;
      CHECK(p.features == cases[i].features,
            "%s: features 0x%x, expected 0x%x", cases[i].name, p.features,
            cases[i].features);
      CHECK(p.export_from_imported == 0,
            "%s: exportFromImportedHandleTypes 0x%x, expected 0",
            cases[i].name, p.export_from_imported);
      CHECK(p.compatible == cases[i].handle_type,
            "%s: compatibleHandleTypes 0x%x, expected the requested 0x%x",
            cases[i].name, p.compatible, cases[i].handle_type);
   }

   /* 表外的输入由调用方按平台规则回答：fd 类型、两位与 0 都不进表。
    * 现有规则（Windows）：三个字段是 0、0、请求的类型 */
   const struct {
      uint32_t handle_type;
      const char *name;
   } fallback[] = {
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT |
           VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
        "OPAQUE_WIN32_BIT|OPAQUE_WIN32_KMT_BIT" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, "OPAQUE_FD_BIT" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, "DMA_BUF_BIT (0x200)" },
      { 0, "handleType 0" },
   };

   for (unsigned i = 0; i < sizeof(fallback) / sizeof(fallback[0]); i++) {
      struct panvk_ext_mem_query_props p;

      CHECK(!panvk_ext_mem_win32_props(PANVK_EXT_MEM_WIN32_BUFFER,
                                       fallback[i].handle_type, &p),
            "%s must not be handled as a Win32 buffer type",
            fallback[i].name);
      CHECK(!panvk_ext_mem_win32_props(PANVK_EXT_MEM_WIN32_IMAGE,
                                       fallback[i].handle_type, &p),
            "%s must not be handled as a Win32 image type", fallback[i].name);

      const struct panvk_ext_mem_query_props rule =
         panvk_ext_mem_query_buffer(fallback[i].handle_type, true);

      CHECK(rule.features == 0 && rule.export_from_imported == 0 &&
               rule.compatible == fallback[i].handle_type,
            "%s: fallback rule gives features 0x%x export 0x%x compatible 0x%x",
            fallback[i].name, rule.features, rule.export_from_imported,
            rule.compatible);
   }
}

/* 格式族：带类型 DXGI 格式要求 pipe 格式逐个相同，无类型母格式接受族内任一成员。
 * pipe 格式取值是 vk_format_to_pipe_format 对注释里那个 VkFormat 的回答
 * （vulkan/util/vk_format.c 的表），DXGI 值取自开发板事实。 */
static void
test_format_family(void)
{
   /* DXGI 取值照 shared/dxgiformat.h：27 R8G8B8A8_TYPELESS、28 R8G8B8A8_UNORM、
    * 90 B8G8R8A8_TYPELESS。本测试只编在主机上，不包含 SDK 的 DXGI 头 */
   CHECK(panvk_ext_mem_win32_format_family(27, PIPE_FORMAT_R8G8B8A8_UINT) ==
            PANVK_EXT_MEM_WIN32_OK,
         "R8G8B8A8_TYPELESS with an R8G8B8A8_UINT image must be compatible");
   CHECK(panvk_ext_mem_win32_format_family(28,
                                           PIPE_FORMAT_R8G8B8A8_UNORM) ==
            PANVK_EXT_MEM_WIN32_OK,
         "R8G8B8A8_UNORM with an R8G8B8A8_UNORM image must be compatible");
   CHECK(panvk_ext_mem_win32_format_family(28,
                                           PIPE_FORMAT_B8G8R8A8_UNORM) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
         "R8G8B8A8_UNORM with a B8G8R8A8 image must not be compatible");
   CHECK(panvk_ext_mem_win32_format_family(90,
                                           PIPE_FORMAT_B8G8R8A8_SRGB) ==
            PANVK_EXT_MEM_WIN32_OK,
         "B8G8R8A8_TYPELESS with a B8G8R8A8_SRGB image must be compatible");

   /* 无类型族的全部成员都要通过，族外的不通过 */
   const uint32_t rgba8_pipes[] = {
      PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_FORMAT_R8G8B8A8_SRGB,
      PIPE_FORMAT_R8G8B8A8_UINT, PIPE_FORMAT_R8G8B8A8_SNORM,
      PIPE_FORMAT_R8G8B8A8_SINT,
   };
   for (unsigned i = 0; i < sizeof(rgba8_pipes) / sizeof(rgba8_pipes[0]); i++)
      CHECK(panvk_ext_mem_win32_format_family(27, rgba8_pipes[i]) ==
               PANVK_EXT_MEM_WIN32_OK,
            "R8G8B8A8_TYPELESS must accept pipe format 0x%x", rgba8_pipes[i]);

   const uint32_t bgra8_pipes[] = { PIPE_FORMAT_B8G8R8A8_UNORM,
                                    PIPE_FORMAT_B8G8R8A8_SRGB };
   for (unsigned i = 0; i < sizeof(bgra8_pipes) / sizeof(bgra8_pipes[0]); i++)
      CHECK(panvk_ext_mem_win32_format_family(90, bgra8_pipes[i]) ==
               PANVK_EXT_MEM_WIN32_OK,
            "B8G8R8A8_TYPELESS must accept pipe format 0x%x", bgra8_pipes[i]);
   CHECK(panvk_ext_mem_win32_format_family(90, PIPE_FORMAT_R8G8B8A8_UNORM) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
         "B8G8R8A8_TYPELESS with an R8G8B8A8 image must not be compatible");

   /* 开发板实测的九种格式（fmt_sweep 的 DXGI 值）与探针导入用的 VkFormat */
   const struct {
      uint32_t dxgi;
      uint32_t pipe;
      const char *vk_name;
   } board[] = {
      { 28, PIPE_FORMAT_R8G8B8A8_UNORM, "VK_FORMAT_R8G8B8A8_UNORM" },
      { 29, PIPE_FORMAT_R8G8B8A8_SRGB, "VK_FORMAT_R8G8B8A8_SRGB" },
      { 27, PIPE_FORMAT_R8G8B8A8_UINT, "VK_FORMAT_R8G8B8A8_UINT" },
      { 91, PIPE_FORMAT_B8G8R8A8_SRGB, "VK_FORMAT_B8G8R8A8_SRGB" },
      { 24, PIPE_FORMAT_R10G10B10A2_UNORM,
        "VK_FORMAT_A2B10G10R10_UNORM_PACK32" },
      { 10, PIPE_FORMAT_R16G16B16A16_FLOAT,
        "VK_FORMAT_R16G16B16A16_SFLOAT" },
      { 2, PIPE_FORMAT_R32G32B32A32_FLOAT, "VK_FORMAT_R32G32B32A32_SFLOAT" },
      { 57, PIPE_FORMAT_R16_UINT, "VK_FORMAT_R16_UINT" },
      { 61, PIPE_FORMAT_R8_UNORM, "VK_FORMAT_R8_UNORM" },
   };
   for (unsigned i = 0; i < sizeof(board) / sizeof(board[0]); i++) {
      CHECK(panvk_ext_mem_win32_format_family(board[i].dxgi, board[i].pipe) ==
               PANVK_EXT_MEM_WIN32_OK,
            "board format %s (DXGI %u) must be compatible", board[i].vk_name,
            board[i].dxgi);
      CHECK(panvk_ext_mem_win32_pipe_has_dxgi(board[i].pipe),
            "board format %s must have a DXGI format", board[i].vk_name);
   }

   /* DXGI_FORMAT_UNKNOWN（0）、表外值与视频、深度格式都不相容。深度格式的取值：
    * 55 D16_UNORM、40 D32_FLOAT；视频格式 103 NV12 */
   CHECK(panvk_ext_mem_win32_format_family(0, PIPE_FORMAT_R8G8B8A8_UNORM) ==
            PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN,
         "DXGI_FORMAT_UNKNOWN must not be compatible");
   CHECK(panvk_ext_mem_win32_format_family(103, PIPE_FORMAT_NV12) ==
            PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN,
         "DXGI_FORMAT_NV12 must not be in the family table");
   CHECK(panvk_ext_mem_win32_format_family(55, PIPE_FORMAT_Z16_UNORM) ==
            PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN,
         "D3D does not share D16 textures with Vulkan");
   CHECK(panvk_ext_mem_win32_format_family(40, PIPE_FORMAT_Z32_FLOAT) ==
            PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN,
         "D3D does not share D32 textures with Vulkan");
   CHECK(panvk_ext_mem_win32_format_family(0xffffffffu,
                                           PIPE_FORMAT_R8G8B8A8_UNORM) ==
            PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN,
         "an out-of-table DXGI value must be rejected");
   CHECK(panvk_ext_mem_win32_format_family(28, PIPE_FORMAT_NONE) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
         "an unmapped VkFormat must not be compatible");

   /* 图像查询用的反查：表里的 pipe 格式都有 DXGI 格式，深度与未映射的没有 */
   CHECK(!panvk_ext_mem_win32_pipe_has_dxgi(PIPE_FORMAT_NONE),
         "PIPE_FORMAT_NONE must not have a DXGI format");
   CHECK(!panvk_ext_mem_win32_pipe_has_dxgi(PIPE_FORMAT_Z16_UNORM),
         "Z16 must not have a DXGI format");
   CHECK(panvk_ext_mem_win32_pipe_has_dxgi(PIPE_FORMAT_B8G8R8A8_SRGB),
         "B8G8R8A8_SRGB must have a DXGI format");

   /* Vulkan 的 BC1_RGB（DXT1_RGB、DXT1_SRGB）与 DXGI 的 BC1（71、72）是同一种块：
    * 开发板 D3D11 建的 64x64 BC1_UNORM 共享纹理（头部 format 71）按 BC1_RGB 导入
    * 要收下，导出时取到的 DXGI 格式也是 71、72；BC1_RGB 与 BC2、无关格式照旧不相容 */
   CHECK(panvk_ext_mem_win32_pipe_has_dxgi(PIPE_FORMAT_DXT1_RGB),
         "BC1_RGB must have a DXGI format");
   CHECK(panvk_ext_mem_win32_format_compatible(71, PIPE_FORMAT_DXT1_RGB) ==
            PANVK_EXT_MEM_WIN32_OK,
         "DXGI BC1_UNORM must accept a BC1_RGB image");
   CHECK(panvk_ext_mem_win32_format_compatible(72, PIPE_FORMAT_DXT1_SRGB) ==
            PANVK_EXT_MEM_WIN32_OK,
         "DXGI BC1_UNORM_SRGB must accept a BC1_RGB sRGB image");
   CHECK(panvk_ext_mem_win32_format_compatible(70, PIPE_FORMAT_DXT1_RGB) ==
            PANVK_EXT_MEM_WIN32_OK,
         "DXGI BC1_TYPELESS must accept a BC1_RGB image");
   CHECK(panvk_ext_mem_win32_format_compatible(71, PIPE_FORMAT_DXT1_SRGB) ==
            PANVK_EXT_MEM_WIN32_OK,
         "DXGI BC1_UNORM must accept the sRGB view of BC1_RGB (UNORM and sRGB pair)");
   CHECK(panvk_ext_mem_win32_format_compatible(74, PIPE_FORMAT_DXT1_RGB) !=
            PANVK_EXT_MEM_WIN32_OK,
         "DXGI BC2_UNORM must not accept a BC1_RGB image");
   CHECK(panvk_ext_mem_win32_fmt_row_from_pipe(PIPE_FORMAT_DXT1_RGB) != NULL &&
            panvk_ext_mem_win32_fmt_row_from_pipe(PIPE_FORMAT_DXT1_RGB)
                  ->dxgi_format == 71,
         "BC1_RGB exports as DXGI_FORMAT_BC1_UNORM");
   CHECK(panvk_ext_mem_win32_fmt_row_from_pipe(PIPE_FORMAT_DXT1_SRGB) != NULL &&
            panvk_ext_mem_win32_fmt_row_from_pipe(PIPE_FORMAT_DXT1_SRGB)
                  ->dxgi_format == 72,
         "BC1_RGB sRGB exports as DXGI_FORMAT_BC1_UNORM_SRGB");

   /* 被拒的两类各有一句原因文字 */
   CHECK(strcmp(panvk_ext_mem_win32_status_name(
                   PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN),
                "unknown") != 0,
         "DXGI unknown status has no reason text");
   CHECK(strcmp(panvk_ext_mem_win32_status_name(
                   PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH),
                "unknown") != 0,
         "family mismatch status has no reason text");
}

/* vkGetMemoryWin32HandlePropertiesKHR 收的句柄类型：不透明句柄按使用错误拒绝。
 * D3D11 的两种与 D3D12 的两种可以查属性 */
static void
test_handle_props_types(void)
{
   const struct {
      uint32_t handle_type;
      const char *name;
      enum panvk_ext_mem_win32_status expected;
   } cases[] = {
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, "D3D11_TEXTURE_BIT",
        PANVK_EXT_MEM_WIN32_OK },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
        "D3D11_TEXTURE_KMT_BIT", PANVK_EXT_MEM_WIN32_OK },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, "D3D12_HEAP_BIT",
        PANVK_EXT_MEM_WIN32_OK },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, "D3D12_RESOURCE_BIT",
        PANVK_EXT_MEM_WIN32_OK },
      /* 规范：handleType 不能是一类无类型句柄
       * （VUID-vkGetMemoryWin32HandlePropertiesKHR-handleType-00666），开发板事实里
       * 探针也照这条报文判 */
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, "OPAQUE_WIN32_BIT",
        PANVK_EXT_MEM_WIN32_HANDLE_TYPE_OPAQUE },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
        "OPAQUE_WIN32_KMT_BIT", PANVK_EXT_MEM_WIN32_HANDLE_TYPE_OPAQUE },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT |
           VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
        "OPAQUE_WIN32_BIT|D3D11_TEXTURE_BIT",
        PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, "OPAQUE_FD_BIT",
        PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED },
      { 0, "handleType 0", PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED },
      { 0x40000000u, "bit 30", PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const enum panvk_ext_mem_win32_status st =
         panvk_ext_mem_win32_check_handle_props(cases[i].handle_type);

      CHECK(st == cases[i].expected, "%s: status %s, expected %d", cases[i].name,
            panvk_ext_mem_win32_status_name(st), (int)cases[i].expected);
   }

   CHECK(strcmp(panvk_ext_mem_win32_status_name(
                   PANVK_EXT_MEM_WIN32_HANDLE_TYPE_OPAQUE),
                "unknown") != 0,
         "opaque handle status has no reason text");
}

/* 图像查询报的采样数（panvk_ext_mem_win32_query_image 逐位交判定入口）：带 D3D11
 * 的两种或 D3D12_RESOURCE 句柄的图像按 D3D 建的纹理布局建，只有 1 个采样点（kmod
 * 打开时核 RKG_SURF_PRIV.SampleCount 为 1），基础查询报 1|4 时只留 1，只报 4 时
 * 回 0 个采样数。D3D12 的堆与不透明句柄是整块内存，基础查询报的集合原样留下。 */
static void
test_samples(void)
{
   CHECK(PANVK_EXT_MEM_SAMPLE_COUNT_1_BIT == VK_SAMPLE_COUNT_1_BIT,
         "sample count constant 0x%x != SDK 0x%x",
         PANVK_EXT_MEM_SAMPLE_COUNT_1_BIT, (unsigned)VK_SAMPLE_COUNT_1_BIT);
   CHECK(VK_SAMPLE_COUNT_4_BIT == 0x4, "VK_SAMPLE_COUNT_4_BIT is 0x%x",
         (unsigned)VK_SAMPLE_COUNT_4_BIT);

   const struct panvk_ext_mem_win32_facts rgba8 = {
      .kind = PANVK_EXT_MEM_WIN32_IMAGE,
      .image_type = VK_IMAGE_TYPE_2D,
      .vk_format = VK_FORMAT_R8G8B8A8_UNORM,
      .pipe_format = PIPE_FORMAT_R8G8B8A8_UNORM,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .plane_count = 1,
   };
   const uint32_t base = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;
   struct panvk_ext_mem_win32_plan plan;
   uint32_t counts;

   const uint32_t dedicated[] = {
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
   };

   for (unsigned i = 0; i < sizeof(dedicated) / sizeof(dedicated[0]); i++) {
      CHECK(panvk_ext_mem_win32_query_image(dedicated[i], &rgba8, base, &counts,
                                            &plan) &&
               counts == VK_SAMPLE_COUNT_1_BIT,
            "handle 0x%x must keep only one sample of 1|4, got 0x%x",
            dedicated[i], counts);
      CHECK(panvk_ext_mem_win32_query_image(dedicated[i], &rgba8,
                                            VK_SAMPLE_COUNT_4_BIT, &counts,
                                            &plan) &&
               counts == 0,
            "handle 0x%x must report no sample count of 4 alone, got 0x%x",
            dedicated[i], counts);

      struct panvk_ext_mem_win32_facts four = rgba8;

      four.samples = VK_SAMPLE_COUNT_4_BIT;
      CHECK(panvk_ext_mem_win32_plan(dedicated[i], &four, &plan) ==
                  PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED &&
               plan.status == PANVK_EXT_MEM_WIN32_SAMPLES_NOT_SINGLE &&
               plan.value == VK_SAMPLE_COUNT_4_BIT,
            "handle 0x%x with four samples must be refused with samples=4",
            dedicated[i]);
   }

   /* 整块内存的句柄不按采样数限 */
   const uint32_t whole_memory[] = {
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
   };
   for (unsigned i = 0; i < sizeof(whole_memory) / sizeof(whole_memory[0]); i++)
      CHECK(panvk_ext_mem_win32_query_image(whole_memory[i], &rgba8, base,
                                            &counts, &plan) &&
               counts == base,
            "handle 0x%x must not be limited by the sample count, got 0x%x",
            whole_memory[i], counts);

   /* 被拒的原因有文字 */
   CHECK(strcmp(panvk_ext_mem_win32_status_name(
                   PANVK_EXT_MEM_WIN32_SAMPLES_NOT_SINGLE),
                "unknown") != 0,
         "samples status has no reason text");
}

/* 导入记录随内存对象走：同时持有的导入个数没有上限。
 *
 * 驱动在每个 panvk_device_memory 里放一份 struct panvk_ext_mem_win32_import，
 * 导入时调 panvk_ext_mem_win32_import_set，vkBindImageMemory 调
 * panvk_ext_mem_win32_import_get。导入本身要打开 D3D11 共享资源，主机上运行不了，
 * 这里输入的是这两个函数与记录结构。过去的进程级定长表只有 16 项，第 17 个导入
 * 起取不到行距；这里同时持有 64 个导入。
 * 第 0 个导入是开发板实测的交换链图像：1920x1061、行距 7680、
 * DXGI_FORMAT_B8G8R8A8_UNORM（87）、请求字节数 8148480（出处同 test_size）。
 * 其余按窗口宽度每次减 16 像素取，行距按 64 字节对齐，使每个导入的行距各不相同。 */
#define IMPORT_COUNT 64

static void
test_import_records(void)
{
   struct panvk_ext_mem_win32_import recs[IMPORT_COUNT];
   struct panvk_ext_mem_win32_import_desc out;

   memset(recs, 0, sizeof(recs));

   /* 非导入的内存：对象清零分配，记录无效 */
   CHECK(!panvk_ext_mem_win32_import_get(&recs[0], &out),
         "a zeroed record must read as not imported");

   for (uint32_t i = 0; i < IMPORT_COUNT; i++) {
      const uint32_t width = 1920 - 16 * i;
      const uint32_t pitch = (width * 4 + 63) & ~63u;
      const struct panvk_ext_mem_win32_import_desc desc = {
         .width = width,
         .height = 1061,
         .pitch = pitch,
         .dxgi_format = 87,
         .size = (uint64_t)pitch * 1061,
      };

      CHECK(panvk_ext_mem_win32_check_pitch(desc.pitch, desc.width, 4) ==
               PANVK_EXT_MEM_WIN32_OK,
            "import %u: %ux%u pitch %u should be accepted", i, width, 1061,
            pitch);
      panvk_ext_mem_win32_import_set(&recs[i], &desc);
   }

   CHECK(recs[0].desc.pitch == 7680 && recs[0].desc.size == 8148480,
         "import 0 must be the board swapchain image");

   for (uint32_t i = 0; i < IMPORT_COUNT; i++) {
      const uint32_t width = 1920 - 16 * i;
      const uint32_t pitch = (width * 4 + 63) & ~63u;

      memset(&out, 0, sizeof(out));
      CHECK(panvk_ext_mem_win32_import_get(&recs[i], &out),
            "import %u: record lost", i);
      CHECK(out.width == width && out.height == 1061 && out.pitch == pitch &&
               out.dxgi_format == 87 && out.size == (uint64_t)pitch * 1061,
            "import %u: got %ux%u pitch %u format %u size %" PRIu64
            ", expected %ux1061 pitch %u", i, out.width, out.height, out.pitch,
            out.dxgi_format, out.size, width, pitch);
   }

   /* 释放后重新导入（交换链重建）：新对象清零分配，旧记录不留痕迹 */
   memset(&recs[3], 0, sizeof(recs[3]));
   CHECK(!panvk_ext_mem_win32_import_get(&recs[3], &out),
         "a freed and reallocated record must read as not imported");
}

/* ---- 导入句柄类型与来源判定 ----------------------------------------------
 *
 * vkAllocateMemory 与 vkGetMemoryWin32HandlePropertiesKHR 收六种 Win32 句柄；
 * 来源按句柄类型与两级私有数据判（头部 RKG_SURF_PRIV、描述块
 * struct pan_wddm_shared_desc）。输入用开发板实测的私有数据：
 *   - D3D11 建的 256x256 共享纹理（kmt_import，全局句柄 0x40000102，头部
 *     surf_magic=0x544b4752 surf_ver=1 pitch=1024 format=87 bind=0x28 misc=0x2
 *     mips=1 array=1 samples=1 modifier=0x0，alloc_size=262144）；
 *   - D3D12 建的 256 KiB 共享堆（desc_version=1 desc_flags=0x1，alloc_size=262144，
 *     资源级 200 字节）；
 *   - D3D12 建并提交的 256x256 R8G8B8A8_UNORM 纹理（desc_flags=0x7，头部有效，
 *     alloc_size=327680）；
 *   - 交换链图像的头部（1920x1061 pitch 7680 format 87，请求 8148480 字节）。
 * 描述块的堆标志与资源标志取开发板实测的 D3D12 原值（D3D12 用户态驱动日志的
 * pfnCreateHeapAndResource 参数行）：共享默认堆 Flags=0x26、连带缓冲 Flags=0x90
 * Layout=1；提交纹理的隐含堆 Flags=0xa6、纹理 Flags=0x11。开发板没有读到的字段
 * 按 D3D12 的默认取值填（对齐 65536、L0、CPU 页不可用），这些字段在同一份数据里
 * 只影响 check 的其余分支。
 */

static void
fill_d3d11_board_head(struct pan_wddm_shared_head *head)
{
   *head = (struct pan_wddm_shared_head){
      .magic = PAN_WDDM_SHARED_HEAD_MAGIC,
      .version = PAN_WDDM_SHARED_HEAD_VERSION,
      .width = 256,
      .height = 256,
      .pitch = 1024,
      .format = 87,                /* DXGI_FORMAT_B8G8R8A8_UNORM */
      .bind_flags = 0x28,          /* SHADER_RESOURCE | RENDER_TARGET */
      .misc_flags = PAN_WDDM_SHARED_MISC_SHARED,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
   };
}

static struct panvk_ext_mem_win32_head
classified_head(const struct pan_wddm_shared_head *head, uint64_t size)
{
   return (struct panvk_ext_mem_win32_head){
      .valid = true,
      .width = head->width,
      .height = head->height,
      .pitch = head->pitch,
      .dxgi_format = head->format,
      .mip_levels = head->mip_levels,
      .array_size = head->array_size,
      .sample_count = head->sample_count,
      .modifier = head->modifier,
      .size = size,
   };
}

/* 开发板实测的 D3D12 共享堆描述块：flags 0x1（带资源描述，缓冲区 256 KiB） */
static void
fill_d3d12_heap_desc(struct pan_wddm_shared_desc *desc, uint32_t flags)
{
   *desc = (struct pan_wddm_shared_desc){
      .magic = PAN_WDDM_SHARED_DESC_MAGIC,
      .version = PAN_WDDM_SHARED_DESC_VERSION,
      .size = sizeof(*desc),
      .flags = flags,
      .heap_byte_size = 262144,
      .heap_alignment = 65536,
      .heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0,
      .heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
      .heap_flags = 0x26,
      .resource_type = PAN_WDDM_SHARED_RT_BUFFER,
      .width = 262144,
      .buffer_byte_size = 262144,
      .height = 1,
      .depth_or_array_size = 1,
      .mip_levels = 1,
      .sample_count = 1,
      .layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR,
      .resource_flags = 0x90,
      .plane_count = 1,
      .layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR,
   };
}

/* 开发板实测的 D3D12 纹理描述块：flags 0x7，256x256 线性单 mip */
static void
fill_d3d12_texture_desc(struct pan_wddm_shared_desc *desc)
{
   *desc = (struct pan_wddm_shared_desc){
      .magic = PAN_WDDM_SHARED_DESC_MAGIC,
      .version = PAN_WDDM_SHARED_DESC_VERSION,
      .size = sizeof(*desc),
      .flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
               PAN_WDDM_SHARED_DESC_F_CROSS_API |
               PAN_WDDM_SHARED_DESC_F_HEAD_VALID,
      .heap_byte_size = 262144,
      .heap_alignment = 65536,
      .heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0,
      .heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
      .heap_flags = 0xa6,
      .resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D,
      .format = 28,                /* DXGI_FORMAT_R8G8B8A8_UNORM */
      .width = 256,
      .height = 256,
      .depth_or_array_size = 1,
      .mip_levels = 1,
      .sample_count = 1,
      .sample_quality = 0,
      .layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED,
      .resource_flags = 0x11,
      .plane_count = 1,
      .layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR,
      .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
      .image_size = 262144,
      .row_pitch = 1024,
      .slice_pitch = 0,
      .plane1_offset = 0,
      .bind_flags = 0,
   };
}

/* 打包资源级私有数据：head 为空时前 56 字节全 0（D3D12 建的堆与非线性纹理） */
static bool
pack_priv(uint8_t *res_priv, const struct pan_wddm_shared_head *head,
          const struct pan_wddm_shared_desc *desc)
{
   return pan_wddm_shared_priv_pack(head, desc, res_priv,
                                    PAN_WDDM_SHARED_PRIV_BYTES) != 0;
}

/* D3D 用户态驱动建的共享纹理只写 56 字节头部，资源级私有数据就到这里为止 */
static void
pack_head_only(uint8_t *res_priv, const struct pan_wddm_shared_head *head)
{
   memset(res_priv, 0, PAN_WDDM_SHARED_PRIV_BYTES);
   memcpy(res_priv, head, PAN_WDDM_SHARED_HEAD_BYTES);
}

static void
test_import_handle_types(void)
{
   const uint32_t accepted[] = {
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
   };
   const uint32_t rejected[] = {
      0,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT |
         VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      0x40000000u,
      0xffffffffu,
   };
   struct panvk_ext_mem_query_props props;

   for (unsigned i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
      CHECK(panvk_ext_mem_win32_check_import_handle_type(accepted[i]) ==
               PANVK_EXT_MEM_WIN32_OK,
            "handle 0x%x must be accepted for import", accepted[i]);
      /* 查询侧报的类型与创建侧接受的类型是同一张表：六种都能在属性表里查到 */
      CHECK(panvk_ext_mem_win32_props(PANVK_EXT_MEM_WIN32_BUFFER, accepted[i],
                                      &props),
            "handle 0x%x is not in the property table", accepted[i]);
   }

   for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++)
      CHECK(panvk_ext_mem_win32_check_import_handle_type(rejected[i]) ==
               PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
            "handle 0x%x must not be accepted for import", rejected[i]);

   CHECK(!panvk_ext_mem_win32_handle_type_is_kmt(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT),
         "OPAQUE_WIN32_BIT is an NT handle");
   CHECK(panvk_ext_mem_win32_handle_type_is_kmt(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT),
         "OPAQUE_WIN32_KMT_BIT is a global share handle");
   CHECK(panvk_ext_mem_win32_handle_type_is_kmt(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT),
         "D3D11_TEXTURE_KMT_BIT is a global share handle");
   CHECK(!panvk_ext_mem_win32_handle_type_is_kmt(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT),
         "D3D12_HEAP_BIT is an NT handle");
}

static void
test_import_info(void)
{
   const struct {
      uint32_t handle_type;
      bool has_handle;
      bool has_name;
      enum panvk_ext_mem_win32_status expected;
      bool by_name;
      const char *name;
   } cases[] = {
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, true, false,
        PANVK_EXT_MEM_WIN32_OK, false, "D3D11_TEXTURE_BIT handle" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, false, true,
        PANVK_EXT_MEM_WIN32_OK, true, "D3D11_TEXTURE_BIT name" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, false, true,
        PANVK_EXT_MEM_WIN32_OK, true, "D3D12_HEAP_BIT name" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT, true, false,
        PANVK_EXT_MEM_WIN32_OK, false, "D3D11_TEXTURE_KMT_BIT handle" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, true, true,
        PANVK_EXT_MEM_WIN32_IMPORT_BOTH_HANDLE_AND_NAME, false,
        "D3D11_TEXTURE_BIT handle and name" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, false, false,
        PANVK_EXT_MEM_WIN32_IMPORT_NO_HANDLE_OR_NAME, false,
        "D3D11_TEXTURE_BIT neither" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT, false, true,
        PANVK_EXT_MEM_WIN32_IMPORT_KMT_WITH_NAME, false,
        "D3D11_TEXTURE_KMT_BIT name" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT, false, true,
        PANVK_EXT_MEM_WIN32_IMPORT_KMT_WITH_NAME, false,
        "OPAQUE_WIN32_KMT_BIT name" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT, false, false,
        PANVK_EXT_MEM_WIN32_IMPORT_NO_HANDLE_OR_NAME, false,
        "OPAQUE_WIN32_KMT_BIT neither" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, true, false,
        PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED, false,
        "OPAQUE_FD_BIT handle" },
      { 0, true, false, PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED, false,
        "handleType 0" },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      bool by_name = !cases[i].by_name;
      const enum panvk_ext_mem_win32_status st = panvk_ext_mem_win32_check_import_info(
         cases[i].handle_type, cases[i].has_handle, cases[i].has_name,
         &by_name);

      CHECK(st == cases[i].expected, "%s: status %s, expected %s",
            cases[i].name, panvk_ext_mem_win32_status_name(st),
            panvk_ext_mem_win32_status_name(cases[i].expected));
      if (st == PANVK_EXT_MEM_WIN32_OK)
         CHECK(by_name == cases[i].by_name, "%s: by_name %d, expected %d",
               cases[i].name, by_name, cases[i].by_name);
      else
         CHECK(!by_name, "%s: a rejection must not set by_name", cases[i].name);
   }

   const enum panvk_ext_mem_win32_status rejected[] = {
      PANVK_EXT_MEM_WIN32_IMPORT_BOTH_HANDLE_AND_NAME,
      PANVK_EXT_MEM_WIN32_IMPORT_NO_HANDLE_OR_NAME,
      PANVK_EXT_MEM_WIN32_IMPORT_KMT_WITH_NAME,
   };
   for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++)
      CHECK(strcmp(panvk_ext_mem_win32_status_name(rejected[i]), "unknown") != 0,
            "status %d has no reason text", (int)rejected[i]);
}

/* D3D11 建的共享纹理：头部有效、没有描述块。头部换成别的句柄类型就不能说明
 * 来源；1920x1061 的交换链头部照旧放行并按页取整后装得下 */
static void
test_classify_d3d11(void)
{
   struct pan_wddm_shared_head board_head;
   uint8_t res_priv[PAN_WDDM_SHARED_PRIV_BYTES];
   struct panvk_ext_mem_win32_classified out;

   fill_d3d11_board_head(&board_head);
   pack_head_only(res_priv, &board_head);

   const struct panvk_ext_mem_win32_head head =
      classified_head(&board_head, 262144);

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &head, res_priv,
            PAN_WDDM_SHARED_HEAD_BYTES, &out) == PANVK_EXT_MEM_WIN32_OK,
         "the board D3D11 texture must classify as a D3D user-mode resource");
   CHECK(out.source == PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD,
         "source must be the D3D user-mode driver, got %d", (int)out.source);
   CHECK(out.desc.width == 256 && out.desc.height == 256 &&
            out.desc.pitch == 1024 && out.desc.dxgi_format == 87 &&
            out.desc.size == 262144 && out.desc.mip_levels == 1 &&
            out.desc.array_size == 1 && out.desc.sample_count == 1 &&
            out.desc.modifier == PAN_WDDM_SHARED_MOD_LINEAR &&
            out.desc.image_size == 0,
         "import description %ux%u pitch %u format %u size %" PRIu64
         " mips %u layers %u samples %u modifier 0x%" PRIx64,
         out.desc.width, out.desc.height, out.desc.pitch, out.desc.dxgi_format,
         out.desc.size, out.desc.mip_levels, out.desc.array_size,
         out.desc.sample_count, out.desc.modifier);
   /* D3D 用户态驱动建的线性纹理按共用布局函数建：绑定时按描述重算 */
   CHECK(out.desc.shared_layout &&
            panvk_ext_mem_win32_check_shared_layout(&out.desc) ==
               PANVK_EXT_MEM_WIN32_OK,
         "a D3D user-mode texture carries the shared layout");

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, &head, res_priv,
            PAN_WDDM_SHARED_HEAD_BYTES, &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID,
         "the D3D11 header must not classify as a D3D12 heap");
   CHECK(out.field != NULL &&
            strcmp(out.field, "ResourcePrivateDriverDataSize") == 0 &&
            out.value == PAN_WDDM_SHARED_HEAD_BYTES,
         "the rejection must name the missing description block, got %s 0x%" PRIx64,
         out.field ? out.field : "-", out.value);

   /* 头部全 0、没有描述块：D3D11 的句柄说明不了来源 */
   memset(res_priv, 0, sizeof(res_priv));
   const struct panvk_ext_mem_win32_head zero_head = { .size = 262144 };

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &zero_head,
            res_priv, PAN_WDDM_SHARED_HEAD_BYTES, &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_HEAD_INVALID,
         "an all-zero header must be rejected as a D3D11 texture");

   /* 交换链图像：1920x1061、行距 7680、请求 8148480，齐全后能装下 8151040 */
   struct pan_wddm_shared_head swapchain_head = board_head;

   swapchain_head.width = 1920;
   swapchain_head.height = 1061;
   swapchain_head.pitch = 7680;
   pack_head_only(res_priv, &swapchain_head);
   const struct panvk_ext_mem_win32_head swapchain =
      classified_head(&swapchain_head, 8148480);

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &swapchain,
            res_priv, PAN_WDDM_SHARED_HEAD_BYTES, &out) ==
            PANVK_EXT_MEM_WIN32_OK,
         "the swapchain image must classify as a D3D user-mode resource");
   CHECK(out.desc.pitch == 7680 && out.desc.size == 8148480,
         "swapchain pitch %u size %" PRIu64, out.desc.pitch, out.desc.size);
   CHECK(panvk_ext_mem_win32_check_size(8151040, out.desc.size) ==
            PANVK_EXT_MEM_WIN32_OK,
         "8151040 bytes must fit the swapchain allocation after page rounding");

   /* 开发板实测的 7 级 mip 纹理（fmt_r8g8b8a8_mips7）：256x256、DXGI 28、
    * 行距 1024、MipLevels=7、ArraySize=1、SampleCount=1、alloc_size=352256。
    * VK 导入档对没有描述块的有效头部放行多 mip，导入描述要按头部记 7 级 */
   struct pan_wddm_shared_head mips7_head = board_head;

   mips7_head.format = 28;
   mips7_head.mip_levels = 7;
   mips7_head.array_size = 1;
   mips7_head.sample_count = 1;
   pack_head_only(res_priv, &mips7_head);
   const struct panvk_ext_mem_win32_head mips7 =
      classified_head(&mips7_head, 352256);

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &mips7, res_priv,
            PAN_WDDM_SHARED_HEAD_BYTES, &out) == PANVK_EXT_MEM_WIN32_OK,
         "the board 7-mip texture must classify as a D3D user-mode resource");
   CHECK(out.source == PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD,
         "the 7-mip texture source must be the D3D user-mode driver, got %d",
         (int)out.source);
   CHECK(out.desc.width == 256 && out.desc.height == 256 &&
            out.desc.pitch == 1024 && out.desc.dxgi_format == 28 &&
            out.desc.size == 352256 && out.desc.mip_levels == 7 &&
            out.desc.array_size == 1 && out.desc.sample_count == 1,
         "7-mip import description %ux%u pitch %u format %u size %" PRIu64
         " mips %u layers %u samples %u", out.desc.width, out.desc.height,
         out.desc.pitch, out.desc.dxgi_format, out.desc.size,
         out.desc.mip_levels, out.desc.array_size, out.desc.sample_count);

   /* 驱动从头部读这三项（RKG_SURF_PRIV 偏移 32 / 36 / 40）；头部无效时按 1 作为最后的处理 */
   uint32_t mips, layers, samples;

   panvk_ext_mem_win32_head_counts(res_priv, PAN_WDDM_SHARED_HEAD_BYTES, true,
                                   &mips, &layers, &samples);
   CHECK(mips == 7 && layers == 1 && samples == 1,
         "head counts from the 7-mip header: %u/%u/%u, expected 7/1/1", mips,
         layers, samples);
   panvk_ext_mem_win32_head_counts(res_priv, PAN_WDDM_SHARED_HEAD_BYTES, false,
                                   &mips, &layers, &samples);
   CHECK(mips == 1 && layers == 1 && samples == 1,
         "an invalid header must fall back to 1/1/1, got %u/%u/%u", mips,
         layers, samples);

   /* 头部里的 DXGI 格式是 DXGI_FORMAT_UNKNOWN（0）：没有对应的 pipe 格式，拒绝 */
   struct pan_wddm_shared_head unknown_head = board_head;

   unknown_head.format = 0;
   pack_head_only(res_priv, &unknown_head);
   const struct panvk_ext_mem_win32_head unknown =
      classified_head(&unknown_head, 262144);
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &unknown,
            res_priv, PAN_WDDM_SHARED_HEAD_BYTES, &out) ==
            PANVK_EXT_MEM_WIN32_FORMAT_NO_DXGI,
         "DXGI_FORMAT_UNKNOWN must be rejected");
   CHECK(out.field != NULL && strcmp(out.field, "DXGI_FORMAT") == 0 &&
            out.value == 0,
         "the rejection must name DXGI_FORMAT 0, got %s 0x%" PRIx64,
         out.field ? out.field : "-", out.value);
   CHECK(out.reason != NULL && strstr(out.reason, "DXGI_FORMAT_UNKNOWN") != NULL,
         "the reason must name DXGI_FORMAT_UNKNOWN, got %s",
         out.reason ? out.reason : "-");

   /* 头部里的 DXGI 格式没有 pipe 格式（视频 NV12 = 103）：拒绝 */
   struct pan_wddm_shared_head nv12_head = board_head;

   nv12_head.format = 103;
   pack_head_only(res_priv, &nv12_head);
   const struct panvk_ext_mem_win32_head nv12 = classified_head(&nv12_head, 262144);
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &nv12, res_priv,
            PAN_WDDM_SHARED_HEAD_BYTES, &out) ==
            PANVK_EXT_MEM_WIN32_FORMAT_NO_DXGI,
         "a video DXGI format must be rejected");
   CHECK(out.field != NULL && strcmp(out.field, "DXGI_FORMAT") == 0 &&
            out.value == 103,
         "the rejection must name DXGI_FORMAT 103, got %s 0x%" PRIx64,
         out.field ? out.field : "-", out.value);

   /* 行距不是 64 的倍数：拒绝 */
   struct pan_wddm_shared_head unaligned_head = board_head;

   unaligned_head.pitch = 1025;
   pack_head_only(res_priv, &unaligned_head);
   const struct panvk_ext_mem_win32_head unaligned =
      classified_head(&unaligned_head, 262144);
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT, &unaligned,
            res_priv, PAN_WDDM_SHARED_HEAD_BYTES, &out) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
         "a 1025-byte row pitch must be rejected");

   /* 头部的 MipLevels 或 ArraySize 为 0：写原因拒绝（"is 0"），不落到绑定期的
    * "级数不同"。开发板没有这样的头部，按字段取值的边界各输入一次 */
   const struct {
      uint32_t mips, layers;
      const char *field;
   } zero[] = {
      { 0, 1, "MipLevels" },
      { 1, 0, "ArraySize" },
      { 0, 0, "MipLevels" },
   };
   for (unsigned i = 0; i < sizeof(zero) / sizeof(zero[0]); i++) {
      struct pan_wddm_shared_head zero_head = board_head;

      zero_head.mip_levels = zero[i].mips;
      zero_head.array_size = zero[i].layers;
      pack_head_only(res_priv, &zero_head);
      const struct panvk_ext_mem_win32_head zh =
         classified_head(&zero_head, 262144);

      memset(&out, 0, sizeof(out));
      CHECK(panvk_ext_mem_win32_classify(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &zh, res_priv,
               PAN_WDDM_SHARED_HEAD_BYTES, &out) ==
               PANVK_EXT_MEM_WIN32_SOURCE_HEAD_INVALID &&
               out.field != NULL && strcmp(out.field, zero[i].field) == 0 &&
               out.value == 0 && out.reason != NULL &&
               strstr(out.reason, "is 0") != NULL,
            "mips %u layers %u must be rejected at %s with \"is 0\", got %s "
            "(%s)", zero[i].mips, zero[i].layers, zero[i].field,
            out.field ? out.field : "-", out.reason ? out.reason : "-");
   }
}

/* D3D12 建的共享堆与资源：描述块说明来源与布局。开发板实测的堆描述块 flags
 * 为 0x1（带资源字段），只有"只建堆不建资源"（flags 为 0）时才没有资源；资源
 * 句柄要求描述块带资源字段。修饰符与 mip、层数按描述块判，不按 Modifier 0 拦 */
static void
test_classify_d3d12(void)
{
   struct pan_wddm_shared_desc desc;
   uint8_t res_priv[PAN_WDDM_SHARED_PRIV_BYTES];
   struct panvk_ext_mem_win32_classified out;
   const struct panvk_ext_mem_win32_head heap_head = { .size = 262144 };

   fill_d3d12_heap_desc(&desc, PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
   CHECK(pack_priv(res_priv, NULL, &desc), "packing the heap description block");

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, &heap_head, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK,
         "the board D3D12 heap must classify as a heap");
   CHECK(out.source == PANVK_EXT_MEM_WIN32_SOURCE_D3D12_HEAP,
         "source must be the D3D12 heap, got %d", (int)out.source);
   CHECK(out.desc.size == 262144 && out.desc.width == 262144 &&
            out.desc.height == 1 && out.desc.pitch == 0,
         "heap import description width %u height %u pitch %u size %" PRIu64,
         out.desc.width, out.desc.height, out.desc.pitch, out.desc.size);

   /* 开发板实测 flags=0x1，带资源字段：D3D12_RESOURCE 句柄也收（堆与资源都
    * 允许带资源描述，只有"只建堆"时 flags 才是 0） */
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, &heap_head,
            res_priv, sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK,
         "the board heap block with the resource flag set must also classify as "
         "a resource");

   /* 只建堆（flags=0）：堆收，资源不收 */
   fill_d3d12_heap_desc(&desc, 0);
   CHECK(pack_priv(res_priv, NULL, &desc), "packing the heap-only block");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, &heap_head, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK,
         "a heap-only block must classify as a heap");
   CHECK(out.desc.width == 0 && out.desc.pitch == 0 && out.desc.size == 262144,
         "a heap-only block records the size only, got %ux%u pitch %u size %" PRIu64,
         out.desc.width, out.desc.height, out.desc.pitch, out.desc.size);
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, &heap_head,
            res_priv, sizeof(res_priv), &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_NO_RESOURCE,
         "a heap-only block must not classify as a resource");
   CHECK(out.field != NULL && strcmp(out.field, "flags") == 0 && out.value == 0,
         "the rejection must name flags 0, got %s 0x%" PRIx64,
         out.field ? out.field : "-", out.value);

   /* 开发板实测的纹理：头部有效、描述块 flags 0x7、256x256 线性单 mip */
   struct pan_wddm_shared_head tex_head;

   fill_d3d11_board_head(&tex_head);
   tex_head.format = 28;
   fill_d3d12_texture_desc(&desc);
   CHECK(pack_priv(res_priv, &tex_head, &desc), "packing the texture description");
   const struct panvk_ext_mem_win32_head tex =
      classified_head(&tex_head, 327680);

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, &tex, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK,
         "the board D3D12 texture must classify as a resource");
   CHECK(out.source == PANVK_EXT_MEM_WIN32_SOURCE_D3D12_RESOURCE,
         "source must be the D3D12 resource, got %d", (int)out.source);
   CHECK(out.desc.width == 256 && out.desc.height == 256 &&
            out.desc.pitch == 1024 && out.desc.dxgi_format == 28 &&
            out.desc.size == 327680 && out.desc.image_size == 262144,
         "texture import description %ux%u pitch %u format %u size %" PRIu64
         " image %" PRIu64, out.desc.width, out.desc.height, out.desc.pitch,
         out.desc.dxgi_format, out.desc.size, out.desc.image_size);
   /* 开发板的 flags 0x7 带 CROSS_API：建侧布局就是共用布局，按描述重算 */
   CHECK(out.desc.shared_layout &&
            panvk_ext_mem_win32_check_shared_layout(&out.desc) ==
               PANVK_EXT_MEM_WIN32_OK,
         "the board D3D12 texture (flags 0x7) carries the shared layout");

   /* 同一张纹理不带 CROSS_API（flags 0x5，D3D12 前端布局与共用函数不同时这样
    * 写）：来源判定照样通过，绑定时按描述重算的前提不成立，写原因拒绝 */
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   CHECK(pack_priv(res_priv, &tex_head, &desc), "packing the non-cross block");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, &tex, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK,
         "a texture block without CROSS_API still classifies");
   CHECK(!out.desc.shared_layout &&
            panvk_ext_mem_win32_check_shared_layout(&out.desc) ==
               PANVK_EXT_MEM_WIN32_LAYOUT_NOT_SHARED,
         "a block without CROSS_API must not be laid out by the shared function");
   CHECK(strcmp(panvk_ext_mem_win32_status_name(
                   PANVK_EXT_MEM_WIN32_LAYOUT_NOT_SHARED),
                "unknown") != 0,
         "the CROSS_API rejection needs a reason string");
   /* 开发板 d3d12_tex 的描述块原样（desc_flags=0x5、heap_flags=0xa6、256x256
    * format 28、mips 1、modifier 0、alloc_size=327680，堆字节数取运行时交来的
    * ByteSize=327680）：堆标志带 DDI 的 0115_IMPLICIT（0x80），描述块的核对认得
    * 这一位，来源判定为 D3D12_RESOURCE、合格 */
   fill_d3d12_texture_desc(&desc);
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   desc.heap_byte_size = 327680;
   desc.heap_flags = 0xa6;
   CHECK(pack_priv(res_priv, &tex_head, &desc), "packing the board d3d12_tex block");
   memset(&out, 0, sizeof(out));
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, &tex, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_D3D12_RESOURCE,
         "the board d3d12_tex block (heap_flags 0xa6) must classify as a D3D12 "
         "resource, got %s=0x%" PRIx64 " (%s)", out.field ? out.field : "-",
         out.value, out.reason ? out.reason : "-");
   CHECK(out.desc.width == 256 && out.desc.height == 256 &&
            out.desc.dxgi_format == 28 && out.desc.mip_levels == 1 &&
            out.desc.modifier == 0 && out.desc.size == 327680,
         "board d3d12_tex import description %ux%u format %u mips %u size %"
         PRIu64, out.desc.width, out.desc.height, out.desc.dxgi_format,
         out.desc.mip_levels, out.desc.size);
   /* 同一块 0x80 以外的未知位（0x100）仍按描述块不合格拒绝 */
   desc.heap_flags = 0xa6 | 0x100;
   CHECK(pack_priv(res_priv, &tex_head, &desc), "packing an unknown heap bit");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, &tex, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID &&
            out.field != NULL && strcmp(out.field, "heap_flags") == 0 &&
            out.value == (0xa6 | 0x100),
         "heap_flags 0x1a6 must be rejected at heap_flags, got %s 0x%" PRIx64,
         out.field ? out.field : "-", out.value);

   fill_d3d12_texture_desc(&desc);
   CHECK(pack_priv(res_priv, &tex_head, &desc), "repacking the texture block");

   /* 带合格描述块的资源按 D3D11 的句柄导入：条件与 D3D 用户态驱动按描述块打开
    * 相同。开发板实测的纹理描述块（flags 0x7、二维、单采样、单平面、资源标志
    * 0x11）收下，来源记为描述块来源、布局按描述块重算、不给键控互斥 */
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &tex, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_D3D11_DESC,
         "the board D3D12 texture block must classify by a D3D11 texture handle, "
         "got %s %s=0x%" PRIx64, panvk_ext_mem_win32_status_name(out.status),
         out.field ? out.field : "-", out.value);
   CHECK(out.desc.width == 256 && out.desc.height == 256 &&
            out.desc.pitch == 1024 && out.desc.dxgi_format == 28 &&
            out.desc.image_size == 262144 && out.desc.shared_layout &&
            panvk_ext_mem_win32_layout_from_desc(out.source),
         "the D3D11-handle import description %ux%u pitch %u format %u image "
         "%" PRIu64, out.desc.width, out.desc.height, out.desc.pitch,
         out.desc.dxgi_format, out.desc.image_size);
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT, &tex,
            res_priv, sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_D3D11_DESC,
         "the board D3D12 texture block must classify by D3D11_TEXTURE_KMT too");

   /* 清掉 CROSS_API（开发板 d3d12_tex 的 0x5）：按 D3D11 句柄拒绝，原因字段
    * flags */
   desc.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                PAN_WDDM_SHARED_DESC_F_HEAD_VALID;
   CHECK(pack_priv(res_priv, &tex_head, &desc), "packing the 0x5 block");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &tex, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_LAYOUT_NOT_SHARED &&
            out.field != NULL && strcmp(out.field, "flags") == 0 &&
            out.value == 0x5,
         "a block without CROSS_API must be rejected at flags 0x5, got %s "
         "0x%" PRIx64, out.field ? out.field : "-", out.value);

   /* 资源标志带深度模板（0x2）：D3D11 共享不了，原因字段 resource_flags */
   fill_d3d12_texture_desc(&desc);
   desc.resource_flags = 0x11 | PAN_WDDM_SHARED_RF_DEPTH_STENCIL;
   CHECK(pack_priv(res_priv, &tex_head, &desc), "packing a depth stencil block");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &tex, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_SOURCE_MISMATCH &&
            out.field != NULL && strcmp(out.field, "resource_flags") == 0 &&
            out.value == 0x13,
         "a depth stencil block must be rejected at resource_flags 0x13, got %s "
         "0x%" PRIx64, out.field ? out.field : "-", out.value);

   /* 开发板实测的堆描述块（flags 0x1、资源是覆盖整堆的缓冲）：不是二维纹理 */
   fill_d3d12_heap_desc(&desc, PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
   CHECK(pack_priv(res_priv, NULL, &desc), "packing the heap block again");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &heap_head,
            res_priv, sizeof(res_priv), &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_MISMATCH &&
            out.field != NULL && strcmp(out.field, "resource_type") == 0 &&
            out.value == PAN_WDDM_SHARED_RT_BUFFER,
         "a heap block must be rejected at resource_type for a D3D11 handle, "
         "got %s 0x%" PRIx64, out.field ? out.field : "-", out.value);

   /* AFBC 0x51、7 级 mip、2 层的资源：合成输入，开发板未实测这一种，数值按描述块
    * 的字段范围取。按描述块判，不因 Modifier 非 0 或多 mip 拒绝 */
   fill_d3d12_texture_desc(&desc);
   desc.width = 512;
   desc.height = 256;
   desc.depth_or_array_size = 2;
   desc.mip_levels = 7;
   desc.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
   desc.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
   desc.heap_byte_size = 524288;
   desc.image_size = 262144;
   desc.row_pitch = 1024;
   CHECK(pack_priv(res_priv, NULL, &desc), "packing the AFBC block");
   const struct panvk_ext_mem_win32_head afbc = { .size = 524288 };

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, &afbc, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK,
         "an AFBC 0x51 texture with 7 mips and 2 layers must classify");
   CHECK(out.desc.mip_levels == 7 && out.desc.array_size == 2 &&
            out.desc.modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51 &&
            out.desc.image_size == 262144,
         "AFBC import description mips %u layers %u modifier 0x%" PRIx64,
         out.desc.mip_levels, out.desc.array_size, out.desc.modifier);

   /* 描述块不合格：魔数错时拒绝并写出字段与原值 */
   desc.magic = 0x12345678u;
   CHECK(pack_priv(res_priv, NULL, &desc), "packing the broken block");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, &afbc, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID,
         "a block with a wrong magic must be rejected");
   CHECK(out.field != NULL && strcmp(out.field, "magic") == 0 &&
            out.value == 0x12345678u,
         "the rejection must name magic 0x12345678, got %s 0x%" PRIx64,
         out.field ? out.field : "-", out.value);

   /* 头部与描述块都无效 */
   memset(res_priv, 0, sizeof(res_priv));
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, &heap_head, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID,
         "an all-zero private data must be rejected for a heap");

   /* 布局类别 4（D3D12 之间按同一组建图参数重建的深度模板布局）：描述块核对的布局
    * 一节按专门的原因拒绝，这里没有合格的描述块，两种 D3D12 句柄都按那处字段与原值
    * 拒绝。输入取开发板 -share 的 D32_FLOAT 64x64（堆 65536/65536/0xa6、资源标志
    * 0x12、单平面、AFBC 16x16 SPARSE 的修饰符、整幅 65536），头部 56 字节全 0，
    * 分配的 Size 是 65536；数值取自 ds_expect 脚本的第 2 节 */
   {
      struct pan_wddm_shared_desc ds = {};

      ds.magic = PAN_WDDM_SHARED_DESC_MAGIC;
      ds.version = PAN_WDDM_SHARED_DESC_VERSION;
      ds.size = sizeof(ds);
      ds.flags = PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE;
      ds.heap_byte_size = 65536;
      ds.heap_alignment = 65536;
      ds.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
      ds.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
      ds.heap_flags = 0xa6;
      ds.resource_type = PAN_WDDM_SHARED_RT_TEXTURE2D;
      ds.format = 40; /* DXGI_FORMAT_D32_FLOAT */
      ds.width = 64;
      ds.height = 64;
      ds.depth_or_array_size = 1;
      ds.mip_levels = 1;
      ds.sample_count = 1;
      ds.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
      /* 开发板实测的资源标志 0x12：SHADER_RESOURCE | DEPTH_STENCIL */
      ds.resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                          PAN_WDDM_SHARED_RF_DEPTH_STENCIL;
      ds.plane_count = 1;
      ds.layout_class = PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD;
      ds.modifier = 0x0800000000000041ull;
      ds.image_size = 65536;
      CHECK(pack_priv(res_priv, NULL, &ds), "packing the rebuild block");

      const struct panvk_ext_mem_win32_head rebuild = { .size = 65536 };
      const uint32_t rebuild_handles[] = {
         VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
         VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
      };

      for (unsigned i = 0;
           i < sizeof(rebuild_handles) / sizeof(rebuild_handles[0]); i++) {
         memset(&out, 0, sizeof(out));
         CHECK(panvk_ext_mem_win32_classify(rebuild_handles[i], &rebuild, res_priv,
                                            sizeof(res_priv), &out) ==
                  PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID,
               "a rebuild block must be rejected for handle 0x%x, got %s \"%s\"",
               rebuild_handles[i], panvk_ext_mem_win32_status_name(out.status),
               out.reason ? out.reason : "-");
         CHECK(out.field != NULL && strcmp(out.field, "layout_class") == 0 &&
                  out.value == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD,
               "the rejection must name layout_class 4, got %s 0x%" PRIx64,
               out.field ? out.field : "-", out.value);
         CHECK(out.reason != NULL &&
                  strstr(out.reason, "is the D3D12 rebuild layout") ==
                     out.reason,
               "the reason must name the D3D12 rebuild layout, got %s",
               out.reason ? out.reason : "-");
      }
   }
}

/* 本驱动导出的分配：不透明句柄按同一驱动的规则收；非专用的设备本地内存只记
 * 分配的字节数。交换链与显存导出之间的区分按句柄类型，不按描述块里的标记位 */
static void
test_classify_export(void)
{
   struct pan_wddm_shared_desc desc;
   uint8_t res_priv[PAN_WDDM_SHARED_PRIV_BYTES];
   struct panvk_ext_mem_win32_classified out;
   const struct panvk_ext_mem_win32_head export_head = { .size = 1048576 };

   /* 1 MiB 的设备本地内存：头部全 0，堆字段照 D3D12 默认堆的口径，没有资源；
    * 描述块的 flags 带 VK_EXPORT（PanVK 的打包函数写入），bind_flags 为 0 */
   memset(&desc, 0, sizeof(desc));
   desc.magic = PAN_WDDM_SHARED_DESC_MAGIC;
   desc.version = PAN_WDDM_SHARED_DESC_VERSION;
   desc.size = sizeof(desc);
   desc.heap_byte_size = 1048576;
   desc.heap_alignment = 65536;
   desc.heap_memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   desc.flags = PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   CHECK(pack_priv(res_priv, NULL, &desc), "packing the export block");

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &export_head,
            res_priv, sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK,
         "an exported allocation must classify by OPAQUE_WIN32");
   CHECK(out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "source must be this driver's export, got %d", (int)out.source);
   CHECK(out.desc.size == 1048576 && out.desc.width == 0 &&
            out.desc.pitch == 0 && out.desc.image_size == 0,
         "a non-dedicated export records the size only, got %ux%u pitch %u "
         "size %" PRIx64, out.desc.width, out.desc.height, out.desc.pitch,
         out.desc.size);

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT, &export_head,
            res_priv, sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "an exported allocation must classify by OPAQUE_WIN32_KMT");

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &export_head,
            res_priv, sizeof(res_priv), &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_MISMATCH,
         "an exported allocation must not classify as a D3D11 texture");

   /* 描述块不带 VK_EXPORT：不透明句柄只收本驱动导出的描述块 */
   desc.flags = 0;
   CHECK(pack_priv(res_priv, NULL, &desc), "packing an unmarked block");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &export_head,
            res_priv, sizeof(res_priv), &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_NOT_PANVK,
         "an unmarked block must not classify as this driver's export");
   CHECK(out.field != NULL && strcmp(out.field, "flags") == 0 &&
            out.value == 0,
         "the rejection must name flags 0, got %s 0x%" PRIx64,
         out.field ? out.field : "-", out.value);

   /* 第 1 版把来源标记写在 136 字节处（当时叫 reserved），第 3 版这里是 bind_flags：
    * 低 32 位是写侧的绑定位，合法；高 32 位不为 0 的块按描述块核对拒绝，不当作来源标记 */
   desc.flags = PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   desc.bind_flags = (uint64_t)1 << 32;
   CHECK(pack_priv(res_priv, NULL, &desc), "packing a block with bind_flags bit 32");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &export_head,
            res_priv, sizeof(res_priv), &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID,
         "a block with bind_flags bit 32 must fail the description check, got %s",
         panvk_ext_mem_win32_status_name(out.status));
   desc.bind_flags = 0;

   /* 不透明句柄但描述块不合格（这里头部全 0、块也全 0）：拒绝 */
   memset(res_priv, 0, sizeof(res_priv));
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &export_head,
            res_priv, sizeof(res_priv), &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID,
         "an opaque handle with no description block must be rejected");

   /* 描述块短于 56 + 144：交回长度本身 */
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &export_head,
            res_priv, PAN_WDDM_SHARED_PRIV_BYTES - 1, &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_DESC_INVALID,
         "a short private data buffer must be rejected");
   CHECK(out.field != NULL &&
            strcmp(out.field, "ResourcePrivateDriverDataSize") == 0 &&
            out.value == PAN_WDDM_SHARED_PRIV_BYTES - 1,
         "the rejection must name the length %u, got %s 0x%" PRIx64,
         (unsigned)(PAN_WDDM_SHARED_PRIV_BYTES - 1),
         out.field ? out.field : "-", out.value);

   /* 表外的句柄类型：判定自己拒绝 */
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, &export_head, res_priv,
            sizeof(res_priv), &out) ==
            PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED,
         "an fd handle type must be rejected by the classifier");
}

/* ---- 导出：类型、描述块的打包与来源判定 -----------------------------------
 *
 * 导出类型只收恰好一位 OPAQUE_WIN32 或 OPAQUE_WIN32_KMT（属性表里可导出的两种）；
 * 两位同时给、fd、D3D11 与 D3D12 的句柄、0 与表外位都拒绝。
 *
 * 打包用任务单给的三组输入：
 *   - 非专用的设备本地内存 1 MiB：头部全 0、描述块只有堆字段，带标记位；
 *   - 专用的 256×256 R8G8B8A8_UNORM 线性图像：行距 1024、布局总长 262144（与
 *     D3D12 一侧同尺寸的纹理同一组值），头部有效；
 *   - 同尺寸 u-interleaved 图像：布局与共享布局函数相同时 CROSS_API 置位，头部
 *     全 0（16×16 交错不改变 4 字节/像素格式的总字节数，行距仍是 1024）。
 * 另输入 CPU 可见的专用图像与 7 级 mip 的图像：头部全 0、只有描述块。
 * 打包结果交 pan_wddm_shared_desc_check 与来源判定各核一遍；标记位清掉时来源判定
 * 拒绝。数值取自 pan_wddm_shared_layout_test 的同参数用例，不手算。
 */
static void
test_export_type(void)
{
   uint32_t out = 0;
   const uint32_t accepted[] = {
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
   };
   const uint32_t rejected[] = {
      0,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT |
         VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      0x40000000u,
   };

   for (unsigned i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
      CHECK(panvk_ext_mem_win32_check_export(accepted[i], &out) ==
               PANVK_EXT_MEM_WIN32_OK &&
               out == accepted[i],
            "export type 0x%x must be accepted and handed back, got 0x%x",
            accepted[i], out);
   }

   CHECK(panvk_ext_mem_win32_check_export(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT |
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
            &out) == PANVK_EXT_MEM_WIN32_EXPORT_BOTH_HANDLES,
         "both opaque handle types must be rejected");
   CHECK(panvk_ext_mem_win32_check_export(0xffffffffu, &out) ==
            PANVK_EXT_MEM_WIN32_EXPORT_BOTH_HANDLES,
         "all bits include both opaque handle types and must be rejected as both");

   for (unsigned i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++)
      CHECK(panvk_ext_mem_win32_check_export(rejected[i], &out) ==
               PANVK_EXT_MEM_WIN32_EXPORT_TYPE_UNSUPPORTED,
            "export type 0x%x must be rejected", rejected[i]);

   /* 成功时写交回的位，失败时不写 */
   out = 0xdeadbeefu;
   (void)panvk_ext_mem_win32_check_export(0, &out);
   CHECK(out == 0xdeadbeefu, "a rejected export type must not write out");
}

static void
test_export_pack(void)
{
   union {
      uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
      struct {
         struct pan_wddm_shared_head head;
         struct pan_wddm_shared_desc desc;
      } parts;
   } priv;
   struct panvk_ext_mem_win32_export_layout layout;
   struct panvk_ext_mem_win32_export_info info;
   struct panvk_ext_mem_win32_classified out;
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;
   static const uint8_t zero_head[PAN_WDDM_SHARED_HEAD_BYTES];
   const struct panvk_ext_mem_win32_head heap_head = { .size = 1048576 };

   CHECK(sizeof(priv.parts) == PAN_WDDM_SHARED_PRIV_BYTES,
         "the packed pair is %u bytes, expected %u", (unsigned)sizeof(priv.parts),
         (unsigned)PAN_WDDM_SHARED_PRIV_BYTES);

   /* 非专用的设备本地内存 1 MiB：头部全 0，描述块的堆字段取运行时给默认堆的
    * 原值（Flags 0x26），另带一块覆盖整个堆的缓冲（与运行时建 ID3D12Heap 时连带
    * 的缓冲同一组字段：Width=堆大小、Flags=0x90、ROW_MAJOR） */
   info = (struct panvk_ext_mem_win32_export_info){
      .cpu_visible = false,
      .size = 1048576,
      .image = NULL,
   };
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing a non-dedicated export");
   CHECK(memcmp(priv.raw, zero_head, sizeof(zero_head)) == 0,
         "a non-dedicated export must write an all-zero head");
   CHECK(priv.parts.desc.magic == PAN_WDDM_SHARED_DESC_MAGIC &&
            priv.parts.desc.version == PAN_WDDM_SHARED_DESC_VERSION &&
            priv.parts.desc.size == sizeof(struct pan_wddm_shared_desc),
         "the block identity is magic 0x%x version %u size %u",
         priv.parts.desc.magic, priv.parts.desc.version, priv.parts.desc.size);
   CHECK(priv.parts.desc.flags == (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                                   PAN_WDDM_SHARED_DESC_F_VK_EXPORT),
         "a non-dedicated export carries the covering buffer only, got 0x%x",
         priv.parts.desc.flags);
   CHECK(priv.parts.desc.resource_type == PAN_WDDM_SHARED_RT_BUFFER &&
            priv.parts.desc.format == 0 && priv.parts.desc.width == 1048576 &&
            priv.parts.desc.height == 1 &&
            priv.parts.desc.depth_or_array_size == 1 &&
            priv.parts.desc.mip_levels == 1 &&
            priv.parts.desc.sample_count == 1 &&
            priv.parts.desc.layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR &&
            priv.parts.desc.resource_flags == 0x90 &&
            priv.parts.desc.modifier == 0 && priv.parts.desc.image_size == 0,
         "covering buffer: type %u width %u height %u layout %u flags 0x%x",
         priv.parts.desc.resource_type, priv.parts.desc.width,
         priv.parts.desc.height, priv.parts.desc.layout,
         priv.parts.desc.resource_flags);
   CHECK(priv.parts.desc.compat_flags == 0, "compat_flags must be 0");
   /* 第 3 版：缓冲的绑定位由形状定，D3D11 一侧的四个缓冲槽位都写 */
   CHECK(priv.parts.desc.bind_flags ==
            (uint64_t)(PAN_WDDM_SHARED_BIND_VERTEX_BUFFER |
                       PAN_WDDM_SHARED_BIND_INDEX_BUFFER |
                       PAN_WDDM_SHARED_BIND_CONSTANT_BUFFER |
                       PAN_WDDM_SHARED_BIND_STREAM_OUTPUT) &&
            (priv.parts.desc.flags & PAN_WDDM_SHARED_DESC_F_VK_EXPORT) != 0,
         "VK_EXPORT must be set and bind_flags the four buffer slots, got flags "
         "0x%x bind_flags 0x%" PRIx64, priv.parts.desc.flags,
         priv.parts.desc.bind_flags);
   CHECK(priv.parts.desc.buffer_byte_size == 1048576,
         "the covering buffer records its byte size, got %" PRIu64,
         priv.parts.desc.buffer_byte_size);
   CHECK(priv.parts.desc.heap_byte_size == 1048576 &&
            priv.parts.desc.heap_alignment == 65536 &&
            priv.parts.desc.heap_memory_pool == PAN_WDDM_SHARED_MEMORY_POOL_L0 &&
            priv.parts.desc.heap_cpu_page_property ==
               PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE &&
            priv.parts.desc.heap_flags == 0x26,
         "heap fields: byte size %" PRIu64 " alignment %" PRIu64 " pool %u page %u"
         " flags 0x%x", priv.parts.desc.heap_byte_size,
         priv.parts.desc.heap_alignment, priv.parts.desc.heap_memory_pool,
         priv.parts.desc.heap_cpu_page_property, priv.parts.desc.heap_flags);
   CHECK(panvk_ext_mem_win32_desc_is_export(&priv.parts.desc),
         "the packed block must read as this driver's export");
   CHECK(pan_wddm_shared_desc_check(&priv.parts.desc,
                                    sizeof(priv.parts.desc), 1048576, &field,
                                    &value, &reason),
         "the packed block must pass the shared description check: %s=%" PRIu64
         " (%s)", field != NULL ? field : "-", value,
         reason != NULL ? reason : "-");

   memset(&out, 0, sizeof(out));
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &heap_head,
            priv.raw, sizeof(priv.raw), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "the packed block must classify as this driver's export");
   CHECK(out.desc.size == 1048576 && out.desc.pitch == 0 &&
            !panvk_ext_mem_win32_import_has_surface(&out.desc),
         "a non-dedicated export carries no texture, got width %u pitch %u"
         " size %" PRIu64, out.desc.width, out.desc.pitch, out.desc.size);
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT, &heap_head,
            priv.raw, sizeof(priv.raw), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "the packed block must classify by OPAQUE_WIN32_KMT");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &heap_head,
            priv.raw, sizeof(priv.raw), &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_MISMATCH,
         "the packed block must not classify as a D3D11 texture");

   /* 专用的 256x256 R8G8B8A8_UNORM 线性图像：头部有效，资源字段与布局字段 */
   layout = (struct panvk_ext_mem_win32_export_layout){
      .width = 256,
      .height = 256,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .dxgi_format = 28, /* DXGI_FORMAT_R8G8B8A8_UNORM */
      .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
      .row_pitch = 1024,
      .image_size = 262144,
      .slice_pitch = 0,
      .resource_flags = PAN_WDDM_SHARED_RF_SHADER_RESOURCE |
                        PAN_WDDM_SHARED_RF_RENDER_TARGET,
      .cross_api = false,
   };
   info = (struct panvk_ext_mem_win32_export_info){
      .cpu_visible = false,
      .size = 262144,
      .image = &layout,
   };
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing a dedicated linear image");

   const struct pan_wddm_shared_head *head = &priv.parts.head;

   CHECK(head->magic == PAN_WDDM_SHARED_HEAD_MAGIC &&
            head->version == PAN_WDDM_SHARED_HEAD_VERSION &&
            head->width == 256 && head->height == 256 && head->pitch == 1024 &&
            head->format == 28 &&
            head->bind_flags == 0x28 &&
            head->misc_flags == PAN_WDDM_SHARED_MISC_SHARED &&
            head->mip_levels == 1 && head->array_size == 1 &&
            head->sample_count == 1 &&
            head->modifier == PAN_WDDM_SHARED_MOD_LINEAR,
         "linear head: %ux%u pitch %u format %u bind 0x%x misc 0x%x mip %u layers"
         " %u samples %u modifier 0x%" PRIx64,
         head->width, head->height, head->pitch, head->format, head->bind_flags,
         head->misc_flags, head->mip_levels, head->array_size,
         head->sample_count, head->modifier);
   CHECK(priv.parts.desc.flags == (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                                    PAN_WDDM_SHARED_DESC_F_HEAD_VALID |
                                    PAN_WDDM_SHARED_DESC_F_VK_EXPORT),
         "a linear single-mip single-layer image sets HAS_RESOURCE and HEAD_VALID,"
         " got 0x%x", priv.parts.desc.flags);
   CHECK(priv.parts.desc.resource_type == PAN_WDDM_SHARED_RT_TEXTURE2D &&
            priv.parts.desc.format == 28 && priv.parts.desc.width == 256 &&
            priv.parts.desc.height == 256 &&
            priv.parts.desc.depth_or_array_size == 1 &&
            priv.parts.desc.mip_levels == 1 &&
            priv.parts.desc.sample_count == 1 &&
            priv.parts.desc.sample_quality == 0 &&
            priv.parts.desc.layout == PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED &&
            priv.parts.desc.resource_flags == 0x11 &&
            priv.parts.desc.heap_flags == 0x26 &&
            priv.parts.desc.plane_count == 1 &&
            priv.parts.desc.layout_class == PAN_WDDM_SHARED_LAYOUT_LINEAR &&
            priv.parts.desc.modifier == PAN_WDDM_SHARED_MOD_LINEAR &&
            priv.parts.desc.image_size == 262144 &&
            priv.parts.desc.row_pitch == 1024 &&
            priv.parts.desc.slice_pitch == 0 &&
            priv.parts.desc.plane1_offset == 0,
         "resource fields: type %u format %u %ux%u layers %u mip %u samples %u"
         " layout %u planes %u class %u modifier 0x%" PRIx64 " image %" PRIu64
         " pitch %" PRIu64 " slice %" PRIu64,
         priv.parts.desc.resource_type, priv.parts.desc.format,
         priv.parts.desc.width, priv.parts.desc.height,
         priv.parts.desc.depth_or_array_size, priv.parts.desc.mip_levels,
         priv.parts.desc.sample_count, priv.parts.desc.layout,
         priv.parts.desc.plane_count, priv.parts.desc.layout_class,
         priv.parts.desc.modifier, priv.parts.desc.image_size,
         priv.parts.desc.row_pitch, priv.parts.desc.slice_pitch);
   CHECK(pan_wddm_shared_desc_check(&priv.parts.desc,
                                    sizeof(priv.parts.desc), 262144, &field,
                                    &value, &reason),
         "the linear image block must pass the check: %s=%" PRIu64 " (%s)",
         field != NULL ? field : "-", value, reason != NULL ? reason : "-");

   const struct panvk_ext_mem_win32_head image_head = { .size = 262144 };

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &image_head,
            priv.raw, sizeof(priv.raw), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "the linear image block must classify as this driver's export");
   CHECK(out.desc.width == 256 && out.desc.height == 256 &&
            out.desc.pitch == 1024 && out.desc.dxgi_format == 28 &&
            out.desc.image_size == 262144 && out.desc.size == 262144 &&
            out.desc.mip_levels == 1 && out.desc.array_size == 1,
         "import description %ux%u pitch %u format %u image %" PRIu64
         " size %" PRIu64, out.desc.width, out.desc.height, out.desc.pitch,
         out.desc.dxgi_format, out.desc.image_size, out.desc.size);

   /* 同尺寸 u-interleaved 图像：布局与共享布局函数相同时 CROSS_API 置位，头部
    * 全 0 由描述块承担 */
   layout.modifier = PAN_WDDM_SHARED_MOD_U_INTERLEAVED;
   layout.cross_api = true;
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing a dedicated u-interleaved image");
   CHECK(memcmp(priv.raw, zero_head, sizeof(zero_head)) == 0,
         "a u-interleaved image must write an all-zero head");
   CHECK(priv.parts.desc.flags == (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                                    PAN_WDDM_SHARED_DESC_F_CROSS_API |
                                    PAN_WDDM_SHARED_DESC_F_VK_EXPORT),
         "a matching u-interleaved layout sets CROSS_API only, got 0x%x",
         priv.parts.desc.flags);
   CHECK(priv.parts.desc.layout_class == PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED &&
            priv.parts.desc.modifier == PAN_WDDM_SHARED_MOD_U_INTERLEAVED &&
            priv.parts.desc.row_pitch == 1024 &&
            priv.parts.desc.image_size == 262144,
         "u-interleaved layout class %u modifier 0x%" PRIx64 " pitch %" PRIu64
         " image %" PRIu64, priv.parts.desc.layout_class,
         priv.parts.desc.modifier, priv.parts.desc.row_pitch,
         priv.parts.desc.image_size);
   CHECK(pan_wddm_shared_desc_check(&priv.parts.desc,
                                    sizeof(priv.parts.desc), 262144, &field,
                                    &value, &reason),
         "the u-interleaved block must pass the check: %s=%" PRIu64 " (%s)",
         field != NULL ? field : "-", value, reason != NULL ? reason : "-");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &image_head,
            priv.raw, sizeof(priv.raw), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "the u-interleaved block must classify as this driver's export");

   /* CPU 可见的专用图像：D3D12 的默认堆要求 CPU 页不可用，头部全 0，堆字段记
    * 写合并 */
   layout.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   layout.cross_api = false;
   info.cpu_visible = true;
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing a CPU-visible image");
   CHECK(memcmp(priv.raw, zero_head, sizeof(zero_head)) == 0,
         "a CPU-visible image must write an all-zero head");
   CHECK(priv.parts.desc.heap_cpu_page_property ==
            PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE &&
            priv.parts.desc.heap_flags == 0x2e,
         "a CPU-visible heap records WRITE_COMBINE and the upload heap flags"
         " 0x2e, got %u 0x%x", priv.parts.desc.heap_cpu_page_property,
         priv.parts.desc.heap_flags);
   CHECK(pan_wddm_shared_desc_check(&priv.parts.desc,
                                    sizeof(priv.parts.desc), 262144, &field,
                                    &value, &reason),
         "the CPU-visible block must pass the check: %s=%" PRIu64 " (%s)",
         field != NULL ? field : "-", value, reason != NULL ? reason : "-");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &image_head,
            priv.raw, sizeof(priv.raw), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "the CPU-visible block must classify as this driver's export");
   info.cpu_visible = false;

   /* 7 级 mip 的图像：头部全 0，描述块记 7 级与总长（开发板 7 级 mip 的分配是
    * 352256 字节） */
   layout.mip_levels = 7;
   layout.image_size = 352256;
   info.size = 352256;
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing a 7-mip image");
   CHECK(memcmp(priv.raw, zero_head, sizeof(zero_head)) == 0,
         "a multi-mip image must write an all-zero head");
   CHECK(priv.parts.desc.flags == (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                                   PAN_WDDM_SHARED_DESC_F_VK_EXPORT) &&
            priv.parts.desc.mip_levels == 7 &&
            priv.parts.desc.image_size == 352256,
         "a multi-mip image sets HAS_RESOURCE only, got flags 0x%x mip %u"
         " image %" PRIu64, priv.parts.desc.flags, priv.parts.desc.mip_levels,
         priv.parts.desc.image_size);
   CHECK(pan_wddm_shared_desc_check(&priv.parts.desc,
                                    sizeof(priv.parts.desc), 352256, &field,
                                    &value, &reason),
         "the 7-mip block must pass the check: %s=%" PRIu64 " (%s)",
         field != NULL ? field : "-", value, reason != NULL ? reason : "-");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
            &(struct panvk_ext_mem_win32_head){ .size = 352256 }, priv.raw,
            sizeof(priv.raw), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "the 7-mip block must classify as this driver's export");

   /* VK_EXPORT 清掉：来源判定拒绝并写出字段与原值 */
   priv.parts.desc.flags &= ~PAN_WDDM_SHARED_DESC_F_VK_EXPORT;

   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
            &(struct panvk_ext_mem_win32_head){ .size = 352256 }, priv.raw,
            sizeof(priv.raw), &out) ==
            PANVK_EXT_MEM_WIN32_SOURCE_NOT_PANVK,
         "a block without the export marker must be rejected");
   CHECK(out.field != NULL && strcmp(out.field, "flags") == 0 &&
            out.value == priv.parts.desc.flags,
         "the rejection must name the flags, got %s 0x%" PRIx64,
         out.field ? out.field : "-", out.value);

   /* 图像用途换算成资源标志与头部 BindFlags：常量与 SDK 的 VkImageUsageFlagBits
    * 逐个比对；只作传输的图像两者都是 0 */
   CHECK(PANVK_EXT_MEM_VK_IMAGE_USAGE_SAMPLED == VK_IMAGE_USAGE_SAMPLED_BIT &&
            PANVK_EXT_MEM_VK_IMAGE_USAGE_STORAGE == VK_IMAGE_USAGE_STORAGE_BIT &&
            PANVK_EXT_MEM_VK_IMAGE_USAGE_COLOR_ATTACHMENT ==
               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT &&
            PANVK_EXT_MEM_VK_IMAGE_USAGE_INPUT_ATTACHMENT ==
               VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT,
         "image usage constants differ from the SDK");
   /* DXGI 28（R8G8B8A8_UNORM）三种用途都能带，不去位 */
   uint32_t dropped = 0xffffffffu;
   CHECK(panvk_ext_mem_win32_export_resource_flags(
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 28, &dropped) == 0x11 &&
            dropped == 0,
         "sampled + color attachment is SHADER_RESOURCE | RENDER_TARGET");
   CHECK(panvk_ext_mem_win32_export_resource_flags(
            VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT, 28,
            &dropped) == 0x90 && dropped == 0,
         "storage + input attachment is SHADER_RESOURCE | UNORDERED_ACCESS");
   CHECK(panvk_ext_mem_win32_export_resource_flags(
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 28, &dropped) == 0 &&
            dropped == 0,
         "transfer and depth-stencil usage map to no resource flag");

   /* 按 DXGI 格式去掉做不到的用途（FL12 格式支持表的 RenderTarget 与 Typed UAV
    * 两行）：R8G8B8A8_SRGB（29）带存储 → 去掉 UNORDERED_ACCESS（0x80），交回去掉
    * 的位供原因行；BC1（71）带颜色附件与存储（可变格式图像）→ 两位都去掉；
    * B8G8R8X8_UNORM（88）只去 UAV；R32G32B32_FLOAT（6）RT 为 optional 保留 */
   const struct {
      uint32_t usage, dxgi, flags, dropped;
      const char *name;
   } drop[] = {
      { VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT, 29, 0x10, 0x80,
        "R8G8B8A8_SRGB sampled + storage" },
      { VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
           VK_IMAGE_USAGE_STORAGE_BIT, 71, 0x10, 0x81,
        "BC1_UNORM sampled + color + storage" },
      { VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT, 88,
        0x01, 0x80, "B8G8R8X8_UNORM color + storage" },
      { VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT, 6,
        0x01, 0x80, "R32G32B32_FLOAT color + storage" },
      { VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT, 87,
        0x81, 0, "B8G8R8A8_UNORM color + storage (UAV optional)" },
      { VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 99,
        0x10, 0x01, "BC7_UNORM_SRGB sampled + color" },
   };
   for (unsigned i = 0; i < sizeof(drop) / sizeof(drop[0]); i++) {
      const uint32_t f = panvk_ext_mem_win32_export_resource_flags(
         drop[i].usage, drop[i].dxgi, &dropped);

      CHECK(f == drop[i].flags && dropped == drop[i].dropped,
            "%s: resource flags 0x%x dropped 0x%x, expected 0x%x / 0x%x",
            drop[i].name, f, dropped, drop[i].flags, drop[i].dropped);
   }
   CHECK(strcmp(panvk_ext_mem_win32_status_name(
                   PANVK_EXT_MEM_WIN32_EXPORT_USAGE_DROPPED), "unknown") != 0,
         "the dropped-usage line needs a reason string");
   CHECK(panvk_ext_mem_win32_export_bind_flags(0x11) == 0x28 &&
            panvk_ext_mem_win32_export_bind_flags(0x90) == 0x108 &&
            panvk_ext_mem_win32_export_bind_flags(0) == 0,
         "resource flags map to D3D10 BindFlags 0x28, 0x108 and 0");

   /* 只作采样的线性图像：资源标志与头部 BindFlags 都只有 SHADER_RESOURCE */
   layout = (struct panvk_ext_mem_win32_export_layout){
      .width = 256,
      .height = 256,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .dxgi_format = 28,
      .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
      .row_pitch = 1024,
      .image_size = 262144,
      .resource_flags = panvk_ext_mem_win32_export_resource_flags(
         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 28, NULL),
   };
   info = (struct panvk_ext_mem_win32_export_info){
      .cpu_visible = false,
      .size = 262144,
      .image = &layout,
   };
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing a sampled-only image");
   CHECK(priv.parts.desc.resource_flags == 0x10 &&
            priv.parts.head.bind_flags == 0x8,
         "a sampled-only image records resource flags 0x10 and BindFlags 0x8,"
         " got 0x%x 0x%x", priv.parts.desc.resource_flags,
         priv.parts.head.bind_flags);

   /* 4 GiB + 64 KiB 的分配（4295032832 字节，calc_expect.txt）：照写覆盖整个
    * 堆的缓冲，width 记 0xFFFFFFFF，buffer_byte_size 记真实大小，堆标志仍是
    * 0x26，核对通过 */
   info = (struct panvk_ext_mem_win32_export_info){
      .cpu_visible = false,
      .size = 4295032832ull,
      .image = NULL,
   };
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing a 4 GiB + 64 KiB export");
   CHECK(priv.parts.desc.flags == (PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE |
                                   PAN_WDDM_SHARED_DESC_F_VK_EXPORT) &&
            priv.parts.desc.heap_flags == 0x26 &&
            priv.parts.desc.heap_byte_size == 4295032832ull &&
            priv.parts.desc.buffer_byte_size == 4295032832ull &&
            priv.parts.desc.width == 0xFFFFFFFFu,
         "a 4 GiB + 64 KiB export carries the covering buffer, got flags 0x%x "
         "heap flags 0x%x width %u buffer %" PRIu64,
         priv.parts.desc.flags, priv.parts.desc.heap_flags,
         priv.parts.desc.width, priv.parts.desc.buffer_byte_size);
   CHECK(pan_wddm_shared_desc_check(&priv.parts.desc, sizeof(priv.parts.desc),
                                    4295032832ull, &field, &value, &reason),
         "the 4 GiB + 64 KiB block must pass the check: %s=%" PRIu64 " (%s)",
         field != NULL ? field : "-", value, reason != NULL ? reason : "-");
   /* 恰好 4 GiB - 1 的分配：width 与 buffer_byte_size 同为 0xFFFFFFFF */
   info.size = 0xFFFFFFFFull;
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1 &&
            priv.parts.desc.width == 0xFFFFFFFFu &&
            priv.parts.desc.buffer_byte_size == 0xFFFFFFFFull &&
            priv.parts.desc.heap_flags == 0x26,
         "a 4 GiB - 1 export carries the covering buffer");

   /* 参数不合法：size 为 0、out 太短，都不写 */
   info.size = 0;
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 0,
         "a zero-sized export must not pack");
   info.size = 1048576;
   info.image = NULL;
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw,
                                         PAN_WDDM_SHARED_PRIV_BYTES - 1) == 0,
         "a short output buffer must not pack");
}

/* 开发板实测的两个 PanVK 导出纹理（第 15 包 vki-arm64-d3d12.txt 的
 * vk_export_image_to_d3d12 desc 行）按第 2 版打包："item=bc1_unorm ... format=71
 * width=64 height=64 mips=1 resource_flags=0x10 modifier=0x0 image_size=4096
 * row_pitch=128"，分配 alloc_size=4096；"item=r8g8b8a8_srgb ... format=29
 * modifier=0x800000000000051 image_size=20480 row_pitch=256"，分配 20480。今天的
 * 打包函数写第 3 版：resource_flags 0x10 不带拒绝着色器资源，绑定位只有着色器资源一位。
 * 核对通过、来源判定为本驱动导出；清掉 VK_EXPORT 时不透明句柄导入按"不是本驱动导出"
 * 拒绝；bind_flags 高 32 位不为 0 时核对拒绝。 */
static void
check_board_v2_export(uint32_t dxgi_format, uint64_t modifier,
                      uint64_t row_pitch, uint64_t size)
{
   union {
      uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
      struct {
         struct pan_wddm_shared_head head;
         struct pan_wddm_shared_desc desc;
      } parts;
   } priv;
   const struct panvk_ext_mem_win32_export_layout layout = {
      .width = 64,
      .height = 64,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .dxgi_format = dxgi_format,
      .modifier = modifier,
      .row_pitch = row_pitch,
      .image_size = size,
      .slice_pitch = 0,
      .resource_flags = 0x10,
      .cross_api = true,
   };
   const struct panvk_ext_mem_win32_export_info info = {
      .cpu_visible = false,
      .size = size,
      .image = &layout,
   };
   const struct panvk_ext_mem_win32_head head = { .size = size };
   struct panvk_ext_mem_win32_classified out;
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;

   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing the board export of format %u", dxgi_format);
   CHECK(priv.parts.desc.version == PAN_WDDM_SHARED_DESC_VERSION &&
            priv.parts.desc.bind_flags ==
               (uint64_t)PAN_WDDM_SHARED_BIND_SHADER_RESOURCE &&
            priv.parts.desc.buffer_byte_size == 0 &&
            (priv.parts.desc.flags & PAN_WDDM_SHARED_DESC_F_VK_EXPORT) != 0 &&
            priv.parts.desc.row_pitch == row_pitch &&
            priv.parts.desc.image_size == size &&
            priv.parts.desc.modifier == modifier,
         "board export of format %u: version %u flags 0x%x bind_flags 0x%" PRIx64,
         dxgi_format, priv.parts.desc.version, priv.parts.desc.flags,
         priv.parts.desc.bind_flags);
   CHECK(pan_wddm_shared_desc_check(&priv.parts.desc, sizeof(priv.parts.desc),
                                    size, &field, &value, &reason),
         "board export of format %u must pass the check: %s=%" PRIu64 " (%s)",
         dxgi_format, field != NULL ? field : "-", value,
         reason != NULL ? reason : "-");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &head, priv.raw,
            sizeof(priv.raw), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "board export of format %u must classify as this driver's export",
         dxgi_format);

   priv.parts.desc.flags &= ~PAN_WDDM_SHARED_DESC_F_VK_EXPORT;
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &head, priv.raw,
            sizeof(priv.raw), &out) == PANVK_EXT_MEM_WIN32_SOURCE_NOT_PANVK,
         "board export of format %u without VK_EXPORT must be rejected",
         dxgi_format);
   priv.parts.desc.flags |= PAN_WDDM_SHARED_DESC_F_VK_EXPORT;

   priv.parts.desc.bind_flags = (uint64_t)1 << 32;
   field = NULL;
   CHECK(!pan_wddm_shared_desc_check(&priv.parts.desc, sizeof(priv.parts.desc),
                                     size, &field, &value, &reason) &&
            field != NULL && strcmp(field, "bind_flags") == 0 &&
            value == ((uint64_t)1 << 32),
         "board export of format %u with bind_flags bit 32 must fail the check",
         dxgi_format);
}

static void
test_board_v2_export(void)
{
   check_board_v2_export(71, PAN_WDDM_SHARED_MOD_LINEAR, 128, 4096);
   check_board_v2_export(29, PAN_WDDM_SHARED_MOD_AFBC_0X51, 256, 20480);
}

/* ---- 导入图像：建图与绑定的判定 --------------------------------------------
 *
 * 输入取自开发板实测：
 *   - D3D11 建的共享纹理头部：256×256 B8G8R8A8_UNORM，行距 1024，mip 1、层 1、
 *     单采样、修饰符 0，分配 262144 字节；同一张纹理 7 级 mip
 *；
 *   - D3D12 建的纹理描述块：256×256 R8G8B8A8_UNORM，行距 1024，修饰符 0，布局
 *     总长 262144 字节；
 *   - 1920×1061 B8G8R8A8_UNORM 共享面：行距 7680，请求 8148480 字节，PanVK 的
 *     线性布局按 4 KiB 取整后是 8151040 字节。
 * 尚无实测的枚举按 SDK 头文件把 0 与表外值各输入一遍。
 */
static void
test_import_image_shape(void)
{
   /* 常量与 SDK 的枚举一致 */
   CHECK(PANVK_EXT_MEM_VK_IMAGE_TYPE_2D == VK_IMAGE_TYPE_2D,
          "image type 2D is %u, SDK %u", PANVK_EXT_MEM_VK_IMAGE_TYPE_2D,
          (unsigned)VK_IMAGE_TYPE_2D);
   CHECK(PANVK_EXT_MEM_VK_IMAGE_TILING_OPTIMAL == VK_IMAGE_TILING_OPTIMAL &&
            PANVK_EXT_MEM_VK_IMAGE_TILING_LINEAR == VK_IMAGE_TILING_LINEAR,
          "tiling values %u/%u, SDK %u/%u",
          PANVK_EXT_MEM_VK_IMAGE_TILING_OPTIMAL,
          PANVK_EXT_MEM_VK_IMAGE_TILING_LINEAR, (unsigned)VK_IMAGE_TILING_OPTIMAL,
          (unsigned)VK_IMAGE_TILING_LINEAR);

   const uint32_t d3d = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
   const uint32_t d3d_kmt =
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT;
   const uint32_t resource = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
   const uint32_t heap = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT;
   const uint32_t opaque = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;

   const struct {
      uint32_t handle_type;
      uint32_t image_type;
      uint32_t tiling;
      uint32_t samples;
      const char *name;
      bool accepted;
   } cases[] = {
      { d3d, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 1,
        "D3D11_TEXTURE_BIT optimal", true },
      { d3d, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, 1,
        "D3D11_TEXTURE_BIT linear", true },
      { d3d_kmt, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 1,
        "D3D11_TEXTURE_KMT_BIT optimal", true },
      { d3d, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, 1,
        "D3D11_TEXTURE_BIT tiling modifier", false },
      { d3d, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL, 1,
        "D3D11_TEXTURE_BIT 3D", false },
      { d3d, VK_IMAGE_TYPE_1D, VK_IMAGE_TILING_LINEAR, 1,
        "D3D11_TEXTURE_BIT 1D", false },
      { d3d, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 4,
        "D3D11_TEXTURE_BIT 4 samples", false },
      { resource, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 1,
        "D3D12_RESOURCE_BIT optimal", true },
      { resource, VK_IMAGE_TYPE_2D,
        VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, 1,
        "D3D12_RESOURCE_BIT tiling modifier", false },
      /* 堆与不透明句柄是整块内存：平铺、类型与采样数都不限 */
      { heap, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, 4,
        "D3D12_HEAP_BIT unrestricted", true },
      { opaque, VK_IMAGE_TYPE_1D, VK_IMAGE_TILING_LINEAR, 2,
        "OPAQUE_WIN32_BIT unrestricted", true },
      /* 表外的句柄类型：判定入口按"不是恰好一种 Win32 句柄"拒绝 */
      { 0, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 1, "handleType 0", false },
      { d3d | opaque, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, 1,
        "two handle types", false },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct panvk_ext_mem_win32_facts facts = {
         .kind = PANVK_EXT_MEM_WIN32_IMAGE,
         .image_type = cases[i].image_type,
         .vk_format = VK_FORMAT_B8G8R8A8_UNORM,
         .pipe_format = PIPE_FORMAT_B8G8R8A8_UNORM,
         .tiling = cases[i].tiling,
         .samples = cases[i].samples,
         .plane_count = 1,
      };
      struct panvk_ext_mem_win32_plan plan;
      const enum panvk_ext_mem_win32_plan_kind kind =
         panvk_ext_mem_win32_plan(cases[i].handle_type, &facts, &plan);

      if (cases[i].accepted) {
         CHECK(kind != PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED,
               "%s should be accepted, got %s", cases[i].name,
               panvk_ext_mem_win32_status_name(plan.status));
         continue;
      }

      CHECK(kind == PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED,
            "%s should be rejected", cases[i].name);
      CHECK(plan.field != NULL, "%s: the rejection names no field",
            cases[i].name);
      /* 原因行写的原值是这一条不合格的字段 */
      const uint64_t expected =
         plan.status == PANVK_EXT_MEM_WIN32_SAMPLES_NOT_SINGLE ? cases[i].samples
         : plan.status == PANVK_EXT_MEM_WIN32_IMAGE_TILING_UNSUPPORTED
            ? cases[i].tiling
         : plan.status == PANVK_EXT_MEM_WIN32_HANDLE_TYPE_UNSUPPORTED
            ? cases[i].handle_type
            : cases[i].image_type;

      CHECK(plan.value == expected,
            "%s: rejection value 0x%" PRIx64 ", expected 0x%" PRIx64
            " (field %s)", cases[i].name, plan.value, expected,
            plan.field ? plan.field : "-");
   }

   /* 三种带纹理的句柄只能专用分配，其余四种不是 */
   const uint32_t dedicated[] = { d3d, d3d_kmt, resource };
   const uint32_t shared[] = { opaque, 0x4, heap, 0 };
   for (unsigned i = 0; i < sizeof(dedicated) / sizeof(dedicated[0]); i++)
      CHECK(panvk_ext_mem_win32_image_requires_dedicated(dedicated[i]),
            "handle 0x%x must require a dedicated allocation", dedicated[i]);
   for (unsigned i = 0; i < sizeof(shared) / sizeof(shared[0]); i++)
      CHECK(!panvk_ext_mem_win32_image_requires_dedicated(shared[i]),
            "handle 0x%x must not require a dedicated allocation", shared[i]);
   CHECK(panvk_ext_mem_win32_image_requires_dedicated(d3d | opaque),
          "a handle mask with one texture type must require a dedicated "
          "allocation");

   /* sRGB 的名单与族表一致：族表里只这七个 DXGI 值是 sRGB 成员 */
   const uint32_t srgb_dxgi[] = { 29, 72, 75, 78, 91, 93, 99 };
   for (unsigned i = 0; i < sizeof(srgb_dxgi) / sizeof(srgb_dxgi[0]); i++) {
      const struct panvk_ext_mem_win32_fmt_row *row =
         panvk_ext_mem_win32_fmt_row_from_dxgi(srgb_dxgi[i]);

      CHECK(row != NULL && panvk_ext_mem_win32_pipe_is_srgb(row->pipe_format),
            "DXGI_FORMAT %u must be an sRGB member", srgb_dxgi[i]);
   }

   uint32_t row_count;
   const struct panvk_ext_mem_win32_fmt_row *rows =
      panvk_ext_mem_win32_fmt_rows(&row_count);
   for (unsigned i = 0; i < row_count; i++) {
      if (!panvk_ext_mem_win32_pipe_is_srgb(rows[i].pipe_format))
         continue;

      bool listed = false;
      for (unsigned j = 0; j < sizeof(srgb_dxgi) / sizeof(srgb_dxgi[0]); j++)
         listed |= rows[i].dxgi_format == srgb_dxgi[j];

      CHECK(listed, "DXGI_FORMAT %u uses an sRGB pipe format but is not in the "
                    "sRGB value list", rows[i].dxgi_format);
   }

   CHECK(!panvk_ext_mem_win32_pipe_is_srgb(PIPE_FORMAT_R8G8B8A8_UNORM) &&
            !panvk_ext_mem_win32_pipe_is_srgb(PIPE_FORMAT_R10G10B10A2_UNORM) &&
            !panvk_ext_mem_win32_pipe_is_srgb(PIPE_FORMAT_NONE),
          "linear pipe formats must not be sRGB members");
}

/* 导入描述与图像的核对，以及重建后的核对。头部与描述块的取值见本节的注释 */
static void
test_import_image_layout(void)
{
   struct panvk_ext_mem_win32_classified out;

   /* D3D11 建的 256×256 B8G8R8A8_UNORM 头部 */
   struct panvk_ext_mem_win32_import_desc desc = {
      .width = 256,
      .height = 256,
      .pitch = 1024,
      .dxgi_format = 87, /* DXGI_FORMAT_B8G8R8A8_UNORM */
      .size = 262144,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
      .image_size = 262144,
   };
   const struct panvk_ext_mem_win32_image_info image = {
      .width = 256,
      .height = 256,
      .mip_levels = 1,
      .array_size = 1,
      .samples = 1,
      .pipe_format = PIPE_FORMAT_B8G8R8A8_UNORM,
      .min_pitch = 256 * 4,
      .tiling = VK_IMAGE_TILING_LINEAR,
   };
   struct panvk_ext_mem_win32_image_info probe = image;

   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &image, &out) ==
            PANVK_EXT_MEM_WIN32_OK,
          "the board's 256x256 linear texture must fit a linear image, got %s",
          panvk_ext_mem_win32_status_name(out.status));

   /* OPTIMAL 平铺的图像同样收：布局在绑定时改定 */
   probe.tiling = VK_IMAGE_TILING_OPTIMAL;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_OK,
          "an optimal image must accept the same import, got %s",
          panvk_ext_mem_win32_status_name(out.status));
   probe = image;

   /* 宽高、mip、层数、采样数不同 */
   probe.width = 512;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_IMAGE_EXTENT_MISMATCH &&
            strcmp(out.field, "width") == 0 && out.value == 256,
          "a 512-wide image must be rejected as width %s 0x%" PRIx64,
          out.field ? out.field : "-", out.value);
   probe = image;
   probe.height = 512;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_IMAGE_EXTENT_MISMATCH &&
            strcmp(out.field, "height") == 0 && out.value == 256,
          "a 512-high image must be rejected as height %s 0x%" PRIx64,
          out.field ? out.field : "-", out.value);
   probe = image;
   probe.mip_levels = 2;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_IMAGE_LEVELS_MISMATCH &&
            strcmp(out.field, "mip_levels") == 0 && out.value == 1,
          "a two-mip image must be rejected as mip_levels %s 0x%" PRIx64,
          out.field ? out.field : "-", out.value);
   probe = image;
   probe.array_size = 2;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_IMAGE_LEVELS_MISMATCH &&
            strcmp(out.field, "depth_or_array_size") == 0 && out.value == 1,
          "a two-layer image must be rejected as depth_or_array_size %s 0x%"
          PRIx64, out.field ? out.field : "-", out.value);
   probe = image;
   probe.samples = 4;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_SAMPLES_NOT_SINGLE && out.value == 1,
          "a four-sample image must be rejected as sample_count %s 0x%" PRIx64,
          out.field ? out.field : "-", out.value);
   probe = image;

   /* 4 采样的纹理头部：同样拒绝 */
   desc.sample_count = 4;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_SAMPLES_NOT_SINGLE && out.value == 4,
          "a four-sample texture must be rejected as sample_count 0x%" PRIx64,
          out.value);
   desc.sample_count = 1;

   /* 格式族：同一张 DXGI R8G8B8A8_UNORM 纹理不能用 BGRA8 的带类型格式建图像 */
   probe.pipe_format = PIPE_FORMAT_R8G8B8A8_UNORM;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH &&
            strcmp(out.field, "DXGI_FORMAT") == 0 && out.value == 87,
          "a typed BGRA texture must not back an RGBA image, got %s",
          panvk_ext_mem_win32_status_name(out.status));
   probe = image;

   /* 交换链的 WSI 按 87（B8G8R8A8_UNORM）的纹理建 B8G8R8A8_SRGB 图像：同族、
    * 同一基础格式的 UNORM 与 SRGB 两行，按相容放行（D3D 把 SRGB 当视图属性，
    * 字节布局相同） */
   CHECK(panvk_ext_mem_win32_format_compatible(
            87, PIPE_FORMAT_B8G8R8A8_SRGB) == PANVK_EXT_MEM_WIN32_OK,
          "the WSI SRGB image over a UNORM texture must be compatible");
   CHECK(panvk_ext_mem_win32_format_compatible(
            28, PIPE_FORMAT_R8G8B8A8_SRGB) == PANVK_EXT_MEM_WIN32_OK,
          "an RGBA8 SRGB image over an RGBA8 UNORM texture must be compatible");
   CHECK(panvk_ext_mem_win32_format_compatible(
            29, PIPE_FORMAT_R8G8B8A8_UNORM) == PANVK_EXT_MEM_WIN32_OK,
          "an RGBA8 UNORM image over an SRGB texture must be compatible");
   CHECK(panvk_ext_mem_win32_format_compatible(
            91, PIPE_FORMAT_B8G8R8A8_UNORM) == PANVK_EXT_MEM_WIN32_OK,
          "a BGRA8 UNORM image over an SRGB texture must be compatible");
   /* 族内同一基础格式以外的成员不配对：SRGB 只配 UNORM，UINT、SINT、SNORM 拒绝 */
   CHECK(panvk_ext_mem_win32_format_compatible(
            29, PIPE_FORMAT_R8G8B8A8_UINT) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
          "an SRGB texture must not back a uint image");
   CHECK(panvk_ext_mem_win32_format_compatible(
            29, PIPE_FORMAT_R8G8B8A8_SINT) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
          "an SRGB texture must not back a sint image");
   CHECK(panvk_ext_mem_win32_format_compatible(
            29, PIPE_FORMAT_R8G8B8A8_SNORM) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
          "an SRGB texture must not back an snorm image");
   CHECK(panvk_ext_mem_win32_format_compatible(
            91, PIPE_FORMAT_B8G8R8A8_UINT) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
          "an SRGB texture must not back a uint image of its family");
   /* 族内的 FLOAT 与 UINT、UNORM 与 FLOAT 不配对 */
   CHECK(panvk_ext_mem_win32_format_compatible(
            2, PIPE_FORMAT_R32G32B32A32_UINT) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
          "a float texture must not back a uint image");
   CHECK(panvk_ext_mem_win32_format_compatible(
            10, PIPE_FORMAT_R16G16B16A16_UNORM) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
          "a float texture must not back a unorm image");
   CHECK(panvk_ext_mem_win32_format_compatible(
            87, PIPE_FORMAT_R8G8B8A8_UNORM) ==
            PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
          "a BGRA texture must not back an RGBA image");

   /* 大小与行距：行距 64 的倍数且装得下一行像素 */
   probe.min_pitch = 7680;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL && out.value == 1024,
          "a 1024-byte pitch must not hold a 7680-byte row, got %s",
          panvk_ext_mem_win32_status_name(out.status));
   probe = image;
   desc.pitch = 1000; /* 不是 64 的倍数 */
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &probe, &out) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED && out.value == 1000,
          "a 1000-byte pitch must be rejected as unaligned, got %s",
          panvk_ext_mem_win32_status_name(out.status));
   CHECK(out.reason != NULL && strstr(out.reason, "multiple of 64 bytes"),
         "the linear pitch reason must name 64 bytes, got %s",
         out.reason ? out.reason : "-");
   desc.pitch = 1024;

   /* 原因短语写出修饰符实际要求的对齐：交错 4、AFBC 0x51 16 */
   CHECK(panvk_ext_mem_win32_check_desc_pitch(
            1022, 0, PAN_WDDM_SHARED_MOD_U_INTERLEAVED) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED &&
            strstr(panvk_ext_mem_win32_desc_pitch_reason(
                      PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
                      PAN_WDDM_SHARED_MOD_U_INTERLEAVED),
                   "multiple of 4 bytes") != NULL,
         "an interleaved pitch of 1022 must be rejected naming 4 bytes");
   CHECK(panvk_ext_mem_win32_check_desc_pitch(
            1000, 0, PAN_WDDM_SHARED_MOD_AFBC_0X51) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED &&
            strstr(panvk_ext_mem_win32_desc_pitch_reason(
                      PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
                      PAN_WDDM_SHARED_MOD_AFBC_0X51),
                   "multiple of 16 bytes") != NULL,
         "an AFBC pitch of 1000 must be rejected naming 16 bytes");
   CHECK(panvk_ext_mem_win32_check_desc_pitch(
            1008, 0, PAN_WDDM_SHARED_MOD_AFBC_0X51) == PANVK_EXT_MEM_WIN32_OK,
         "an AFBC pitch of 1008 is a multiple of 16");
   CHECK(strstr(panvk_ext_mem_win32_desc_pitch_reason(
                   PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL,
                   PAN_WDDM_SHARED_MOD_LINEAR),
                "smaller than one row") != NULL,
         "the too-small reason names one row");

   /* 线性平铺的图像不能用非线性的导入布局 */
   desc.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &image, &out) ==
            PANVK_EXT_MEM_WIN32_IMAGE_TILING_MODIFIER && out.value ==
            PAN_WDDM_SHARED_MOD_AFBC_0X51,
          "a linear image must not take an AFBC 0x51 import, got %s",
          panvk_ext_mem_win32_status_name(out.status));
   desc.modifier = PAN_WDDM_SHARED_MOD_LINEAR;

   /* 没有纹理描述（堆或缓冲）：拒绝 */
   struct panvk_ext_mem_win32_import_desc heap_desc = { .size = 262144 };
   CHECK(panvk_ext_mem_win32_check_image_layout(&heap_desc, &image, &out) ==
            PANVK_EXT_MEM_WIN32_IMAGE_NO_SURFACE && out.field != NULL,
          "a heap import must not back an image, got %s",
          panvk_ext_mem_win32_status_name(out.status));

   /* DXGI_FORMAT_UNKNOWN：拒绝 */
   desc.dxgi_format = 0;
   CHECK(panvk_ext_mem_win32_check_image_layout(&desc, &image, &out) ==
            PANVK_EXT_MEM_WIN32_DXGI_FORMAT_UNKNOWN && out.value == 0,
          "DXGI_FORMAT_UNKNOWN must be rejected, got %s",
          panvk_ext_mem_win32_status_name(out.status));
   desc.dxgi_format = 87;

   /* fmt_sweep：64×64 的头部，行距按 256 字节对齐。每种按同参数的
    * 图像判可绑；无类型的 27 由探针按 VK_FORMAT_R8G8B8A8_UINT 导入（DXGI 的无类型
    * 母格式接受族内任一 pipe 格式） */
   const struct {
      uint32_t dxgi;
      uint32_t pitch;
      uint32_t pipe;
      uint32_t bpp;
      const char *name;
   } sweep[] = {
      { 28, 256, PIPE_FORMAT_R8G8B8A8_UNORM, 4, "fmt_r8g8b8a8_unorm" },
      { 29, 256, PIPE_FORMAT_R8G8B8A8_SRGB, 4, "fmt_r8g8b8a8_srgb" },
      { 27, 256, PIPE_FORMAT_R8G8B8A8_UINT, 4,
        "fmt_r8g8b8a8_typeless as UINT" },
      { 91, 256, PIPE_FORMAT_B8G8R8A8_SRGB, 4, "fmt_b8g8r8a8_srgb" },
      { 24, 256, PIPE_FORMAT_R10G10B10A2_UNORM, 4, "fmt_r10g10b10a2_unorm" },
      { 10, 512, PIPE_FORMAT_R16G16B16A16_FLOAT, 8, "fmt_r16g16b16a16_float" },
      { 2, 1024, PIPE_FORMAT_R32G32B32A32_FLOAT, 16,
        "fmt_r32g32b32a32_float" },
      { 57, 256, PIPE_FORMAT_R16_UINT, 2, "fmt_r16_uint" },
      { 61, 256, PIPE_FORMAT_R8_UNORM, 1, "fmt_r8_unorm" },
   };

   for (unsigned i = 0; i < sizeof(sweep) / sizeof(sweep[0]); i++) {
      const struct panvk_ext_mem_win32_import_desc sweep_desc = {
         .width = 64,
         .height = 64,
         .pitch = sweep[i].pitch,
         .dxgi_format = sweep[i].dxgi,
         .size = (uint64_t)sweep[i].pitch * 64,
         .mip_levels = 1,
         .array_size = 1,
         .sample_count = 1,
         .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
         .image_size = (uint64_t)sweep[i].pitch * 64,
      };
      const struct panvk_ext_mem_win32_image_info sweep_image = {
         .width = 64,
         .height = 64,
         .mip_levels = 1,
         .array_size = 1,
         .samples = 1,
         .pipe_format = sweep[i].pipe,
         .min_pitch = 64 * sweep[i].bpp,
         .tiling = VK_IMAGE_TILING_LINEAR,
      };

      CHECK(panvk_ext_mem_win32_check_image_layout(&sweep_desc, &sweep_image,
                                                   &out) ==
               PANVK_EXT_MEM_WIN32_OK,
            "%s (DXGI_FORMAT %u, pitch %u) must fit a 64x64 image, got %s",
            sweep[i].name, sweep[i].dxgi, sweep[i].pitch,
            panvk_ext_mem_win32_status_name(out.status));
   }

   /* 同一个 28（R8G8B8A8_UNORM）配 BGRA8 的 pipe 格式：格式族拒绝 */
   {
      const struct panvk_ext_mem_win32_import_desc sweep_desc = {
         .width = 64,
         .height = 64,
         .pitch = 256,
         .dxgi_format = 28,
         .size = 16384,
         .mip_levels = 1,
         .array_size = 1,
         .sample_count = 1,
         .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
         .image_size = 16384,
      };
      const struct panvk_ext_mem_win32_image_info sweep_image = {
         .width = 64,
         .height = 64,
         .mip_levels = 1,
         .array_size = 1,
         .samples = 1,
         .pipe_format = PIPE_FORMAT_B8G8R8A8_UNORM,
         .min_pitch = 64 * 4,
         .tiling = VK_IMAGE_TILING_LINEAR,
      };

      CHECK(panvk_ext_mem_win32_check_image_layout(&sweep_desc, &sweep_image,
                                                   &out) ==
               PANVK_EXT_MEM_WIN32_FORMAT_FAMILY_MISMATCH,
            "DXGI 28 must not back a BGRA8 image, got %s",
            panvk_ext_mem_win32_status_name(out.status));
   }

   /* 1920×1061，行距 7680。PanVK 的线性布局按 4 KiB 取整是
    * 8151040，导入描述记的是 7680 × 1061 = 8148480 */
   struct panvk_ext_mem_win32_import_desc wide = {
      .width = 1920,
      .height = 1061,
      .pitch = 7680,
      .dxgi_format = 87,
      .size = 8148480,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
      .image_size = 8148480,
   };
   struct panvk_ext_mem_win32_image_info wide_image = {
      .width = 1920,
      .height = 1061,
      .mip_levels = 1,
      .array_size = 1,
      .samples = 1,
      .pipe_format = PIPE_FORMAT_B8G8R8A8_UNORM,
      .min_pitch = 1920 * 4,
      .tiling = VK_IMAGE_TILING_LINEAR,
   };

   CHECK(panvk_ext_mem_win32_check_image_layout(&wide, &wide_image, &out) ==
            PANVK_EXT_MEM_WIN32_OK,
          "the board's 1920x1061 surface must fit, got %s",
          panvk_ext_mem_win32_status_name(out.status));
   wide_image.min_pitch = 1920 * 8;
   CHECK(panvk_ext_mem_win32_check_image_layout(&wide, &wide_image, &out) ==
            PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL,
          "a row of twice the width must not fit the 7680-byte pitch, got %s",
          panvk_ext_mem_win32_status_name(out.status));

   /* 7 级 mip 的头部，行距 1024，分配 352256 */
   struct panvk_ext_mem_win32_import_desc mips = desc;
   mips.mip_levels = 7;
   mips.size = 352256;
   /* 头部不记布局总长，只核共享分配 */
   mips.image_size = 0;
   struct panvk_ext_mem_win32_image_info mips_image = image;
   mips_image.mip_levels = 7;

   CHECK(panvk_ext_mem_win32_check_image_layout(&mips, &mips_image, &out) ==
            PANVK_EXT_MEM_WIN32_OK,
          "the board's seven-mip texture must fit, got %s",
          panvk_ext_mem_win32_status_name(out.status));
   /* 布局一律按描述用共用布局函数重算：显式行距只在单级单层时给 */
   CHECK(panvk_ext_mem_win32_layout_explicit_pitch(&mips) == 0,
          "a seven-mip import must take the implicit layout, got %u",
          panvk_ext_mem_win32_layout_explicit_pitch(&mips));
   CHECK(panvk_ext_mem_win32_layout_explicit_pitch(&desc) == 1024,
          "a single-mip single-layer import must keep the imported pitch, got %u",
          panvk_ext_mem_win32_layout_explicit_pitch(&desc));
   struct panvk_ext_mem_win32_import_desc layers = desc;
   layers.array_size = 4;
   CHECK(panvk_ext_mem_win32_layout_explicit_pitch(&layers) == 0,
          "a four-layer import must take the implicit layout, got %u",
          panvk_ext_mem_win32_layout_explicit_pitch(&layers));

   /* 共用布局函数对开发板这组头部（R8G8B8A8 256x256、7 级、线性、隐式布局）
    * 算出的总长是 352256、第 0 级行距 1024，单级（显式行距 1024）是 262144：
    * 两组值由 pan_wddm_shared_layout_test 的 test_board_d3d11 用函数算出并核
    * 与开发板的 alloc_size 相同。这里核重算后的布局能通过绑定核对（头部来源：
    * 修饰符、行距、不超过分配），且放得进共享分配 */
   struct pan_wddm_shared_diff diff;

   CHECK(import_layout_check(&mips, PAN_WDDM_SHARED_MOD_LINEAR, 1024, 352256,
                             &diff) == PAN_WDDM_SHARED_DIFF_NONE,
          "the shared layout of the board's seven-mip texture must pass, got %s",
          diff.field ? diff.field : "-");
   CHECK(352256 <= panvk_ext_mem_win32_shared_capacity(mips.size),
          "the seven-mip shared layout must fit the 352256-byte allocation");
   CHECK(import_layout_check(&desc, PAN_WDDM_SHARED_MOD_LINEAR, 1024, 262144,
                             &diff) == PAN_WDDM_SHARED_DIFF_NONE,
          "the shared layout of the board's single-mip texture must pass, got %s",
          diff.field ? diff.field : "-");

   /* 来源：D3D 用户态驱动的纹理与 D3D12 的资源按描述重算，本驱动导出的分配与
    * D3D12 的堆不重算 */
   CHECK(panvk_ext_mem_win32_layout_from_desc(PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD),
          "a D3D user-mode driver texture must be laid out from its description");
   CHECK(panvk_ext_mem_win32_layout_from_desc(
            PANVK_EXT_MEM_WIN32_SOURCE_D3D12_RESOURCE),
          "a D3D12 resource must be laid out from its description");
   CHECK(!panvk_ext_mem_win32_layout_from_desc(PANVK_EXT_MEM_WIN32_SOURCE_PANVK),
          "this driver's own export keeps the exporter's layout");
   CHECK(!panvk_ext_mem_win32_layout_from_desc(
            PANVK_EXT_MEM_WIN32_SOURCE_D3D12_HEAP),
          "a D3D12 heap has no texture description");
   CHECK(!panvk_ext_mem_win32_layout_from_desc(PANVK_EXT_MEM_WIN32_SOURCE_NONE),
          "memory without a source has no texture description");

   /* 绑定偏移：按描述重算的布局从共享分配的起点开始，只收偏移 0 */
   CHECK(panvk_ext_mem_win32_check_bind_offset(
            PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD, 0) == PANVK_EXT_MEM_WIN32_OK,
          "offset 0 must be accepted for a D3D texture");
   CHECK(panvk_ext_mem_win32_check_bind_offset(
            PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD, 4096) ==
            PANVK_EXT_MEM_WIN32_LAYOUT_OFFSET_NOT_ZERO,
          "offset 4096 must be rejected for a D3D texture");
   CHECK(panvk_ext_mem_win32_check_bind_offset(
            PANVK_EXT_MEM_WIN32_SOURCE_D3D12_RESOURCE, 65536) ==
            PANVK_EXT_MEM_WIN32_LAYOUT_OFFSET_NOT_ZERO,
          "offset 65536 must be rejected for a D3D12 resource");
   CHECK(panvk_ext_mem_win32_check_bind_offset(
            PANVK_EXT_MEM_WIN32_SOURCE_D3D12_HEAP, 65536) ==
            PANVK_EXT_MEM_WIN32_OK,
          "a D3D12 heap takes images at any offset");
   /* 每个状态都有原因短语：拒绝行按状态计数并写出短语 */
   for (uint32_t st = 1; st < PANVK_EXT_MEM_WIN32_STATUS_COUNT; st++) {
      CHECK(strcmp(panvk_ext_mem_win32_status_name(
                      (enum panvk_ext_mem_win32_status)st),
                   "unknown") != 0,
            "status %u has no reason string", st);
   }
   CHECK(strcmp(panvk_ext_mem_win32_status_name(
                   PANVK_EXT_MEM_WIN32_LAYOUT_NOT_REBUILDABLE),
                "the shared layout function cannot lay out the imported "
                "description") == 0,
          "the layout rejection names the shared layout function");

   /* 单级单层的头部来源：重算后的修饰符与 mip 0 行距要与头部相同，总长不超过
    * 共享分配（头部不记总长） */
   CHECK(import_layout_check(&desc, PAN_WDDM_SHARED_MOD_LINEAR, 1024, 262144,
                             &diff) == PAN_WDDM_SHARED_DIFF_NONE,
          "the rebuilt linear layout must match the import, got %s",
          diff.field ? diff.field : "-");
   CHECK(import_layout_check(&desc, PAN_WDDM_SHARED_MOD_AFBC_0X51, 1024, 262144,
                             &diff) == PAN_WDDM_SHARED_DIFF_MODIFIER &&
            strcmp(diff.field, "Modifier") == 0,
          "an AFBC layout must not match a linear import, got %s",
          diff.field ? diff.field : "-");
   CHECK(import_layout_check(&desc, PAN_WDDM_SHARED_MOD_LINEAR, 1280, 262144,
                             &diff) == PAN_WDDM_SHARED_DIFF_ROW_PITCH &&
            diff.local == 1280 && diff.recorded == 1024,
          "a 1280-byte layout must not match the 1024-byte import, got %s",
          diff.field ? diff.field : "-");
   CHECK(import_layout_check(&desc, PAN_WDDM_SHARED_MOD_LINEAR, 1024, 249856,
                             &diff) == PAN_WDDM_SHARED_DIFF_NONE,
          "a 249856-byte layout must fit the 262144-byte allocation, got %s",
          diff.field ? diff.field : "-");
   CHECK(import_layout_check(&desc, PAN_WDDM_SHARED_MOD_LINEAR, 1024, 266240,
                             &diff) == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE &&
            diff.local == 266240,
          "a 266240-byte layout must not fit the 262144-byte allocation, got %s",
          diff.field ? diff.field : "-");

   /* 同一组值记在描述块里（has_block）：总长按 4 KiB 取整后要相等，比记的小一页
    * 也拒绝（只核"不超过"时 249856 会被收下） */
   struct panvk_ext_mem_win32_import_desc blk = desc;

   blk.has_block = true;
   memset(&blk.block, 0, sizeof(blk.block));
   blk.block.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   blk.block.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   blk.block.plane_count = 1;
   blk.block.row_pitch = 1024;
   blk.block.image_size = 262144;
   CHECK(import_layout_check(&blk, PAN_WDDM_SHARED_MOD_LINEAR, 1024, 262144,
                             &diff) == PAN_WDDM_SHARED_DIFF_NONE,
          "the block-recorded layout must match, got %s",
          diff.field ? diff.field : "-");
   CHECK(import_layout_check(&blk, PAN_WDDM_SHARED_MOD_LINEAR, 1024, 249856,
                             &diff) == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE &&
            strcmp(diff.field, "image_size") == 0 &&
            diff.recorded == 262144 && diff.local == 249856,
          "a layout one page smaller than the block records must be rejected, "
          "got %s", diff.field ? diff.field : "-");

   /* 交换链的线性图像（头部来源）：建图时算出的布局按 4 KiB 取整是 8151040，大于
    * 共享分配的 8148480（要重建），重建后按导入行距算出的总长与分配相同 */
   CHECK(import_layout_check(&wide, PAN_WDDM_SHARED_MOD_LINEAR, 7680, 8151040,
                             &diff) == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE,
          "the page-rounded linear layout must not fit the import, got %s",
          diff.field ? diff.field : "-");
   CHECK(import_layout_check(&wide, PAN_WDDM_SHARED_MOD_LINEAR, 7680, 8148480,
                             &diff) == PAN_WDDM_SHARED_DIFF_NONE,
          "the rebuilt layout must match the import, got %s",
          diff.field ? diff.field : "-");

   /* 多级 mip 的头部：不记布局总长，只核放得进共享分配 */
   CHECK(import_layout_check(&mips, PAN_WDDM_SHARED_MOD_LINEAR, 1024, 349520,
                             &diff) == PAN_WDDM_SHARED_DIFF_NONE,
          "a multi-mip import must not compare the layout total, got %s",
          diff.field ? diff.field : "-");

   /* 导入描述的行距按可共享布局表里修饰符那一行的对齐：16x16 交错 4（宽 100
    * 的 R8 交错行距 112）、AFBC 0x51 16（宽 100 的 R8G8B8 为 336）、线性 64 */
   CHECK(panvk_ext_mem_win32_check_desc_pitch(
            112, 100, PAN_WDDM_SHARED_MOD_U_INTERLEAVED) ==
            PANVK_EXT_MEM_WIN32_OK,
          "a u-interleaved pitch of 112 must be accepted");
   CHECK(panvk_ext_mem_win32_check_desc_pitch(
            114, 100, PAN_WDDM_SHARED_MOD_U_INTERLEAVED) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
          "a u-interleaved pitch that is not a multiple of 4 must be rejected");
   CHECK(panvk_ext_mem_win32_check_desc_pitch(
            336, 300, PAN_WDDM_SHARED_MOD_AFBC_0X51) == PANVK_EXT_MEM_WIN32_OK,
          "an AFBC pitch of 336 must be accepted");
   CHECK(panvk_ext_mem_win32_check_desc_pitch(
            112, 100, PAN_WDDM_SHARED_MOD_LINEAR) ==
            PANVK_EXT_MEM_WIN32_PITCH_NOT_ALIGNED,
          "a linear pitch that is not a multiple of 64 must be rejected");
   CHECK(panvk_ext_mem_win32_check_desc_pitch(
            128, 200, PAN_WDDM_SHARED_MOD_AFBC_0X51) ==
            PANVK_EXT_MEM_WIN32_PITCH_TOO_SMALL,
          "an AFBC pitch shorter than one row must be rejected");
}

/* ---- 导出的资源标志、绑定时换修饰符与总长核对 ------------------------------
 *
 * 导出按应用给的用途换算资源标志（不取 panvk_image_init 补过元操作位的用途）；
 * 绑定时描述的修饰符与建图时选的不同，按建图选修饰符的同一组条件
 * （panvk_image_mod_rules.h）重判；换成之后从选修饰符时的用途起重新补后置用途。
 * D3D11 建的块压缩纹理与 AFBC 可显示资源、D3D12 隐式布局大小不是 4 KiB 倍数的
 * 资源，重算的总长都只核"不超过"。块压缩与 AFBC 两种 D3D11 头部开发板未实测，
 * 取 D3D 用户态驱动建共享资源的算法（Resource.cpp 的 CreateSharedResource 与
 * panfrost_wddm_shared_linear_layout）算出的值；AFBC 行距 5504 是开发板实测。 */

/* panvk_image_init 为元操作补的前置用途（panvk_image.c 的
 * panvk_image_pre_mod_select_meta_adjustments，颜色图像的那几条），用来演示
 * 按补过的用途换算会写出什么 */
static uint32_t
test_pre_mod_color_usage(uint32_t usage)
{
   if (usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
      usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
   if (usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)
      usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
      usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
   return usage;
}

static void
test_review_export_flags(void)
{
   const uint32_t app = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                        VK_IMAGE_USAGE_SAMPLED_BIT;
   /* 块压缩与 sRGB 的线性图像：选出线性之后补 STORAGE */
   const uint32_t adjusted = panvk_image_mod_rules_post_usage(
      test_pre_mod_color_usage(app), true, PAN_WDDM_SHARED_MOD_LINEAR);
   union {
      uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
      struct {
         struct pan_wddm_shared_head head;
         struct pan_wddm_shared_desc desc;
      } parts;
   } priv;
   struct panvk_ext_mem_win32_export_layout layout;
   struct panvk_ext_mem_win32_export_info info;
   static const uint32_t formats[] = {
      71, /* BC1_UNORM */
      77, /* BC3_UNORM */
      98, /* BC7_UNORM */
      29, /* R8G8B8A8_UNORM_SRGB */
      91, /* B8G8R8A8_UNORM_SRGB */
   };

   CHECK(adjusted == (app | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                      VK_IMAGE_USAGE_STORAGE_BIT),
         "the driver-adjusted usage of TRANSFER_DST | SAMPLED is 0x%x", adjusted);
   CHECK(panvk_ext_mem_win32_export_resource_flags(adjusted, 0, NULL) == 0x91,
         "the adjusted usage would export RENDER_TARGET and UNORDERED_ACCESS");
   CHECK(panvk_ext_mem_win32_export_resource_flags(app, 0, NULL) == 0x10,
         "the application usage TRANSFER_DST | SAMPLED exports SHADER_RESOURCE "
         "only, got 0x%x",
         panvk_ext_mem_win32_export_resource_flags(app, 0, NULL));

   for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
      layout = (struct panvk_ext_mem_win32_export_layout){
         .width = 256,
         .height = 256,
         .mip_levels = 1,
         .array_size = 1,
         .sample_count = 1,
         .dxgi_format = formats[i],
         .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
         .row_pitch = 1024,
         .image_size = 262144,
         .resource_flags =
            panvk_ext_mem_win32_export_resource_flags(app, formats[i], NULL),
      };
      info = (struct panvk_ext_mem_win32_export_info){
         .cpu_visible = false,
         .size = 262144,
         .image = &layout,
      };
      CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw,
                                            sizeof(priv.raw)) == 1,
            "packing DXGI format %u", formats[i]);
      CHECK((priv.parts.desc.resource_flags &
             (PAN_WDDM_SHARED_RF_RENDER_TARGET |
              PAN_WDDM_SHARED_RF_UNORDERED_ACCESS)) == 0,
            "DXGI format %u with TRANSFER_DST | SAMPLED must not export "
            "RENDER_TARGET or UNORDERED_ACCESS, got 0x%x",
            formats[i], priv.parts.desc.resource_flags);
   }

   /* 描述块的对齐填充（偏移 92～95）写 0：先把输出填满 0xAA 再打包 */
   memset(priv.raw, 0xAA, sizeof(priv.raw));
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing over a filled buffer");
   for (unsigned off = 92; off < 96; off++) {
      CHECK(priv.raw[PAN_WDDM_SHARED_HEAD_BYTES + off] == 0,
            "description block padding byte %u is 0x%02x", off,
            priv.raw[PAN_WDDM_SHARED_HEAD_BYTES + off]);
   }
   info.image = NULL;
   info.size = 1048576;
   memset(priv.raw, 0xAA, sizeof(priv.raw));
   CHECK(panvk_ext_mem_win32_pack_export(&info, priv.raw, sizeof(priv.raw)) == 1,
         "packing a non-dedicated export over a filled buffer");
   for (unsigned off = 92; off < 96; off++) {
      CHECK(priv.raw[PAN_WDDM_SHARED_HEAD_BYTES + off] == 0,
            "non-dedicated block padding byte %u is 0x%02x", off,
            priv.raw[PAN_WDDM_SHARED_HEAD_BYTES + off]);
   }
}

static const struct panvk_image_mod_facts test_optimal_color = {
   .arch = 10,
   .tiling = VK_IMAGE_TILING_OPTIMAL,
   .image_type = VK_IMAGE_TYPE_2D,
   .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
   .format_plane_count = 1,
};

static void
test_review_mod_rules(void)
{
   struct panvk_image_mod_facts f;
   const char *reason;

   /* 选修饰符时的用途（补过前置位，没有 STORAGE）：AFBC 交处理表再判 */
   f = test_optimal_color;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) ==
            PANVK_IMAGE_MOD_RULE_CHECK_HANDLER && reason == NULL,
         "an optimal color image may take AFBC 0x51");
   /* 建图选了线性后补上的 STORAGE 若拿来重判，会把 AFBC 挡掉：绑定时按选修饰符
    * 时的用途判，不按补过后置位的用途判 */
   f.usage = panvk_image_mod_rules_post_usage(f.usage, true,
                                              PAN_WDDM_SHARED_MOD_LINEAR);
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT,
         "the post-adjusted usage carries STORAGE and blocks AFBC");
   /* 换成 AFBC 之后从选修饰符时的用途起补：不带 STORAGE；换成线性带 */
   CHECK(panvk_image_mod_rules_post_usage(test_optimal_color.usage, true,
                                          PAN_WDDM_SHARED_MOD_AFBC_0X51) ==
            test_optimal_color.usage,
         "a rebound AFBC image must not carry STORAGE");
   CHECK(panvk_image_mod_rules_post_usage(test_optimal_color.usage, true,
                                          PAN_WDDM_SHARED_MOD_LINEAR) ==
            (test_optimal_color.usage | VK_IMAGE_USAGE_STORAGE_BIT),
         "a rebound linear image carries STORAGE");
   CHECK(panvk_image_mod_rules_post_usage(test_optimal_color.usage, false,
                                          PAN_WDDM_SHARED_MOD_LINEAR) ==
            test_optimal_color.usage,
         "a depth image gets no STORAGE");

   /* 应用要了存储或主机拷贝：AFBC 拒绝，原因写出用途 */
   f = test_optimal_color;
   f.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT &&
            reason != NULL && strstr(reason, "STORAGE") != NULL,
         "a storage image must not take AFBC");
   f = test_optimal_color;
   f.usage |= VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT &&
            reason != NULL && strstr(reason, "HOST_TRANSFER") != NULL,
         "a host-transfer image must not take AFBC");
   /* 两种用途都不挡线性与 16x16 交错 */
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_LINEAR, &reason) ==
            PANVK_IMAGE_MOD_RULE_CHECK_HANDLER,
         "a host-transfer image may stay linear");
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_U_INTERLEAVED,
                                     &reason) == PANVK_IMAGE_MOD_RULE_USABLE,
         "a host-transfer image may take 16x16 u-interleaved");

   /* 调试开关 */
   f = test_optimal_color;
   f.debug_no_afbc = true;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT &&
            strstr(reason, "no_afbc") != NULL,
         "PANVK_DEBUG=no_afbc rejects AFBC");
   f = test_optimal_color;
   f.debug_linear = true;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_U_INTERLEAVED,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT &&
            strstr(reason, "linear") != NULL,
         "PANVK_DEBUG=linear rejects 16x16 u-interleaved");
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_LINEAR, &reason) ==
            PANVK_IMAGE_MOD_RULE_USABLE,
         "PANVK_DEBUG=linear takes linear");

   /* LINEAR 平铺与一维图像只收线性 */
   f = test_optimal_color;
   f.tiling = VK_IMAGE_TILING_LINEAR;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT,
         "a LINEAR-tiled image must not take AFBC");
   f = test_optimal_color;
   f.image_type = VK_IMAGE_TYPE_1D;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_U_INTERLEAVED,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT,
         "a 1D image must not take 16x16 u-interleaved");

   /* v7 及以下的可变格式；v10 的可变格式交处理表 */
   f = test_optimal_color;
   f.create_flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
   f.arch = 7;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT &&
            strstr(reason, "MUTABLE_FORMAT") != NULL,
         "MUTABLE_FORMAT on arch 7 rejects AFBC");
   f.arch = 10;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) ==
            PANVK_IMAGE_MOD_RULE_CHECK_HANDLER,
         "MUTABLE_FORMAT on arch 10 leaves AFBC to the handler");

   /* 多平面、交错深度模板、别名加 disjoint、渲染到单采样 */
   f = test_optimal_color;
   f.format_plane_count = 2;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT &&
            panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_U_INTERLEAVED,
                                        &reason) == PANVK_IMAGE_MOD_RULE_REJECT,
         "a two-plane format takes neither AFBC nor 16x16 u-interleaved");
   f = test_optimal_color;
   f.separate_ds_interleaved = true;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT,
         "interleaved depth/stencil with separate layouts rejects AFBC");
   f = test_optimal_color;
   f.create_flags = VK_IMAGE_CREATE_ALIAS_BIT | VK_IMAGE_CREATE_DISJOINT_BIT;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT,
         "ALIAS with DISJOINT rejects AFBC");
   f = test_optimal_color;
   f.create_flags =
      VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_AFBC_0X51,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT,
         "MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED rejects AFBC");

   /* 块压缩图像带传输用途时建图补 BLOCK_TEXEL_VIEW_COMPATIBLE：16x16 交错拒绝 */
   f = test_optimal_color;
   f.create_flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                    VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_U_INTERLEAVED,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT &&
            strstr(reason, "BLOCK_TEXEL_VIEW_COMPATIBLE") != NULL,
         "BLOCK_TEXEL_VIEW_COMPATIBLE rejects 16x16 u-interleaved");
   f = test_optimal_color;
   f.can_alias_yuv_plane = true;
   CHECK(panvk_image_mod_rules_check(&f, PAN_WDDM_SHARED_MOD_U_INTERLEAVED,
                                     &reason) == PANVK_IMAGE_MOD_RULE_REJECT,
         "an image aliasable to a YUV plane rejects 16x16 u-interleaved");

   /* 拒绝的状态有原因短语，绑定的拒绝行写出 */
   CHECK(strcmp(panvk_ext_mem_win32_status_name(
                   PANVK_EXT_MEM_WIN32_LAYOUT_MODIFIER_NOT_USABLE),
                "the imported modifier cannot be used for this image") == 0,
         "the modifier rejection has its reason string");
}

static void
test_review_layout_size(void)
{
   struct panvk_ext_mem_win32_classified out;
   struct panvk_ext_mem_win32_import_desc d;
   struct pan_wddm_shared_diff diff;

   /* D3D11 建的 BC1 256x256 共享纹理：行距按块行 64 × 8 = 512（已是 256 的倍数），
    * 64 个块行，单级按显式行距排，总长 512 × 64 = 32768。头部按像素高写 256，
    * 行距 × 高是 131072，比实际总长大 4 倍；头部不记总长，按分配核 */
   {
      uint8_t priv[PAN_WDDM_SHARED_PRIV_BYTES] = { 0 };
      const struct panvk_ext_mem_win32_head head = {
         .valid = true,
         .width = 256,
         .height = 256,
         .pitch = 512,
         .dxgi_format = 71,
         .mip_levels = 1,
         .array_size = 1,
         .sample_count = 1,
         .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
         .size = 32768,
      };

      CHECK(panvk_ext_mem_win32_classify(
               PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT, &head, priv,
               PAN_WDDM_SHARED_HEAD_BYTES, &out) == PANVK_EXT_MEM_WIN32_OK &&
               out.desc.image_size == 0 && out.desc.shared_layout,
            "a D3D11 BC1 texture head must classify with no layout size, "
            "got %s", panvk_ext_mem_win32_status_name(out.status));
      d = out.desc;
      CHECK(!d.has_block, "a head-only import carries no description block");
      CHECK(import_layout_check(&d, PAN_WDDM_SHARED_MOD_LINEAR, 512, 32768,
                                &diff) == PAN_WDDM_SHARED_DIFF_NONE,
            "the BC1 layout of 32768 bytes must pass, got %s",
            diff.field ? diff.field : "-");
      CHECK(import_layout_check(&d, PAN_WDDM_SHARED_MOD_LINEAR, 512, 131072,
                                &diff) == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE,
            "a 131072-byte layout must not fit the 32768-byte BC1 allocation, "
            "got %s", diff.field ? diff.field : "-");
   }

   /* D3D11 的 AFBC 0x51 可显示资源：头部修饰符是 AFBC、行距 5504（开发板实测
    * 1366 宽），总长取分配大小。按行距显式重算的总长不按 4 KiB 取整，不大于分配
    * 时通过，大于时拒绝 */
   d = (struct panvk_ext_mem_win32_import_desc){
      .width = 1366,
      .height = 768,
      .pitch = 5504,
      .dxgi_format = 87,
      .size = 4300800,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51,
      .image_size = 0,
      .shared_layout = true,
   };
   CHECK(import_layout_check(&d, PAN_WDDM_SHARED_MOD_AFBC_0X51, 5504, 4300800,
                             &diff) == PAN_WDDM_SHARED_DIFF_NONE,
         "an AFBC layout equal to the allocation must pass, got %s",
         diff.field ? diff.field : "-");
   CHECK(import_layout_check(&d, PAN_WDDM_SHARED_MOD_AFBC_0X51, 5504,
                             4300800 - 1000, &diff) == PAN_WDDM_SHARED_DIFF_NONE,
         "a smaller AFBC layout must pass, got %s",
         diff.field ? diff.field : "-");
   CHECK(import_layout_check(&d, PAN_WDDM_SHARED_MOD_AFBC_0X51, 5504,
                             4300800 + 64, &diff) ==
            PAN_WDDM_SHARED_DIFF_IMAGE_SIZE &&
            strcmp(diff.field, "Size") == 0,
         "a larger AFBC layout must be rejected, got %s",
         diff.field ? diff.field : "-");

   /* D3D12 建的隐式布局资源，大小不是 4 KiB 倍数：1920x1061 B8G8R8A8 线性，描述
    * 块记的总长按 4 KiB 取整为 8151040；打开方按行距 7680 显式重算得 8148480，
    * 两者按 4 KiB 取整后相同，通过；多一页拒绝 */
   d = (struct panvk_ext_mem_win32_import_desc){
      .width = 1920,
      .height = 1061,
      .pitch = 7680,
      .dxgi_format = 87,
      .size = 8151040,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
      .image_size = 8151040,
      .shared_layout = true,
      .has_block = true,
   };
   d.block.modifier = PAN_WDDM_SHARED_MOD_LINEAR;
   d.block.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   d.block.plane_count = 1;
   d.block.row_pitch = 7680;
   d.block.image_size = 8151040;
   CHECK(import_layout_check(&d, PAN_WDDM_SHARED_MOD_LINEAR, 7680, 8148480,
                             &diff) == PAN_WDDM_SHARED_DIFF_NONE,
         "an explicit rebuild of an implicit 8151040-byte layout must pass, "
         "got %s", diff.field ? diff.field : "-");
   CHECK(import_layout_check(&d, PAN_WDDM_SHARED_MOD_LINEAR, 7680,
                             8151040 + 4096, &diff) ==
            PAN_WDDM_SHARED_DIFF_IMAGE_SIZE &&
            strcmp(diff.field, "image_size") == 0,
         "a layout larger than the recorded size must be rejected, got %s",
         diff.field ? diff.field : "-");
}

/* ---- 判定入口：查询、建图、导出、导入一致 ---------------------------------
 *
 * 查询、建图、专用导出与绑定导入都调 panvk_ext_mem_win32_plan，这一节按族表的每个
 * 格式交叉核对规范对查询与创建一致的要求：查询报 EXPORTABLE 的组合按同一组参数
 * 建图（修饰符未定）不回 UNSUPPORTED，选定任一修饰符后的专用导出也不回
 * UNSUPPORTED，打包一定成功、描述块过得了核对、本驱动的不透明句柄导入认得它；
 * 查询报 IMPORTABLE 的 D3D 纹理句柄组合，建图与绑定都回 IMPORT_OK；查询报的
 * DEDICATED_ONLY 与 requiresDedicatedAllocation 同一口径。 */

static void
test_plan_constants(void)
{
   CHECK(PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE_BINDING ==
               VK_IMAGE_CREATE_SPARSE_BINDING_BIT &&
            PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE_RESIDENCY ==
               VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT &&
            PANVK_EXT_MEM_VK_IMAGE_CREATE_SPARSE_ALIASED ==
               VK_IMAGE_CREATE_SPARSE_ALIASED_BIT &&
            PANVK_EXT_MEM_VK_IMAGE_CREATE_MSRTSS ==
               VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT,
         "image create flag constants differ from the SDK");
   CHECK(PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT ==
               VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT &&
            PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT ==
               VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT &&
            PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT ==
               VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT,
         "external memory feature constants differ from the SDK");
}

/* 判定入口给出 EXPORT_RESOURCE 或 EXPORT_HEAP_ONLY 之后按驱动的做法打包（资源时
 * 用一个 64x64、行距 256、mips 级 layers 层的布局；每级每层按 mip 0 的 16384 字节
 * 取上界），核打包成功、描述块过核对、本驱动的不透明句柄导入判为本驱动导出。
 * 返回假时已记失败 */
static bool
check_plan_export_shape(const char *what, uint32_t handle_type,
                        const struct panvk_ext_mem_win32_facts *f,
                        const struct panvk_ext_mem_win32_plan *plan,
                        uint32_t mips, uint32_t layers)
{
   union {
      uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
      struct {
         struct pan_wddm_shared_head head;
         struct pan_wddm_shared_desc desc;
      } parts;
   } priv;
   const struct panvk_ext_mem_win32_fmt_row *row =
      panvk_ext_mem_win32_fmt_row_from_pipe(f->pipe_format);
   const uint64_t layer_bytes = (uint64_t)16384 * (mips > 1 ? 2 : 1);
   const uint64_t size = 1048576;
   const struct panvk_ext_mem_win32_export_layout layout = {
      .width = 64,
      .height = 64,
      .mip_levels = mips,
      .array_size = layers,
      .sample_count = 1,
      .dxgi_format = row != NULL ? row->dxgi_format : 0,
      .modifier = f->modifier,
      .row_pitch = 256,
      .image_size = layer_bytes * layers,
      .slice_pitch = layers > 1 ? layer_bytes : 0,
      .resource_flags = panvk_ext_mem_win32_export_resource_flags(
         f->usage, row != NULL ? row->dxgi_format : 0, NULL),
      .cross_api = true,
   };
   struct panvk_ext_mem_win32_export_info info = {
      .cpu_visible = false,
      .size = size,
      .image = plan->kind == PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE ? &layout
                                                                      : NULL,
   };
   const struct panvk_ext_mem_win32_head head = { .size = size };
   struct panvk_ext_mem_win32_plan why;
   struct panvk_ext_mem_win32_classified out;
   bool ok = true;

   if (plan->kind == PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE && row == NULL) {
      CHECK(false, "%s: EXPORT_RESOURCE without a typed DXGI row", what);
      return false;
   }

   if (!panvk_ext_mem_win32_pack_export_checked(&info, priv.raw,
                                                sizeof(priv.raw), &why)) {
      CHECK(false, "%s: the export failed to pack: %s", what,
            panvk_ext_mem_win32_status_name(why.status));
      return false;
   }

   ok &= pan_wddm_shared_desc_check(&priv.parts.desc, sizeof(priv.parts.desc),
                                    size, NULL, NULL, NULL) != 0;
   ok &= panvk_ext_mem_win32_classify(handle_type, &head, priv.raw,
                                      sizeof(priv.raw), &out) ==
            PANVK_EXT_MEM_WIN32_OK &&
         out.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK;
   /* 只写堆的描述块是覆盖整个堆的缓冲，没有图像字段 */
   if (info.image == NULL)
      ok &= priv.parts.desc.resource_type == PAN_WDDM_SHARED_RT_BUFFER &&
            priv.parts.desc.format == 0 && priv.parts.desc.modifier == 0 &&
            priv.parts.desc.row_pitch == 0 &&
            priv.parts.desc.buffer_byte_size == size;
   else
      ok &= priv.parts.desc.resource_type == PAN_WDDM_SHARED_RT_TEXTURE2D &&
            priv.parts.desc.format == layout.dxgi_format &&
            priv.parts.desc.modifier == f->modifier;

   if (info.image != NULL)
      ok &= priv.parts.desc.mip_levels == mips &&
            priv.parts.desc.depth_or_array_size == layers;

   CHECK(ok, "%s mips %u layers %u: the packed export (plan %d) is not a "
             "valid this-driver export", what, mips, layers, (int)plan->kind);
   return ok;
}

static bool
check_plan_export(const char *what, uint32_t handle_type,
                  const struct panvk_ext_mem_win32_facts *f,
                  const struct panvk_ext_mem_win32_plan *plan)
{
   return check_plan_export_shape(what, handle_type, f, plan, 1, 1);
}

/* 查询对 Win32 句柄照基础查询报级数与层数（不压成 1）：交叉核对每个组合按一级
 * 一层、7 级、6 层与 7 级 6 层四种形状各核一次 */
static const struct {
   uint32_t mips;
   uint32_t layers;
} plan_shapes[] = { { 1, 1 }, { 7, 1 }, { 1, 6 }, { 7, 6 } };

static void
test_plan_cross(void)
{
   const uint32_t handles[] = {
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
   };
   const uint32_t usages[] = {
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      VK_IMAGE_USAGE_STORAGE_BIT,
      VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT,
   };
   const uint32_t tilings[] = { VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_TILING_LINEAR };
   const uint32_t flags[] = {
      0,
      VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT,
      VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
   };
   /* 导出时选定的修饰符：可共享布局表的三种与一个表外的 AFBC 变体 */
   const uint64_t mods[] = {
      PAN_WDDM_SHARED_MOD_LINEAR,
      PAN_WDDM_SHARED_MOD_U_INTERLEAVED,
      PAN_WDDM_SHARED_MOD_AFBC_0X51,
      0x0800000000000071ull,
   };

   /* 格式：族表的每一行（pipe 格式按行取，同一 pipe 格式出现多次也照输），外加
    * 两种深度格式、一种多平面格式（D24S8 在 v9 以上建成两平面，两种都输），
    * 与一维、三维图像 */
   struct fmt_case {
      uint32_t vk_format;
      uint32_t pipe_format;
      uint32_t plane_count;
      uint32_t image_type;
   };
   struct fmt_case cases[160];
   unsigned n = 0;
   uint32_t row_count;
   const struct panvk_ext_mem_win32_fmt_row *rows =
      panvk_ext_mem_win32_fmt_rows(&row_count);

   for (unsigned i = 0; i < row_count && n < 150; i++)
      cases[n++] = (struct fmt_case){ 0, rows[i].pipe_format, 1,
                                      VK_IMAGE_TYPE_2D };
   cases[n++] = (struct fmt_case){ VK_FORMAT_D32_SFLOAT, PIPE_FORMAT_Z32_FLOAT,
                                   1, VK_IMAGE_TYPE_2D };
   cases[n++] = (struct fmt_case){ VK_FORMAT_D24_UNORM_S8_UINT,
                                   PIPE_FORMAT_Z24_UNORM_S8_UINT, 1,
                                   VK_IMAGE_TYPE_2D };
   cases[n++] = (struct fmt_case){ VK_FORMAT_D24_UNORM_S8_UINT,
                                   PIPE_FORMAT_Z24_UNORM_S8_UINT, 2,
                                   VK_IMAGE_TYPE_2D };
   cases[n++] = (struct fmt_case){ VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,
                                   PIPE_FORMAT_G8_B8R8_420_UNORM, 2,
                                   VK_IMAGE_TYPE_2D };
   cases[n++] = (struct fmt_case){ VK_FORMAT_R8G8B8A8_UNORM,
                                   PIPE_FORMAT_R8G8B8A8_UNORM, 1,
                                   VK_IMAGE_TYPE_1D };
   cases[n++] = (struct fmt_case){ VK_FORMAT_R8G8B8A8_UNORM,
                                   PIPE_FORMAT_R8G8B8A8_UNORM, 1,
                                   VK_IMAGE_TYPE_3D };

   unsigned combos = 0, exportable = 0, importable = 0, refused = 0;
   const uint32_t base_samples = VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT;

   for (unsigned c = 0; c < n; c++)
   for (unsigned u = 0; u < sizeof(usages) / sizeof(usages[0]); u++)
   for (unsigned t = 0; t < sizeof(tilings) / sizeof(tilings[0]); t++)
   for (unsigned h = 0; h < sizeof(handles) / sizeof(handles[0]); h++)
   for (unsigned fl = 0; fl < sizeof(flags) / sizeof(flags[0]); fl++) {
      const struct panvk_ext_mem_win32_facts query = {
         .kind = PANVK_EXT_MEM_WIN32_IMAGE,
         .image_type = cases[c].image_type,
         .vk_format = cases[c].vk_format,
         .pipe_format = cases[c].pipe_format,
         .tiling = tilings[t],
         .usage = usages[u],
         .create_flags = flags[fl],
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .plane_count = cases[c].plane_count,
      };
      struct panvk_ext_mem_win32_plan qplan, cplan, eplan;
      uint32_t counts = 0;
      char what[160];

      snprintf(what, sizeof(what),
               "pipe format %u planes %u type %u tiling %u usage 0x%x handle "
               "0x%x flags 0x%x",
               cases[c].pipe_format, cases[c].plane_count, cases[c].image_type,
               tilings[t], usages[u], handles[h], flags[fl]);
      combos++;

      if (!panvk_ext_mem_win32_query_image(handles[h], &query, base_samples,
                                           &counts, &qplan)) {
         refused++;
         CHECK(qplan.kind == PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED &&
                  qplan.field != NULL,
               "%s: a refused query names no field", what);
         continue;
      }

      const uint32_t features = qplan.props.features;

      CHECK((counts & VK_SAMPLE_COUNT_1_BIT) != 0,
            "%s: a supported query reports no single sample (0x%x)", what,
            counts);
      CHECK(((features & PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT) != 0) ==
               panvk_ext_mem_win32_image_requires_dedicated(handles[h]),
            "%s: DEDICATED_ONLY and requiresDedicatedAllocation differ", what);

      /* 建图：同一组参数、修饰符未定 */
      const enum panvk_ext_mem_win32_plan_kind create_kind =
         panvk_ext_mem_win32_plan(handles[h], &query, &cplan);

      if ((features & PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT) != 0) {
         exportable++;
         CHECK(create_kind == PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE ||
                  create_kind == PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY,
               "%s: reported exportable but vkCreateImage would get %s", what,
               panvk_ext_mem_win32_status_name(cplan.status));

         /* 专用导出：选定任一修饰符后都不能失败 */
         for (unsigned m = 0; m < sizeof(mods) / sizeof(mods[0]); m++) {
            struct panvk_ext_mem_win32_facts exported = query;

            exported.modifier_known = true;
            exported.modifier = mods[m];
            const enum panvk_ext_mem_win32_plan_kind export_kind =
               panvk_ext_mem_win32_plan(handles[h], &exported, &eplan);

            CHECK(export_kind == PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE ||
                     export_kind == PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY,
                  "%s modifier 0x%" PRIx64 ": reported exportable but the "
                  "dedicated export would get %s",
                  what, mods[m], panvk_ext_mem_win32_status_name(eplan.status));
            /* 降级一定写出字段 */
            if (export_kind == PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY)
               CHECK(eplan.field != NULL &&
                        eplan.status != PANVK_EXT_MEM_WIN32_OK,
                     "%s modifier 0x%" PRIx64 ": the heap-only export has no "
                     "reason", what, mods[m]);
            for (unsigned sh = 0; sh < sizeof(plan_shapes) / sizeof(plan_shapes[0]); sh++)
               check_plan_export_shape(what, handles[h], &exported, &eplan,
                                       plan_shapes[sh].mips,
                                       plan_shapes[sh].layers);
         }
      }

      if ((features & PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT) != 0) {
         importable++;
         CHECK(create_kind != PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED,
               "%s: reported importable but vkCreateImage would get %s", what,
               panvk_ext_mem_win32_status_name(cplan.status));
         if ((features & PANVK_EXT_MEM_FEATURE_DEDICATED_ONLY_BIT) != 0) {
            /* D3D 纹理句柄：建图与绑定（修饰符已选定）都回 IMPORT_OK */
            struct panvk_ext_mem_win32_facts bound = query;

            bound.modifier_known = true;
            bound.modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51;
            CHECK(create_kind == PANVK_EXT_MEM_WIN32_PLAN_IMPORT_OK &&
                     panvk_ext_mem_win32_plan(handles[h], &bound, &cplan) ==
                        PANVK_EXT_MEM_WIN32_PLAN_IMPORT_OK,
                  "%s: reported importable but the D3D texture is not "
                  "IMPORT_OK", what);
            /* D3D 纹理句柄只报单采样 */
            CHECK(counts == VK_SAMPLE_COUNT_1_BIT,
                  "%s: a D3D texture handle reports samples 0x%x", what,
                  counts);
            /* 级数与层数照基础查询报：D3D 建的多级、多层纹理按同一形状的
             * 图像绑定时核得过（行距 256 对三种修饰符都对齐；装不装得下
             * 一行由行距的单测另核，这里不看） */
            const struct panvk_ext_mem_win32_fmt_row *frow =
               panvk_ext_mem_win32_fmt_row_from_pipe(cases[c].pipe_format);
            for (unsigned sh = 0;
                 frow != NULL &&
                 sh < sizeof(plan_shapes) / sizeof(plan_shapes[0]);
                 sh++) {
               const struct panvk_ext_mem_win32_import_desc idesc = {
                  .width = 64,
                  .height = 64,
                  .pitch = 256,
                  .dxgi_format = frow->dxgi_format,
                  .size = 1048576,
                  .mip_levels = plan_shapes[sh].mips,
                  .array_size = plan_shapes[sh].layers,
                  .sample_count = 1,
                  .modifier = tilings[t] == VK_IMAGE_TILING_LINEAR
                                 ? PAN_WDDM_SHARED_MOD_LINEAR
                                 : PAN_WDDM_SHARED_MOD_AFBC_0X51,
                  .shared_layout = true,
               };
               const struct panvk_ext_mem_win32_image_info iinfo = {
                  .width = 64,
                  .height = 64,
                  .mip_levels = plan_shapes[sh].mips,
                  .array_size = plan_shapes[sh].layers,
                  .samples = VK_SAMPLE_COUNT_1_BIT,
                  .pipe_format = cases[c].pipe_format,
                  .min_pitch = 0,
                  .tiling = tilings[t],
               };
               struct panvk_ext_mem_win32_classified bound_why;

               CHECK(panvk_ext_mem_win32_check_image_layout(
                        &idesc, &iinfo, &bound_why) == PANVK_EXT_MEM_WIN32_OK,
                     "%s mips %u layers %u: reported importable but the bind "
                     "check rejects %s", what, plan_shapes[sh].mips,
                     plan_shapes[sh].layers,
                     bound_why.field ? bound_why.field : "-");
            }
         }
      }

      /* 多采样渲染到单采样与 D3D 纹理句柄：查询不报 */
      if (flags[fl] == VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT)
         CHECK(!panvk_ext_mem_win32_image_requires_dedicated(handles[h]),
               "%s: a D3D texture handle with multisampled render to single "
               "sampled is reported", what);
   }

   /* 缓冲：六种句柄，查询报可导出的按只写堆打包 */
   for (unsigned h = 0; h < sizeof(handles) / sizeof(handles[0]); h++) {
      const struct panvk_ext_mem_win32_facts buffer = {
         .kind = PANVK_EXT_MEM_WIN32_BUFFER,
      };
      struct panvk_ext_mem_win32_plan plan;
      const enum panvk_ext_mem_win32_plan_kind kind =
         panvk_ext_mem_win32_plan(handles[h], &buffer, &plan);

      if ((plan.props.features & PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT) != 0) {
         CHECK(kind == PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY &&
                  plan.status == PANVK_EXT_MEM_WIN32_OK,
               "buffer handle 0x%x: an exportable buffer is not a plain heap "
               "export", handles[h]);
         check_plan_export("buffer", handles[h], &buffer, &plan);
      }
      if ((plan.props.features & PANVK_EXT_MEM_FEATURE_IMPORTABLE_BIT) != 0)
         CHECK(kind != PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED,
               "buffer handle 0x%x: importable but refused", handles[h]);
      if (plan.props.features == 0)
         CHECK(kind == PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED,
               "buffer handle 0x%x: no feature but not refused", handles[h]);
   }

   printf("plan cross check: %u formats, %u combinations, %u exportable, "
          "%u importable, %u refused\n",
          n, combos, exportable, importable, refused);
   CHECK(exportable > 0 && importable > 0 && refused > 0,
         "the cross check must cover all three outcomes");
}

/* 只写堆的降级与开发板实测的两个可导出纹理 */
static void
test_plan_pack(void)
{
   const uint32_t opaque = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
   const struct {
      const char *name;
      struct panvk_ext_mem_win32_facts facts;
      enum panvk_ext_mem_win32_status status;
      const char *field;
      uint64_t value;
   } heap_cases[] = {
      { "NV12 dedicated export",
        { PANVK_EXT_MEM_WIN32_IMAGE, VK_IMAGE_TYPE_2D,
          VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, PIPE_FORMAT_G8_B8R8_420_UNORM,
          VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT, 0,
          VK_SAMPLE_COUNT_1_BIT, 2, true, PAN_WDDM_SHARED_MOD_LINEAR },
        PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED, "plane_count", 2 },
      { "D32_SFLOAT dedicated export",
        { PANVK_EXT_MEM_WIN32_IMAGE, VK_IMAGE_TYPE_2D, VK_FORMAT_D32_SFLOAT,
          PIPE_FORMAT_Z32_FLOAT, VK_IMAGE_TILING_OPTIMAL,
          VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, 0, VK_SAMPLE_COUNT_1_BIT,
          1, true, PAN_WDDM_SHARED_MOD_U_INTERLEAVED },
        PANVK_EXT_MEM_WIN32_EXPORT_FORMAT_NO_DXGI, "format",
        VK_FORMAT_D32_SFLOAT },
      { "D24S8 two-plane dedicated export",
        { PANVK_EXT_MEM_WIN32_IMAGE, VK_IMAGE_TYPE_2D,
          VK_FORMAT_D24_UNORM_S8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT,
          VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
          0, VK_SAMPLE_COUNT_1_BIT, 2, true, PAN_WDDM_SHARED_MOD_LINEAR },
        PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED, "plane_count", 2 },
      { "3D dedicated export",
        { PANVK_EXT_MEM_WIN32_IMAGE, VK_IMAGE_TYPE_3D, VK_FORMAT_R8G8B8A8_UNORM,
          PIPE_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
          VK_IMAGE_USAGE_SAMPLED_BIT, 0, VK_SAMPLE_COUNT_1_BIT, 1, true,
          PAN_WDDM_SHARED_MOD_LINEAR },
        PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED, "image_type",
        VK_IMAGE_TYPE_3D },
      { "four samples dedicated export",
        { PANVK_EXT_MEM_WIN32_IMAGE, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
          PIPE_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL,
          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 0, VK_SAMPLE_COUNT_4_BIT, 1, true,
          PAN_WDDM_SHARED_MOD_LINEAR },
        PANVK_EXT_MEM_WIN32_EXPORT_SHAPE_UNSUPPORTED, "samples",
        VK_SAMPLE_COUNT_4_BIT },
      { "off-table modifier dedicated export",
        { PANVK_EXT_MEM_WIN32_IMAGE, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
          PIPE_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
          VK_IMAGE_USAGE_SAMPLED_BIT, 0, VK_SAMPLE_COUNT_1_BIT, 1, true,
          0x0800000000000071ull },
        PANVK_EXT_MEM_WIN32_EXPORT_MODIFIER_UNSUPPORTED, "modifier",
        0x0800000000000071ull },
   };

   for (unsigned i = 0; i < sizeof(heap_cases) / sizeof(heap_cases[0]); i++) {
      struct panvk_ext_mem_win32_plan plan;

      CHECK(panvk_ext_mem_win32_plan(opaque, &heap_cases[i].facts, &plan) ==
                  PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY &&
               plan.status == heap_cases[i].status && plan.field != NULL &&
               strcmp(plan.field, heap_cases[i].field) == 0 &&
               plan.value == heap_cases[i].value,
            "%s: expected heap only with %s=0x%" PRIx64 ", got plan %d %s "
            "%s=0x%" PRIx64,
            heap_cases[i].name, heap_cases[i].field, heap_cases[i].value,
            (int)plan.kind, panvk_ext_mem_win32_status_name(plan.status),
            plan.field != NULL ? plan.field : "-", plan.value);
      check_plan_export(heap_cases[i].name, opaque, &heap_cases[i].facts,
                        &plan);
   }

   /* 开发板实测的两个导出纹理（第 15 包 vk_export_image_to_d3d12 的 desc 行，
    * 字段见 check_board_v2_export）：BC1 线性与 RGBA8 sRGB AFBC 0x51，判定入口
    * 给出 EXPORT_RESOURCE，打包不降级，字段与当前实现相同 */
   const struct {
      uint32_t vk_format;
      uint32_t pipe_format;
      uint32_t dxgi_format;
      uint64_t modifier;
      uint64_t row_pitch;
      uint64_t size;
   } board[] = {
      { VK_FORMAT_BC1_RGBA_UNORM_BLOCK, PIPE_FORMAT_DXT1_RGBA, 71,
        PAN_WDDM_SHARED_MOD_LINEAR, 128, 4096 },
      { VK_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_R8G8B8A8_SRGB, 29,
        PAN_WDDM_SHARED_MOD_AFBC_0X51, 256, 20480 },
   };

   for (unsigned i = 0; i < sizeof(board) / sizeof(board[0]); i++) {
      const struct panvk_ext_mem_win32_facts facts = {
         .kind = PANVK_EXT_MEM_WIN32_IMAGE,
         .image_type = VK_IMAGE_TYPE_2D,
         .vk_format = board[i].vk_format,
         .pipe_format = board[i].pipe_format,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                  VK_IMAGE_USAGE_TRANSFER_DST_BIT,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .plane_count = 1,
         .modifier_known = true,
         .modifier = board[i].modifier,
      };
      const struct panvk_ext_mem_win32_export_layout layout = {
         .width = 64,
         .height = 64,
         .mip_levels = 1,
         .array_size = 1,
         .sample_count = 1,
         .dxgi_format = board[i].dxgi_format,
         .modifier = board[i].modifier,
         .row_pitch = board[i].row_pitch,
         .image_size = board[i].size,
         .resource_flags = 0x10,
         .cross_api = true,
      };
      const struct panvk_ext_mem_win32_export_info info = {
         .size = board[i].size,
         .image = &layout,
      };
      union {
         uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
         struct {
            struct pan_wddm_shared_head head;
            struct pan_wddm_shared_desc desc;
         } parts;
      } priv;
      struct panvk_ext_mem_win32_plan plan, why;

      CHECK(panvk_ext_mem_win32_plan(opaque, &facts, &plan) ==
               PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE,
            "board export of format %u must stay a resource, got %s",
            board[i].dxgi_format, panvk_ext_mem_win32_status_name(plan.status));
      const struct panvk_ext_mem_win32_fmt_row *row =
         panvk_ext_mem_win32_fmt_row_from_pipe(board[i].pipe_format);

      CHECK(row != NULL && row->dxgi_format == board[i].dxgi_format,
            "board export of pipe format %u must map to DXGI %u",
            board[i].pipe_format, board[i].dxgi_format);
      CHECK(panvk_ext_mem_win32_pack_export_checked(&info, priv.raw,
                                                    sizeof(priv.raw), &why) &&
               why.status == PANVK_EXT_MEM_WIN32_OK &&
               priv.parts.desc.resource_type == PAN_WDDM_SHARED_RT_TEXTURE2D &&
               priv.parts.desc.format == board[i].dxgi_format &&
               priv.parts.desc.modifier == board[i].modifier &&
               priv.parts.desc.row_pitch == board[i].row_pitch &&
               priv.parts.desc.image_size == board[i].size,
            "board export of format %u must pack as the same resource",
            board[i].dxgi_format);
   }

   /* 按资源打包的描述块过不了核对（宽 20000 超过 16384）：退回只写堆，原因取
    * 核对给出的字段 */
   {
      const struct panvk_ext_mem_win32_export_layout wide = {
         .width = 20000,
         .height = 4,
         .mip_levels = 1,
         .array_size = 1,
         .sample_count = 1,
         .dxgi_format = 28,
         .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
         .row_pitch = 80000,
         .image_size = 320000,
         .cross_api = true,
      };
      const struct panvk_ext_mem_win32_export_info info = {
         .size = 327680,
         .image = &wide,
      };
      union {
         uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
         struct {
            struct pan_wddm_shared_head head;
            struct pan_wddm_shared_desc desc;
         } parts;
      } priv;
      struct panvk_ext_mem_win32_plan why;

      CHECK(panvk_ext_mem_win32_pack_export_checked(&info, priv.raw,
                                                    sizeof(priv.raw), &why) &&
               why.status == PANVK_EXT_MEM_WIN32_EXPORT_DESC_INVALID &&
               why.field != NULL && strcmp(why.field, "width") == 0 &&
               why.value == 20000 &&
               priv.parts.desc.resource_type == PAN_WDDM_SHARED_RT_BUFFER &&
               priv.parts.desc.buffer_byte_size == 327680,
            "a resource that fails the check must fall back to the heap, got "
            "%s %s",
            panvk_ext_mem_win32_status_name(why.status),
            why.field != NULL ? why.field : "-");

      /* 分配大小为 0：只写堆也打不出来，是拒绝 */
      const struct panvk_ext_mem_win32_export_info zero = { .size = 0 };

      CHECK(!panvk_ext_mem_win32_pack_export_checked(&zero, priv.raw,
                                                     sizeof(priv.raw), &why) &&
               why.kind == PANVK_EXT_MEM_WIN32_PLAN_UNSUPPORTED &&
               why.status == PANVK_EXT_MEM_WIN32_EXPORT_DESC_INVALID,
            "a zero-sized export must be refused");
   }
}

/* 多采样渲染到单采样：D3D11 纹理句柄的查询不报（探针 x_d3d11_msrtss 的输入：
 * R8G8B8A8 64x64、COLOR_ATTACHMENT | SAMPLED、OPTIMAL），原因写 flags；不透明
 * 句柄照报可导出（主图像单采样，能写成资源） */
static void
test_plan_msrtss(void)
{
   const struct panvk_ext_mem_win32_facts facts = {
      .kind = PANVK_EXT_MEM_WIN32_IMAGE,
      .image_type = VK_IMAGE_TYPE_2D,
      .vk_format = VK_FORMAT_R8G8B8A8_UNORM,
      .pipe_format = PIPE_FORMAT_R8G8B8A8_UNORM,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      .create_flags =
         VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .plane_count = 1,
   };
   struct panvk_ext_mem_win32_plan plan;
   uint32_t counts;

   CHECK(!panvk_ext_mem_win32_query_image(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &facts,
            VK_SAMPLE_COUNT_1_BIT, &counts, &plan) &&
            plan.status == PANVK_EXT_MEM_WIN32_IMAGE_FLAGS_UNSUPPORTED &&
            plan.value ==
               VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT,
         "D3D11_TEXTURE_BIT with multisampled render to single sampled must "
         "not be reported, got %s",
         panvk_ext_mem_win32_status_name(plan.status));
   CHECK(panvk_ext_mem_win32_query_image(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &facts,
            VK_SAMPLE_COUNT_1_BIT, &counts, &plan) &&
            (plan.props.features & PANVK_EXT_MEM_FEATURE_EXPORTABLE_BIT) != 0 &&
            plan.kind == PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE,
         "OPAQUE_WIN32_BIT with multisampled render to single sampled must be "
         "exportable as a resource");
}

/* ---- 建图选修饰符、不透明句柄导入的布局、D3D 纹理句柄的 LINEAR 行距 ---------
 *
 * 主机上调不了 panvk_image_get_mod_from_list（要设备的修饰符处理表），这里按它的
 * 做法模拟：按 pan_format.h 的偏好次序逐个试，修饰符规则
 * （panvk_image_mod_rules_check）拒绝的跳过，候选集合（不限时为全部）以外的跳过；
 * 处理表一项按参数 afbc_ok 决定 AFBC 收不收，线性与交错都收。 */

/* pan_format.h 的 PAN_SUPPORTED_MODIFIERS，次序相同（单测不链 genxml，照抄成
 * 输入） */
static const uint64_t test_pan_mods[] = {
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |
                           AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_SPLIT),
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_32x8 |
                           AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_SPLIT |
                           AFBC_FORMAT_MOD_YTR),
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                           AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SC |
                           AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_YTR),
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                           AFBC_FORMAT_MOD_TILED | AFBC_FORMAT_MOD_SC |
                           AFBC_FORMAT_MOD_SPARSE),
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                           AFBC_FORMAT_MOD_SPARSE | AFBC_FORMAT_MOD_YTR),
   DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                           AFBC_FORMAT_MOD_SPARSE),
   DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED,
   DRM_FORMAT_MOD_ARM_INTERLEAVED_64K,
   DRM_FORMAT_MOD_LINEAR,
   DRM_FORMAT_MOD_ARM_AFRC(AFRC_FORMAT_MOD_CU_SIZE_P0(AFRC_FORMAT_MOD_CU_SIZE_16)),
   DRM_FORMAT_MOD_ARM_AFRC(AFRC_FORMAT_MOD_CU_SIZE_P0(AFRC_FORMAT_MOD_CU_SIZE_24)),
   DRM_FORMAT_MOD_ARM_AFRC(AFRC_FORMAT_MOD_CU_SIZE_P0(AFRC_FORMAT_MOD_CU_SIZE_32)),
   DRM_FORMAT_MOD_ARM_AFRC(AFRC_FORMAT_MOD_CU_SIZE_P0(AFRC_FORMAT_MOD_CU_SIZE_16) |
                           AFRC_FORMAT_MOD_LAYOUT_SCAN),
   DRM_FORMAT_MOD_ARM_AFRC(AFRC_FORMAT_MOD_CU_SIZE_P0(AFRC_FORMAT_MOD_CU_SIZE_24) |
                           AFRC_FORMAT_MOD_LAYOUT_SCAN),
   DRM_FORMAT_MOD_ARM_AFRC(AFRC_FORMAT_MOD_CU_SIZE_P0(AFRC_FORMAT_MOD_CU_SIZE_32) |
                           AFRC_FORMAT_MOD_LAYOUT_SCAN),
};

static bool
test_mod_in(uint64_t mod, const uint64_t *mods, uint32_t count)
{
   for (uint32_t i = 0; i < count; i++) {
      if (mods[i] == mod)
         return true;
   }
   return false;
}

/* 模拟 panvk_image_find_mod_in_list：找不到回 DRM_FORMAT_MOD_INVALID。AFRC 只在
 * 应用显式要求时用（处理表对它报"非最优"），模拟里不收 */
static uint64_t
test_pick_mod(const struct panvk_image_mod_facts *f, bool afbc_ok,
              const uint64_t *mods, uint32_t count)
{
   for (unsigned i = 0; i < sizeof(test_pan_mods) / sizeof(test_pan_mods[0]);
        i++) {
      const uint64_t mod = test_pan_mods[i];
      const char *reason;

      if ((mod >> 52) == ((uint64_t)DRM_FORMAT_MOD_VENDOR_ARM << 4 |
                          DRM_FORMAT_MOD_ARM_TYPE_AFRC))
         continue;
      if (panvk_image_mod_rules_check(f, mod, &reason) ==
          PANVK_IMAGE_MOD_RULE_REJECT)
         continue;
      if (panvk_image_mod_rules_is_afbc(mod) && !afbc_ok)
         continue;
      if (count != 0 && !test_mod_in(mod, mods, count))
         continue;
      return mod;
   }
   return DRM_FORMAT_MOD_INVALID;
}

/* 候选集合：可共享布局表的三种，与表逐项相同；不限的三种情况回 0 */
static void
test_t7_shareable_mods(void)
{
   unsigned table_count;
   const struct pan_wddm_shared_mod_row *table =
      pan_wddm_shared_mod_table(&table_count);
   uint64_t mods[PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX];
   uint32_t n;

   CHECK(table_count == PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX,
         "the shareable layout table has %u rows, the candidate array %u",
         table_count, PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX);

   n = panvk_image_mod_rules_shareable_mods(true, VK_IMAGE_TILING_OPTIMAL,
                                            mods, PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX);
   CHECK(n == table_count, "OPTIMAL exportable image: %u candidates", n);
   for (uint32_t i = 0; i < n; i++)
      CHECK(mods[i] == table[i].modifier &&
               pan_wddm_shared_mod_find(mods[i]) != NULL,
            "candidate %u is 0x%" PRIx64 ", table row 0x%" PRIx64, i, mods[i],
            table[i].modifier);
   CHECK(test_mod_in(PAN_WDDM_SHARED_MOD_LINEAR, mods, n) &&
            test_mod_in(PAN_WDDM_SHARED_MOD_U_INTERLEAVED, mods, n) &&
            test_mod_in(PAN_WDDM_SHARED_MOD_AFBC_0X51, mods, n),
         "the candidates must be linear, 16x16 u-interleaved and AFBC 0x51");

   CHECK(panvk_image_mod_rules_shareable_mods(
            true, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, mods,
            PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX) == 0,
         "DRM_FORMAT_MODIFIER tiling keeps the application's modifiers");
   CHECK(panvk_image_mod_rules_shareable_mods(false, VK_IMAGE_TILING_OPTIMAL,
                                              mods,
                                              PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX) ==
            0,
         "a heap-only export keeps all modifiers");
   CHECK(panvk_image_mod_rules_shareable_mods(true, VK_IMAGE_TILING_OPTIMAL,
                                              mods, 2) == 2,
         "the candidate count is bounded by the array size");

   /* F2 未取：pan_format.h 候选表的每一项作修饰符输入。候选集合收它当且
    * 仅当它在可共享布局表内；判定入口对表外的那几项给只写堆（导出结果），
    * 表内的给导出成资源 */
   n = panvk_image_mod_rules_shareable_mods(true, VK_IMAGE_TILING_OPTIMAL,
                                            mods, PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX);
   for (unsigned i = 0; i < sizeof(test_pan_mods) / sizeof(test_pan_mods[0]);
        i++) {
      const bool in_table = pan_wddm_shared_mod_find(test_pan_mods[i]) != NULL;
      const struct panvk_ext_mem_win32_facts f = {
         .kind = PANVK_EXT_MEM_WIN32_IMAGE,
         .image_type = VK_IMAGE_TYPE_2D,
         .vk_format = VK_FORMAT_R8G8B8A8_UNORM,
         .pipe_format = PIPE_FORMAT_R8G8B8A8_UNORM,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .plane_count = 1,
         .modifier_known = true,
         .modifier = test_pan_mods[i],
      };
      struct panvk_ext_mem_win32_plan plan;

      CHECK(test_mod_in(test_pan_mods[i], mods, n) == in_table,
            "pan_format.h modifier 0x%" PRIx64 ": candidate %d, in table %d",
            test_pan_mods[i], test_mod_in(test_pan_mods[i], mods, n), in_table);
      CHECK(panvk_ext_mem_win32_plan(VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
                                     &f, &plan) ==
               (in_table ? PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE
                         : PANVK_EXT_MEM_WIN32_PLAN_EXPORT_HEAP_ONLY),
            "pan_format.h modifier 0x%" PRIx64 ": plan %d", test_pan_mods[i],
            (int)plan.kind);
   }
}

/* 族表每个格式 × 判定入口交叉用例的用途 × 建图标志 × 两种平铺 × 两种不透明句柄
 * × PANVK_DEBUG 三档：判定入口在修饰符未定时报 EXPORT_RESOURCE 的组合，按候选
 * 选出的修饰符一定在可共享布局表内、选定后判定入口仍是 EXPORT_RESOURCE；线性
 * 从不被修饰符规则拒绝（处理表收线性，候选里总有一种能用） */
static void
test_t7_export_pick_cross(void)
{
   const uint32_t handles[] = {
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
   };
   const uint32_t usages[] = {
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
      VK_IMAGE_USAGE_STORAGE_BIT,
      VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT,
   };
   const uint32_t tilings[] = { VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_TILING_LINEAR };
   const uint32_t flags[] = {
      0,
      VK_IMAGE_CREATE_MULTISAMPLED_RENDER_TO_SINGLE_SAMPLED_BIT_EXT,
      VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
   };
   uint32_t row_count;
   const struct panvk_ext_mem_win32_fmt_row *rows =
      panvk_ext_mem_win32_fmt_rows(&row_count);
   unsigned restricted = 0;

   for (uint32_t r = 0; r < row_count; r++)
   for (unsigned u = 0; u < sizeof(usages) / sizeof(usages[0]); u++)
   for (unsigned t = 0; t < sizeof(tilings) / sizeof(tilings[0]); t++)
   for (unsigned fl = 0; fl < sizeof(flags) / sizeof(flags[0]); fl++)
   for (unsigned h = 0; h < sizeof(handles) / sizeof(handles[0]); h++)
   for (unsigned dbg = 0; dbg < 3; dbg++) {
      const struct panvk_ext_mem_win32_facts query = {
         .kind = PANVK_EXT_MEM_WIN32_IMAGE,
         .image_type = VK_IMAGE_TYPE_2D,
         .pipe_format = rows[r].pipe_format,
         .tiling = tilings[t],
         .usage = usages[u],
         .create_flags = flags[fl],
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .plane_count = 1,
      };
      /* 修饰符规则看选修饰符时的用途（补过元操作的前置位） */
      const struct panvk_image_mod_facts mf = {
         .arch = 10,
         .debug_linear = dbg == 1,
         .debug_no_afbc = dbg == 2,
         .tiling = tilings[t],
         .image_type = VK_IMAGE_TYPE_2D,
         .usage = test_pre_mod_color_usage(usages[u]),
         .create_flags = flags[fl],
         .format_plane_count = 1,
      };
      struct panvk_ext_mem_win32_plan plan;
      uint64_t mods[PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX];
      const char *reason;

      CHECK(panvk_image_mod_rules_check(&mf, DRM_FORMAT_MOD_LINEAR, &reason) !=
               PANVK_IMAGE_MOD_RULE_REJECT,
            "pipe format %u tiling %u usage 0x%x flags 0x%x debug %u: linear "
            "is rejected (%s)",
            rows[r].pipe_format, tilings[t], usages[u], flags[fl], dbg,
            reason != NULL ? reason : "-");

      const uint32_t n = panvk_image_mod_rules_shareable_mods(
         panvk_ext_mem_win32_plan(handles[h], &query, &plan) ==
            PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE,
         tilings[t], mods, PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX);

      CHECK(n == PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX,
            "pipe format %u handle 0x%x: a 2D single-plane family format must "
            "be restricted to the shareable table (plan %d)",
            rows[r].pipe_format, handles[h], (int)plan.kind);
      if (n == 0)
         continue;
      restricted++;

      const uint64_t picked = test_pick_mod(&mf, true, mods, n);
      struct panvk_ext_mem_win32_facts exported = query;

      exported.modifier_known = true;
      exported.modifier = picked;
      CHECK(picked != DRM_FORMAT_MOD_INVALID &&
               pan_wddm_shared_mod_find(picked) != NULL &&
               panvk_ext_mem_win32_plan(handles[h], &exported, &plan) ==
                  PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE,
            "pipe format %u tiling %u usage 0x%x flags 0x%x handle 0x%x "
            "debug %u: picked 0x%" PRIx64 " outside the shareable table",
            rows[r].pipe_format, tilings[t], usages[u], flags[fl], handles[h],
            dbg, picked);
   }

   printf("export modifier pick: %u restricted combinations\n", restricted);
   CHECK(restricted > 0, "the cross check must cover restricted combinations");

   /* 只写堆的图像不限：三维与多平面 */
   const struct panvk_ext_mem_win32_facts heap_only[] = {
      { .kind = PANVK_EXT_MEM_WIN32_IMAGE, .image_type = VK_IMAGE_TYPE_3D,
        .pipe_format = PIPE_FORMAT_R8G8B8A8_UNORM,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .samples = VK_SAMPLE_COUNT_1_BIT,
        .plane_count = 1 },
      { .kind = PANVK_EXT_MEM_WIN32_IMAGE, .image_type = VK_IMAGE_TYPE_2D,
        .pipe_format = PIPE_FORMAT_G8_B8R8_420_UNORM,
        .tiling = VK_IMAGE_TILING_OPTIMAL, .samples = VK_SAMPLE_COUNT_1_BIT,
        .plane_count = 2 },
   };

   for (unsigned i = 0; i < sizeof(heap_only) / sizeof(heap_only[0]); i++) {
      struct panvk_ext_mem_win32_plan plan;
      uint64_t mods[PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX];

      CHECK(panvk_image_mod_rules_shareable_mods(
               panvk_ext_mem_win32_plan(
                  VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
                  &heap_only[i], &plan) ==
                  PANVK_EXT_MEM_WIN32_PLAN_EXPORT_RESOURCE,
               VK_IMAGE_TILING_OPTIMAL, mods,
               PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX) == 0,
            "heap-only image %u must keep all modifiers", i);
   }

   /* 第 15 包 vkinterop 导出给 D3D12 的两张 64×64 图像（d12-arm64.txt 第 219、
    * 231 行：bc1_unorm modifier=0x0、r8g8b8a8_srgb modifier=0x800000000000051，
    * 用途 0x6 即 TRANSFER_DST | SAMPLED）。限制后选出的修饰符与开发板相同：
    * BC1 带传输用途时建图补 MUTABLE_FORMAT | BLOCK_TEXEL_VIEW_COMPATIBLE，交错被
    * 规则排除，AFBC 被处理表排除（pan_afbc_supports_format 不收块压缩格式），
    * 落到线性；RGBA8 sRGB 选 AFBC 0x51 */
   {
      const uint32_t usage =
         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
      uint64_t mods[PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX];
      const uint32_t n = panvk_image_mod_rules_shareable_mods(
         true, VK_IMAGE_TILING_OPTIMAL, mods,
         PANVK_IMAGE_MOD_RULES_SHAREABLE_MAX);
      const struct panvk_image_mod_facts bc1 = {
         .arch = 10,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .image_type = VK_IMAGE_TYPE_2D,
         .usage = test_pre_mod_color_usage(usage),
         .create_flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                         VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT,
         .format_plane_count = 1,
      };
      const struct panvk_image_mod_facts srgb = {
         .arch = 10,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .image_type = VK_IMAGE_TYPE_2D,
         .usage = test_pre_mod_color_usage(usage),
         .format_plane_count = 1,
      };

      CHECK(test_pick_mod(&bc1, false, mods, n) == 0x0ull,
            "board bc1_unorm: picked 0x%" PRIx64 ", board 0x0",
            test_pick_mod(&bc1, false, mods, n));
      CHECK(test_pick_mod(&srgb, true, mods, n) == 0x800000000000051ull,
            "board r8g8b8a8_srgb: picked 0x%" PRIx64
            ", board 0x800000000000051",
            test_pick_mod(&srgb, true, mods, n));
   }
}

/* 本驱动导出的分配被不透明句柄导入：描述块带二维纹理时按图像自己的布局核描述块
 * （panvk_image_check_panvk_import 经 panvk_image_check_imported_layout 调三个打开方
 * 共用的 pan_wddm_shared_layout_check）。
 * 导出方按 AFBC 0x51 写描述块（64x64 RGBA8，行距 256、总长 20480，与第 15 包
 * r8g8b8a8_srgb 的字段相同），导入方在 PANVK_DEBUG=linear 下选了线性：拒绝，
 * 原因行的两侧修饰符分别取自描述与图像。只写堆的导出没有纹理，不核 */
static void
test_t7_opaque_import_layout(void)
{
   union {
      uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
      struct {
         struct pan_wddm_shared_head head;
         struct pan_wddm_shared_desc desc;
      } parts;
   } priv;
   const uint64_t size = 65536;
   const struct panvk_ext_mem_win32_export_layout layout = {
      .width = 64,
      .height = 64,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .dxgi_format = 29,
      .modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51,
      .row_pitch = 256,
      .image_size = 20480,
      .resource_flags = panvk_ext_mem_win32_export_resource_flags(
         VK_IMAGE_USAGE_SAMPLED_BIT, 29, NULL),
      .cross_api = true,
   };
   struct panvk_ext_mem_win32_export_info info = {
      .cpu_visible = false,
      .size = size,
      .image = &layout,
   };
   const struct panvk_ext_mem_win32_head head = { .size = size };
   struct panvk_ext_mem_win32_classified cls;
   struct panvk_ext_mem_win32_plan why;

   CHECK(panvk_ext_mem_win32_pack_export_checked(&info, priv.raw,
                                                 sizeof(priv.raw), &why) &&
            why.status == PANVK_EXT_MEM_WIN32_OK,
         "the 0x51 export must pack as a resource");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &head, priv.raw,
            sizeof(priv.raw), &cls) == PANVK_EXT_MEM_WIN32_OK &&
            cls.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK &&
            panvk_ext_mem_win32_import_has_surface(&cls.desc),
         "the opaque import must see this driver's texture description");

   /* 导入记录带描述块原样，绑定时交三个打开方共用的纯函数 */
   struct pan_wddm_shared_diff diff;

   CHECK(cls.desc.has_block &&
            cls.desc.block.modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51 &&
            cls.desc.block.row_pitch == 256 &&
            cls.desc.block.image_size == 20480,
         "the opaque import must keep the exported description block");
   /* 导入方选了线性 */
   CHECK(import_layout_check(&cls.desc, PAN_WDDM_SHARED_MOD_LINEAR, 0, 16384,
                             &diff) == PAN_WDDM_SHARED_DIFF_MODIFIER &&
            diff.local == PAN_WDDM_SHARED_MOD_LINEAR &&
            diff.recorded == PAN_WDDM_SHARED_MOD_AFBC_0X51 &&
            strcmp(diff.field, "modifier") == 0,
         "0x51 exported, linear imported must be rejected on the modifier, "
         "got %s", diff.field ? diff.field : "-");
   /* 两侧相同 */
   CHECK(import_layout_check(&cls.desc, PAN_WDDM_SHARED_MOD_AFBC_0X51, 256,
                             20480, &diff) == PAN_WDDM_SHARED_DIFF_NONE,
         "the same layout must pass, got %s", diff.field ? diff.field : "-");
   /* 行距不同、总长更大 */
   CHECK(import_layout_check(&cls.desc, PAN_WDDM_SHARED_MOD_AFBC_0X51, 512,
                             20480, &diff) == PAN_WDDM_SHARED_DIFF_ROW_PITCH,
         "a different row pitch must be rejected, got %s",
         diff.field ? diff.field : "-");
   CHECK(import_layout_check(&cls.desc, PAN_WDDM_SHARED_MOD_AFBC_0X51, 256,
                             24576, &diff) == PAN_WDDM_SHARED_DIFF_IMAGE_SIZE,
         "a larger layout must be rejected, got %s",
         diff.field ? diff.field : "-");

   /* 只写堆（专用导出退回或非专用导出）：没有纹理，绑定不核布局 */
   info.image = NULL;
   CHECK(panvk_ext_mem_win32_pack_export_checked(&info, priv.raw,
                                                 sizeof(priv.raw), &why) &&
            panvk_ext_mem_win32_classify(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT, &head,
               priv.raw, sizeof(priv.raw), &cls) == PANVK_EXT_MEM_WIN32_OK &&
            cls.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK &&
            !panvk_ext_mem_win32_import_has_surface(&cls.desc),
         "a heap-only export must carry no texture to check");
}

/* D3D 纹理句柄的 LINEAR 图像在建图时的行距：D3D11 两种句柄按 256 对齐（开发板
 * 实测的 D3D11 头部：256x256 BGRA8 行距 1024、交换链 1920x1061 行距 7680、
 * fmt_sweep 九种 64x64 的行距），D3D12_RESOURCE 按 64 对齐（开发板实测的 D3D12
 * 行主序纹理 16x16 RGBA8 行距 64，其余三行取 d3d12_shared_test 的行主序用例）；
 * 多级、多层、OPTIMAL、三维、多平面与其它句柄类型不给行距 */
static void
test_t7_import_linear_pitch(void)
{
   const uint32_t d3d11[] = {
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
   };
   const struct {
      uint64_t row_bytes;
      uint32_t block_rows;
      uint32_t pitch;
      const char *what;
   } d3d11_cases[] = {
      { 256 * 4, 256, 1024, "board 256x256 B8G8R8A8" },
      { 1920 * 4, 1061, 7680, "board swapchain 1920x1061" },
      { 64 * 4, 64, 256, "board fmt_sweep 64x64 4-byte formats" },
      { 64 * 8, 64, 512, "board fmt_sweep 64x64 R16G16B16A16_FLOAT" },
      { 64 * 16, 64, 1024, "board fmt_sweep 64x64 R32G32B32A32_FLOAT" },
      { 64 * 2, 64, 256, "board fmt_sweep 64x64 R16_UINT" },
      { 64 * 1, 64, 256, "board fmt_sweep 64x64 R8_UNORM" },
      { 64 * 8, 64, 512, "BC1 256x256 (64 blocks of 8 bytes)" },
      { 16 * 4, 16, 256, "16x16 R8G8B8A8" },
      { 100 * 4, 50, 512, "100x50 R8G8B8A8" },
   };
   const struct {
      uint64_t row_bytes;
      uint32_t block_rows;
      uint32_t pitch;
      const char *what;
   } d3d12_cases[] = {
      { 16 * 4, 16, 64, "board row-major 16x16 R8G8B8A8" },
      { 100 * 4, 50, 448, "row-major 100x50 R8G8B8A8" },
      { 17, 3, 64, "row-major 17x3 R8" },
      { 64 * 8, 64, 512, "row-major BC1 256x256" },
   };

   for (unsigned h = 0; h < 2; h++)
      for (unsigned i = 0; i < sizeof(d3d11_cases) / sizeof(d3d11_cases[0]);
           i++) {
         const uint32_t pitch = panvk_image_mod_rules_import_linear_pitch(
            d3d11[h], VK_IMAGE_TILING_LINEAR, VK_IMAGE_TYPE_2D, 1, 1, 1,
            d3d11_cases[i].row_bytes, d3d11_cases[i].block_rows);

         CHECK(pitch == d3d11_cases[i].pitch,
               "handle 0x%x %s: pitch %u, expected %u", d3d11[h],
               d3d11_cases[i].what, pitch, d3d11_cases[i].pitch);
      }

   for (unsigned i = 0; i < sizeof(d3d12_cases) / sizeof(d3d12_cases[0]); i++) {
      const uint32_t pitch = panvk_image_mod_rules_import_linear_pitch(
         VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
         VK_IMAGE_TILING_LINEAR, VK_IMAGE_TYPE_2D, 1, 1, 1,
         d3d12_cases[i].row_bytes, d3d12_cases[i].block_rows);

      CHECK(pitch == d3d12_cases[i].pitch, "D3D12_RESOURCE %s: pitch %u, "
            "expected %u", d3d12_cases[i].what, pitch, d3d12_cases[i].pitch);
   }

   /* 不给行距的情况 */
   const struct {
      uint32_t handle, tiling, type, mips, layers, planes;
      const char *what;
   } none[] = {
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_TYPE_2D, 7, 1, 1, "7 mip levels" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_TYPE_2D, 1, 2, 1, "2 layers" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
        VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_TYPE_2D, 1, 1, 1, "OPTIMAL" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_TYPE_3D, 1, 1, 1, "3D" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_TYPE_2D, 1, 1, 2, "2 planes" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_TYPE_2D, 1, 6, 1,
        "D3D12_RESOURCE 6 layers" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_TYPE_2D, 1, 1, 1, "OPAQUE_WIN32" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_TYPE_2D, 1, 1, 1, "OPAQUE_WIN32_KMT" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_TYPE_2D, 1, 1, 1, "D3D12_HEAP" },
      { VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT |
           VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
        VK_IMAGE_TILING_LINEAR, VK_IMAGE_TYPE_2D, 1, 1, 1, "two handle types" },
      { 0, VK_IMAGE_TILING_LINEAR, VK_IMAGE_TYPE_2D, 1, 1, 1, "no handle type" },
   };

   for (unsigned i = 0; i < sizeof(none) / sizeof(none[0]); i++)
      CHECK(panvk_image_mod_rules_import_linear_pitch(
               none[i].handle, none[i].tiling, none[i].type, none[i].mips,
               none[i].layers, none[i].planes, 256, 64) == 0,
            "%s must use the implicit layout", none[i].what);
}

/* RKG_ALLOC_PRIV2 的 48 字节（主仓库 driver/rk3588gpu_wddm.h：Magic、Version、
 * Flags、BoFlags、ExclusiveVmSeq、Label、Size、Alignment、Reserved），按开发板
 * 探针打印的字段取值填 */
static void
fill_alloc_priv2(uint8_t out[48], uint16_t flags, uint64_t size)
{
   const uint32_t magic = 0x414b4752u; /* 'AKGR' */
   const uint16_t version = 2;

   memset(out, 0, 48);
   memcpy(out + 0, &magic, sizeof(magic));
   memcpy(out + 4, &version, sizeof(version));
   memcpy(out + 6, &flags, sizeof(flags));
   memcpy(out + 32, &size, sizeof(size));
}

/* 导入内存的内存类型：与 vkAllocateMemory 核 memoryTypeIndex 同一个判定。
 * 内存类型表照 panvk_physical_device.c 在 kmod 不报 WB_MMAP 时建的两种：非 IO 一致
 * 的设备是 {设备本地、设备本地 + 主机可见 + 主机一致}（types_plain，本平台，kmod
 * 按内核报的 selected_coherency=NONE 取 is_io_coherent 为假）；IO 一致的设备另有
 * 一条带主机缓存的类型排在中间（types_io，上游语义的覆盖）。
 * 开发板实测的 D3D12 默认堆：
 * alloc_flags=0x1 alloc_size=262144，描述块 desc_flags=0x1，堆的 CPU 页属性按
 * D3D12 默认堆为 NOT_AVAILABLE）不报主机可见；上传堆（WRITE_COMBINE、分配级
 * Flags 为 0；D3D12 规则不允许共享上传堆，这一组是合成输入）报 */
static void
test_t8_import_memory_types(void)
{
   const uint32_t dl = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
   const uint32_t hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
   const uint32_t hc = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
   const uint32_t ca = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
   const uint32_t types_plain[] = { dl, dl | hv | hc };
   const uint32_t types_io[] = { dl, dl | hv | ca | hc, dl | hv | hc };
   struct pan_wddm_shared_desc desc;
   uint8_t res_priv[PAN_WDDM_SHARED_PRIV_BYTES];
   uint8_t alloc_priv[48];
   struct panvk_ext_mem_win32_classified out, why;
   const struct panvk_ext_mem_win32_head heap_head = { .size = 262144 };

   /* 默认堆：来源判定从描述块记下 CPU 页不可用，分配级 Flags 取 0x1 */
   fill_d3d12_heap_desc(&desc, PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE);
   CHECK(pack_priv(res_priv, NULL, &desc), "packing the default heap block");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, &heap_head, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK &&
            out.desc.heap_cpu_not_available,
         "the default heap must classify with a CPU-unavailable heap");
   fill_alloc_priv2(alloc_priv, 0x1, 262144);
   CHECK(panvk_ext_mem_win32_alloc_priv_flags(alloc_priv, sizeof(alloc_priv)) ==
            0x1 &&
            panvk_ext_mem_win32_alloc_priv_flags(alloc_priv, 7) == 0 &&
            panvk_ext_mem_win32_alloc_priv_flags(NULL, 48) == 0,
         "RKG_ALLOC_PRIV2 Flags is read at offset 6, short buffers give 0");

   /* 本平台的 kmod 报设备不 IO 一致（pan_wddm_kmod_io_coherent，内核报
    * selected_coherency=NONE），缺省取假；types_io 的用例临时取真 */
   struct panvk_ext_mem_win32_import_host host = {
      .alloc_priv_flags =
         panvk_ext_mem_win32_alloc_priv_flags(alloc_priv, sizeof(alloc_priv)),
      .heap_cpu_not_available = out.desc.heap_cpu_not_available,
      .dev_io_coherent = false,
   };

   CHECK(panvk_ext_mem_win32_import_type_bits(types_plain, 2, &host) == 0x1,
         "the default heap must only report the device-local type, got 0x%x",
         panvk_ext_mem_win32_import_type_bits(types_plain, 2, &host));
   host.dev_io_coherent = true;
   CHECK(panvk_ext_mem_win32_import_type_bits(types_io, 3, &host) == 0x1,
         "the default heap must only report the device-local type (IO "
         "coherent), got 0x%x",
         panvk_ext_mem_win32_import_type_bits(types_io, 3, &host));
   host.dev_io_coherent = false;
   CHECK(panvk_ext_mem_win32_check_import_type(types_plain, 2, 0, &host, &why) ==
            PANVK_EXT_MEM_WIN32_OK,
         "the default heap imports into the device-local type");
   CHECK(panvk_ext_mem_win32_check_import_type(types_plain, 2, 1, &host, &why) ==
            PANVK_EXT_MEM_WIN32_MEMORY_TYPE_UNSUPPORTED &&
            why.field != NULL &&
            strcmp(why.field, "heap_cpu_page_property") == 0 &&
            why.value == PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE,
         "a host-visible type must be rejected at heap_cpu_page_property, got "
         "%s 0x%" PRIx64, why.field ? why.field : "-", why.value);
   CHECK(panvk_ext_mem_win32_check_import_type(types_plain, 2, 2, &host, &why) ==
            PANVK_EXT_MEM_WIN32_MEMORY_TYPE_UNSUPPORTED &&
            why.field != NULL && strcmp(why.field, "memoryTypeIndex") == 0 &&
            why.value == 2,
         "memoryTypeIndex 2 is out of range, got %s 0x%" PRIx64,
         why.field ? why.field : "-", why.value);

   /* 描述块说 WRITE_COMBINE 而分配级 Flags 仍是 NO_CPU_VISIBLE：按后者拒绝 */
   desc.heap_cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE;
   desc.heap_flags = 0x2e;
   CHECK(pack_priv(res_priv, NULL, &desc), "packing the upload heap block");
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT, &heap_head, res_priv,
            sizeof(res_priv), &out) == PANVK_EXT_MEM_WIN32_OK &&
            !out.desc.heap_cpu_not_available,
         "the upload heap must classify with a CPU-visible heap, got %s %s",
         panvk_ext_mem_win32_status_name(out.status),
         out.field ? out.field : "-");
   host.heap_cpu_not_available = out.desc.heap_cpu_not_available;
   CHECK(panvk_ext_mem_win32_check_import_type(types_plain, 2, 1, &host, &why) ==
            PANVK_EXT_MEM_WIN32_MEMORY_TYPE_UNSUPPORTED &&
            why.field != NULL &&
            strcmp(why.field, "RKG_ALLOC_PRIV2.Flags") == 0 && why.value == 0x1,
         "NO_CPU_VISIBLE must reject a host-visible type, got %s 0x%" PRIx64,
         why.field ? why.field : "-", why.value);

   /* 上传堆：分配级 Flags 为 0，主机可见的类型报。IO 一致的设备上带主机缓存的
    * 类型同时主机一致，本设备给它建的可导出 BO 同样不带 WB_MMAP，导入 BO 缺
    * WB_MMAP 不剔除，三个类型都报；设备不 IO 一致时（合成输入）这一类型要求
    * 缓存映射，按 BO 标志剔除 */
   fill_alloc_priv2(alloc_priv, 0, 262144);
   host.alloc_priv_flags =
      panvk_ext_mem_win32_alloc_priv_flags(alloc_priv, sizeof(alloc_priv));
   CHECK(panvk_ext_mem_win32_import_type_bits(types_plain, 2, &host) == 0x3,
         "the upload heap must report both types, got 0x%x",
         panvk_ext_mem_win32_import_type_bits(types_plain, 2, &host));
   CHECK(panvk_ext_mem_win32_check_import_type(types_plain, 2, 1, &host, &why) ==
            PANVK_EXT_MEM_WIN32_OK,
         "memory type 1 (0x7) must be importable on this platform, got %s",
         why.field ? why.field : "-");
   host.dev_io_coherent = true;
   CHECK(panvk_ext_mem_win32_import_type_bits(types_io, 3, &host) == 0x7,
         "the upload heap must report the cached coherent type on an "
         "IO-coherent device, got 0x%x",
         panvk_ext_mem_win32_import_type_bits(types_io, 3, &host));
   CHECK(panvk_ext_mem_win32_check_import_type(types_io, 3, 1, &host, &why) ==
            PANVK_EXT_MEM_WIN32_OK,
         "memory type 1 must be importable on an IO-coherent device, got %s",
         why.field ? why.field : "-");
   host.dev_io_coherent = false;
   CHECK(panvk_ext_mem_win32_import_type_bits(types_io, 3, &host) == 0x5,
         "without IO coherency the cached type needs WB_MMAP, got 0x%x",
         panvk_ext_mem_win32_import_type_bits(types_io, 3, &host));
   CHECK(panvk_ext_mem_win32_check_import_type(types_io, 3, 1, &host, &why) ==
            PANVK_EXT_MEM_WIN32_MEMORY_TYPE_UNSUPPORTED &&
            why.field != NULL && strcmp(why.field, "BO flags") == 0,
         "the cached type must be rejected at the BO flags, got %s",
         why.field ? why.field : "-");

   /* BO 带 WB_MMAP 而不 IO 一致：不报主机一致的类型；带 NO_MMAP：不报主机可见 */
   host.bo_wb_mmap = true;
   CHECK(panvk_ext_mem_win32_import_type_bits(types_io, 3, &host) == 0x1,
         "a WB_MMAP BO without IO coherency reports only device-local, got "
         "0x%x", panvk_ext_mem_win32_import_type_bits(types_io, 3, &host));
   host.bo_io_coherent = true;
   CHECK(panvk_ext_mem_win32_import_type_bits(types_io, 3, &host) == 0x7,
         "an IO-coherent WB_MMAP BO reports all three types, got 0x%x",
         panvk_ext_mem_win32_import_type_bits(types_io, 3, &host));
   host.bo_wb_mmap = false;
   host.bo_io_coherent = false;
   host.bo_no_mmap = true;
   CHECK(panvk_ext_mem_win32_import_type_bits(types_plain, 2, &host) == 0x1,
         "a NO_MMAP BO reports only device-local, got 0x%x",
         panvk_ext_mem_win32_import_type_bits(types_plain, 2, &host));
   host.bo_no_mmap = false;

   /* D3D 用户态驱动建的纹理（只有头部）：没有堆的 CPU 页属性，按分配级 Flags
    * 判。开发板实测的 D3D11 纹理头部，分配级 Flags 分别取 0x1 与 0 */
   struct pan_wddm_shared_head board_head;

   fill_d3d11_board_head(&board_head);
   pack_head_only(res_priv, &board_head);
   const struct panvk_ext_mem_win32_head head =
      classified_head(&board_head, 262144);
   CHECK(panvk_ext_mem_win32_classify(
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, &head, res_priv,
            PAN_WDDM_SHARED_HEAD_BYTES, &out) == PANVK_EXT_MEM_WIN32_OK &&
            !out.desc.heap_cpu_not_available,
         "a head-only D3D11 texture has no heap CPU page property");
   host.heap_cpu_not_available = out.desc.heap_cpu_not_available;
   host.alloc_priv_flags = 0x1;
   CHECK(panvk_ext_mem_win32_import_type_bits(types_plain, 2, &host) == 0x1,
         "a CPU-invisible D3D11 texture reports only device-local");
   host.alloc_priv_flags = 0;
   CHECK(panvk_ext_mem_win32_import_type_bits(types_plain, 2, &host) == 0x3,
         "a CPU-visible D3D11 texture reports both types");

   /* 本驱动在内存类型 1 上导出、另一进程以不透明句柄按同一 memoryTypeIndex 导入：
    * 导出的 BO 不带 WB_MMAP（可导出的分配不做缓存映射，WDDM 后端也不报 WB_MMAP），
    * 分配级 Flags 为 0（CPU 可见），描述块的堆 CPU 页属性为 WRITE_COMBINE。导入必须
    * 成功。本平台的类型 1 是设备本地 + 主机可见 + 主机一致（0x7，设备不 IO 一致）；
    * IO 一致的设备上类型 1 另带主机缓存（0xf） */
   {
      union {
         uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
         struct {
            struct pan_wddm_shared_head head;
            struct pan_wddm_shared_desc desc;
         } parts;
      } exported;
      const struct panvk_ext_mem_win32_export_info info = {
         .cpu_visible = true,
         .size = 1048576,
      };
      const struct panvk_ext_mem_win32_head opaque_head = { .size = 1048576 };
      struct panvk_ext_mem_win32_plan pack_why;
      struct panvk_ext_mem_win32_classified opaque;

      CHECK(panvk_ext_mem_win32_pack_export_checked(
               &info, exported.raw, sizeof(exported.raw), &pack_why) == 1,
            "packing a CPU-visible export: %s",
            panvk_ext_mem_win32_status_name(pack_why.status));
      CHECK(panvk_ext_mem_win32_classify(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &opaque_head,
               exported.raw, sizeof(exported.raw), &opaque) ==
               PANVK_EXT_MEM_WIN32_OK &&
               opaque.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK &&
               !opaque.desc.heap_cpu_not_available,
            "a CPU-visible export must classify as this driver's export with "
            "a CPU-visible heap");
      fill_alloc_priv2(alloc_priv, 0, 1048576);
      struct panvk_ext_mem_win32_import_host exported_host = {
         .alloc_priv_flags =
            panvk_ext_mem_win32_alloc_priv_flags(alloc_priv, sizeof(alloc_priv)),
         .heap_cpu_not_available = opaque.desc.heap_cpu_not_available,
         .dev_io_coherent = false,
      };

      CHECK(panvk_ext_mem_win32_check_import_type(types_plain, 2, 1,
                                                  &exported_host, &why) ==
               PANVK_EXT_MEM_WIN32_OK,
            "an opaque import of a type 1 export must accept type 1 on this "
            "platform, got %s 0x%" PRIx64, why.field ? why.field : "-",
            why.value);
      CHECK(panvk_ext_mem_win32_import_type_bits(types_plain, 2,
                                                 &exported_host) == 0x3,
            "an opaque import of a CPU-visible export reports both types on "
            "this platform, got 0x%x",
            panvk_ext_mem_win32_import_type_bits(types_plain, 2,
                                                 &exported_host));

      exported_host.dev_io_coherent = true;
      CHECK(panvk_ext_mem_win32_check_import_type(types_io, 3, 1,
                                                  &exported_host, &why) ==
               PANVK_EXT_MEM_WIN32_OK,
            "an opaque import of a type 1 export must accept type 1, got %s "
            "0x%" PRIx64, why.field ? why.field : "-", why.value);
      CHECK(panvk_ext_mem_win32_import_type_bits(types_io, 3, &exported_host) ==
               0x7,
            "an opaque import of a CPU-visible export reports all three "
            "types, got 0x%x",
            panvk_ext_mem_win32_import_type_bits(types_io, 3, &exported_host));
   }
}

/* 缓冲的专用分配要求：与查询报的 DEDICATED_ONLY 出自同一张属性表。缓冲带
 * D3D12_RESOURCE 时为真，不带时为假；六种句柄逐个与判定入口（缓冲一列）的
 * 属性交叉核对，图像一列同样核一遍 */
static void
test_t8_dedicated(void)
{
   const uint32_t handles[] = {
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT,
      VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT,
   };
   const enum panvk_ext_mem_win32_kind kinds[] = {
      PANVK_EXT_MEM_WIN32_BUFFER,
      PANVK_EXT_MEM_WIN32_IMAGE,
   };

   CHECK(panvk_ext_mem_win32_requires_dedicated(
            PANVK_EXT_MEM_WIN32_BUFFER,
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT),
         "a D3D12_RESOURCE buffer requires a dedicated allocation");
   CHECK(panvk_ext_mem_win32_requires_dedicated(
            PANVK_EXT_MEM_WIN32_BUFFER,
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT |
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT),
         "D3D12_RESOURCE among other handle types still requires one");
   CHECK(!panvk_ext_mem_win32_requires_dedicated(PANVK_EXT_MEM_WIN32_BUFFER, 0),
         "a buffer without external handle types does not require one");
   CHECK(!panvk_ext_mem_win32_requires_dedicated(
            PANVK_EXT_MEM_WIN32_BUFFER,
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT |
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT |
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT),
         "opaque, heap and D3D11 handle types do not require one for a buffer");

   for (unsigned k = 0; k < 2; k++) {
      const struct panvk_ext_mem_win32_facts facts = {
         .kind = kinds[k],
         .image_type = VK_IMAGE_TYPE_2D,
         .vk_format = VK_FORMAT_R8G8B8A8_UNORM,
         .pipe_format = PIPE_FORMAT_R8G8B8A8_UNORM,
         .tiling = VK_IMAGE_TILING_OPTIMAL,
         .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
         .samples = VK_SAMPLE_COUNT_1_BIT,
         .plane_count = 1,
      };

      for (unsigned h = 0; h < sizeof(handles) / sizeof(handles[0]); h++) {
         struct panvk_ext_mem_win32_plan plan;

         panvk_ext_mem_win32_plan(handles[h], &facts, &plan);
         const bool query = (plan.props.features &
                             VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) != 0;
         const bool req =
            panvk_ext_mem_win32_requires_dedicated(kinds[k], handles[h]);

         CHECK(query == req,
               "%s handle 0x%x: query DEDICATED_ONLY %d, requiresDedicated %d",
               kinds[k] == PANVK_EXT_MEM_WIN32_BUFFER ? "buffer" : "image",
               handles[h], query, req);
      }
   }
}

/* 多采样渲染到单采样的图像以不透明句柄导入：主图像按本驱动导出的描述块核，驱动
 * 内部的多采样子图像不核。子图像的布局与描述块记的主图像布局必然不同（下面以一张
 * 4 采样、16x16 交错、四倍总长的子图像为例，合成输入），按描述块核会被拒，绑定就
 * 失败；各种来源下子图像都不核，主图像的核对照来源不变 */
static void
test_review_bind_ms_sub_image(void)
{
   const enum panvk_ext_mem_win32_source sources[] = {
      PANVK_EXT_MEM_WIN32_SOURCE_NONE,
      PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD,
      PANVK_EXT_MEM_WIN32_SOURCE_D3D12_HEAP,
      PANVK_EXT_MEM_WIN32_SOURCE_D3D12_RESOURCE,
      PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
      PANVK_EXT_MEM_WIN32_SOURCE_D3D11_DESC,
   };
   const enum panvk_ext_mem_win32_bind_check primary[] = {
      PANVK_EXT_MEM_WIN32_BIND_CHECK_HEAP_RANGE, /* NONE 不出现在导入记录里 */
      PANVK_EXT_MEM_WIN32_BIND_CHECK_REBUILD,
      PANVK_EXT_MEM_WIN32_BIND_CHECK_HEAP_RANGE,
      PANVK_EXT_MEM_WIN32_BIND_CHECK_REBUILD,
      PANVK_EXT_MEM_WIN32_BIND_CHECK_PANVK_DESC,
      PANVK_EXT_MEM_WIN32_BIND_CHECK_REBUILD,
   };

   for (unsigned i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
      CHECK(panvk_ext_mem_win32_bind_check_of(true, sources[i], true) ==
               PANVK_EXT_MEM_WIN32_BIND_CHECK_NONE,
            "source %d: an internal multisampled sub-image must not be "
            "checked against the imported description", (int)sources[i]);
      CHECK(panvk_ext_mem_win32_bind_check_of(false, sources[i], false) ==
               PANVK_EXT_MEM_WIN32_BIND_CHECK_NONE,
            "source %d: memory that is not imported is not checked",
            (int)sources[i]);
      CHECK(panvk_ext_mem_win32_bind_check_of(true, sources[i], false) ==
               primary[i],
            "source %d: the application image check is %d, expected %d",
            (int)sources[i],
            (int)panvk_ext_mem_win32_bind_check_of(true, sources[i], false),
            (int)primary[i]);
   }

   /* 主图像：64x64 RGBA8 单采样 0x51 导出；同一主图像核得过，子图像核不过 */
   union {
      uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
      struct {
         struct pan_wddm_shared_head head;
         struct pan_wddm_shared_desc desc;
      } parts;
   } priv;
   const struct panvk_ext_mem_win32_export_layout layout = {
      .width = 64,
      .height = 64,
      .mip_levels = 1,
      .array_size = 1,
      .sample_count = 1,
      .dxgi_format = 28,
      .modifier = PAN_WDDM_SHARED_MOD_AFBC_0X51,
      .row_pitch = 256,
      .image_size = 20480,
      .resource_flags = panvk_ext_mem_win32_export_resource_flags(
         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, 28, NULL),
      .cross_api = true,
   };
   const struct panvk_ext_mem_win32_export_info info = {
      .size = 262144,
      .image = &layout,
   };
   const struct panvk_ext_mem_win32_head head = { .size = 262144 };
   struct panvk_ext_mem_win32_classified cls;
   struct panvk_ext_mem_win32_plan why;
   struct pan_wddm_shared_diff diff;

   CHECK(panvk_ext_mem_win32_pack_export_checked(&info, priv.raw,
                                                 sizeof(priv.raw), &why) &&
            why.status == PANVK_EXT_MEM_WIN32_OK &&
            panvk_ext_mem_win32_classify(
               VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT, &head,
               priv.raw, sizeof(priv.raw), &cls) == PANVK_EXT_MEM_WIN32_OK &&
            cls.source == PANVK_EXT_MEM_WIN32_SOURCE_PANVK,
         "the single-sampled main image must export as a resource");
   CHECK(import_layout_check(&cls.desc, PAN_WDDM_SHARED_MOD_AFBC_0X51, 256,
                             20480, &diff) == PAN_WDDM_SHARED_DIFF_NONE,
         "the main image passes its own description, got %s",
         diff.field ? diff.field : "-");
   CHECK(import_layout_check(&cls.desc, PAN_WDDM_SHARED_MOD_U_INTERLEAVED,
                             1024, 65536, &diff) != PAN_WDDM_SHARED_DIFF_NONE,
         "a 4-sample sub-image layout must differ from the main image "
         "description");
}

/* 只写堆的导出按 64 KiB 取整：D3D12 把它打开成 ID3D12Heap 后要能在偏移 0 放置
 * 一个不带紧密对齐标志的缓冲（缓冲的大小按 64 KiB 取整，偏移加大小不超过堆）。
 * 开发板实测的三份只写堆导出：16384 字节的 GL 缓冲、8192 字节的 16x16x8 三维
 * RGBA8 纹理、4096 字节的 16x16 深度纹理，取整前都被 D3D12 用户态驱动按"覆盖缓冲
 * 取整后 65536 大于堆"拒绝（E_OUTOFMEMORY）。带图像资源的导出（开发板实测
 * 60x40 RGBA8，行距 256，分配 12288 字节）打开成纹理，保持原大小 */
static void
test_export_heap_only_size(void)
{
   static const struct {
      uint64_t in;
      bool has_image;
      uint64_t want;
   } rows[] = {
      { 16384, false, 65536 },
      { 8192, false, 65536 },
      { 4096, false, 65536 },
      { 1, false, 65536 },
      { 65536, false, 65536 },
      { 65537, false, 131072 },
      { 262144, false, 262144 },
      { 4295032832ull, false, 4295032832ull },
      { 12288, true, 12288 },
      { 16384, true, 16384 },
      { 0, false, 0 },
      { UINT64_MAX, false, UINT64_MAX },
      { UINT64_MAX - 65535u, false, UINT64_MAX - 65535u },
      { UINT64_MAX - 65536u, false, UINT64_MAX - 65535u },
   };

   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      const uint64_t got =
         panvk_ext_mem_win32_export_alloc_size(rows[i].in, rows[i].has_image);

      CHECK(got == rows[i].want,
            "export size %llu (image %d) must be %llu, got %llu",
            (unsigned long long)rows[i].in, (int)rows[i].has_image,
            (unsigned long long)rows[i].want, (unsigned long long)got);
   }

   /* 打包：非专用的 16384 字节导出写成 65536 字节的堆与覆盖缓冲，取回的建分配
    * 大小也是 65536；按资源打包成功的 60x40 纹理保持 12288 */
   {
      const struct panvk_ext_mem_win32_export_info buf = { .size = 16384 };
      const struct panvk_ext_mem_win32_export_layout npot = {
         .width = 60,
         .height = 40,
         .mip_levels = 1,
         .array_size = 1,
         .sample_count = 1,
         .dxgi_format = 28,
         .modifier = PAN_WDDM_SHARED_MOD_LINEAR,
         .row_pitch = 256,
         .image_size = 10240,
         .resource_flags = 0x10,
         .cross_api = true,
      };
      const struct panvk_ext_mem_win32_export_info tex = {
         .size = 12288,
         .image = &npot,
      };
      union {
         uint8_t raw[PAN_WDDM_SHARED_PRIV_BYTES];
         struct {
            struct pan_wddm_shared_head head;
            struct pan_wddm_shared_desc desc;
         } parts;
      } priv;
      struct panvk_ext_mem_win32_plan why;

      CHECK(panvk_ext_mem_win32_pack_export_checked(&buf, priv.raw,
                                                    sizeof(priv.raw), &why) &&
               priv.parts.desc.resource_type == PAN_WDDM_SHARED_RT_BUFFER &&
               priv.parts.desc.heap_byte_size == 65536 &&
               priv.parts.desc.buffer_byte_size == 65536 &&
               priv.parts.desc.width == 65536 &&
               panvk_ext_mem_win32_export_heap_byte_size(priv.raw) == 65536,
            "a 16384-byte heap-only export must pack as a 65536-byte heap, "
            "got heap %llu buffer %llu",
            (unsigned long long)priv.parts.desc.heap_byte_size,
            (unsigned long long)priv.parts.desc.buffer_byte_size);

      CHECK(panvk_ext_mem_win32_pack_export_checked(&tex, priv.raw,
                                                    sizeof(priv.raw), &why) &&
               why.status == PANVK_EXT_MEM_WIN32_OK &&
               priv.parts.desc.resource_type == PAN_WDDM_SHARED_RT_TEXTURE2D &&
               priv.parts.desc.heap_byte_size == 12288 &&
               panvk_ext_mem_win32_export_heap_byte_size(priv.raw) == 12288,
            "a 60x40 texture export must keep its 12288-byte allocation, got "
            "%llu (%s)",
            (unsigned long long)priv.parts.desc.heap_byte_size,
            panvk_ext_mem_win32_status_name(why.status));
   }
}

/* 驱动 UUID 两侧同一串同一取法（A6.11 的第 2 项）。Vulkan 一侧
 * （panvk_vX_physical_device.c 的 properties->driverUUID）与 OpenCL 一侧
 * （gallium 的 pan_screen.c 的 panfrost_get_driver_uuid）都调
 * src/panfrost/lib/pan_driver_uuid.h 的 pan_driver_uuid：串是 PACKAGE_VERSION 与
 * MESA_GIT_SHA1 直接相接，取摘要的前 16 字节。
 *
 * 这里把同一组版本号与提交号交给那个函数，另按"手写的串 + _mesa_sha1_compute"算
 * 一遍，要求串与 16 字节逐字节相同；并要求串里不含编译时刻与驱动文件名——两者
 * 是两侧各按自己的构建编号派生时算不相等的原因（Vulkan 一侧取 driver_build_sha，那串由
 * PANVK_WIN_BUILD_ID_SEED 与五个架构的着色器布局快照派生）。 */
static void
test_driver_uuid_sides(void)
{
   char id[PAN_DRIVER_UUID_STRING_SIZE];
   char id_other[PAN_DRIVER_UUID_STRING_SIZE];
   uint8_t digest[SHA1_DIGEST_LENGTH];
   uint8_t uuid[PAN_DRIVER_UUID_SIZE];
   uint8_t expected[PAN_DRIVER_UUID_SIZE];
   uint8_t uuid_other[PAN_DRIVER_UUID_SIZE];

   CHECK(PAN_DRIVER_UUID_SIZE == VK_UUID_SIZE,
         "the driver UUID size %u is not VK_UUID_SIZE %u",
         (unsigned)PAN_DRIVER_UUID_SIZE, (unsigned)VK_UUID_SIZE);

   pan_driver_uuid(id, sizeof(id), "26.0.8", " (git-e19befc06d)", uuid);

   /* 串只有版本号与提交号两段 */
   CHECK(strcmp(id, "26.0.8 (git-e19befc06d)") == 0,
         "the driver id string is \"%s\"", id);
   /* 不含编译时刻：时刻写作 HH:MM:SS，串里不出现冒号 */
   CHECK(strchr(id, ':') == NULL,
         "the driver id string \"%s\" must not carry a clock time", id);
   CHECK(strlen(id) == strlen("26.0.8") + strlen(" (git-e19befc06d)"),
         "the driver id string \"%s\" carries more than the version and the "
         "commit",
         id);

   /* 另一条独立取法：同一个串交给 _mesa_sha1_compute，取前 16 字节 */
   _mesa_sha1_compute(id, strlen(id), digest);
   memcpy(expected, digest, PAN_DRIVER_UUID_SIZE);
   CHECK(memcmp(uuid, expected, PAN_DRIVER_UUID_SIZE) == 0,
         "pan_driver_uuid and _mesa_sha1_compute disagree for \"%s\"", id);

   /* 同一个串算两次得到同一个 UUID（同一棵树上的两次构建） */
   pan_driver_uuid(NULL, 0, "26.0.8", " (git-e19befc06d)", uuid_other);
   CHECK(memcmp(uuid, uuid_other, PAN_DRIVER_UUID_SIZE) == 0,
         "two calls with the same version and commit gave different UUIDs");

   /* 提交号一变，UUID 就变；取不到提交号时串里只剩版本号 */
   pan_driver_uuid(id_other, sizeof(id_other), "26.0.8", " (git-0000000000)",
                   uuid_other);
   CHECK(memcmp(uuid, uuid_other, PAN_DRIVER_UUID_SIZE) != 0,
         "a different commit must give a different driver UUID");
   pan_driver_uuid(id_other, sizeof(id_other), "26.0.8", "", uuid_other);
   CHECK(strcmp(id_other, "26.0.8") == 0,
         "an empty commit must leave only the version, got \"%s\"", id_other);
}

int
main(void)
{
   test_import_records();
   test_sdk_constants();
   test_handle_types();
   test_handle_properties();
   test_format_family();
   test_handle_props_types();
   test_samples();
   test_query_side();
   test_formats();
   test_pitch();
   test_size();
   test_import_size();
   test_import_handle_types();
   test_import_info();
   test_import_image_shape();
   test_import_image_layout();
   test_classify_d3d11();
   test_classify_d3d12();
   test_classify_export();
   test_export_type();
   test_export_pack();
   test_board_v2_export();
   test_review_export_flags();
   test_review_mod_rules();
   test_review_layout_size();
   test_plan_constants();
   test_plan_cross();
   test_plan_pack();
   test_plan_msrtss();
   test_t7_shareable_mods();
   test_t7_export_pick_cross();
   test_t7_opaque_import_layout();
   test_t7_import_linear_pitch();
   test_t8_import_memory_types();
   test_t8_dedicated();
   test_review_bind_ms_sub_image();
   test_export_heap_only_size();
   test_driver_uuid_sides();

   if (failures) {
      printf("panvk_ext_mem_win32: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_ext_mem_win32: all checks passed\n");
   return 0;
}
