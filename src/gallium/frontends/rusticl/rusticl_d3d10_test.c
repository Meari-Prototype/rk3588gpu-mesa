/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D10 互操作的参数判定、LUID 字节序与 COM 取 LUID 的主机单测。
 *
 * 判定函数只依赖标准头，这里直接传入：
 *   - 常量：cl_d3d10.h 的设备源、设备集与两个上下文键逐个对照本头的副本，并核对它们与
 *     D3D11 的同名项不相等（抄错一个值就会把 D3D11 的调用当成 D3D10）。
 *   - 设备源与设备集：SDK 头里的每一种取值都输入一遍，另加表外的取值。
 *   - LUID：全 0、开发板实测的 00000000:0000ac59、另一次启动的 00000000:0000abc4、
 *     高 32 位不同的值与没有 LUID 的 OpenCL 设备。
 *   - 上下文属性：D3D10 与 D3D11 同时指定、D3D10 与非空的 GL 上下文同时指定、只有 D3D10
 *     与 D3D10 为 NULL 四种组合。
 *   - 资源：D3D10_RESOURCE_DIMENSION 的每个取值、D3D10_RESOURCE_MISC_FLAG 的每一位、
 *     D3D10_USAGE_IMMUTABLE、全局共享句柄的三种取值、纹理形状与子资源号。
 *   - 记账：四个布尔全输入一遍（16 种），两种同步路径与四个 D3D10 错误码对照。
 *
 * COM 一支在本机的 WARP D3D10 设备上运行：设备经 QueryInterface(IID_IDXGIDevice) 与
 * GetAdapter 取到的 LUID，要与直接以适配器为源（GetDesc）取到的相同；按共享标志建的纹理
 * 要取得非 0 的全局共享句柄，非共享的纹理取不到；事件查询在空设备上轮询到完成（本机实测
 * 第一次 GetData 回 S_FALSE、第二次回 S_OK）。建不成 WARP 设备、或这台 WARP 无法创建共享
 * 资源时写一行 SKIP 与原因，其余各项照判。
 *
 * 开发板实测的 LUID 取自 rk3588gpu-win/docs/compute/opencl-features/extensions/README.md 第 53 行；
 * 另一次启动的 00000000:0000abc4 取自 rk3588gpu-win/docs/compute/opencl-features/extensions/README.md 第 58 行。
 * 文档：CMP-FEAT-DX9
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 本文件里的 IID 用 initguid.h 定义。rusticl_d3d10.c 与 rusticl_d3d11.c 也这样定义，定义
 * 带 DECLSPEC_SELECTANY，链接时只留一份。initguid.h 要在所有带 DEFINE_GUID 的头之前包含，
 * 否则 dxgi.h 的 IID 只声明不定义，链接期报未定义 */
#include <initguid.h>

/* 只在单测里引 CL 头，用来核对纯函数里的常量；判定函数本身不带它们。
 * 不写 CL_TARGET_OPENCL_VERSION 时 cl_version.h 发一条 #pragma message 警告。 */
#define CL_TARGET_OPENCL_VERSION 300
#include "CL/cl.h"
#include "CL/cl_ext.h"

#ifdef _WIN32
#include "CL/cl_d3d11.h"
#include "CL/cl_d3d10.h"
#include <d3d10.h>
#include <d3d10_1.h>
#include <dxgi.h>
#endif

#include "rusticl_d3d10.h"
#include "rusticl_d3d11.h"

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
   CHECK(RUSTICL_D3D10_SOURCE_DEVICE == (uint32_t)CL_D3D10_DEVICE_KHR,
         "device source %#x != cl_d3d10.h 的 %#x", RUSTICL_D3D10_SOURCE_DEVICE,
         (uint32_t)CL_D3D10_DEVICE_KHR);
   CHECK(RUSTICL_D3D10_SOURCE_DXGI_ADAPTER ==
            (uint32_t)CL_D3D10_DXGI_ADAPTER_KHR,
         "adapter source %#x != cl_d3d10.h 的 %#x",
         RUSTICL_D3D10_SOURCE_DXGI_ADAPTER,
         (uint32_t)CL_D3D10_DXGI_ADAPTER_KHR);
   CHECK(RUSTICL_D3D10_SET_PREFERRED ==
            (uint32_t)CL_PREFERRED_DEVICES_FOR_D3D10_KHR,
         "preferred set %#x != cl_d3d10.h 的 %#x", RUSTICL_D3D10_SET_PREFERRED,
         (uint32_t)CL_PREFERRED_DEVICES_FOR_D3D10_KHR);
   CHECK(RUSTICL_D3D10_SET_ALL == (uint32_t)CL_ALL_DEVICES_FOR_D3D10_KHR,
         "all set %#x != cl_d3d10.h 的 %#x", RUSTICL_D3D10_SET_ALL,
         (uint32_t)CL_ALL_DEVICES_FOR_D3D10_KHR);
   CHECK(RUSTICL_D3D10_CONTEXT_DEVICE == (uint32_t)CL_CONTEXT_D3D10_DEVICE_KHR,
         "context device key %#x != cl_d3d10.h 的 %#x",
         RUSTICL_D3D10_CONTEXT_DEVICE, (uint32_t)CL_CONTEXT_D3D10_DEVICE_KHR);
   CHECK(RUSTICL_D3D10_CONTEXT_PREFER_SHARED ==
            (uint32_t)CL_CONTEXT_D3D10_PREFER_SHARED_RESOURCES_KHR,
         "context shared key %#x != cl_d3d10.h 的 %#x",
         RUSTICL_D3D10_CONTEXT_PREFER_SHARED,
         (uint32_t)CL_CONTEXT_D3D10_PREFER_SHARED_RESOURCES_KHR);

   /* D3D10 与 D3D11 的取值都不同：同值时会把 D3D11 的调用当成 D3D10 */
   CHECK((uint32_t)CL_D3D10_DEVICE_KHR != (uint32_t)CL_D3D11_DEVICE_KHR,
         "D3D10 and D3D11 device sources have the same value");
   CHECK((uint32_t)CL_D3D10_DXGI_ADAPTER_KHR !=
            (uint32_t)CL_D3D11_DXGI_ADAPTER_KHR,
         "D3D10 and D3D11 adapter sources have the same value");
   CHECK((uint32_t)CL_CONTEXT_D3D10_DEVICE_KHR !=
            (uint32_t)CL_CONTEXT_D3D11_DEVICE_KHR,
         "D3D10 and D3D11 context device keys have the same value");
#endif
}

