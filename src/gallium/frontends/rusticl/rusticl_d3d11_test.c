/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D11 互操作的参数判定与 LUID 字节序，主机单测。
 *
 * 主机上建不了 D3D11 设备（COM 调用要 WDDM 与运行中的 D3D 运行时），所以这里只传入纯判
 * 定函数，输入用真常量与开发板的真实值：
 *   - 常量：cl_d3d11.h 的设备源、设备集与两个上下文键逐个对照本头的副本。
 *   - 设备源与设备集：SDK 头里的每一种取值都输入一遍，另加表外的取值。
 *   - 设备对象：空与非空各一次。
 *   - LUID：全 0、开发板真实的 00000000:0000ac59、另一次启动的 00000000:0000abc4、
 *     高 32 位非 0 的一例。
 *   - 资源：D3D11_RESOURCE_DIMENSION 的每个取值对三个建对象入口、D3D11_USAGE 的每个
 *     取值、D3D11_RESOURCE_MISC_FLAG 里与共享有关的每一位、格式表 41 行逐个对照
 *     dxgiformat.h 与 cl.h（前 37 行即规范的对照表）、子资源号 0 与表外的值。
 *   - 拷贝式影子：选路对 CTS d3d11 组的全部资源形状（缓冲、
 *     二维 9 组、三维 4 组，MiscFlags 全为 0）都不拒，带 NT 共享标志的单子资源二维纹理才
 *     零拷贝；子资源号解成 mip、array 层与宽高深（取 CTS 的几组值）；紧排大小、Map 行距
 *     核对与按行重排。
 *   - acquire 的次序：CL 的提交在共享栅栏这条路上等哪一点（拷贝点先于内核）。判定是纯函数
 *     （rusticl_d3d11_acquire_wait），这里判它的真值表；D3D11 的 Signal 是否覆盖了排进立即
 *     上下文的拷入、CPU 等这一点之后内核的写是否落在拷贝之后，主机上没有 D3D11 设备判不了：
 *     上板看 clinterop 的 `TEST d3d11shadow PASS`、`TEST d3d11waitlist PASS`，以及 rusticl 的
 *     `... acquire fence point N: the queue thread waits on the D3D11 fence on the CPU` 一行
 *     （有这一行说明 GPU 影子的 acquire 走的是 CPU 等这一点）。
 *
 * 开发板取值的来源： 与
（LUID 的两种写法），
（另一次启动），
（1920×1061 的
 * D3D11 共享纹理，行距 7680、分配 8148480 字节）。
 * 文档：CMP-FEAT-D3D11
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 只在单测里引 CL 头，用来核对纯函数里的常量；判定函数本身不带它们。
 * 不写 CL_TARGET_OPENCL_VERSION 时 cl_version.h 发一条 #pragma message 警告。 */
#define CL_TARGET_OPENCL_VERSION 300
#include "CL/cl.h"
#include "CL/cl_ext.h"

/* cl_d3d11.h 要 d3d11.h，只有 Windows 的 SDK 里有；本测试在 Windows x64 上注册，
 * 别的平台上只运行与 CL 头无关的那几条 */
#ifdef _WIN32
#include "CL/cl_d3d11.h"
#endif

#include "rusticl_d3d11.h"
/* 入口在应用线程上等什么：三种 D3D 互操作共用的纯判定，本文件核对 D3D11 这一侧 */
#include "rusticl_d3d_wait.h"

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

/* 本文件的常量必须与 CL 头一致：不一致说明抄错了 */
static void
test_constants(void)
{
#ifdef _WIN32
   CHECK(RUSTICL_D3D11_SOURCE_DEVICE == (uint32_t)CL_D3D11_DEVICE_KHR,
         "device source %#x != cl_d3d11.h 的 %#x", RUSTICL_D3D11_SOURCE_DEVICE,
         (uint32_t)CL_D3D11_DEVICE_KHR);
   CHECK(RUSTICL_D3D11_SOURCE_DXGI_ADAPTER ==
            (uint32_t)CL_D3D11_DXGI_ADAPTER_KHR,
         "adapter source %#x != cl_d3d11.h 的 %#x",
         RUSTICL_D3D11_SOURCE_DXGI_ADAPTER,
         (uint32_t)CL_D3D11_DXGI_ADAPTER_KHR);
   CHECK(RUSTICL_D3D11_SET_PREFERRED ==
            (uint32_t)CL_PREFERRED_DEVICES_FOR_D3D11_KHR,
         "preferred set %#x != cl_d3d11.h 的 %#x", RUSTICL_D3D11_SET_PREFERRED,
         (uint32_t)CL_PREFERRED_DEVICES_FOR_D3D11_KHR);
   CHECK(RUSTICL_D3D11_SET_ALL == (uint32_t)CL_ALL_DEVICES_FOR_D3D11_KHR,
         "all set %#x != cl_d3d11.h 的 %#x", RUSTICL_D3D11_SET_ALL,
         (uint32_t)CL_ALL_DEVICES_FOR_D3D11_KHR);
   CHECK(RUSTICL_D3D11_CONTEXT_DEVICE == (uint32_t)CL_CONTEXT_D3D11_DEVICE_KHR,
         "context device key %#x != cl_d3d11.h 的 %#x",
         RUSTICL_D3D11_CONTEXT_DEVICE, (uint32_t)CL_CONTEXT_D3D11_DEVICE_KHR);
   CHECK(RUSTICL_D3D11_CONTEXT_PREFER_SHARED ==
            (uint32_t)CL_CONTEXT_D3D11_PREFER_SHARED_RESOURCES_KHR,
         "context shared key %#x != cl_d3d11.h 的 %#x",
         RUSTICL_D3D11_CONTEXT_PREFER_SHARED,
         (uint32_t)CL_CONTEXT_D3D11_PREFER_SHARED_RESOURCES_KHR);
#endif
}

/* 设备源：cl_d3d11.h 只有两项，表外的取值一律拒绝 */
static void
test_source(void)
{
   CHECK(rusticl_d3d11_check_source(RUSTICL_D3D11_SOURCE_DEVICE) == NULL,
         "CL_D3D11_DEVICE_KHR rejected");
   CHECK(rusticl_d3d11_check_source(RUSTICL_D3D11_SOURCE_DXGI_ADAPTER) == NULL,
         "CL_D3D11_DXGI_ADAPTER_KHR rejected");

   /* 表外的取值：0、两个键之间的值、键的另一半、0xffffffff */
   static const uint32_t bad[] = {0, 1, 0x4018, 0x401bu, 0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(rusticl_d3d11_check_source(bad[i]) != NULL,
            "source %#x accepted", bad[i]);
}

/* 设备集：cl_d3d11.h 只有两项，两种都通过，表外拒绝 */
static void
test_device_set(void)
{
   CHECK(rusticl_d3d11_check_device_set(RUSTICL_D3D11_SET_PREFERRED) == NULL,
         "CL_PREFERRED_DEVICES_FOR_D3D11_KHR rejected");
   CHECK(rusticl_d3d11_check_device_set(RUSTICL_D3D11_SET_ALL) == NULL,
         "CL_ALL_DEVICES_FOR_D3D11_KHR rejected");

   static const uint32_t bad[] = {0, 1, 0x401a, 0x401du, 0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(rusticl_d3d11_check_device_set(bad[i]) != NULL, "set %#x accepted",
            bad[i]);
}

/* 设备对象：空的 D3D11 设备取不到 LUID */
static void
test_object(void)
{
   CHECK(rusticl_d3d11_check_object(0) != NULL, "null object accepted");
   /* 一个非 0 的指针值就够：判定只看空与不空 */
   CHECK(rusticl_d3d11_check_object((uint64_t)(uintptr_t)&failures) == NULL,
         "non-null object rejected");
}

/* LUID：全 0 拒绝，其余通过；8 字节按 panfrost_luid_fill 的顺序写 */
static void
test_luid(void)
{
   CHECK(rusticl_d3d11_check_luid(0, 0) != NULL, "all zero LUID accepted");
   /* 开发板的 LUID 00000000:0000ac59  */
   CHECK(rusticl_d3d11_check_luid(0x0000ac59u, 0) == NULL, "board LUID rejected");
   /* 只有高 32 位非 0 也是有效 LUID */
   CHECK(rusticl_d3d11_check_luid(0, 1) == NULL,
         "high part only LUID rejected");

   uint8_t luid[RUSTICL_D3D11_LUID_SIZE];

   /* 开发板 00000000:0000ac59 的 8 字节：低 32 位 0xac59 在低 4 字节 */
   rusticl_d3d11_luid_store(0x0000ac59u, 0, luid);
   static const uint8_t ac59[RUSTICL_D3D11_LUID_SIZE] = {
      0x59, 0xac, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(luid, ac59, sizeof(luid)) == 0, "LUID 0000ac59 bytes differ");

   /* 另一次启动的 00000000:0000abc4  */
   rusticl_d3d11_luid_store(0x0000abc4u, 0, luid);
   static const uint8_t abc4[RUSTICL_D3D11_LUID_SIZE] = {
      0xc4, 0xab, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(luid, abc4, sizeof(luid)) == 0, "LUID 0000abc4 bytes differ");

   /* 高 32 位非 0：落进第 4~7 字节，低 32 位仍在第 0~3 字节 */
   rusticl_d3d11_luid_store(0x0000ac59u, 0x00000001u, luid);
   static const uint8_t high_part[RUSTICL_D3D11_LUID_SIZE] = {
      0x59, 0xac, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(luid, high_part, sizeof(luid)) == 0,
         "LUID high part bytes differ");

   /* 同一个输入取两次得到同一个 8 字节 */
   uint8_t again[RUSTICL_D3D11_LUID_SIZE];
   rusticl_d3d11_luid_store(0x0000ac59u, 0x00000001u, again);
   CHECK(memcmp(luid, again, sizeof(luid)) == 0, "LUID store is not stable");
}

/* clCreateContext 的 D3D11 设备与 OpenCL 设备是否在同一个适配器上：开发板两次启动的 LUID
 * 0000ac59 与 0000abc4 互相比。同一 LUID 通过；不同 LUID 拒绝；OpenCL 设备不报 LUID
 * （电脑上的 llvmpipe）时不论 D3D11 设备在哪都拒绝，两种拒绝的原因不同 */
static void
test_context_luid(void)
{
   uint8_t board[RUSTICL_D3D11_LUID_SIZE];
   uint8_t other[RUSTICL_D3D11_LUID_SIZE];
   uint8_t high[RUSTICL_D3D11_LUID_SIZE];

   rusticl_d3d11_luid_store(0x0000ac59u, 0, board);
   rusticl_d3d11_luid_store(0x0000abc4u, 0, other);
   /* 只差高 32 位也是另一个适配器 */
   rusticl_d3d11_luid_store(0x0000ac59u, 1, high);

   CHECK(rusticl_d3d11_check_context_luid(board, true, board) == NULL,
         "D3D11 device on the OpenCL device adapter rejected");

   const char *differ = rusticl_d3d11_check_context_luid(other, true, board);
   CHECK(differ != NULL, "D3D11 device on another adapter accepted");
   CHECK(rusticl_d3d11_check_context_luid(high, true, board) != NULL,
         "D3D11 device whose LUID differs in the high part accepted");

   const char *none = rusticl_d3d11_check_context_luid(board, false, NULL);
   CHECK(none != NULL, "OpenCL device without a LUID accepted");
   CHECK(differ != NULL && none != NULL && strcmp(differ, none) != 0,
         "the two context LUID reasons are the same text");
   for (const char *c = none; c != NULL && *c != '\0'; c++)
      CHECK((unsigned char)*c < 0x80u, "context LUID reason is not ASCII");
}

/* 资源的一组长量：D3D11_RESOURCE_DIMENSION 与 D3D11_RESOURCE_MISC_FLAG 抄自 SDK，
 * OpenCL 的通道顺序与类型抄自 cl.h。两边不一致说明本头抄错了 */
static void
test_resource_constants(void)
{
   /* cl.h 的那几个常量在非 Windows 上也有，所以这段不在 _WIN32 里 */
   CHECK(RUSTICL_D3D11_CL_RGB == (uint32_t)CL_RGB, "CL_RGB %#x",
         RUSTICL_D3D11_CL_RGB);
   CHECK(RUSTICL_D3D11_CL_RGBA == (uint32_t)CL_RGBA, "CL_RGBA %#x",
         RUSTICL_D3D11_CL_RGBA);
   CHECK(RUSTICL_D3D11_CL_BGRA == (uint32_t)CL_BGRA, "CL_BGRA %#x",
         RUSTICL_D3D11_CL_BGRA);
   CHECK(RUSTICL_D3D11_CL_sRGBA == (uint32_t)CL_sRGBA, "CL_sRGBA %#x",
         RUSTICL_D3D11_CL_sRGBA);
   CHECK(RUSTICL_D3D11_CL_sBGRA == (uint32_t)CL_sBGRA, "CL_sBGRA %#x",
         RUSTICL_D3D11_CL_sBGRA);
   CHECK(RUSTICL_D3D11_CL_UNORM_INT8 == (uint32_t)CL_UNORM_INT8,
         "CL_UNORM_INT8 %#x", RUSTICL_D3D11_CL_UNORM_INT8);
   CHECK(RUSTICL_D3D11_CL_UNORM_SHORT_565 == (uint32_t)CL_UNORM_SHORT_565,
         "CL_UNORM_SHORT_565 %#x", RUSTICL_D3D11_CL_UNORM_SHORT_565);
   CHECK(RUSTICL_D3D11_CL_HALF_FLOAT == (uint32_t)CL_HALF_FLOAT,
         "CL_HALF_FLOAT %#x", RUSTICL_D3D11_CL_HALF_FLOAT);
   CHECK(RUSTICL_D3D11_CL_ABGR == (uint32_t)CL_ABGR, "CL_ABGR %#x",
         RUSTICL_D3D11_CL_ABGR);
   CHECK(RUSTICL_D3D11_CL_UNORM_INT_2_101010_EXT ==
            (uint32_t)CL_UNORM_INT_2_101010_EXT,
         "CL_UNORM_INT_2_101010_EXT %#x",
         RUSTICL_D3D11_CL_UNORM_INT_2_101010_EXT);

   /* 规范对照表用到的另外十二个常量 */
   CHECK(RUSTICL_D3D11_CL_R == (uint32_t)CL_R, "CL_R %#x", RUSTICL_D3D11_CL_R);
   CHECK(RUSTICL_D3D11_CL_RG == (uint32_t)CL_RG, "CL_RG %#x", RUSTICL_D3D11_CL_RG);
   CHECK(RUSTICL_D3D11_CL_SNORM_INT8 == (uint32_t)CL_SNORM_INT8, "CL_SNORM_INT8 %#x",
         RUSTICL_D3D11_CL_SNORM_INT8);
   CHECK(RUSTICL_D3D11_CL_SNORM_INT16 == (uint32_t)CL_SNORM_INT16, "CL_SNORM_INT16 %#x",
         RUSTICL_D3D11_CL_SNORM_INT16);
   CHECK(RUSTICL_D3D11_CL_UNORM_INT16 == (uint32_t)CL_UNORM_INT16, "CL_UNORM_INT16 %#x",
         RUSTICL_D3D11_CL_UNORM_INT16);
   CHECK(RUSTICL_D3D11_CL_SIGNED_INT8 == (uint32_t)CL_SIGNED_INT8, "CL_SIGNED_INT8 %#x",
         RUSTICL_D3D11_CL_SIGNED_INT8);
   CHECK(RUSTICL_D3D11_CL_SIGNED_INT16 == (uint32_t)CL_SIGNED_INT16, "CL_SIGNED_INT16 %#x",
         RUSTICL_D3D11_CL_SIGNED_INT16);
   CHECK(RUSTICL_D3D11_CL_SIGNED_INT32 == (uint32_t)CL_SIGNED_INT32, "CL_SIGNED_INT32 %#x",
         RUSTICL_D3D11_CL_SIGNED_INT32);
   CHECK(RUSTICL_D3D11_CL_UNSIGNED_INT8 == (uint32_t)CL_UNSIGNED_INT8, "CL_UNSIGNED_INT8 %#x",
         RUSTICL_D3D11_CL_UNSIGNED_INT8);
   CHECK(RUSTICL_D3D11_CL_UNSIGNED_INT16 == (uint32_t)CL_UNSIGNED_INT16,
         "CL_UNSIGNED_INT16 %#x", RUSTICL_D3D11_CL_UNSIGNED_INT16);
   CHECK(RUSTICL_D3D11_CL_UNSIGNED_INT32 == (uint32_t)CL_UNSIGNED_INT32,
         "CL_UNSIGNED_INT32 %#x", RUSTICL_D3D11_CL_UNSIGNED_INT32);
   CHECK(RUSTICL_D3D11_CL_FLOAT == (uint32_t)CL_FLOAT, "CL_FLOAT %#x", RUSTICL_D3D11_CL_FLOAT);

#ifdef _WIN32
   CHECK(RUSTICL_D3D11_USAGE_DEFAULT == (uint32_t)D3D11_USAGE_DEFAULT, "usage default %#x",
         RUSTICL_D3D11_USAGE_DEFAULT);
   CHECK(RUSTICL_D3D11_USAGE_IMMUTABLE == (uint32_t)D3D11_USAGE_IMMUTABLE,
         "usage immutable %#x", RUSTICL_D3D11_USAGE_IMMUTABLE);
   CHECK(RUSTICL_D3D11_USAGE_DYNAMIC == (uint32_t)D3D11_USAGE_DYNAMIC, "usage dynamic %#x",
         RUSTICL_D3D11_USAGE_DYNAMIC);
   CHECK(RUSTICL_D3D11_USAGE_STAGING == (uint32_t)D3D11_USAGE_STAGING, "usage staging %#x",
         RUSTICL_D3D11_USAGE_STAGING);

   CHECK(RUSTICL_D3D11_DIMENSION_UNKNOWN ==
            (uint32_t)D3D11_RESOURCE_DIMENSION_UNKNOWN,
         "dimension unknown %#x", RUSTICL_D3D11_DIMENSION_UNKNOWN);
   CHECK(RUSTICL_D3D11_DIMENSION_BUFFER ==
            (uint32_t)D3D11_RESOURCE_DIMENSION_BUFFER,
         "dimension buffer %#x", RUSTICL_D3D11_DIMENSION_BUFFER);
   CHECK(RUSTICL_D3D11_DIMENSION_TEXTURE1D ==
            (uint32_t)D3D11_RESOURCE_DIMENSION_TEXTURE1D,
         "dimension 1d %#x", RUSTICL_D3D11_DIMENSION_TEXTURE1D);
   CHECK(RUSTICL_D3D11_DIMENSION_TEXTURE2D ==
            (uint32_t)D3D11_RESOURCE_DIMENSION_TEXTURE2D,
         "dimension 2d %#x", RUSTICL_D3D11_DIMENSION_TEXTURE2D);
   CHECK(RUSTICL_D3D11_DIMENSION_TEXTURE3D ==
            (uint32_t)D3D11_RESOURCE_DIMENSION_TEXTURE3D,
         "dimension 3d %#x", RUSTICL_D3D11_DIMENSION_TEXTURE3D);

   /* 键控互斥那一位是 0x100：抄成 0x10 就会把它当成别的位 */
   CHECK(RUSTICL_D3D11_MISC_SHARED == (uint32_t)D3D11_RESOURCE_MISC_SHARED,
         "misc shared %#x", RUSTICL_D3D11_MISC_SHARED);
   CHECK(RUSTICL_D3D11_MISC_SHARED_KEYEDMUTEX ==
            (uint32_t)D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX,
         "misc keyed mutex %#x", RUSTICL_D3D11_MISC_SHARED_KEYEDMUTEX);
   CHECK(RUSTICL_D3D11_MISC_SHARED_NTHANDLE ==
            (uint32_t)D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
         "misc nt handle %#x", RUSTICL_D3D11_MISC_SHARED_NTHANDLE);
#endif
}

/* 资源维度对入口：SDK 的五个取值对三个建对象入口各输入一遍，只有维度与入口相符的通过。
 * 改动前（只收共享的二维纹理）缓冲入口收缓冲、三维入口收三维纹理这两格都拒绝 */
static void
test_dimension(void)
{
   static const uint32_t entries[] = {RUSTICL_D3D11_ENTRY_BUFFER, RUSTICL_D3D11_ENTRY_TEXTURE2D,
                                      RUSTICL_D3D11_ENTRY_TEXTURE3D};
   static const uint32_t wants[] = {RUSTICL_D3D11_DIMENSION_BUFFER,
                                    RUSTICL_D3D11_DIMENSION_TEXTURE2D,
                                    RUSTICL_D3D11_DIMENSION_TEXTURE3D};
   static const uint32_t dims[] = {
      RUSTICL_D3D11_DIMENSION_UNKNOWN,   RUSTICL_D3D11_DIMENSION_BUFFER,
      RUSTICL_D3D11_DIMENSION_TEXTURE1D, RUSTICL_D3D11_DIMENSION_TEXTURE2D,
      RUSTICL_D3D11_DIMENSION_TEXTURE3D, 5,
      0xffffffffu,
   };

   for (unsigned e = 0; e < 3; e++) {
      for (unsigned d = 0; d < sizeof(dims) / sizeof(dims[0]); d++) {
         const char *reason = rusticl_d3d11_check_dimension(entries[e], dims[d]);
         CHECK((reason == NULL) == (dims[d] == wants[e]), "entry %u dimension %#x: %s",
               entries[e], dims[d], reason != NULL ? reason : "accepted");
      }
   }

   /* 表外的入口编号一律拒绝 */
   CHECK(rusticl_d3d11_check_dimension(0, RUSTICL_D3D11_DIMENSION_TEXTURE2D) != NULL,
         "entry 0 accepted");
   CHECK(rusticl_d3d11_check_dimension(4, RUSTICL_D3D11_DIMENSION_BUFFER) != NULL,
         "entry 4 accepted");
}

/* 用法与多重采样：规范只拒 IMMUTABLE 与多重采样。DEFAULT、DYNAMIC、STAGING 都收（CTS 的
 * 缓冲组用 DEFAULT 与 DYNAMIC）；表外的用法取值拒绝 */
static void
test_usage_samples(void)
{
   CHECK(rusticl_d3d11_check_usage(RUSTICL_D3D11_USAGE_DEFAULT) == NULL, "DEFAULT rejected");
   CHECK(rusticl_d3d11_check_usage(RUSTICL_D3D11_USAGE_DYNAMIC) == NULL, "DYNAMIC rejected");
   CHECK(rusticl_d3d11_check_usage(RUSTICL_D3D11_USAGE_STAGING) == NULL, "STAGING rejected");
   CHECK(rusticl_d3d11_check_usage(RUSTICL_D3D11_USAGE_IMMUTABLE) != NULL,
         "IMMUTABLE accepted");
   CHECK(rusticl_d3d11_check_usage(4) != NULL, "usage 4 accepted");

   CHECK(rusticl_d3d11_check_samples(1) == NULL, "single sample rejected");
   CHECK(rusticl_d3d11_check_samples(4) != NULL, "4x MSAA accepted");
   CHECK(rusticl_d3d11_check_samples(0) != NULL, "0 samples accepted");
}

/* 通道顺序与通道类型的搭配是否合法，照 rusticl 的 validate_image_format（api/memory.rs）：
 * 565、555、101010 三种只配 CL_RGB 或 CL_RGBx，CL_UNORM_INT_101010_2 只配 CL_RGBA，其余不限。
 * 表里换出的格式若不合法，建图像时必被拒，这一行等于没有 */
static int
cl_format_combination_valid(uint32_t order, uint32_t type)
{
   switch (type) {
   case CL_UNORM_SHORT_565:
   case CL_UNORM_SHORT_555:
   case CL_UNORM_INT_101010:
      return order == CL_RGB || order == CL_RGBx;
   case CL_UNORM_INT_101010_2:
      return order == CL_RGBA;
   default:
      return 1;
   }
}

/* 格式表：41 行逐个对照 dxgiformat.h 与 cl.h 的原值。前 37 行是规范的对照表，顺序按原样写；
 * 后 4 行是原有的线性导入格式。每行的搭配合法，DXGI 取值不重复，表外的取值一律拒绝 */
static void
test_format_table(void)
{
   uint32_t count = 0;
   const struct rusticl_d3d11_format *formats = rusticl_d3d11_formats(&count);
   CHECK(count == 41, "format table has %u rows", count);
   CHECK(RUSTICL_D3D11_SPEC_FORMAT_COUNT == 37, "spec format count %u",
         RUSTICL_D3D11_SPEC_FORMAT_COUNT);

   /* 每一行的通道顺序与类型都要是 OpenCL 收的搭配。另外核对判定函数本身：
    * 合法的 CL_RGB + 565，不合法的 CL_RGBA + 101010 与 CL_BGRA + 555 */
   CHECK(cl_format_combination_valid(CL_RGB, CL_UNORM_SHORT_565),
         "CL_RGB + CL_UNORM_SHORT_565 judged invalid");
   CHECK(!cl_format_combination_valid(CL_RGBA, CL_UNORM_INT_101010),
         "CL_RGBA + CL_UNORM_INT_101010 judged valid");
   CHECK(!cl_format_combination_valid(CL_BGRA, CL_UNORM_SHORT_555),
         "CL_BGRA + CL_UNORM_SHORT_555 judged valid");
   for (uint32_t i = 0; i < count; i++) {
      CHECK(cl_format_combination_valid(formats[i].cl_order, formats[i].cl_type),
            "row %u DXGI format %u maps to order %#x type %#x, not a valid OpenCL "
            "image format",
            i, formats[i].dxgi_format, formats[i].cl_order, formats[i].cl_type);
      for (uint32_t j = 0; j < i; j++)
         CHECK(formats[i].dxgi_format != formats[j].dxgi_format,
               "rows %u and %u both map DXGI format %u", j, i, formats[i].dxgi_format);
   }

#ifdef _WIN32
   /* 前 37 行照规范的"DXGI Formats and Corresponding OpenCL Image Formats"表
    * [参考: ext-src\opencl-docs\api\opencl_runtime_layer.asciidoc]，
    * 顺序相同；后 4 行是原有的线性导入格式。R10G10B10A2_UNORM 换成 CL_ABGR +
    * CL_UNORM_INT_2_101010_EXT：两边在 rusticl 与 D3D 用户态驱动里都是
    * PIPE_FORMAT_R10G10B10A2_UNORM */
   static const struct {
      uint32_t dxgi;
      uint32_t order;
      uint32_t type;
   } expected[] = {
      {DXGI_FORMAT_R32G32B32A32_FLOAT, CL_RGBA, CL_FLOAT},
      {DXGI_FORMAT_R32G32B32A32_UINT, CL_RGBA, CL_UNSIGNED_INT32},
      {DXGI_FORMAT_R32G32B32A32_SINT, CL_RGBA, CL_SIGNED_INT32},
      {DXGI_FORMAT_R16G16B16A16_FLOAT, CL_RGBA, CL_HALF_FLOAT},
      {DXGI_FORMAT_R16G16B16A16_UNORM, CL_RGBA, CL_UNORM_INT16},
      {DXGI_FORMAT_R16G16B16A16_UINT, CL_RGBA, CL_UNSIGNED_INT16},
      {DXGI_FORMAT_R16G16B16A16_SNORM, CL_RGBA, CL_SNORM_INT16},
      {DXGI_FORMAT_R16G16B16A16_SINT, CL_RGBA, CL_SIGNED_INT16},
      {DXGI_FORMAT_B8G8R8A8_UNORM, CL_BGRA, CL_UNORM_INT8},
      {DXGI_FORMAT_R8G8B8A8_UNORM, CL_RGBA, CL_UNORM_INT8},
      {DXGI_FORMAT_R8G8B8A8_UINT, CL_RGBA, CL_UNSIGNED_INT8},
      {DXGI_FORMAT_R8G8B8A8_SNORM, CL_RGBA, CL_SNORM_INT8},
      {DXGI_FORMAT_R8G8B8A8_SINT, CL_RGBA, CL_SIGNED_INT8},
      {DXGI_FORMAT_R32G32_FLOAT, CL_RG, CL_FLOAT},
      {DXGI_FORMAT_R32G32_UINT, CL_RG, CL_UNSIGNED_INT32},
      {DXGI_FORMAT_R32G32_SINT, CL_RG, CL_SIGNED_INT32},
      {DXGI_FORMAT_R16G16_FLOAT, CL_RG, CL_HALF_FLOAT},
      {DXGI_FORMAT_R16G16_UNORM, CL_RG, CL_UNORM_INT16},
      {DXGI_FORMAT_R16G16_UINT, CL_RG, CL_UNSIGNED_INT16},
      {DXGI_FORMAT_R16G16_SNORM, CL_RG, CL_SNORM_INT16},
      {DXGI_FORMAT_R16G16_SINT, CL_RG, CL_SIGNED_INT16},
      {DXGI_FORMAT_R8G8_UNORM, CL_RG, CL_UNORM_INT8},
      {DXGI_FORMAT_R8G8_UINT, CL_RG, CL_UNSIGNED_INT8},
      {DXGI_FORMAT_R8G8_SNORM, CL_RG, CL_SNORM_INT8},
      {DXGI_FORMAT_R8G8_SINT, CL_RG, CL_SIGNED_INT8},
      {DXGI_FORMAT_R32_FLOAT, CL_R, CL_FLOAT},
      {DXGI_FORMAT_R32_UINT, CL_R, CL_UNSIGNED_INT32},
      {DXGI_FORMAT_R32_SINT, CL_R, CL_SIGNED_INT32},
      {DXGI_FORMAT_R16_FLOAT, CL_R, CL_HALF_FLOAT},
      {DXGI_FORMAT_R16_UNORM, CL_R, CL_UNORM_INT16},
      {DXGI_FORMAT_R16_UINT, CL_R, CL_UNSIGNED_INT16},
      {DXGI_FORMAT_R16_SNORM, CL_R, CL_SNORM_INT16},
      {DXGI_FORMAT_R16_SINT, CL_R, CL_SIGNED_INT16},
      {DXGI_FORMAT_R8_UNORM, CL_R, CL_UNORM_INT8},
      {DXGI_FORMAT_R8_UINT, CL_R, CL_UNSIGNED_INT8},
      {DXGI_FORMAT_R8_SNORM, CL_R, CL_SNORM_INT8},
      {DXGI_FORMAT_R8_SINT, CL_R, CL_SIGNED_INT8},
      {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, CL_sBGRA, CL_UNORM_INT8},
      {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, CL_sRGBA, CL_UNORM_INT8},
      {DXGI_FORMAT_R10G10B10A2_UNORM, CL_ABGR, CL_UNORM_INT_2_101010_EXT},
      {DXGI_FORMAT_B5G6R5_UNORM, CL_RGB, CL_UNORM_SHORT_565},
   };
   const unsigned n = (unsigned)(sizeof(expected) / sizeof(expected[0]));

   CHECK(n == count, "expected table has %u rows, format table %u", n, count);
   for (unsigned i = 0; i < n && i < count; i++) {
      uint32_t order = 0;
      uint32_t type = 0;
      CHECK(rusticl_d3d11_cl_format(expected[i].dxgi, &order, &type) == NULL,
            "DXGI format %u rejected", expected[i].dxgi);
      CHECK(order == expected[i].order, "DXGI format %u order %#x", expected[i].dxgi, order);
      CHECK(type == expected[i].type, "DXGI format %u type %#x", expected[i].dxgi, type);
      CHECK(formats[i].dxgi_format == expected[i].dxgi, "row %u DXGI format %u", i,
            formats[i].dxgi_format);
   }
#endif

   /* 表外的格式：0、1、R32G32B32_FLOAT (6，三通道不在规范表里)、D24_UNORM_S8_UINT (45)、
    * D16_UNORM (55)、没有合法 OpenCL 格式的 B5G5R5A1_UNORM (86)、B8G8R8X8_UNORM (88)
    * 与 0xffffffff */
   static const uint32_t bad[] = {0, 1, 6, 45, 55, 86, 88, 0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
      uint32_t order = 0;
      uint32_t type = 0;
      CHECK(rusticl_d3d11_cl_format(bad[i], &order, &type) != NULL, "DXGI format %u accepted",
            bad[i]);
      /* 被拒时不写出参 */
      CHECK(order == 0 && type == 0, "rejected format %u wrote its outputs", bad[i]);
   }
}

/* 子资源号是不是有效下标：上限是 mip 层数 x array 层数 */
static void
test_subresource(void)
{
   /* 共享纹理（单 mip、单层）：只有 0。开发板上 clinterop 各项建的共享纹理都是这个形状 */
   CHECK(rusticl_d3d11_check_subresource(0, 1, 1) == NULL, "subresource 0 of 1x1 rejected");
   static const uint32_t bad[] = {1, 2, 0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(rusticl_d3d11_check_subresource(bad[i], 1, 1) != NULL,
            "subresource %u of 1x1 accepted", bad[i]);

   /* CTS d3d11 misc 用例的纹理：4 mip、4 层，0..15 有效，16 出界 */
   CHECK(rusticl_d3d11_check_subresource(15, 4, 4) == NULL, "subresource 15 of 4x4 rejected");
   CHECK(rusticl_d3d11_check_subresource(16, 4, 4) != NULL, "subresource 16 of 4x4 accepted");

   /* 三维纹理：调用方给 array 层数 1，子资源就是 mip 层 */
   CHECK(rusticl_d3d11_check_subresource(2, 3, 1) == NULL, "mip 2 of 3 rejected");
   CHECK(rusticl_d3d11_check_subresource(3, 3, 1) != NULL, "mip 3 of 3 accepted");

   /* mip 层数 0（完整链未解出）：上限不明，这里不拒（取资源描述时已解成实际层数） */
   CHECK(rusticl_d3d11_check_subresource(7, 0, 1) == NULL, "subresource with mip_levels 0 rejected");

   /* 乘积按 64 位算：0xffffffff x 2 不回绕，0xffffffff 仍在界内 */
   CHECK(rusticl_d3d11_check_subresource(0xffffffffu, 0xffffffffu, 2) == NULL,
         "subresource 0xffffffff of 0xffffffff x 2 rejected (product wrapped)");
   /* array 层数 0（D3D11 无法创建这种纹理）：没有有效下标 */
   CHECK(rusticl_d3d11_check_subresource(0, 1, 0) != NULL, "subresource 0 of 1x0 accepted");
}

/* 选路 [参考: CTS texture2d.cpp、buffer.cpp、texture3d.cpp]：CTS 的资源全按 MiscFlags = 0 建。
 * 缓冲与三维纹理走 CPU 暂存；只有带 NT 共享标志的单子资源二维纹理零拷贝；其余二维纹理缺省走
 * GPU 影子，GPU 影子开关（RUSTICL_D3D11_GPU_SHADOW=0）关闭时退回 CPU 暂存。旧式 MISC_SHARED
 * （0x2）取不到 NT 句柄，同样不零拷贝 */
static void
test_route(void)
{
   CHECK(RUSTICL_D3D11_ROUTE_ZERO_COPY == 1 && RUSTICL_D3D11_ROUTE_GPU_SHADOW == 2 &&
            RUSTICL_D3D11_ROUTE_CPU_STAGING == 3,
         "route codes changed, core/d3d11.rs compares 1, 2, 3");
   CHECK(RUSTICL_D3D11_ENTRY_BUFFER == 1 && RUSTICL_D3D11_ENTRY_TEXTURE2D == 2 &&
            RUSTICL_D3D11_ENTRY_TEXTURE3D == 3,
         "entry codes changed, core/d3d11.rs uses 1, 2, 3");
   CHECK(RUSTICL_D3D11_DIMENSION_TEXTURE3D == 4, "3D dimension changed, core/d3d11.rs uses 4");
   CHECK(strcmp(RUSTICL_D3D11_GPU_SHADOW_ENV, "RUSTICL_D3D11_GPU_SHADOW") == 0,
         "GPU shadow switch name changed, core/d3d11.rs reads RUSTICL_D3D11_GPU_SHADOW");

   const uint32_t nt = RUSTICL_D3D11_MISC_SHARED | RUSTICL_D3D11_MISC_SHARED_NTHANDLE;

   /* 开关的取值：缺省打开，恰为 "0" 时关；没设、空串、"1"、"00"、"0 "、"false"、"off" 都开 */
   CHECK(rusticl_d3d11_gpu_shadow_wanted("0") == 0, "GPU shadow switch \"0\" is not off");
   static const char *const on_values[] = {"", "1", "00", "0 ", "false", "off"};
   CHECK(rusticl_d3d11_gpu_shadow_wanted(NULL) == 1, "GPU shadow switch is off when unset");
   for (unsigned i = 0; i < sizeof(on_values) / sizeof(on_values[0]); i++)
      CHECK(rusticl_d3d11_gpu_shadow_wanted(on_values[i]) == 1,
            "GPU shadow switch \"%s\" is off", on_values[i]);

   /* 原有的零拷贝形状不变，与开关无关 */
   for (uint32_t gpu_shadow = 0; gpu_shadow < 2; gpu_shadow++) {
      CHECK(rusticl_d3d11_route(RUSTICL_D3D11_DIMENSION_TEXTURE2D, nt, 1, 1, gpu_shadow) ==
               RUSTICL_D3D11_ROUTE_ZERO_COPY,
            "NT shared single subresource 2D texture is not zero copy (switch %u)", gpu_shadow);
      CHECK(rusticl_d3d11_route(RUSTICL_D3D11_DIMENSION_TEXTURE2D,
                                RUSTICL_D3D11_MISC_SHARED_NTHANDLE |
                                   RUSTICL_D3D11_MISC_SHARED_KEYEDMUTEX,
                                1, 1, gpu_shadow) == RUSTICL_D3D11_ROUTE_ZERO_COPY,
            "keyed mutex NT shared 2D texture is not zero copy (switch %u)", gpu_shadow);
   }

   /* NT 共享但多 mip 或多层、旧式共享：缺省 GPU 影子，开关关闭时 CPU 暂存 */
   static const uint32_t not_zero_copy[][3] = {
      {nt, 4, 1},
      {nt, 1, 6},
      {RUSTICL_D3D11_MISC_SHARED, 1, 1},
      {0, 1, 1},
   };
   for (unsigned i = 0; i < sizeof(not_zero_copy) / sizeof(not_zero_copy[0]); i++) {
      CHECK(rusticl_d3d11_route(RUSTICL_D3D11_DIMENSION_TEXTURE2D, not_zero_copy[i][0],
                                not_zero_copy[i][1], not_zero_copy[i][2], 0) ==
               RUSTICL_D3D11_ROUTE_CPU_STAGING,
            "2D texture misc %#x mips %u layers %u is not cpu staging with the switch off",
            not_zero_copy[i][0], not_zero_copy[i][1], not_zero_copy[i][2]);
      CHECK(rusticl_d3d11_route(RUSTICL_D3D11_DIMENSION_TEXTURE2D, not_zero_copy[i][0],
                                not_zero_copy[i][1], not_zero_copy[i][2], 1) ==
               RUSTICL_D3D11_ROUTE_GPU_SHADOW,
            "2D texture misc %#x mips %u layers %u is not a gpu shadow by default",
            not_zero_copy[i][0], not_zero_copy[i][1], not_zero_copy[i][2]);
   }

   /* CTS 的二维 9 组 [参考: CTS texture2d.cpp]：宽、高、mip 层数（256x256 那组写 0，
    * 取描述时解成完整链 9 层）、array 层数；MiscFlags 全为 0。缺省走 GPU 影子（不支持 NT 共享或
    * 线性导入的格式由建对象侧退到 CPU 暂存），设 RUSTICL_D3D11_GPU_SHADOW=0 时直走 CPU 暂存 */
   static const uint32_t tex2d[][4] = {
      {4, 4, 1, 1},     {15, 37, 2, 1},   {65, 17, 1, 1},    {127, 125, 4, 1}, {128, 128, 4, 6},
      {256, 256, 9, 256}, {258, 511, 1, 1}, {767, 1025, 4, 1}, {2048, 2048, 1, 1},
   };
   const uint32_t default_shadow = rusticl_d3d11_gpu_shadow_wanted(NULL);
   for (unsigned i = 0; i < sizeof(tex2d) / sizeof(tex2d[0]); i++) {
      CHECK(rusticl_d3d11_check_dimension(RUSTICL_D3D11_ENTRY_TEXTURE2D,
                                          RUSTICL_D3D11_DIMENSION_TEXTURE2D) == NULL &&
               rusticl_d3d11_check_usage(RUSTICL_D3D11_USAGE_DEFAULT) == NULL &&
               rusticl_d3d11_check_samples(1) == NULL,
            "CTS 2D texture %ux%u rejected", tex2d[i][0], tex2d[i][1]);
      CHECK(rusticl_d3d11_route(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 0, tex2d[i][2], tex2d[i][3],
                                default_shadow) == RUSTICL_D3D11_ROUTE_GPU_SHADOW,
            "CTS 2D texture %ux%u is not gpu shadow by default", tex2d[i][0], tex2d[i][1]);
      CHECK(rusticl_d3d11_route(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 0, tex2d[i][2], tex2d[i][3],
                                0) == RUSTICL_D3D11_ROUTE_CPU_STAGING,
            "CTS 2D texture %ux%u is not cpu staging when switch is off", tex2d[i][0], tex2d[i][1]);
   }

   /* CTS 的缓冲（DEFAULT 与 DYNAMIC）与三维纹理：CPU 暂存，与开关无关 */
   static const uint32_t usages[] = {RUSTICL_D3D11_USAGE_DEFAULT, RUSTICL_D3D11_USAGE_DYNAMIC};
   for (unsigned i = 0; i < 2; i++) {
      CHECK(rusticl_d3d11_check_dimension(RUSTICL_D3D11_ENTRY_BUFFER,
                                          RUSTICL_D3D11_DIMENSION_BUFFER) == NULL &&
               rusticl_d3d11_check_usage(usages[i]) == NULL,
            "CTS buffer with usage %u rejected", usages[i]);
   }
   CHECK(rusticl_d3d11_check_dimension(RUSTICL_D3D11_ENTRY_TEXTURE3D,
                                       RUSTICL_D3D11_DIMENSION_TEXTURE3D) == NULL,
         "CTS 3D texture rejected");
   for (uint32_t gpu_shadow = 0; gpu_shadow < 2; gpu_shadow++) {
      CHECK(rusticl_d3d11_route(RUSTICL_D3D11_DIMENSION_BUFFER, 0, 1, 1, gpu_shadow) ==
               RUSTICL_D3D11_ROUTE_CPU_STAGING,
            "buffer is not cpu staging (switch %u)", gpu_shadow);
      CHECK(rusticl_d3d11_route(RUSTICL_D3D11_DIMENSION_BUFFER, nt, 1, 1, gpu_shadow) ==
               RUSTICL_D3D11_ROUTE_CPU_STAGING,
            "buffer with share flags is not cpu staging (switch %u)", gpu_shadow);
      CHECK(rusticl_d3d11_route(RUSTICL_D3D11_DIMENSION_TEXTURE3D, 0, 4, 1, gpu_shadow) ==
               RUSTICL_D3D11_ROUTE_CPU_STAGING,
            "3D texture is not cpu staging (switch %u)", gpu_shadow);
   }

   /* 理由文字：六种情形各一句，互不相同、纯 ASCII；缺省走 GPU 影子的两句写出退回 CPU 暂存的开关写法 */
   const char *reasons[] = {
      rusticl_d3d11_route_reason(RUSTICL_D3D11_DIMENSION_TEXTURE2D, nt, 1, 1, 0),
      rusticl_d3d11_route_reason(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 0, 1, 1, 0),
      rusticl_d3d11_route_reason(RUSTICL_D3D11_DIMENSION_TEXTURE2D, nt, 2, 1, 0),
      rusticl_d3d11_route_reason(RUSTICL_D3D11_DIMENSION_BUFFER, 0, 1, 1, 0),
      rusticl_d3d11_route_reason(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 0, 1, 1, 1),
      rusticl_d3d11_route_reason(RUSTICL_D3D11_DIMENSION_TEXTURE2D, nt, 2, 1, 1),
   };
   const unsigned nreasons = sizeof(reasons) / sizeof(reasons[0]);
   for (unsigned i = 0; i < nreasons; i++) {
      CHECK(reasons[i] != NULL && reasons[i][0] != '\0', "route reason %u is empty", i);
      for (const char *c = reasons[i]; c != NULL && *c != '\0'; c++)
         CHECK((unsigned char)*c < 0x80u, "route reason %u is not ASCII", i);
      for (unsigned j = 0; j < i; j++)
         CHECK(reasons[i] != NULL && reasons[j] != NULL && strcmp(reasons[i], reasons[j]) != 0,
               "route reasons %u and %u are the same text", i, j);
   }
   CHECK(strstr(reasons[1], "STAGING") != NULL && strstr(reasons[1], "RUSTICL_D3D11_GPU_SHADOW=0") != NULL &&
            strstr(reasons[2], "STAGING") != NULL &&
            strstr(reasons[2], "RUSTICL_D3D11_GPU_SHADOW=0") != NULL,
         "CPU staging override route reasons do not name the STAGING copy and the switch");
   CHECK(strstr(reasons[4], "shadow texture") != NULL &&
            strstr(reasons[4], "RUSTICL_D3D11_GPU_SHADOW=0") != NULL &&
            strstr(reasons[5], "shadow texture") != NULL &&
            strstr(reasons[5], "RUSTICL_D3D11_GPU_SHADOW=0") != NULL,
         "default GPU shadow route reasons do not name the shadow texture and override switch");
}

/* 子资源号解码：CTS 用 D3D11CalcSubresource(mip, slice, MipLevels) 算号，期望的宽高按 mip
 * 逐级减半 [参考: CTS texture2d.cpp] */
static void
test_decode_subresource(void)
{
   struct rusticl_d3d11_subresource_geom g;

   /* 128x128、4 mip、6 层，{3, 5}：号 = 3 + 5 x 4 = 23，16x16 */
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 128, 128, 1, 4, 6,
                                          23, &g) == NULL,
         "128x128x4x6 subresource 23 rejected");
   CHECK(g.mip == 3 && g.slice == 5 && g.width == 16 && g.height == 16 && g.depth == 1,
         "subresource 23: mip %u slice %u %ux%ux%u", g.mip, g.slice, g.width, g.height, g.depth);

   /* 256x256、完整链（9 层）、256 层：CTS 按 MipLevels = 0 算号，{1, 255} 的号是 1，即 mip 1
    * slice 0，128x128；{3, 128} 的号是 3，32x32。宽高与 CTS 的期望一致 */
   CHECK(rusticl_d3d11_full_mip_levels(256, 256, 1) == 9, "full chain of 256x256 is %u",
         rusticl_d3d11_full_mip_levels(256, 256, 1));
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 256, 256, 1, 9, 256,
                                          1, &g) == NULL &&
            g.mip == 1 && g.slice == 0 && g.width == 128 && g.height == 128,
         "256x256 full chain subresource 1: mip %u slice %u %ux%u", g.mip, g.slice, g.width,
         g.height);
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 256, 256, 1, 9, 256,
                                          3, &g) == NULL &&
            g.width == 32 && g.height == 32,
         "256x256 full chain subresource 3: %ux%u", g.width, g.height);

   /* 15x37、2 mip，{1, 0}：7x18（奇数边向下取整） */
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 15, 37, 1, 2, 1, 1,
                                          &g) == NULL &&
            g.width == 7 && g.height == 18,
         "15x37 mip 1: %ux%u", g.width, g.height);

   /* 三维 128x256x64、4 mip，号 2：32x64x16 [参考: CTS texture3d.cpp] */
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE3D, 128, 256, 64, 4, 1,
                                          2, &g) == NULL &&
            g.mip == 2 && g.width == 32 && g.height == 64 && g.depth == 16,
         "3D mip 2: mip %u %ux%ux%u", g.mip, g.width, g.height, g.depth);
   /* 三维 512x64x32、3 mip，号 2：128x16x8 */
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE3D, 512, 64, 32, 3, 1, 2,
                                          &g) == NULL &&
            g.width == 128 && g.height == 16 && g.depth == 8,
         "3D 512x64x32 mip 2: %ux%ux%u", g.width, g.height, g.depth);
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE3D, 4, 4, 4, 1, 1, 1,
                                          &g) != NULL,
         "3D mip 1 of 1 accepted");

   /* 缓冲：只有 0，宽是字节数 */
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_BUFFER, 0x110001, 1, 1, 1, 1,
                                          0, &g) == NULL &&
            g.width == 0x110001 && g.height == 1 && g.depth == 1,
         "buffer geometry %ux%ux%u", g.width, g.height, g.depth);
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_BUFFER, 16, 1, 1, 1, 1, 1,
                                          &g) != NULL,
         "buffer subresource 1 accepted");

   /* 出界、一维纹理与空出参 */
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 256, 256, 1, 4, 4,
                                          16, &g) != NULL,
         "4x4 subresource 16 accepted");
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE1D, 16, 1, 1, 1, 1, 0,
                                          &g) != NULL,
         "1D texture decoded");
   CHECK(rusticl_d3d11_decode_subresource(RUSTICL_D3D11_DIMENSION_TEXTURE2D, 4, 4, 1, 1, 1, 0,
                                          NULL) != NULL,
         "NULL output accepted");

   /* mip 边长：右移到 0 时取 1；移位数 32 及以上不越界 */
   CHECK(rusticl_d3d11_mip_extent(1, 5) == 1, "mip extent of 1 at mip 5");
   CHECK(rusticl_d3d11_mip_extent(767, 3) == 95, "mip extent of 767 at mip 3");
   CHECK(rusticl_d3d11_mip_extent(0xffffffffu, 40) == 1, "mip extent with shift 40");
   CHECK(rusticl_d3d11_full_mip_levels(767, 1025, 1) == 11, "full chain of 767x1025 is %u",
         rusticl_d3d11_full_mip_levels(767, 1025, 1));
   CHECK(rusticl_d3d11_full_mip_levels(1, 1, 1) == 1, "full chain of 1x1");
   CHECK(rusticl_d3d11_full_mip_levels(4, 4, 64) == 7, "full chain of 4x4x64");
}