/* 设备源：cl_d3d10.h 只有两项，D3D11 的两个源与表外的取值一律拒绝 */
static void
test_source(void)
{
   CHECK(rusticl_d3d10_check_source(RUSTICL_D3D10_SOURCE_DEVICE) == NULL,
         "CL_D3D10_DEVICE_KHR rejected");
   CHECK(rusticl_d3d10_check_source(RUSTICL_D3D10_SOURCE_DXGI_ADAPTER) == NULL,
         "CL_D3D10_DXGI_ADAPTER_KHR rejected");

   /* 表外的取值：0、D3D11 的两个源、两个设备集、两个上下文键与 0xffffffff */
   static const uint32_t bad[] = {0,        1,        0x4012u,   0x4013u,
                                  0x4014u,  0x4019u,  0x401au,   0x401bu,
                                  0x402cu,  0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(rusticl_d3d10_check_source(bad[i]) != NULL,
            "source %#x accepted", bad[i]);
}

/* 设备集：cl_d3d10.h 只有两项，两种都通过，D3D11 的设备集与表外拒绝 */
static void
test_device_set(void)
{
   CHECK(rusticl_d3d10_check_device_set(RUSTICL_D3D10_SET_PREFERRED) == NULL,
         "CL_PREFERRED_DEVICES_FOR_D3D10_KHR rejected");
   CHECK(rusticl_d3d10_check_device_set(RUSTICL_D3D10_SET_ALL) == NULL,
         "CL_ALL_DEVICES_FOR_D3D10_KHR rejected");

   static const uint32_t bad[] = {0,        1,        0x4010u,   0x4011u,
                                  0x4014u,  0x401bu,  0x401cu,   0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(rusticl_d3d10_check_device_set(bad[i]) != NULL, "set %#x accepted",
            bad[i]);
}

/* 设备对象：空的 D3D10 设备取不到 LUID */
static void
test_object(void)
{
   CHECK(rusticl_d3d10_check_object(0) != NULL, "null object accepted");
   /* 一个非 0 的指针值就够：判定只看空与不空 */
   CHECK(rusticl_d3d10_check_object((uint64_t)(uintptr_t)&failures) == NULL,
         "non-null object rejected");
}

/* LUID：全 0 拒绝，其余通过；8 字节按 panfrost_luid_fill 的顺序写 */
static void
test_luid(void)
{
   uint8_t luid[RUSTICL_D3D10_LUID_SIZE];

   CHECK(rusticl_d3d10_check_luid(0, 0) != NULL, "all zero LUID accepted");
   /* 开发板实测的 LUID 00000000:0000ac59 */
   CHECK(rusticl_d3d10_check_luid(0x0000ac59u, 0) == NULL, "board LUID rejected");
   /* 只有高 32 位非 0 也是有效 LUID */
   CHECK(rusticl_d3d10_check_luid(0, 1) == NULL,
         "high part only LUID rejected");

   /* 开发板实测的 8 字节：59 ac 00 00 00 00 00 00 */
   rusticl_d3d10_luid_store(0x0000ac59u, 0, luid);
   static const uint8_t ac59[RUSTICL_D3D10_LUID_SIZE] = {
      0x59, 0xac, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(luid, ac59, sizeof(luid)) == 0, "LUID 0000ac59 bytes differ");

   /* 高 32 位非 0：落进第 4~7 字节，低 32 位仍在第 0~3 字节 */
   rusticl_d3d10_luid_store(0x0000ac59u, 0x00000001u, luid);
   static const uint8_t high_part[RUSTICL_D3D10_LUID_SIZE] = {
      0x59, 0xac, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   };
   CHECK(memcmp(luid, high_part, sizeof(luid)) == 0,
         "LUID high part bytes differ");

   /* 同一个输入取两次得到同一个 8 字节 */
   uint8_t again[RUSTICL_D3D10_LUID_SIZE];
   rusticl_d3d10_luid_store(0x0000ac59u, 0x00000001u, again);
   CHECK(memcmp(luid, again, sizeof(luid)) == 0, "LUID store is not stable");
}

/* clCreateContext 的 D3D10 设备与 OpenCL 设备是否在同一个适配器上：开发板实测的
 * 00000000:0000ac59 与它本身、与另一次启动的 00000000:0000abc4 互相比。同一 LUID 通过；
 * 不同启动的适配器号不同，拒绝；OpenCL 设备不报 LUID（电脑上的 llvmpipe）时不论 D3D10
 * 设备在哪都拒绝，两种拒绝的原因不同 */
static void
test_context_luid(void)
{
   uint8_t board[RUSTICL_D3D10_LUID_SIZE];
   uint8_t other_boot[RUSTICL_D3D10_LUID_SIZE];
   uint8_t high_plus_one[RUSTICL_D3D10_LUID_SIZE];

   rusticl_d3d10_luid_store(0x0000ac59u, 0, board);
   rusticl_d3d10_luid_store(0x0000abc4u, 0, other_boot);
   rusticl_d3d10_luid_store(0x0000ac59u, 1, high_plus_one);

   CHECK(rusticl_d3d10_check_context_luid(board, true, board) == NULL,
         "D3D10 device on the OpenCL device adapter rejected");

   const char *differ =
      rusticl_d3d10_check_context_luid(other_boot, true, board);
   CHECK(differ != NULL, "D3D10 device whose LUID comes from another boot accepted");
   CHECK(rusticl_d3d10_check_context_luid(high_plus_one, true, board) != NULL,
         "D3D10 device whose LUID differs in the high part accepted");

   const char *none = rusticl_d3d10_check_context_luid(board, false, NULL);
   CHECK(none != NULL, "OpenCL device without a LUID accepted");
   CHECK(differ != NULL && none != NULL && strcmp(differ, none) != 0,
         "the two context LUID reasons are the same text");
   for (const char *c = none; c != NULL && *c != '\0'; c++)
      CHECK((unsigned char)*c < 0x80u, "context LUID reason is not ASCII");
}

/* 上下文属性的互斥：四个组合逐个输入。同时带 D3D10 与 D3D11、或同时带 D3D10 与非空的 GL
 * 上下文时拒绝；只有 D3D10 与 D3D10 为 NULL 时通过（后者等于没指定） */
static void
test_context_interop(void)
{
   const char *both_d3d = rusticl_d3d10_check_context_interop(0x1000, 0x2000, 0);
   const char *with_gl = rusticl_d3d10_check_context_interop(0x1000, 0, 0x3000);
   const char *all_three =
      rusticl_d3d10_check_context_interop(0x1000, 0x2000, 0x3000);

   CHECK(both_d3d != NULL, "D3D10 with D3D11 accepted");
   CHECK(with_gl != NULL, "D3D10 with a non-null GL context accepted");
   CHECK(all_three != NULL, "D3D10 with D3D11 and a GL context accepted");
   CHECK(strcmp(both_d3d, with_gl) != 0,
         "the D3D11 and GL conflict reasons are the same text");

   CHECK(rusticl_d3d10_check_context_interop(0x1000, 0, 0) == NULL,
         "D3D10 alone rejected");
   CHECK(rusticl_d3d10_check_context_interop(0, 0, 0) == NULL,
         "D3D10 NULL with nothing else rejected");
   CHECK(rusticl_d3d10_check_context_interop(0, 0x2000, 0) == NULL,
         "D3D10 NULL with D3D11 rejected");

   for (const char *c = both_d3d; c != NULL && *c != '\0'; c++)
      CHECK((unsigned char)*c < 0x80u, "interop reason is not ASCII");
   for (const char *c = with_gl; c != NULL && *c != '\0'; c++)
      CHECK((unsigned char)*c < 0x80u, "GL interop reason is not ASCII");
}

/* 资源的一组长量：D3D10 的维度、MiscFlags 与用途抄自 SDK，四个错误码照 cl_d3d10.h。两边不
 * 一致说明本头抄错了。0x8 在 D3D10 里没有名字（D3D10 只有 0x1、0x2、0x4、0x10、0x20 五位），
 * 单测照样输入一遍，判定必须拒绝 */
static void
test_resource_constants(void)
{
#ifdef _WIN32
   CHECK(RUSTICL_D3D10_DIMENSION_UNKNOWN == (uint32_t)D3D10_RESOURCE_DIMENSION_UNKNOWN,
         "dimension unknown %#x", RUSTICL_D3D10_DIMENSION_UNKNOWN);
   CHECK(RUSTICL_D3D10_DIMENSION_BUFFER == (uint32_t)D3D10_RESOURCE_DIMENSION_BUFFER,
         "dimension buffer %#x", RUSTICL_D3D10_DIMENSION_BUFFER);
   CHECK(RUSTICL_D3D10_DIMENSION_TEXTURE1D == (uint32_t)D3D10_RESOURCE_DIMENSION_TEXTURE1D,
         "dimension 1d %#x", RUSTICL_D3D10_DIMENSION_TEXTURE1D);
   CHECK(RUSTICL_D3D10_DIMENSION_TEXTURE2D == (uint32_t)D3D10_RESOURCE_DIMENSION_TEXTURE2D,
         "dimension 2d %#x", RUSTICL_D3D10_DIMENSION_TEXTURE2D);
   CHECK(RUSTICL_D3D10_DIMENSION_TEXTURE3D == (uint32_t)D3D10_RESOURCE_DIMENSION_TEXTURE3D,
         "dimension 3d %#x", RUSTICL_D3D10_DIMENSION_TEXTURE3D);

   CHECK(RUSTICL_D3D10_USAGE_IMMUTABLE == (uint32_t)D3D10_USAGE_IMMUTABLE,
         "usage immutable %#x", RUSTICL_D3D10_USAGE_IMMUTABLE);

   /* D3D10 的键控互斥是 0x10：与 D3D11 的 0x100 不同，不能按原样写 */
   CHECK(RUSTICL_D3D10_MISC_SHARED == (uint32_t)D3D10_RESOURCE_MISC_SHARED,
         "misc shared %#x", RUSTICL_D3D10_MISC_SHARED);
   CHECK(RUSTICL_D3D10_MISC_TEXTURECUBE == (uint32_t)D3D10_RESOURCE_MISC_TEXTURECUBE,
         "misc texture cube %#x", RUSTICL_D3D10_MISC_TEXTURECUBE);
   CHECK(RUSTICL_D3D10_MISC_SHARED_KEYEDMUTEX ==
            (uint32_t)D3D10_RESOURCE_MISC_SHARED_KEYEDMUTEX,
         "misc keyed mutex %#x", RUSTICL_D3D10_MISC_SHARED_KEYEDMUTEX);
   CHECK(RUSTICL_D3D10_MISC_GDI_COMPATIBLE == (uint32_t)D3D10_RESOURCE_MISC_GDI_COMPATIBLE,
         "misc gdi compatible %#x", RUSTICL_D3D10_MISC_GDI_COMPATIBLE);

   /* 四个专用错误码：D3D10 与 D3D11 的各四个都不同，不能互相顶替 */
   CHECK((cl_int)CL_INVALID_D3D10_DEVICE_KHR == -1002, "invalid device code");
   CHECK((cl_int)CL_INVALID_D3D10_RESOURCE_KHR == -1003, "invalid resource code");
   CHECK((cl_int)CL_D3D10_RESOURCE_ALREADY_ACQUIRED_KHR == -1004,
         "already acquired code");
   CHECK((cl_int)CL_D3D10_RESOURCE_NOT_ACQUIRED_KHR == -1005, "not acquired code");
   CHECK((cl_int)CL_INVALID_D3D10_DEVICE_KHR != (cl_int)CL_INVALID_D3D11_DEVICE_KHR,
         "D3D10 and D3D11 device error codes are the same");
   CHECK((cl_int)CL_INVALID_D3D10_RESOURCE_KHR != (cl_int)CL_INVALID_D3D11_RESOURCE_KHR,
         "D3D10 and D3D11 resource error codes are the same");
   CHECK((cl_int)CL_D3D10_RESOURCE_NOT_ACQUIRED_KHR !=
            (cl_int)CL_D3D11_RESOURCE_NOT_ACQUIRED_KHR,
         "D3D10 and D3D11 not acquired error codes are the same");
#endif
}

/* 资源维度：SDK 的五个取值都输入一遍，只有二维纹理通过；另加表外的取值。五条原因互不相同 */
static void
test_dimension(void)
{
   CHECK(rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_TEXTURE2D) == NULL,
         "2D texture rejected");
   CHECK(rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_BUFFER) == NULL,
         "buffer rejected");
   CHECK(rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_TEXTURE3D) == NULL,
         "3D texture rejected");
   CHECK(rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_TEXTURE1D) != NULL,
         "1D texture accepted");
   CHECK(rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_UNKNOWN) != NULL,
         "unknown dimension accepted");

   static const uint32_t bad[] = {5, 0x100, 0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(rusticl_d3d10_check_dimension(bad[i]) != NULL, "dimension %#x accepted",
            bad[i]);

   const char *reasons[] = {
      rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_TEXTURE1D),
      rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_UNKNOWN),
   };
   const unsigned n = (unsigned)(sizeof(reasons) / sizeof(reasons[0]));
   for (unsigned i = 0; i < n; i++) {
      CHECK(reasons[i] != NULL && reasons[i][0] != '\0', "dimension reason %u is empty", i);
      for (const char *c = reasons[i]; c != NULL && *c != '\0'; c++)
         CHECK((unsigned char)*c < 0x80u, "dimension reason %u is not ASCII", i);
      for (unsigned j = 0; j < i; j++)
         CHECK(strcmp(reasons[i], reasons[j]) != 0,
               "dimension reasons %u and %u are the same text", i, j);
   }
}