/* 紧排大小、Map 行距核对与按行重排 */
static void
test_repack(void)
{
   uint64_t size = 0;

   CHECK(rusticl_d3d11_packed_size(16 * 4, 125, 1, &size) == NULL && size == 16 * 4 * 125,
         "packed size %llu", (unsigned long long)size);
   CHECK(rusticl_d3d11_packed_size(1, 1, 1, &size) == NULL && size == 1, "1 byte");
   CHECK(rusticl_d3d11_packed_size(0, 1, 1, &size) != NULL && size == 0, "empty row accepted");
   CHECK(rusticl_d3d11_packed_size(UINT64_MAX / 2, 3, 1, &size) != NULL,
         "row overflow accepted");
   CHECK(rusticl_d3d11_packed_size(UINT64_MAX / 4, 2, 3, &size) != NULL,
         "slice overflow accepted");

   /* 行距：多行时至少一行的字节；三维的层距至少能放下一层的最后一行 */
   CHECK(rusticl_d3d11_check_mapped_pitch(60, 7, 1, 64, 0) == NULL, "2D pitch 64 rejected");
   CHECK(rusticl_d3d11_check_mapped_pitch(60, 7, 1, 32, 0) != NULL, "2D pitch 32 accepted");
   CHECK(rusticl_d3d11_check_mapped_pitch(60, 1, 1, 0, 0) == NULL,
         "single row with unset pitch rejected");
   CHECK(rusticl_d3d11_check_mapped_pitch(60, 7, 3, 64, 64 * 7) == NULL, "3D pitch rejected");
   CHECK(rusticl_d3d11_check_mapped_pitch(60, 7, 3, 64, 64 * 6 + 60) == NULL,
         "3D tight depth pitch rejected");
   CHECK(rusticl_d3d11_check_mapped_pitch(60, 7, 3, 64, 64 * 6 + 59) != NULL,
         "3D short depth pitch accepted");

   /* 3 层、每层 2 行、每行 5 字节：从行距 8、层距 24 的布局搬成紧排，再搬回去 */
   uint8_t src[3 * 24];
   uint8_t packed[3 * 2 * 5];
   uint8_t back[3 * 24];

   for (unsigned i = 0; i < sizeof(src); i++)
      src[i] = (uint8_t)(i * 7 + 3);
   memset(packed, 0xee, sizeof(packed));
   rusticl_d3d11_repack(packed, 5, 10, src, 8, 24, 5, 2, 3);
   for (unsigned z = 0; z < 3; z++)
      for (unsigned y = 0; y < 2; y++)
         for (unsigned x = 0; x < 5; x++)
            CHECK(packed[z * 10 + y * 5 + x] == src[z * 24 + y * 8 + x],
                  "packed byte z%u y%u x%u", z, y, x);

   memset(back, 0, sizeof(back));
   rusticl_d3d11_repack(back, 8, 24, packed, 5, 10, 5, 2, 3);
   for (unsigned z = 0; z < 3; z++)
      for (unsigned y = 0; y < 2; y++)
         for (unsigned x = 0; x < 8; x++) {
            uint8_t want = x < 5 ? src[z * 24 + y * 8 + x] : 0;
            CHECK(back[z * 24 + y * 8 + x] == want, "unpacked byte z%u y%u x%u", z, y, x);
         }
   /* 行距之外与层距之外的填充不访问 */
   for (unsigned z = 0; z < 3; z++)
      for (unsigned i = 16; i < 24; i++)
         CHECK(back[z * 24 + i] == 0, "slice padding z%u byte %u written", z, i);
}

static void
test_reason_text(void)
{
   static const char *reasons[] = {
      "device source is neither CL_D3D11_DEVICE_KHR nor "
      "CL_D3D11_DXGI_ADAPTER_KHR",
      "device set is neither CL_PREFERRED_DEVICES_FOR_D3D11_KHR nor "
      "CL_ALL_DEVICES_FOR_D3D11_KHR",
      "D3D11 device object is NULL",
      "adapter LUID is all zero",
   };
   for (unsigned i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++) {
      CHECK(reasons[i] != NULL && reasons[i][0] != '\0', "reason %u is empty",
            i);
      for (const char *c = reasons[i]; *c != '\0'; c++)
         CHECK((unsigned char)*c < 0x80u, "reason %u is not ASCII", i);
   }

   /* 判定回的文字就是上面这几条：取一次比对，改了一边不改另一边会报出来 */
   CHECK(strcmp(rusticl_d3d11_check_source(0), reasons[0]) == 0,
         "source reason text changed");
   CHECK(strcmp(rusticl_d3d11_check_device_set(0), reasons[1]) == 0,
         "device set reason text changed");
   CHECK(strcmp(rusticl_d3d11_check_object(0), reasons[2]) == 0,
         "object reason text changed");
   CHECK(strcmp(rusticl_d3d11_check_luid(0, 0), reasons[3]) == 0,
         "LUID reason text changed");

   /* 资源那几条原因：同样要非空、纯 ASCII，且每种拒绝的原因互不相同，日志里分得清 */
   uint32_t order = 0;
   uint32_t type = 0;
   const char *resource_reasons[] = {
      rusticl_d3d11_check_dimension(RUSTICL_D3D11_ENTRY_TEXTURE2D, RUSTICL_D3D11_DIMENSION_BUFFER),
      rusticl_d3d11_check_dimension(RUSTICL_D3D11_ENTRY_TEXTURE2D,
                                    RUSTICL_D3D11_DIMENSION_TEXTURE1D),
      rusticl_d3d11_check_dimension(RUSTICL_D3D11_ENTRY_BUFFER, RUSTICL_D3D11_DIMENSION_TEXTURE2D),
      rusticl_d3d11_check_dimension(RUSTICL_D3D11_ENTRY_TEXTURE2D,
                                    RUSTICL_D3D11_DIMENSION_TEXTURE3D),
      rusticl_d3d11_check_dimension(RUSTICL_D3D11_ENTRY_TEXTURE2D,
                                    RUSTICL_D3D11_DIMENSION_UNKNOWN),
      rusticl_d3d11_check_dimension(0, RUSTICL_D3D11_DIMENSION_TEXTURE2D),
      rusticl_d3d11_check_usage(RUSTICL_D3D11_USAGE_IMMUTABLE),
      rusticl_d3d11_check_usage(4),
      rusticl_d3d11_check_samples(4),
      rusticl_d3d11_check_subresource(1, 1, 1),
      rusticl_d3d11_cl_format(0, &order, &type),
   };
   const unsigned n =
      (unsigned)(sizeof(resource_reasons) / sizeof(resource_reasons[0]));

   for (unsigned i = 0; i < n; i++) {
      CHECK(resource_reasons[i] != NULL && resource_reasons[i][0] != '\0',
            "resource reason %u is empty", i);
      for (const char *c = resource_reasons[i]; c != NULL && *c != '\0'; c++)
         CHECK((unsigned char)*c < 0x80u, "resource reason %u is not ASCII", i);
      for (unsigned j = 0; j < i; j++)
         CHECK(strcmp(resource_reasons[i], resource_reasons[j]) != 0,
               "resource reasons %u and %u are the same text", i, j);
   }
}