/* 共享标志：只拒立方体纹理。0、0x2、0x8、0x10、0x20 都收（不支持共享标志的走拷贝式路径），
 * 0x4（立方体）与带立方体位的组合拒 */
static void
test_misc_flags(void)
{
   CHECK(rusticl_d3d10_check_misc_flags(RUSTICL_D3D10_MISC_SHARED) == NULL,
         "MISC_SHARED rejected");
   CHECK(rusticl_d3d10_check_misc_flags(RUSTICL_D3D10_MISC_SHARED_KEYEDMUTEX) == NULL,
         "MISC_SHARED_KEYEDMUTEX rejected");
   CHECK(rusticl_d3d10_check_misc_flags(0x2u | 0x20u) == NULL,
         "MISC_SHARED with GDI compatible rejected");

   CHECK(rusticl_d3d10_check_misc_flags(0) == NULL, "no flag rejected");
   CHECK(rusticl_d3d10_check_misc_flags(0x8u) == NULL, "unnamed bit 0x8 rejected");
   CHECK(rusticl_d3d10_check_misc_flags(RUSTICL_D3D10_MISC_GDI_COMPATIBLE) == NULL,
         "GDI compatible only rejected");
   CHECK(rusticl_d3d10_check_misc_flags(RUSTICL_D3D10_MISC_TEXTURECUBE) != NULL,
         "MISC_TEXTURECUBE accepted");
   /* 立方体位与共享位同时给：仍是立方体纹理，拒绝 */
   CHECK(rusticl_d3d10_check_misc_flags(RUSTICL_D3D10_MISC_SHARED |
                                        RUSTICL_D3D10_MISC_TEXTURECUBE) != NULL,
         "cube texture with MISC_SHARED accepted");

   const char *cube = rusticl_d3d10_check_misc_flags(RUSTICL_D3D10_MISC_TEXTURECUBE);
   CHECK(cube != NULL && strstr(cube, "cube texture") != NULL,
         "cube reason lost its wording");
}

/* 用途：只有 D3D10_USAGE_IMMUTABLE 拒绝；SDK 的另外三种取值（DEFAULT、DYNAMIC、STAGING）
 * 通过。规范在三张错误表里各写一条，三个维度的原因各不相同，这里逐个看 */
static void
test_usage(void)
{
#ifdef _WIN32
   CHECK(RUSTICL_D3D10_USAGE_IMMUTABLE == (uint32_t)D3D10_USAGE_IMMUTABLE,
         "IMMUTABLE %#x != um/d3d10.h 的 %#x", RUSTICL_D3D10_USAGE_IMMUTABLE,
         (uint32_t)D3D10_USAGE_IMMUTABLE);
#endif
   CHECK(rusticl_d3d10_check_usage(RUSTICL_D3D10_DIMENSION_BUFFER,
                                   RUSTICL_D3D10_USAGE_IMMUTABLE) != NULL,
         "IMMUTABLE buffer accepted");
   CHECK(rusticl_d3d10_check_usage(RUSTICL_D3D10_DIMENSION_TEXTURE2D,
                                   RUSTICL_D3D10_USAGE_IMMUTABLE) != NULL,
         "IMMUTABLE 2D texture accepted");
   CHECK(rusticl_d3d10_check_usage(RUSTICL_D3D10_DIMENSION_TEXTURE3D,
                                   RUSTICL_D3D10_USAGE_IMMUTABLE) != NULL,
         "IMMUTABLE 3D texture accepted");
   /* 原因按维度分开：日志里看得出是哪种资源 */
   {
      const char *buffer = rusticl_d3d10_check_usage(
         RUSTICL_D3D10_DIMENSION_BUFFER, RUSTICL_D3D10_USAGE_IMMUTABLE);
      const char *tex2d = rusticl_d3d10_check_usage(
         RUSTICL_D3D10_DIMENSION_TEXTURE2D, RUSTICL_D3D10_USAGE_IMMUTABLE);
      const char *tex3d = rusticl_d3d10_check_usage(
         RUSTICL_D3D10_DIMENSION_TEXTURE3D, RUSTICL_D3D10_USAGE_IMMUTABLE);

      CHECK(strstr(buffer, "the D3D10 buffer") != NULL,
            "buffer reason is \"%s\"", buffer);
      CHECK(strstr(tex2d, "the D3D10 2D texture") != NULL,
            "2D texture reason is \"%s\"", tex2d);
      CHECK(strstr(tex3d, "the D3D10 3D texture") != NULL,
            "3D texture reason is \"%s\"", tex3d);
   }
   {
      const unsigned dims[] = {RUSTICL_D3D10_DIMENSION_BUFFER,
                               RUSTICL_D3D10_DIMENSION_TEXTURE2D,
                               RUSTICL_D3D10_DIMENSION_TEXTURE3D};
      const uint32_t usages[] = {0, 2, 3};

      for (unsigned i = 0; i < sizeof(dims) / sizeof(dims[0]); i++) {
         for (unsigned j = 0; j < sizeof(usages) / sizeof(usages[0]); j++) {
            CHECK(rusticl_d3d10_check_usage(dims[i], usages[j]) == NULL,
                  "dimension %u usage %u rejected", dims[i], usages[j]);
         }
      }
   }
}

/* 全局共享句柄：开发板实测的 0x40000742 收；高 32 位不为 0 的拒；0 拒 */
static void
test_global_handle(void)
{
   /* 开发板实测：D3D 侧交出 0x40000742 */
   CHECK(rusticl_d3d10_check_global_handle(0x40000742u) == NULL,
         "board global handle rejected");
   CHECK(rusticl_d3d10_check_global_handle(0x1u) == NULL, "small handle rejected");
   CHECK(rusticl_d3d10_check_global_handle(0xffffffffu) == NULL,
         "the widest 32-bit handle rejected");

   CHECK(rusticl_d3d10_check_global_handle(0) != NULL, "handle 0 accepted");
   CHECK(rusticl_d3d10_check_global_handle(0x100000000ull) != NULL,
         "handle with the high part set accepted");
   CHECK(rusticl_d3d10_check_global_handle(0x4000074200000000ull) != NULL,
         "board handle with a high part accepted");

   const char *zero = rusticl_d3d10_check_global_handle(0);
   const char *wide = rusticl_d3d10_check_global_handle(0x100000000ull);
   CHECK(zero != NULL && wide != NULL && strcmp(zero, wide) != 0,
         "the zero and too-wide handle reasons are the same text");
}

/* 格式：与 D3D11 共用导入表，七种格式逐个核对换出的通道顺序与通道类型；未定的两类取值
 * （DXGI_FORMAT_UNKNOWN 与 0xffffffff）拒收且不写出参 */