/* 选路：CL_CONTEXT_INTEROP_USER_SYNC 的真假两种与"共享栅栏建没建成"两种，四种都输入
 * 一遍。三个返回码是 Rust 侧比对的那三个数，改了这里要同时改 core/d3d11.rs */
static void
test_sync_path(void)
{
   CHECK(RUSTICL_D3D11_PATH_USER_SYNC == 1, "user sync path code changed");
   CHECK(RUSTICL_D3D11_PATH_SHARED_FENCE == 2, "shared fence path code changed");
   CHECK(RUSTICL_D3D11_PATH_EVENT_QUERY == 3, "event query path code changed");

   /* 应用自己同步时不管栅栏有没有都用用户同步 */
   CHECK(rusticl_d3d11_sync_path(true, true) == RUSTICL_D3D11_PATH_USER_SYNC,
         "user sync context with a fence did not pick user sync");
   CHECK(rusticl_d3d11_sync_path(true, false) == RUSTICL_D3D11_PATH_USER_SYNC,
         "user sync context without a fence did not pick user sync");

   CHECK(rusticl_d3d11_sync_path(false, true) == RUSTICL_D3D11_PATH_SHARED_FENCE,
         "fence available did not pick the shared fence path");
   CHECK(rusticl_d3d11_sync_path(false, false) == RUSTICL_D3D11_PATH_EVENT_QUERY,
         "no fence did not fall back to the event query path");
}