static void
test_format(void)
{
#ifdef _WIN32
   static const struct {
      uint32_t dxgi;
      uint32_t order;
      uint32_t type;
   } expected[] = {
      {DXGI_FORMAT_B8G8R8A8_UNORM, CL_BGRA, CL_UNORM_INT8},
      {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, CL_sBGRA, CL_UNORM_INT8},
      {DXGI_FORMAT_R8G8B8A8_UNORM, CL_RGBA, CL_UNORM_INT8},
      {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, CL_sRGBA, CL_UNORM_INT8},
      {DXGI_FORMAT_R10G10B10A2_UNORM, CL_ABGR, CL_UNORM_INT_2_101010_EXT},
      {DXGI_FORMAT_R16G16B16A16_FLOAT, CL_RGBA, CL_HALF_FLOAT},
      {DXGI_FORMAT_B5G6R5_UNORM, CL_RGB, CL_UNORM_SHORT_565},
   };

   for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
      uint32_t order = 0;
      uint32_t type = 0;
      CHECK(rusticl_d3d10_cl_format(expected[i].dxgi, &order, &type) == NULL,
            "DXGI format %u rejected", expected[i].dxgi);
      CHECK(order == expected[i].order, "DXGI format %u order %#x",
            expected[i].dxgi, order);
      CHECK(type == expected[i].type, "DXGI format %u type %#x",
            expected[i].dxgi, type);
   }

   static const uint32_t bad[] = {DXGI_FORMAT_UNKNOWN, 0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
      uint32_t order = 0;
      uint32_t type = 0;
      CHECK(rusticl_d3d10_cl_format(bad[i], &order, &type) != NULL,
            "DXGI format %u accepted", bad[i]);
      /* 被拒时不写出参 */
      CHECK(order == 0 && type == 0, "rejected format %u wrote its outputs",
            bad[i]);
   }
#endif
}

/* 纹理形状：开发板一张共享纹理是 64×64、单 mip、单 array、无多重采样。多 mip、多层现在收
 * （走拷贝式路径），只拒多重采样 */
static void
test_texture(void)
{
   CHECK(rusticl_d3d10_check_texture(1, 1, 1) == NULL, "board texture shape rejected");
   CHECK(rusticl_d3d10_check_texture(2, 1, 1) == NULL, "two mips rejected");
   CHECK(rusticl_d3d10_check_texture(1, 2, 1) == NULL, "two array layers rejected");

   CHECK(rusticl_d3d10_check_texture(1, 1, 4) != NULL, "4x MSAA accepted");
   CHECK(rusticl_d3d10_check_texture(1, 1, 0) != NULL, "zero samples accepted");

   CHECK(strcmp(rusticl_d3d10_check_texture(1, 1, 4), "texture is multisampled") == 0,
         "MSAA reason text changed");
}


/* 完整链：MipLevels 为 0 时解成最大一边减半到 1 为止的层数，缓冲只有一份 */
static void
test_resolve_mips(void)
{
   struct rusticl_d3d10_resource_info info;

   memset(&info, 0, sizeof(info));
   info.dimension = RUSTICL_D3D10_DIMENSION_TEXTURE2D;
   info.width = 64;
   info.height = 64;
   info.mip_levels = 0;
   info.array_size = 1;
   CHECK(rusticl_d3d10_resolve_mips(&info) == NULL, "64x64 full chain rejected");
   CHECK(info.mip_levels == 7, "64x64 full chain is %u levels, want 7", info.mip_levels);
   CHECK(rusticl_d3d10_check_subresource(6, info.mip_levels, info.array_size) == NULL,
         "last mip of the full chain rejected");
   CHECK(rusticl_d3d10_check_subresource(7, info.mip_levels, info.array_size) != NULL,
         "one past the full chain accepted");

   memset(&info, 0, sizeof(info));
   info.dimension = RUSTICL_D3D10_DIMENSION_TEXTURE2D;
   info.width = 1;
   info.height = 1;
   CHECK(rusticl_d3d10_resolve_mips(&info) == NULL, "1x1 full chain rejected");
   CHECK(info.mip_levels == 1, "1x1 full chain is %u levels, want 1", info.mip_levels);

   memset(&info, 0, sizeof(info));
   info.dimension = RUSTICL_D3D10_DIMENSION_BUFFER;
   info.width = 256;
   CHECK(rusticl_d3d10_resolve_mips(&info) == NULL, "buffer resolve rejected");
   CHECK(info.mip_levels == 1 && info.array_size == 1,
         "buffer resolve wrote %u/%u, want 1/1", info.mip_levels, info.array_size);

   memset(&info, 0, sizeof(info));
   info.dimension = RUSTICL_D3D10_DIMENSION_TEXTURE3D;
   info.width = 4;
   info.height = 4;
   info.depth = 4;
   CHECK(rusticl_d3d10_resolve_mips(&info) == NULL, "4x4x4 resolve rejected");
   CHECK(info.mip_levels == 3, "4x4x4 full chain is %u levels, want 3", info.mip_levels);

   CHECK(rusticl_d3d10_resolve_mips(NULL) != NULL, "NULL description accepted");

   memset(&info, 0, sizeof(info));
   info.dimension = RUSTICL_D3D10_DIMENSION_TEXTURE2D;
   CHECK(rusticl_d3d10_resolve_mips(&info) != NULL, "empty extent accepted");
}

/* 入口与维度：缓冲入口收缓冲，二维与三维各收自己那种，一维没有入口 */
static void
test_dimension_entry(void)
{
   CHECK(RUSTICL_D3D10_ENTRY_BUFFER == 1, "buffer entry code changed");
   CHECK(RUSTICL_D3D10_ENTRY_TEXTURE2D == 2, "2D entry code changed");
   CHECK(RUSTICL_D3D10_ENTRY_TEXTURE3D == 3, "3D entry code changed");

   CHECK(rusticl_d3d10_check_dimension_entry(RUSTICL_D3D10_ENTRY_BUFFER,
                                             RUSTICL_D3D10_DIMENSION_BUFFER) == NULL,
         "buffer entry rejected a buffer");
   CHECK(rusticl_d3d10_check_dimension_entry(RUSTICL_D3D10_ENTRY_TEXTURE2D,
                                             RUSTICL_D3D10_DIMENSION_TEXTURE2D) == NULL,
         "2D entry rejected a 2D texture");
   CHECK(rusticl_d3d10_check_dimension_entry(RUSTICL_D3D10_ENTRY_TEXTURE3D,
                                             RUSTICL_D3D10_DIMENSION_TEXTURE3D) == NULL,
         "3D entry rejected a 3D texture");

   CHECK(rusticl_d3d10_check_dimension_entry(RUSTICL_D3D10_ENTRY_TEXTURE2D,
                                             RUSTICL_D3D10_DIMENSION_BUFFER) != NULL,
         "2D entry accepted a buffer");
   CHECK(rusticl_d3d10_check_dimension_entry(RUSTICL_D3D10_ENTRY_BUFFER,
                                             RUSTICL_D3D10_DIMENSION_TEXTURE2D) != NULL,
         "buffer entry accepted a 2D texture");
   CHECK(rusticl_d3d10_check_dimension_entry(9, RUSTICL_D3D10_DIMENSION_TEXTURE2D) != NULL,
         "an unknown entry accepted a texture");

   /* 三种维度都收，一维没有入口 */
   CHECK(rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_BUFFER) == NULL,
         "buffer dimension rejected");
   CHECK(rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_TEXTURE3D) == NULL,
         "3D dimension rejected");
   CHECK(rusticl_d3d10_check_dimension(RUSTICL_D3D10_DIMENSION_TEXTURE1D) != NULL,
         "1D dimension accepted");
}

/* 选路：什么形状走零拷贝、什么走拷贝式，理由文字与选路同序 */
static void
test_route(void)
{
   CHECK(RUSTICL_D3D10_ROUTE_ZERO_COPY == 1, "zero copy code changed");
   CHECK(RUSTICL_D3D10_ROUTE_CPU_STAGING == 3, "cpu staging code changed");

   /* 单 mip、单层、带共享标志的二维纹理：零拷贝 */
   CHECK(rusticl_d3d10_route(RUSTICL_D3D10_DIMENSION_TEXTURE2D,
                             RUSTICL_D3D10_MISC_SHARED, 1, 1) ==
            RUSTICL_D3D10_ROUTE_ZERO_COPY,
         "shared single layer 2D texture did not take zero copy");
   CHECK(rusticl_d3d10_route(RUSTICL_D3D10_DIMENSION_TEXTURE2D,
                             RUSTICL_D3D10_MISC_SHARED_KEYEDMUTEX, 1, 1) ==
            RUSTICL_D3D10_ROUTE_ZERO_COPY,
         "keyed mutex texture did not take zero copy");

   /* 其余全走拷贝式 */
   CHECK(rusticl_d3d10_route(RUSTICL_D3D10_DIMENSION_TEXTURE2D, 0, 1, 1) ==
            RUSTICL_D3D10_ROUTE_CPU_STAGING,
         "texture without a shared flag did not take cpu staging");
   CHECK(rusticl_d3d10_route(RUSTICL_D3D10_DIMENSION_TEXTURE2D,
                             RUSTICL_D3D10_MISC_SHARED, 4, 1) ==
            RUSTICL_D3D10_ROUTE_CPU_STAGING,
         "multi mip texture did not take cpu staging");
   CHECK(rusticl_d3d10_route(RUSTICL_D3D10_DIMENSION_TEXTURE2D,
                             RUSTICL_D3D10_MISC_SHARED, 1, 6) ==
            RUSTICL_D3D10_ROUTE_CPU_STAGING,
         "multi layer texture did not take cpu staging");
   CHECK(rusticl_d3d10_route(RUSTICL_D3D10_DIMENSION_BUFFER, 0, 1, 1) ==
            RUSTICL_D3D10_ROUTE_CPU_STAGING,
         "buffer did not take cpu staging");
   CHECK(rusticl_d3d10_route(RUSTICL_D3D10_DIMENSION_TEXTURE3D, 0, 1, 1) ==
            RUSTICL_D3D10_ROUTE_CPU_STAGING,
         "3D texture did not take cpu staging");

   /* 立方体纹理仍不收：check_misc_flags 先拒，选路也回 NONE */
   CHECK(rusticl_d3d10_route(RUSTICL_D3D10_DIMENSION_TEXTURE2D,
                             RUSTICL_D3D10_MISC_SHARED |
                                RUSTICL_D3D10_MISC_TEXTURECUBE, 1, 6) ==
            RUSTICL_D3D10_ROUTE_NONE,
         "cube texture got a route");
   CHECK(rusticl_d3d10_check_misc_flags(RUSTICL_D3D10_MISC_TEXTURECUBE) != NULL,
         "cube texture accepted");
   CHECK(strcmp(rusticl_d3d10_check_misc_flags(RUSTICL_D3D10_MISC_TEXTURECUBE),
                "a cube texture is a 2D texture array with six layers, the "
                "extension has no shape for it") == 0,
         "cube reason text changed");

   /* 理由文字：四种拷贝式各一句，零拷贝一句 */
   CHECK(strstr(rusticl_d3d10_route_reason(RUSTICL_D3D10_DIMENSION_TEXTURE2D, 0, 1, 1),
                "neither D3D10_RESOURCE_MISC_SHARED") != NULL,
         "reason for a texture without a shared flag changed");
   CHECK(strstr(rusticl_d3d10_route_reason(RUSTICL_D3D10_DIMENSION_TEXTURE2D,
                                           RUSTICL_D3D10_MISC_SHARED, 4, 1),
                "more than one mip level") != NULL,
         "reason for a multi mip texture changed");
   CHECK(strstr(rusticl_d3d10_route_reason(RUSTICL_D3D10_DIMENSION_BUFFER, 0, 1, 1),
                "buffers are copied") != NULL,
         "reason for a buffer changed");
   CHECK(strstr(rusticl_d3d10_route_reason(RUSTICL_D3D10_DIMENSION_TEXTURE3D, 0, 1, 1),
                "3D") != NULL,
         "reason for a 3D texture changed");
   CHECK(strstr(rusticl_d3d10_route_reason(RUSTICL_D3D10_DIMENSION_TEXTURE2D,
                                           RUSTICL_D3D10_MISC_SHARED, 1, 1),
                "global shared handle") != NULL,
         "reason for zero copy changed");
}

/* 拷贝计划：行字节、行数、层数、总字节与分块。一块最多 RUSTICL_D3D10_COPY_CHUNK_ROWS 行 */
static void
test_copy_plan(void)
{
   struct rusticl_d3d10_copy_plan plan;

   CHECK(RUSTICL_D3D10_COPY_CHUNK_ROWS == 64, "chunk rows changed");

   /* 二维纹理 64x64、每像素 4 字节：一块 64 行就是整张，共一块 */
   CHECK(rusticl_d3d10_copy_plan(RUSTICL_D3D10_DIMENSION_TEXTURE2D, 64, 64, 1, 4,
                                 &plan) == NULL,
         "64x64 plan rejected");
   CHECK(plan.row_bytes == 256, "row bytes %llu, want 256",
         (unsigned long long)plan.row_bytes);
   CHECK(plan.rows == 64 && plan.slices == 1, "rows/slices %u/%u, want 64/1",
         plan.rows, plan.slices);
   CHECK(plan.slice_bytes == 256 * 64, "slice bytes changed");
   CHECK(plan.total_bytes == 256 * 64, "total bytes changed");
   CHECK(plan.chunk_rows == 64, "chunk rows %u, want 64", plan.chunk_rows);
   CHECK(plan.chunks == 1, "chunks %u, want 1", plan.chunks);

   /* 128x64 的 mip 1：64x32，行字节 256，32 行 */
   CHECK(rusticl_d3d10_copy_plan(RUSTICL_D3D10_DIMENSION_TEXTURE2D, 64, 32, 1, 4,
                                 &plan) == NULL,
         "64x32 plan rejected");
   CHECK(plan.row_bytes == 256 && plan.rows == 32, "mip 1 plan changed");

   /* 200 行、行字节 4：按 64 行分块，共 4 块（64+64+64+8） */
   CHECK(rusticl_d3d10_copy_plan(RUSTICL_D3D10_DIMENSION_TEXTURE2D, 4, 200, 1, 1,
                                 &plan) == NULL,
         "200 row plan rejected");
   CHECK(plan.chunk_rows == 64 && plan.chunks == 4, "chunks %u, want 4", plan.chunks);
   CHECK(plan.total_bytes == 800, "total bytes %llu, want 800",
         (unsigned long long)plan.total_bytes);

   /* 三维纹理 4x4x4、每像素 4 字节：4 行、4 层、4 块 */
   CHECK(rusticl_d3d10_copy_plan(RUSTICL_D3D10_DIMENSION_TEXTURE3D, 4, 4, 4, 4,
                                 &plan) == NULL,
         "4x4x4 plan rejected");
   CHECK(plan.rows == 4 && plan.slices == 4, "3D rows/slices changed");
   CHECK(plan.row_bytes == 16 && plan.slice_bytes == 64, "3D pitches changed");
   CHECK(plan.total_bytes == 256 && plan.chunks == 4, "3D total/chunks changed");

   /* 缓冲：一行就是整个字节数，一层一块 */
   CHECK(rusticl_d3d10_copy_plan(RUSTICL_D3D10_DIMENSION_BUFFER, 256, 1, 1, 1,
                                 &plan) == NULL,
         "buffer plan rejected");
   CHECK(plan.row_bytes == 256 && plan.rows == 1 && plan.slices == 1,
         "buffer plan changed");
   CHECK(plan.total_bytes == 256 && plan.chunks == 1, "buffer total/chunks changed");

   /* 拒绝：空输出、每像素 0 字节、空宽、一维纹理 */
   CHECK(rusticl_d3d10_copy_plan(RUSTICL_D3D10_DIMENSION_TEXTURE2D, 64, 64, 1, 4,
                                 NULL) != NULL,
         "NULL plan output accepted");
   CHECK(rusticl_d3d10_copy_plan(RUSTICL_D3D10_DIMENSION_TEXTURE2D, 64, 64, 1, 0,
                                 &plan) != NULL,
         "zero bytes per element accepted");
   CHECK(rusticl_d3d10_copy_plan(RUSTICL_D3D10_DIMENSION_TEXTURE2D, 0, 64, 1, 4,
                                 &plan) != NULL,
         "empty width accepted");
   CHECK(rusticl_d3d10_copy_plan(RUSTICL_D3D10_DIMENSION_TEXTURE1D, 64, 1, 1, 4,
                                 &plan) != NULL,
         "1D texture planned");
}

/* 拷贝式的方向：acquire 一律读进；release 只在不是 CL_MEM_READ_ONLY 时写回，
 * CL_MEM_WRITE_ONLY 也写回（内核可能只写一部分） */
static void
test_copy_direction(void)
{
   /* 与 include/CL/cl.h 的 CL_MEM_READ_ONLY / CL_MEM_WRITE_ONLY / CL_MEM_READ_WRITE 对照 */
   CHECK(RUSTICL_D3D10_MEM_READ_ONLY == 4u, "CL_MEM_READ_ONLY value changed");
   CHECK(rusticl_d3d10_copy_back(0) == true, "flags 0 does not copy back");
   CHECK(rusticl_d3d10_copy_back(1u) == true, "CL_MEM_READ_WRITE does not copy back");
   CHECK(rusticl_d3d10_copy_back(2u) == true, "CL_MEM_WRITE_ONLY does not copy back");
   CHECK(rusticl_d3d10_copy_back(4u) == false, "CL_MEM_READ_ONLY copies back");
   CHECK(rusticl_d3d10_copy_back(4u | 0x10u) == false,
         "CL_MEM_READ_ONLY with CL_MEM_HOST_NO_ACCESS copies back");
   CHECK(rusticl_d3d10_copy_back(1u | 4u) == false, "READ_WRITE with READ_ONLY copies back");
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

   /* 共享栅栏、D3D 一侧已排好 Wait、没有要拷回的对象：立即返回 */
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

   /* 有要拷回的对象：等本队列此前提交的工作（读回那条内部命令跑完） */
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_SHARED_FENCE, true, true, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "a copy back does not wait for the prior work");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_SHARED_FENCE, true, true, 2) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "a copy back with pending user events in the wait list does not wait for the prior work");

   /* 这边的两条路都没有栅栏：没有要拷回的对象时也要等此前的工作，此后应用发出的命令才不会
    * 读到旧内容 */
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_EVENT_QUERY, false, false, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "the event query path does not wait for the prior work");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_EVENT_QUERY, false, false, 1) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "a pending user event in the wait list skips the prior work on the event query path");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_EVENT_QUERY, true, false, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK,
         "a copy back on the event query path does not wait for the prior work");

   /* 用户同步：应用自己排它自己的 D3D 命令，入口不等 */
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_USER_SYNC, false, false, 0) ==
            RUSTICL_D3D_ENTRY_WAIT_NONE,
         "a user sync context waits for the prior work");
   CHECK(rusticl_d3d_entry_wait(RUSTICL_D3D_PATH_USER_SYNC, false, false, 2) ==
            RUSTICL_D3D_ENTRY_WAIT_NONE,
         "a user sync context with pending user events waits for the prior work");

   /* 拷回这一步：读回跑过、且对象要拷回时才拷回 */
   CHECK(rusticl_d3d_copy_back(true, true), "a read back that ran is not copied back");
   CHECK(!rusticl_d3d_copy_back(true, false), "a read back that did not run is copied back");
   CHECK(!rusticl_d3d_copy_back(false, true), "an object that does not copy back is copied back");
   CHECK(!rusticl_d3d_copy_back(false, false), "nothing to copy back is copied back");

   /* 不等等待表时写进日志的原因 */
   CHECK(strstr(rusticl_d3d_wait_list_skip_reason(), "does not wait for it") != NULL,
         "skip reason text changed");
}