/* acquire 一侧 CL 的提交等什么：共享栅栏这条路、又没有实现插入的 GPU 拷贝时，在 GPU 侧等本队列
 * 设备导入的那份栅栏；有 GPU 拷入（GPU 影子）时改由队列工作线程在 CPU 上等 D3D11 的这一点，
 * 拷贝点先于内核这一条就不靠 CL 设备等导入的栅栏；事件查询与用户同步两条路没有 acquire 栅栏。
 * 三个返回码是 Rust 侧比对的那三个数，改了这里要同时改 core/d3d11.rs */
static void
test_acquire_wait(void)
{
   CHECK(RUSTICL_D3D11_ACQUIRE_WAIT_NONE == 0u, "the no acquire wait number changed");
   CHECK(RUSTICL_D3D11_ACQUIRE_WAIT_GPU_FENCE == 1u, "the gpu fence wait number changed");
   CHECK(RUSTICL_D3D11_ACQUIRE_WAIT_CPU == 2u, "the cpu wait number changed");

   /* 没有共享栅栏：事件查询这条路拷入由 drain 排在 CL 一侧之前，用户同步由应用排，都不等栅栏 */
   CHECK(rusticl_d3d11_acquire_wait(false, false) == RUSTICL_D3D11_ACQUIRE_WAIT_NONE,
         "a path without an acquire fence waits");
   CHECK(rusticl_d3d11_acquire_wait(false, true) == RUSTICL_D3D11_ACQUIRE_WAIT_NONE,
         "a path without an acquire fence waits with gpu copies");

   /* 零拷贝：没有实现插入的拷贝，等导入的那份栅栏，不阻塞 CPU */
   CHECK(rusticl_d3d11_acquire_wait(true, false) == RUSTICL_D3D11_ACQUIRE_WAIT_GPU_FENCE,
         "an acquire without gpu copies does not wait on the imported fence");

   /* GPU 影子：拷入排在 Signal 之前，等到这一点就是拷贝做完，内核的写不会落在拷贝之前 */
   CHECK(rusticl_d3d11_acquire_wait(true, true) == RUSTICL_D3D11_ACQUIRE_WAIT_CPU,
         "an acquire with a gpu copy does not wait on the CPU for the D3D11 fence point");
}

/* 栅栏的点：第一次 acquire 用 1（0 不能用来等），一路加一；到 UINT64_MAX 前一格就拒绝。
 * 序列按一次完整的 acquire/release 轮流走：1 acquire、2 release、3 acquire、4 release */
static void
test_point(void)
{
   static const uint64_t sequence[] = {1, 2, 3, 4};
   uint64_t current = 0;
   uint64_t next = 0;

   for (unsigned i = 0; i < sizeof(sequence) / sizeof(sequence[0]); i++) {
      CHECK(rusticl_d3d11_next_point(current, &next) == NULL,
            "point %u rejected", i);
      CHECK(next == sequence[i], "point %u is %llu, expected %llu", i,
            (unsigned long long)next, (unsigned long long)sequence[i]);
      current = next;
   }

   /* 顶：UINT64_MAX 是 TDR 饱和值，UINT64_MAX - 1 再走一格就到它，所以两格都拒绝 */
   next = 0;
   CHECK(rusticl_d3d11_next_point(UINT64_MAX - 1, &next) != NULL,
         "UINT64_MAX - 1 gave a point");
   CHECK(next == 0, "rejected point wrote the output");
   CHECK(rusticl_d3d11_next_point(UINT64_MAX, &next) != NULL,
         "UINT64_MAX gave a point");

   /* 出参为空时拒绝，不要写空指针 */
   CHECK(rusticl_d3d11_next_point(0, NULL) != NULL, "NULL out pointer accepted");

   /* 顶下面一格仍可用：UINT64_MAX - 2 走一格得 UINT64_MAX - 1 */
   CHECK(rusticl_d3d11_next_point(UINT64_MAX - 2, &next) == NULL,
         "UINT64_MAX - 2 rejected");
   CHECK(next == UINT64_MAX - 1, "UINT64_MAX - 2 gave %llu",
         (unsigned long long)next);
}

/* acquire 与 release 的记账：d3d11、acquired、duplicate、acquire 四个布尔全输入一遍，
 * 共 16 种，逐个对照该过还是该拒 */
static void
test_state(void)
{
   for (unsigned bits = 0; bits < 16; bits++) {
      const bool d3d11 = (bits & 1u) != 0;
      const bool acquired = (bits & 2u) != 0;
      const bool duplicate = (bits & 4u) != 0;
      const bool acquire = (bits & 8u) != 0;
      const char *reason =
         rusticl_d3d11_check_state(d3d11, acquired, duplicate, acquire);
      const bool expect_reject = !d3d11 || (acquire ? (acquired || duplicate)
                                                   : (!acquired || duplicate));

      CHECK((reason != NULL) == expect_reject, "state %u (%d %d %d %d) is wrong",
            bits, d3d11, acquired, duplicate, acquire);
   }

   /* 四种拒绝的原因互不相同，日志里分得出是哪一种 */
   const char *reasons[] = {
      rusticl_d3d11_check_state(false, false, false, true),
      rusticl_d3d11_check_state(true, true, false, true),
      rusticl_d3d11_check_state(true, false, true, true),
      rusticl_d3d11_check_state(true, false, false, false),
      rusticl_d3d11_check_state(true, true, true, false),
   };
   const unsigned n = (unsigned)(sizeof(reasons) / sizeof(reasons[0]));

   for (unsigned i = 0; i < n; i++) {
      CHECK(reasons[i] != NULL, "reason %u is NULL", i);
      for (const char *c = reasons[i]; c != NULL && *c != '\0'; c++)
         CHECK((unsigned char)*c < 0x80u, "reason %u is not ASCII", i);
      for (unsigned j = 0; j < i; j++)
         CHECK(reasons[i] != NULL && reasons[j] != NULL &&
                  strcmp(reasons[i], reasons[j]) != 0,
               "reasons %u and %u are the same text", i, j);
   }

   /* 通过时是 NULL：已 acquire 的对象可以 release，acquire 过的对象重复 acquire 不行 */
   CHECK(rusticl_d3d11_check_state(true, true, false, false) == NULL,
         "acquired object refused release");
   CHECK(rusticl_d3d11_check_state(true, false, false, true) == NULL,
         "released object refused acquire");
}