/* 子资源号：上限是 mip 层数 x array 层数。共享纹理只有 0；CTS 的 d3d10 misc 用例用 4 mip、
 * 4 层的纹理，子资源号 1 有效、16 出界（那条用例期望的正是 CL_INVALID_VALUE） */
static void
test_subresource(void)
{
   CHECK(rusticl_d3d10_check_subresource(0, 1, 1) == NULL,
         "subresource 0 of 1x1 rejected");
   static const uint32_t bad[] = {1, 2, 0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(rusticl_d3d10_check_subresource(bad[i], 1, 1) != NULL,
            "subresource %u of 1x1 accepted", bad[i]);

   CHECK(rusticl_d3d10_check_subresource(1, 4, 4) == NULL,
         "subresource 1 of 4x4 rejected");
   CHECK(rusticl_d3d10_check_subresource(16, 4, 4) != NULL,
         "subresource 16 of 4x4 accepted");

   /* 三维纹理：调用方给 array 层数 1，子资源就是 mip 层 */
   CHECK(rusticl_d3d10_check_subresource(2, 3, 1) == NULL, "mip 2 of 3 rejected");
   CHECK(rusticl_d3d10_check_subresource(3, 3, 1) != NULL, "mip 3 of 3 accepted");

   /* mip 层数 0（完整链未解出）：上限不明，这里不拒，交给形状检查。
    * array 层数 0 时没有有效下标 */
   CHECK(rusticl_d3d10_check_subresource(7, 0, 1) == NULL,
         "subresource with mip_levels 0 rejected");
   CHECK(rusticl_d3d10_check_subresource(0, 1, 0) != NULL,
         "subresource 0 of 1x0 accepted");
}

/* 选路：CL_CONTEXT_INTEROP_USER_SYNC 的真假两种，两个返回码是 Rust 侧比对的那两个数 */
static void
test_sync_path(void)
{
   CHECK(RUSTICL_D3D10_PATH_USER_SYNC == 1, "user sync path code changed");
   CHECK(RUSTICL_D3D10_PATH_EVENT_QUERY == 3, "event query path code changed");

   CHECK(rusticl_d3d10_sync_path(true) == RUSTICL_D3D10_PATH_USER_SYNC,
         "user sync context did not pick user sync");
   CHECK(rusticl_d3d10_sync_path(false) == RUSTICL_D3D10_PATH_EVENT_QUERY,
         "a context without user sync did not pick the event query path");
}

/* acquire 与 release 的记账：d3d10、acquired、duplicate、acquire 四个布尔全输入一遍，共 16
 * 种，逐个对照该过还是该拒；五种拒绝的原因互不相同 */
static void
test_state(void)
{
   for (unsigned bits = 0; bits < 16; bits++) {
      const bool d3d10 = (bits & 1u) != 0;
      const bool acquired = (bits & 2u) != 0;
      const bool duplicate = (bits & 4u) != 0;
      const bool acquire = (bits & 8u) != 0;
      const char *reason =
         rusticl_d3d10_check_state(d3d10, acquired, duplicate, acquire);
      const bool expect_reject = !d3d10 || (acquire ? (acquired || duplicate)
                                                   : (!acquired || duplicate));

      CHECK((reason != NULL) == expect_reject, "state %u (%d %d %d %d) is wrong",
            bits, d3d10, acquired, duplicate, acquire);
   }

   const char *reasons[] = {
      rusticl_d3d10_check_state(false, false, false, true),
      rusticl_d3d10_check_state(true, true, false, true),
      rusticl_d3d10_check_state(true, false, true, true),
      rusticl_d3d10_check_state(true, false, false, false),
      rusticl_d3d10_check_state(true, true, true, false),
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

   CHECK(rusticl_d3d10_check_state(true, true, false, false) == NULL,
         "acquired object refused release");
   CHECK(rusticl_d3d10_check_state(true, false, false, true) == NULL,
         "released object refused acquire");
}

/* 判定回的文字：四种拒绝各一句，改了一边不改另一边会报出来。D3D10 与 D3D11 的设备源、
 * 设备集两句必须不同，日志里才分得清是哪一种 API 的调用被拒 */
static void
test_reason_text(void)
{
   static const char *reasons[] = {
      "device source is neither CL_D3D10_DEVICE_KHR nor "
      "CL_D3D10_DXGI_ADAPTER_KHR",
      "device set is neither CL_PREFERRED_DEVICES_FOR_D3D10_KHR nor "
      "CL_ALL_DEVICES_FOR_D3D10_KHR",
      "D3D10 device object is NULL",
      "adapter LUID is all zero",
   };
   for (unsigned i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++) {
      CHECK(reasons[i] != NULL && reasons[i][0] != '\0', "reason %u is empty",
            i);
      for (const char *c = reasons[i]; *c != '\0'; c++)
         CHECK((unsigned char)*c < 0x80u, "reason %u is not ASCII", i);
   }

   CHECK(strcmp(rusticl_d3d10_check_source(0), reasons[0]) == 0,
         "source reason text changed");
   CHECK(strcmp(rusticl_d3d10_check_device_set(0), reasons[1]) == 0,
         "device set reason text changed");
   CHECK(strcmp(rusticl_d3d10_check_object(0), reasons[2]) == 0,
         "object reason text changed");
   CHECK(strcmp(rusticl_d3d10_check_luid(0, 0), reasons[3]) == 0,
         "LUID reason text changed");

   /* 与 D3D11 的同名判定分开成两句 */
   CHECK(strcmp(rusticl_d3d10_check_source(0), rusticl_d3d11_check_source(0)) != 0,
         "D3D10 and D3D11 source reasons are the same text");
   CHECK(strcmp(rusticl_d3d10_check_device_set(0),
                rusticl_d3d11_check_device_set(0)) != 0,
         "D3D10 and D3D11 device set reasons are the same text");
   CHECK(strcmp(rusticl_d3d10_check_object(0), rusticl_d3d11_check_object(0)) != 0,
         "D3D10 and D3D11 object reasons are the same text");
}

#ifdef _WIN32
/* 在 WARP 上建一台 D3D10 设备。建不成时写 SKIP 与原因并回 -1 */
static int
warp_create(ID3D10Device1 **device)
{
   HRESULT hr;

   *device = NULL;
   hr = D3D10CreateDevice1(NULL, D3D10_DRIVER_TYPE_WARP, NULL, 0,
                           D3D10_FEATURE_LEVEL_10_0, D3D10_1_SDK_VERSION,
                           device);
   if (FAILED(hr) || *device == NULL) {
      printf("SKIP: D3D10CreateDevice1(WARP) failed hr=0x%08lx, "
             "the COM part is not tested; the pure checks above still ran\n",
             (unsigned long)hr);
      *device = NULL;
      return -1;
   }

   return 0;
}

/* 设备源取 LUID：rusticl_d3d10_adapter_luid 以 CL_D3D10_DEVICE_KHR 为源时经
 * QueryInterface(IID_IDXGIDevice) 与 GetAdapter 问出适配器；以 CL_D3D10_DXGI_ADAPTER_KHR
 * 为源时直接 GetDesc。两者要与 GetDesc 的 AdapterLuid 相同。IID 写错时 QueryInterface 回
 * E_NOINTERFACE，设备源恒失败。
 *
 * 交给实现的是 ID3D10Device 指针（上下文属性 CL_CONTEXT_D3D10_DEVICE_KHR 的类型），
 * 应用交来的可能是 ID3D10Device1，两者是同一个 COM 对象 */
static void
test_warp_luid(ID3D10Device1 *device1)
{
   ID3D10Device *device = (ID3D10Device *)device1;
   IDXGIDevice *dxgi_device = NULL;
   IDXGIAdapter *adapter = NULL;
   DXGI_ADAPTER_DESC desc;
   uint8_t from_device[RUSTICL_D3D10_LUID_SIZE];
   uint8_t from_adapter[RUSTICL_D3D10_LUID_SIZE];
   uint8_t expected[RUSTICL_D3D10_LUID_SIZE];
   const char *reason;
   HRESULT hr;

   /* 先走一次持有与放开：这两个入口是 Rust 侧 D3D10DeviceRef 用的，引用计数错时
    * 设备会被提前销毁，后面的调用就失败 */
   rusticl_d3d10_retain_object(device);
   rusticl_d3d10_release_object(device);

   hr = device->lpVtbl->QueryInterface(device, &IID_IDXGIDevice,
                                       (void **)&dxgi_device);
   CHECK(SUCCEEDED(hr) && dxgi_device != NULL,
         "ID3D10Device::QueryInterface(IDXGIDevice) hr=0x%08lx",
         (unsigned long)hr);
   if (FAILED(hr) || dxgi_device == NULL)
      return;

   hr = dxgi_device->lpVtbl->GetAdapter(dxgi_device, &adapter);
   dxgi_device->lpVtbl->Release(dxgi_device);
   CHECK(SUCCEEDED(hr) && adapter != NULL, "IDXGIDevice::GetAdapter hr=0x%08lx",
         (unsigned long)hr);
   if (FAILED(hr) || adapter == NULL)
      return;

   memset(&desc, 0, sizeof(desc));
   hr = adapter->lpVtbl->GetDesc(adapter, &desc);
   CHECK(SUCCEEDED(hr), "IDXGIAdapter::GetDesc hr=0x%08lx", (unsigned long)hr);
   if (FAILED(hr)) {
      adapter->lpVtbl->Release(adapter);
      return;
   }

   printf("WARP D3D10 adapter LUID %08lx:%08lx\n",
          (unsigned long)desc.AdapterLuid.HighPart,
          (unsigned long)desc.AdapterLuid.LowPart);

   rusticl_d3d10_luid_store((uint32_t)desc.AdapterLuid.LowPart,
                            (uint32_t)desc.AdapterLuid.HighPart, expected);

   memset(from_device, 0xcc, sizeof(from_device));
   memset(from_adapter, 0xcc, sizeof(from_adapter));

   reason =
      rusticl_d3d10_adapter_luid(RUSTICL_D3D10_SOURCE_DEVICE, device, from_device);
   CHECK(reason == NULL,
         "rusticl_d3d10_adapter_luid(CL_D3D10_DEVICE_KHR, WARP) failed: %s",
         reason != NULL ? reason : "");
   CHECK(reason == NULL && memcmp(from_device, expected, sizeof(expected)) == 0,
         "LUID from the device source differs from IDXGIAdapter::GetDesc");

   reason = rusticl_d3d10_adapter_luid(RUSTICL_D3D10_SOURCE_DXGI_ADAPTER, adapter,
                                       from_adapter);
   adapter->lpVtbl->Release(adapter);
   CHECK(reason == NULL,
         "rusticl_d3d10_adapter_luid(CL_D3D10_DXGI_ADAPTER_KHR) failed: %s",
         reason != NULL ? reason : "");
   CHECK(reason == NULL &&
            memcmp(from_adapter, expected, sizeof(expected)) == 0,
         "LUID from the adapter source differs from IDXGIAdapter::GetDesc");
   CHECK(memcmp(from_device, from_adapter, sizeof(from_device)) == 0,
         "LUID from the device source differs from the adapter source");
}
#endif

/* ---- WARP 上的资源描述、共享句柄与事件查询 ------------------------------- */

#ifdef _WIN32
/* 在 WARP 设备上建一张 64×64 R8G8B8A8_UNORM、单 mip、单 array、无多重采样的二维纹理。
 * 建不成时回 NULL（WARP 与 REF 不支持共享资源，带 MISC_SHARED 的无法创建） */
static ID3D10Texture2D *
warp_texture(ID3D10Device *device, uint32_t misc_flags)
{
   D3D10_TEXTURE2D_DESC desc;
   ID3D10Texture2D *texture = NULL;
   HRESULT hr;

   memset(&desc, 0, sizeof(desc));
   desc.Width = 64;
   desc.Height = 64;
   desc.MipLevels = 1;
   desc.ArraySize = 1;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.SampleDesc.Quality = 0;
   desc.Usage = D3D10_USAGE_DEFAULT;
   desc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
   desc.CPUAccessFlags = 0;
   desc.MiscFlags = misc_flags;

   hr = device->lpVtbl->CreateTexture2D(device, &desc, NULL, &texture);
   if (FAILED(hr) || texture == NULL)
      return NULL;

   return texture;
}

/* 资源描述与共享句柄：按共享标志建的纹理要取得非 0 的全局共享句柄，非共享的取不到；资源
 * 所属设备的核对；事件查询在本机 WARP 上实测需 2 次 GetData，代码按轮询不限次处理。全部
 * 在 WARP 上运行 */
static void
test_warp_resource(ID3D10Device1 *device1, ID3D10Device1 *other1)
{
   ID3D10Device *device = (ID3D10Device *)device1;
   ID3D10Texture2D *texture;
   struct rusticl_d3d10_resource_info info;
   const char *reason;
   uint64_t handle = 0;
   uint32_t hresult = 0;
   HRESULT hr;
   struct rusticl_d3d10_sync *sync = NULL;

   /* 带共享标志：这一台 WARP 上实测能建出共享纹理并交出全局句柄；别的机器上无法创建时
    * （D3D10 的文档写明 WARP 与 REF 设备不支持带 MISC_SHARED 的资源）这一步按 SKIP 处理 */
   texture = warp_texture(device, RUSTICL_D3D10_MISC_SHARED);
   if (texture == NULL) {
      printf("SKIP: this WARP device cannot create a D3D10 shared resource, the "
             "shared handle is not tested; the non-shared resource and the event "
             "query are still tested\n");
   } else {
      memset(&info, 0, sizeof(info));
      reason = rusticl_d3d10_resource_desc(texture, &info);
      CHECK(reason == NULL, "resource_desc(shared WARP texture) failed: %s",
            reason != NULL ? reason : "");
      CHECK(info.dimension == (uint32_t)D3D10_RESOURCE_DIMENSION_TEXTURE2D,
            "dimension is %u", info.dimension);
      CHECK(info.misc_flags == RUSTICL_D3D10_MISC_SHARED, "misc_flags is %#x",
            info.misc_flags);
      CHECK(info.dxgi_format == (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM,
            "DXGI format is %u", info.dxgi_format);
      CHECK(info.width == 64 && info.height == 64, "extent is %ux%u", info.width,
            info.height);
      CHECK(info.mip_levels == 1 && info.array_size == 1 && info.sample_count == 1,
            "shape is mip %u array %u samples %u", info.mip_levels, info.array_size,
            info.sample_count);

      reason = rusticl_d3d10_shared_handle(texture, &handle, &hresult);
      CHECK(reason == NULL, "GetSharedHandle on a shared WARP texture failed: %s "
            "hr=0x%08x", reason != NULL ? reason : "", (unsigned)hresult);
      CHECK(reason == NULL && handle != 0, "shared handle is 0");
      CHECK(reason == NULL && handle <= RUSTICL_D3D10_GLOBAL_HANDLE_MAX,
            "shared handle %#llx is wider than 32 bits",
            (unsigned long long)handle);
      if (reason == NULL)
         printf("WARP D3D10 shared handle %#llx\n", (unsigned long long)handle);

      /* 资源由这台设备建 */
      CHECK(rusticl_d3d10_check_resource_device(texture, device) == NULL,
            "resource device check rejected the creating device");
      if (other1 != NULL) {
         const char *mismatch =
            rusticl_d3d10_check_resource_device(texture, (ID3D10Device *)other1);
         CHECK(mismatch != NULL, "resource created by another device accepted");
      }

      texture->lpVtbl->Release(texture);
   }

   /* 不带共享标志：GetSharedHandle 失败，原因与 HRESULT 都写出来 */
   texture = warp_texture(device, 0);
   CHECK(texture != NULL, "CreateTexture2D(non-shared) failed");
   if (texture != NULL) {
      memset(&info, 0, sizeof(info));
      reason = rusticl_d3d10_resource_desc(texture, &info);
      CHECK(reason == NULL, "resource_desc(non-shared texture) failed: %s",
            reason != NULL ? reason : "");
      CHECK(info.misc_flags == 0, "non-shared texture misc_flags is %#x",
            info.misc_flags);

      reason = rusticl_d3d10_shared_handle(texture, &handle, &hresult);
      CHECK(reason != NULL,
            "GetSharedHandle on a non-shared texture returned a handle");
      if (reason != NULL)
         printf("WARP D3D10 non-shared texture: %s hr=0x%08x\n", reason,
                (unsigned)hresult);

      texture->lpVtbl->Release(texture);
   }

   /* 事件查询：空设备上 End 之后本机 WARP 实测第一次 GetData 回 S_FALSE、第二次才回
    * S_OK，即需 2 次 GetData。rusticl 的 drain 按这一点轮询、不限次数，这里也轮询到
    * S_OK，并断言不超过 2 次，防止以后退化成多次等待 */
   {
      ID3D10Query *query = NULL;
      D3D10_QUERY_DESC desc;
      unsigned polls = 0;
      unsigned max_polls = 100;

      desc.Query = D3D10_QUERY_EVENT;
      desc.MiscFlags = 0;
      hr = device->lpVtbl->CreateQuery(device, &desc, &query);
      CHECK(SUCCEEDED(hr) && query != NULL,
            "CreateQuery(D3D10_QUERY_EVENT) hr=0x%08lx", (unsigned long)hr);
      if (SUCCEEDED(hr) && query != NULL) {
         ID3D10Asynchronous *async = (ID3D10Asynchronous *)query;

         device->lpVtbl->Flush(device);
         async->lpVtbl->End(async);
         do {
            hr = async->lpVtbl->GetData(async, NULL, 0, 0);
            polls++;
            if (hr == S_FALSE)
               Sleep(1);
         } while (hr == S_FALSE && polls < max_polls);

         printf("WARP D3D10 event query: %u GetData call(s) before S_OK\n", polls);
         CHECK(hr == S_OK, "GetData on an empty device returned 0x%08lx after %u "
               "call(s)", (unsigned long)hr, polls);
         CHECK(polls <= 2, "the empty device query took %u GetData calls", polls);
         query->lpVtbl->Release(query);
      }
   }

   reason = NULL;
   hresult = 0;
   CHECK(rusticl_d3d10_sync_init(device, &sync, &reason, &hresult) == 0,
         "rusticl_d3d10_sync_init failed: %s hr=0x%08x",
         reason != NULL ? reason : "", (unsigned)hresult);
   if (sync != NULL) {
      hresult = 0;
      CHECK(rusticl_d3d10_sync_drain(sync, &hresult) == 0,
            "rusticl_d3d10_sync_drain failed hr=0x%08x", (unsigned)hresult);
      rusticl_d3d10_sync_destroy(sync);
   }

   /* 空的设备指针：拒绝并写原因 */
   sync = NULL;
   reason = NULL;
   CHECK(rusticl_d3d10_sync_init(NULL, &sync, &reason, &hresult) == -1,
         "rusticl_d3d10_sync_init(NULL) accepted");
   CHECK(reason != NULL, "rusticl_d3d10_sync_init(NULL) wrote no reason");
}

/* 别的维度：缓冲与三维纹理的描述也要能填出来（导入入口按维度拒绝它们，但描述要准） */
static void
test_warp_other_dimensions(ID3D10Device1 *device1)
{
   ID3D10Device *device = (ID3D10Device *)device1;
   D3D10_BUFFER_DESC bdesc;
   D3D10_TEXTURE3D_DESC tdesc;
   D3D10_SUBRESOURCE_DATA immutable_data;
   ID3D10Buffer *buffer = NULL;
   ID3D10Texture3D *texture = NULL;
   struct rusticl_d3d10_resource_info info;
   const char *reason;
   HRESULT hr;

   memset(&bdesc, 0, sizeof(bdesc));
   bdesc.ByteWidth = 1024;
   bdesc.Usage = D3D10_USAGE_DEFAULT;
   bdesc.BindFlags = D3D10_BIND_VERTEX_BUFFER;
   bdesc.CPUAccessFlags = 0;
   bdesc.MiscFlags = 0;
   hr = device->lpVtbl->CreateBuffer(device, &bdesc, NULL, &buffer);
   CHECK(SUCCEEDED(hr) && buffer != NULL, "CreateBuffer hr=0x%08lx",
         (unsigned long)hr);
   if (SUCCEEDED(hr) && buffer != NULL) {
      memset(&info, 0, sizeof(info));
      reason = rusticl_d3d10_resource_desc(buffer, &info);
      CHECK(reason == NULL, "resource_desc(buffer) failed: %s",
            reason != NULL ? reason : "");
      CHECK(info.dimension == (uint32_t)D3D10_RESOURCE_DIMENSION_BUFFER,
            "buffer dimension is %u", info.dimension);
      CHECK(info.usage == 0, "buffer usage is %u", info.usage);
      CHECK(info.width == 1024, "buffer width is %u", info.width);
      /* DEFAULT 用途的缓冲通过用途检查；缓冲走拷贝式路径，由建对象入口建成对象 */
      CHECK(rusticl_d3d10_check_usage(info.dimension, info.usage) == NULL,
            "DEFAULT buffer rejected by the usage check");
      buffer->lpVtbl->Release(buffer);
   }

   memset(&tdesc, 0, sizeof(tdesc));
   tdesc.Width = 8;
   tdesc.Height = 8;
   tdesc.Depth = 4;
   tdesc.MipLevels = 1;
   tdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   tdesc.Usage = D3D10_USAGE_DEFAULT;
   tdesc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
   tdesc.CPUAccessFlags = 0;
   tdesc.MiscFlags = 0;
   hr = device->lpVtbl->CreateTexture3D(device, &tdesc, NULL, &texture);
   CHECK(SUCCEEDED(hr) && texture != NULL, "CreateTexture3D hr=0x%08lx",
         (unsigned long)hr);
   if (SUCCEEDED(hr) && texture != NULL) {
      memset(&info, 0, sizeof(info));
      reason = rusticl_d3d10_resource_desc(texture, &info);
      CHECK(reason == NULL, "resource_desc(3D texture) failed: %s",
            reason != NULL ? reason : "");
      CHECK(info.dimension == (uint32_t)D3D10_RESOURCE_DIMENSION_TEXTURE3D,
            "3D dimension is %u", info.dimension);
      CHECK(info.width == 8 && info.height == 8 && info.depth == 4,
            "3D extent is %ux%ux%u", info.width, info.height, info.depth);
      CHECK(info.array_size == 1 && info.sample_count == 1,
            "3D array %u samples %u", info.array_size, info.sample_count);
      texture->lpVtbl->Release(texture);
   }

   /* 带 D3D10_USAGE_IMMUTABLE 的三维纹理：资源描述读得出这个用途，用途检查按三维拒绝
    * （二维那一句由 test_usage 直接喂维度核对）。IMMUTABLE 的资源要交初值，不交时运行时报
    * E_INVALIDARG，所以给一份清零的数据：8x8 每像素 4 字节，行距 32，层距 256 */
   {
      static const uint8_t immutable_texels[8 * 8 * 4 * 4];

      memset(&immutable_data, 0, sizeof(immutable_data));
      immutable_data.pSysMem = immutable_texels;
      immutable_data.SysMemPitch = 8 * 4;
      immutable_data.SysMemSlicePitch = 8 * 4 * 8;
   }
   memset(&tdesc, 0, sizeof(tdesc));
   tdesc.Width = 8;
   tdesc.Height = 8;
   tdesc.Depth = 4;
   tdesc.MipLevels = 1;
   tdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   tdesc.Usage = D3D10_USAGE_IMMUTABLE;
   tdesc.BindFlags = D3D10_BIND_SHADER_RESOURCE;
   tdesc.CPUAccessFlags = 0;
   tdesc.MiscFlags = 0;
   texture = NULL;
   hr = device->lpVtbl->CreateTexture3D(device, &tdesc, &immutable_data,
                                        &texture);
   CHECK(SUCCEEDED(hr) && texture != NULL,
         "CreateTexture3D(IMMUTABLE) hr=0x%08lx", (unsigned long)hr);
   if (SUCCEEDED(hr) && texture != NULL) {
      memset(&info, 0, sizeof(info));
      reason = rusticl_d3d10_resource_desc(texture, &info);
      CHECK(reason == NULL, "resource_desc(IMMUTABLE 3D) failed: %s",
            reason != NULL ? reason : "");
      CHECK(info.usage == (uint32_t)D3D10_USAGE_IMMUTABLE,
            "IMMUTABLE 3D usage is %u", info.usage);
      CHECK(rusticl_d3d10_check_usage(info.dimension, info.usage) != NULL,
            "IMMUTABLE 3D texture accepted");
      texture->lpVtbl->Release(texture);
   }
}
#endif

int
main(void)
{
   test_constants();
   test_source();
   test_device_set();
   test_object();
   test_luid();
   test_context_luid();
   test_context_interop();
   test_resource_constants();
   test_dimension();
   test_misc_flags();
   test_usage();
   test_global_handle();
   test_format();
   test_texture();
   test_resolve_mips();
   test_dimension_entry();
   test_route();
   test_copy_plan();
   test_copy_direction();
   test_entry_wait();
   test_subresource();
   test_sync_path();
   test_state();
   test_reason_text();

#ifdef _WIN32
   {
      ID3D10Device1 *device = NULL;
      ID3D10Device1 *other = NULL;

      if (warp_create(&device) == 0) {
         test_warp_luid(device);
         test_warp_other_dimensions(device);

         /* 第二台设备用来核对"另一台设备建的资源"被拒；建不成时只测第一台 */
         if (SUCCEEDED(D3D10CreateDevice1(NULL, D3D10_DRIVER_TYPE_WARP, NULL, 0,
                                          D3D10_FEATURE_LEVEL_10_0,
                                          D3D10_1_SDK_VERSION, &other)))
            test_warp_resource(device, other);
         else
            test_warp_resource(device, NULL);

         if (other != NULL)
            other->lpVtbl->Release(other);
         device->lpVtbl->Release(device);
      }
   }
#endif

   if (failures != 0) {
      printf("rusticl_d3d10: %d failure(s)\n", failures);
      return 1;
   }

   printf("rusticl_d3d10: all checks passed\n");
   return 0;
}