/* 内核命令入队时用：只有"是 D3D11 的对象且还没 acquire"这一种要拒，其余三种都通过 */
static void
test_use(void)
{
   CHECK(rusticl_d3d11_check_use(true, false) != NULL,
         "D3D11 object used before acquire accepted");
   CHECK(rusticl_d3d11_check_use(true, true) == NULL,
         "acquired D3D11 object refused");
   CHECK(rusticl_d3d11_check_use(false, false) == NULL,
         "ordinary object without acquire refused");
   CHECK(rusticl_d3d11_check_use(false, true) == NULL,
         "ordinary acquired object refused");

   const char *reason = rusticl_d3d11_check_use(true, false);
   for (const char *c = reason; c != NULL && *c != '\0'; c++)
      CHECK((unsigned char)*c < 0x80u, "use reason is not ASCII");
}

/* 入口在应用线程上等什么、拷回这一步要不要做（已知缺陷 A6.10 的修法，纯判定在
 * rusticl_d3d_wait.h）。等待表不参与判定：等待表里有没有应用之后才置位的用户事件，结果都
 * 一样，入口才不会自己等自己 */
static void
test_entry_wait(void)
{
   /* 路编号与等待目标的取值：Rust 侧那几份常量要跟这里对上（core/d3d11.rs、core/d3d10.rs、
    * core/dx9.rs 的 WAIT_PATH_*，api/memory.rs 的 ENTRY_WAIT_PRIOR_WORK） */
   CHECK(RUSTICL_D3D_PATH_USER_SYNC == 0u, "the user sync path number changed");
   CHECK(RUSTICL_D3D_PATH_SHARED_FENCE == 1u, "the shared fence path number changed");
   CHECK(RUSTICL_D3D_PATH_EVENT_QUERY == 2u, "the event query path number changed");
   CHECK(RUSTICL_D3D_ENTRY_WAIT_NONE == 0u, "the do not wait number changed");
   CHECK(RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK == 1u, "the wait for the prior work number changed");

   /* 共享栅栏、D3D11 一侧已排好 Wait、没有要拷回的对象：立即返回 */
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_SHARED_FENCE, false, true, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_NONE,
         "an ordered release with nothing to copy back waits");

   /* 等待表里有未置位的用户事件：照样立即返回，应用才能在入口返回之后置位它 */
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_SHARED_FENCE, false, true, 1) ==
            RUSTICL_D3D_ENTRY_WAIT_NONE,
         "one pending user event in the wait list makes the entry wait");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_SHARED_FENCE, false, true, 3) ==
            RUSTICL_D3D_ENTRY_WAIT_NONE,
         "three pending user events in the wait list make the entry wait");

   /* 有要拷回的对象：等本队列此前提交的工作（读回那条内部命令跑完），否则主机缓冲里不是 CL
    * 写的内容 */
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_SHARED_FENCE, true, true, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "a copy back does not wait for the prior work");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_SHARED_FENCE, true, true, 2) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "a copy back with pending user events in the wait list does not wait for the prior work");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_EVENT_QUERY, true, false, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "a copy back on the event query path does not wait for the prior work");

   /* 没有 GPU 保序：事件查询这条路、取不到 release 栅栏、D3D11 不收 Wait。此后应用发出的
    * D3D11 命令要排在 CL 做完之后，靠的就是入口等这一次 */
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_EVENT_QUERY, false, false, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "the event query path does not wait for the prior work");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_SHARED_FENCE, false, false, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "a release without a D3D11 wait does not wait for the prior work");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_EVENT_QUERY, false, false, 1) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "a pending user event in the wait list skips the prior work on the event query path");

   /* 用户同步：应用自己排它自己的 D3D11 命令，入口不等 */
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_USER_SYNC, false, false, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_NONE,
         "a user sync context waits for the prior work");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_USER_SYNC, false, true, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_NONE,
         "a user sync context with a D3D11 wait waits for the prior work");

   /* 拷回这一步：读回跑过、且对象要拷回时才拷回 */
   CHECK(rusticl_d3d_copy_back(true, true), "a read back that ran is not copied back");
   CHECK(!rusticl_d3d_copy_back(true, false), "a read back that did not run is copied back");
   CHECK(!rusticl_d3d_copy_back(false, true), "an object that does not copy back is copied back");
   CHECK(!rusticl_d3d_copy_back(false, false), "nothing to copy back is copied back");

   /* 不等等待表时写进日志的原因 */
   CHECK(strstr(rusticl_d3d_wait_list_skip_reason(), "does not wait for it") != NULL,
         "skip reason text changed");
}

/* 拷回这一步的输入：CL 的内容什么时候已经可以交给 D3D 一侧（rusticl_d3d11.h 的
 * rusticl_d3d11_cl_content_ready）。把 GPU 影子也按"主机读回跑过"判时，影子没有主机读回、标志
 * 永远不置，release 的拷回整条不排，D3D11 一侧读回的是 acquire 之前的内容（开发板上
 * d3d11shadow/d3d11waitlist 两项的 verdict=acquire-order 就是这一条） */
static void
test_cl_content_ready(void)
{
   /* 路编号与选路用的是同一组，C 侧单测 test_route 已经逐个对照过，这里只核对本判定认的那三个 */
   CHECK(RUSTICL_D3D11_ROUTE_GPU_SHADOW == 2u, "the gpu shadow route number changed");
   CHECK(RUSTICL_D3D11_ROUTE_CPU_STAGING == 3u, "the cpu staging route number changed");

   /* GPU 影子：没有主机读回（read_back_ran 恒为假），入口等过此前提交的工作就拷回 */
   CHECK(rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_GPU_SHADOW, false, true),
         "a gpu shadow whose prior work finished is not copied back");
   CHECK(!rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_GPU_SHADOW, false, false),
         "a gpu shadow whose prior work did not finish is copied back");
   /* 影子的判定不看主机读回：这条路根本没有读回这一笔，按它判会把拷回永远关掉 */
   CHECK(!rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_GPU_SHADOW, true, false),
         "the gpu shadow route follows the host read back");

   /* CPU 暂存：主机缓冲里才是 CL 写的内容，读回跑过才拷回（此前的工作做完没做完不单独判，
    * 读回跑过就说明它做完了） */
   CHECK(rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_CPU_STAGING, true, true),
         "a cpu staging copy whose read back ran is not copied back");
   CHECK(rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_CPU_STAGING, true, false),
         "a cpu staging copy whose read back ran is not copied back");
   CHECK(!rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_CPU_STAGING, false, true),
         "a cpu staging copy whose read back did not run is copied back");

   /* 零拷贝没有影子、不走这一条；万一传进来，按 CPU 暂存的规则（没有读回就不拷回） */
   CHECK(!rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_ZERO_COPY, false, true),
         "the zero copy route is copied back without a read back");

   /* 与 rusticl_d3d_wait.h 的判据合成：开发板 d3d11shadow 的那一次 release（CL_MEM_READ_WRITE
    * 的影子、入口等过此前的工作、没有主机读回）要拷回 */
   CHECK(rusticl_d3d_copy_back(
            true, rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_GPU_SHADOW, false, true)),
         "the gpu shadow release on the board does not copy back");
   /* 此前的工作没做完（依赖失败）时不拷回，D3D11 的资源保持 acquire 之前的内容 */
   CHECK(!rusticl_d3d_copy_back(
            true, rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_GPU_SHADOW, false, false)),
         "a failed prior work still copies the gpu shadow back");
   /* CL_MEM_READ_ONLY 的影子不拷回 */
   CHECK(!rusticl_d3d_copy_back(
            false, rusticl_d3d11_cl_content_ready(RUSTICL_D3D11_ROUTE_GPU_SHADOW, false, true)),
         "a read only gpu shadow is copied back");
}

int
main(void)
{
   test_constants();
   test_source();
   test_device_set();
   test_object();
   test_luid();
   test_context_luid();
   test_resource_constants();
   test_dimension();
   test_usage_samples();
   test_format_table();
   test_subresource();
   test_route();
   test_decode_subresource();
   test_repack();
   test_sync_path();
   test_acquire_wait();
   test_point();
   test_state();
   test_use();
   test_reason_text();
   test_entry_wait();
   test_cl_content_ready();

   if (failures != 0) {
      printf("rusticl_d3d11: %d failure(s)\n", failures);
      return 1;
   }

   printf("rusticl_d3d11: all checks passed\n");
   return 0;
}
