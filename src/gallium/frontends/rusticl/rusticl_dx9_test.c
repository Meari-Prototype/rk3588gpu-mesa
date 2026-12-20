/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9 媒体表面互操作的参数判定、LUID 字节序、多项选择与 COM 取 LUID 的主机单测。
 *
 * 判定函数只依赖标准头，这里直接传入：
 *   - 常量：cl_dx9_media_sharing.h 的三种适配器类型、两个设备集与三个上下文键逐个对照本
 *     头的副本，再加上 cl_intel_dx9_media_sharing 的 0x4022（不在本实现的表里）。
 *   - 适配器类型与设备集：每一种合法取值都输入一遍，另加表外的取值。
 *   - LUID 与多项选择：开发板实测的 00000000:000097d3（本 GPU）、DXGI 一侧同名虚拟显示器
 *     的 00000000:00014c6e，以及两项里带 DXVA 项、只有 DXVA 项、类型不匹配三种组合。
 *   - 上下文属性：三个 D3D9 键与 D3D10、D3D11、OpenGL 之间的全部两两组合，外加单独一个
 *     D3D9 或 D3D9Ex 键、以及值为 NULL 的项。
 *
 * COM 一支在一台隐藏窗口上的 D3D9Ex 设备上运行：rusticl_dx9_adapter_luid 取到的 LUID 要与
 * DXGI 枚举里同名适配器的 LUID 相同；同一台适配器上的非 Ex 设备走 D3DKMT 那一支，也要得到
 * 同一个 LUID。建不成设备或显卡不支持 D3D9 时写一行 SKIP 与原因，其余各项照判。
 *
 * 开发板实测的两个 LUID 取自开发板的 d3d9probe -share 与 clinterop -loader 输出：
 * 本 GPU 的 00000000:000097d3 与 DXGI 一侧同名虚拟显示器的 00000000:00014c6e。
 * 文档：CMP-FEAT-DX9
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
/* 本文件里的 IID 用 initguid.h 定义。rusticl_dx9.c 也这样定义，定义带 DECLSPEC_SELECTANY，
 * 链接时只留一份。initguid.h 要在所有带 DEFINE_GUID 的头之前包含 */
#include <initguid.h>
#endif

/* 只在单测里引 CL 头，用来核对纯函数里的常量；判定函数本身不带它们。
 * 不写 CL_TARGET_OPENCL_VERSION 时 cl_version.h 发一条 #pragma message 警告。 */
#define CL_TARGET_OPENCL_VERSION 300
#include "CL/cl.h"

#ifdef _WIN32
#include <windows.h>
#include <d3d9.h>
#include <dxgi.h>
#include "CL/cl_dx9_media_sharing.h"
/* D3D10、D3D11 的上下文键用来核对三个 D3D9 键与它们不同值。次序不能反：cl_d3d11.h 带
 * d3d11.h，后者先引入 d3d10_1.h；cl_d3d10.h 带 d3d10.h，d3d10.h 在 d3d10_1.h 之后包含
 * 会触发那个头里的 #error */
#include "CL/cl_d3d11.h"
#include "CL/cl_d3d10.h"
#endif

#include "rusticl_dx9.h"
/* d3d10 的互斥纯函数用来核对不含 D3D9 项的组合；它只依赖标准头 */
#include "rusticl_d3d10.h"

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
   CHECK(RUSTICL_DX9_ADAPTER_D3D9 == (uint32_t)CL_ADAPTER_D3D9_KHR,
         "D3D9 adapter type %#x != %#x from cl_dx9_media_sharing.h",
         RUSTICL_DX9_ADAPTER_D3D9, (uint32_t)CL_ADAPTER_D3D9_KHR);
   CHECK(RUSTICL_DX9_ADAPTER_D3D9EX == (uint32_t)CL_ADAPTER_D3D9EX_KHR,
         "D3D9Ex adapter type %#x != %#x from cl_dx9_media_sharing.h",
         RUSTICL_DX9_ADAPTER_D3D9EX, (uint32_t)CL_ADAPTER_D3D9EX_KHR);
   CHECK(RUSTICL_DX9_ADAPTER_DXVA == (uint32_t)CL_ADAPTER_DXVA_KHR,
         "DXVA adapter type %#x != %#x from cl_dx9_media_sharing.h",
         RUSTICL_DX9_ADAPTER_DXVA, (uint32_t)CL_ADAPTER_DXVA_KHR);
   CHECK(RUSTICL_DX9_SET_PREFERRED ==
            (uint32_t)CL_PREFERRED_DEVICES_FOR_DX9_MEDIA_ADAPTER_KHR,
         "preferred set %#x != %#x from cl_dx9_media_sharing.h",
         RUSTICL_DX9_SET_PREFERRED,
         (uint32_t)CL_PREFERRED_DEVICES_FOR_DX9_MEDIA_ADAPTER_KHR);
   CHECK(RUSTICL_DX9_SET_ALL == (uint32_t)CL_ALL_DEVICES_FOR_DX9_MEDIA_ADAPTER_KHR,
         "all set %#x != %#x from cl_dx9_media_sharing.h", RUSTICL_DX9_SET_ALL,
         (uint32_t)CL_ALL_DEVICES_FOR_DX9_MEDIA_ADAPTER_KHR);
   CHECK(RUSTICL_DX9_CONTEXT_D3D9 == (uint32_t)CL_CONTEXT_ADAPTER_D3D9_KHR,
         "D3D9 context key %#x != %#x from cl_dx9_media_sharing.h",
         RUSTICL_DX9_CONTEXT_D3D9, (uint32_t)CL_CONTEXT_ADAPTER_D3D9_KHR);
   CHECK(RUSTICL_DX9_CONTEXT_D3D9EX == (uint32_t)CL_CONTEXT_ADAPTER_D3D9EX_KHR,
         "D3D9Ex context key %#x != %#x from cl_dx9_media_sharing.h",
         RUSTICL_DX9_CONTEXT_D3D9EX, (uint32_t)CL_CONTEXT_ADAPTER_D3D9EX_KHR);
   CHECK(RUSTICL_DX9_CONTEXT_DXVA == (uint32_t)CL_CONTEXT_ADAPTER_DXVA_KHR,
         "DXVA context key %#x != %#x from cl_dx9_media_sharing.h",
         RUSTICL_DX9_CONTEXT_DXVA, (uint32_t)CL_CONTEXT_ADAPTER_DXVA_KHR);

   /* 三个上下文键与 D3D10、D3D11 的同名项都不同：同值时会把别的互操作的属性当成 D3D9 的 */
   CHECK((uint32_t)CL_CONTEXT_ADAPTER_D3D9_KHR !=
            (uint32_t)CL_CONTEXT_D3D10_DEVICE_KHR,
         "D3D9 and D3D10 context keys have the same value");
   CHECK((uint32_t)CL_CONTEXT_ADAPTER_D3D9_KHR !=
            (uint32_t)CL_CONTEXT_D3D11_DEVICE_KHR,
         "D3D9 and D3D11 context keys have the same value");
#endif
}

/* 适配器类型：规范的三项之内才认。0x2023 是设备集，0 与 0x4022（cl_intel_dx9_media_sharing
 * 的 CL_D3D9_DEVICE_INTEL）都在表外，各要一个原因 */
static void
test_adapter_type(void)
{
   CHECK(rusticl_dx9_check_adapter_type(RUSTICL_DX9_ADAPTER_D3D9) == NULL,
         "CL_ADAPTER_D3D9_KHR rejected");
   CHECK(rusticl_dx9_check_adapter_type(RUSTICL_DX9_ADAPTER_D3D9EX) == NULL,
         "CL_ADAPTER_D3D9EX_KHR rejected");
   CHECK(rusticl_dx9_check_adapter_type(RUSTICL_DX9_ADAPTER_DXVA) == NULL,
         "CL_ADAPTER_DXVA_KHR rejected by the type check");

   static const uint32_t bad[] = {0,        0x2023u, 0x4022u, 0x4070u,
                                  0x4071u,  0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(rusticl_dx9_check_adapter_type(bad[i]) != NULL,
            "adapter type %#x accepted", bad[i]);

   /* 本实现支持 D3D9 与 D3D9Ex；DXVA 不支持（取不到可比的 LUID） */
   CHECK(rusticl_dx9_check_adapter_type_supported(RUSTICL_DX9_ADAPTER_D3D9) == NULL,
         "CL_ADAPTER_D3D9_KHR not supported");
   CHECK(rusticl_dx9_check_adapter_type_supported(RUSTICL_DX9_ADAPTER_D3D9EX) == NULL,
         "CL_ADAPTER_D3D9EX_KHR not supported");
   CHECK(rusticl_dx9_check_adapter_type_supported(RUSTICL_DX9_ADAPTER_DXVA) != NULL,
         "CL_ADAPTER_DXVA_KHR accepted though IDXVAHD_Device has no adapter LUID");
   /* 表外取值在支持判定里也要有原因 */
   CHECK(rusticl_dx9_check_adapter_type_supported(0) != NULL, "type 0 accepted");
   CHECK(rusticl_dx9_check_adapter_type_supported(0x2023u) != NULL,
         "type 0x2023 accepted");
   CHECK(rusticl_dx9_check_adapter_type_supported(0x4022u) != NULL,
         "type 0x4022 accepted");
}

/* 设备集：两种都接受，表外取值拒绝 */
static void
test_adapter_set(void)
{
   CHECK(rusticl_dx9_check_adapter_set(RUSTICL_DX9_SET_PREFERRED) == NULL,
         "CL_PREFERRED_DEVICES_FOR_DX9_MEDIA_ADAPTER_KHR rejected");
   CHECK(rusticl_dx9_check_adapter_set(RUSTICL_DX9_SET_ALL) == NULL,
         "CL_ALL_DEVICES_FOR_DX9_MEDIA_ADAPTER_KHR rejected");

   static const uint32_t bad[] = {0, 0x2020u, 0x2021u, 0x2022u, 0x4012u,
                                  0x4024u, 0xffffffffu};
   for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
      CHECK(rusticl_dx9_check_adapter_set(bad[i]) != NULL, "set %#x accepted",
            bad[i]);
}

/* LUID 的字节序与两项判定：全 0 不能匹配 */
static void
test_luid_store(void)
{
   uint8_t luid[RUSTICL_DX9_LUID_SIZE];
   uint8_t expected[RUSTICL_DX9_LUID_SIZE] = {0xd3, 0x97, 0x00, 0x00,
                                              0x00, 0x00, 0x00, 0x00};

   memset(luid, 0xcc, sizeof(luid));
   rusticl_dx9_luid_store(0x000097d3u, 0x00000000u, luid);
   CHECK(memcmp(luid, expected, sizeof(expected)) == 0,
         "LUID byte order differs from low-then-high little endian");

   /* 高 32 位也要按小端写在第 4~7 字节 */
   memset(luid, 0xcc, sizeof(luid));
   rusticl_dx9_luid_store(0x00000001u, 0x00000002u, luid);
   CHECK(luid[0] == 0x01 && luid[1] == 0x00 && luid[4] == 0x02 && luid[5] == 0x00,
         "LUID high half is not at byte 4");

   CHECK(rusticl_dx9_check_luid(0x000097d3u, 0x00000000u) == NULL,
         "the board's adapter LUID rejected");
   CHECK(rusticl_dx9_check_luid(0x00014c6eu, 0x00000000u) == NULL,
         "the display-only adapter LUID rejected");
   CHECK(rusticl_dx9_check_luid(0, 0) != NULL, "all-zero LUID accepted");
}

/* 适配器对象的空值判定 */
static void
test_adapter_object(void)
{
   CHECK(rusticl_dx9_check_adapter_object(1) == NULL, "non-NULL object rejected");
   CHECK(rusticl_dx9_check_adapter_object((uint64_t)(uintptr_t)0x1000) == NULL,
         "non-NULL object rejected");
   CHECK(rusticl_dx9_check_adapter_object(0) != NULL, "NULL object accepted");
}

/* 多项适配器的设备选择：开发板实测本 GPU 的 LUID 是 00000000:000097d3，DXGI 一侧同名虚拟
 * 显示器是 00000000:00014c6e。2 项用例按三组：D3D9Ex 匹配 + DXVA、只有 DXVA、
 * D3D9 不匹配 */
static void
test_select_device(void)
{
   uint8_t devs[2][RUSTICL_DX9_LUID_SIZE];
   uint32_t types[2];
   uint8_t item_luids[2 * RUSTICL_DX9_LUID_SIZE];

   /* 本平台的设备表：只有 GPU 一台，LUID 取自开发板实测量 */
   rusticl_dx9_luid_store(0x000097d3u, 0, devs[0]);

   memset(item_luids, 0, sizeof(item_luids));
   rusticl_dx9_luid_store(0x000097d3u, 0, item_luids);

   /* 一项 D3D9Ex 与本 GPU 同 LUID：选中第 0 台 */
   types[0] = RUSTICL_DX9_ADAPTER_D3D9EX;
   CHECK(rusticl_dx9_select_device(types, item_luids, 1, devs[0],
                                  1) == 0,
         "D3D9Ex adapter with the GPU LUID did not select the device");

   /* 两项：D3D9Ex 匹配 + DXVA。DXVA 项跳过，结果仍是第 0 台 */
   types[0] = RUSTICL_DX9_ADAPTER_D3D9EX;
   types[1] = RUSTICL_DX9_ADAPTER_DXVA;
   CHECK(rusticl_dx9_select_device(types, item_luids, 2, devs[0],
                                  1) == 0,
         "D3D9Ex + DXVA items did not select the matching device");

   /* 两项：第一项是 DXVA，第二项是本 GPU 的 D3D9Ex；取第二项 */
   types[0] = RUSTICL_DX9_ADAPTER_DXVA;
   types[1] = RUSTICL_DX9_ADAPTER_D3D9EX;
   memset(item_luids, 0, sizeof(item_luids));
   rusticl_dx9_luid_store(0x000097d3u, 0,
                          item_luids + RUSTICL_DX9_LUID_SIZE);
   CHECK(rusticl_dx9_select_device(types, item_luids, 2, devs[0],
                                  1) == 0,
         "a DXVA item before a matching item did not skip to the match");

   /* 只有 DXVA：没有设备可回，结果 -1（调用方回 CL_DEVICE_NOT_FOUND） */
   types[0] = RUSTICL_DX9_ADAPTER_DXVA;
   memset(item_luids, 0, sizeof(item_luids));
   CHECK(rusticl_dx9_select_device(types, item_luids, 1, devs[0], 1) == -1,
         "an all-DXVA item list selected a device");

   /* 一项 D3D9 但 LUID 是只显示适配器的 00000000:00014c6e：不匹配本 GPU，结果 -1 */
   types[0] = RUSTICL_DX9_ADAPTER_D3D9;
   memset(item_luids, 0, sizeof(item_luids));
   rusticl_dx9_luid_store(0x00014c6eu, 0, item_luids);
   CHECK(rusticl_dx9_select_device(types, item_luids, 1, devs[0], 1) == -1,
         "the display-only adapter LUID matched the GPU device");

   /* 设备表里有两台：第一台是 GPU，第二台是只显示适配器。项是本 GPU 时选第 0 台 */
   rusticl_dx9_luid_store(0x00014c6eu, 0, devs[1]);
   memset(item_luids, 0, sizeof(item_luids));
   rusticl_dx9_luid_store(0x000097d3u, 0, item_luids);
   CHECK(rusticl_dx9_select_device(types, item_luids, 1, devs[0], 2) == 0,
         "a GPU item did not select the GPU out of two devices");
}

/* 上下文属性交进来的 D3D9 设备要与每台 OpenCL 设备在同一适配器上 */
static void
test_context_luid(void)
{
   uint8_t dx9[RUSTICL_DX9_LUID_SIZE];
   uint8_t cl[RUSTICL_DX9_LUID_SIZE];
   uint8_t other[RUSTICL_DX9_LUID_SIZE];

   rusticl_dx9_luid_store(0x000097d3u, 0, dx9);
   rusticl_dx9_luid_store(0x000097d3u, 0, cl);
   rusticl_dx9_luid_store(0x00014c6eu, 0, other);

   CHECK(rusticl_dx9_check_context_luid(dx9, true, cl) == NULL,
         "the same adapter LUID rejected");
   CHECK(rusticl_dx9_check_context_luid(dx9, true, other) != NULL,
         "another adapter LUID accepted");
   CHECK(rusticl_dx9_check_context_luid(dx9, false, NULL) != NULL,
         "a device without LUID accepted");
}

/* 三个 D3D9 适配器键与 D3D10、D3D11、OpenGL 之间的两两组合。三个 D3D9 键之间、以及它们与
 * 别的图形 API 之间同时指定都回 CL_INVALID_OPERATION（错误码在 core/dx9.rs 固定），这里判
 * 纯函数回原因、并给出冲突的那一项。
 *
 * 不含 D3D9 项的三个组合不属于本函数的判定：d3d10+d3d11、d3d10+gl 由 rusticl_d3d10.h
 * 的纯函数判（下面单独核对），d3d11+gl 在 api/context.rs 的 D3D11 块里判，C 侧没有可调的
 * 纯函数。三处在 api/context.rs 里都回 CL_INVALID_OPERATION */
static void
test_context_interop(void)
{
   struct {
      uint64_t d3d9, d3d9ex, dxva, d3d10, d3d11, gl;
      const char *expect_field;
   } both[12] = {
      {1, 2, 0, 0, 0, 0, "CL_CONTEXT_ADAPTER_D3D9EX_KHR"},
      {1, 0, 3, 0, 0, 0, "CL_CONTEXT_ADAPTER_DXVA_KHR"},
      {0, 2, 3, 0, 0, 0, "CL_CONTEXT_ADAPTER_DXVA_KHR"},
      {1, 0, 0, 4, 0, 0, "CL_CONTEXT_D3D10_DEVICE_KHR"},
      {1, 0, 0, 0, 5, 0, "CL_CONTEXT_D3D11_DEVICE_KHR"},
      {1, 0, 0, 0, 0, 6, "CL_GL_CONTEXT_KHR"},
      {0, 2, 0, 4, 0, 0, "CL_CONTEXT_D3D10_DEVICE_KHR"},
      {0, 2, 0, 0, 5, 0, "CL_CONTEXT_D3D11_DEVICE_KHR"},
      {0, 2, 0, 0, 0, 6, "CL_GL_CONTEXT_KHR"},
      {0, 0, 3, 4, 0, 0, "CL_CONTEXT_D3D10_DEVICE_KHR"},
      {0, 0, 3, 0, 5, 0, "CL_CONTEXT_D3D11_DEVICE_KHR"},
      {0, 0, 3, 0, 0, 6, "CL_GL_CONTEXT_KHR"},
   };

   for (unsigned i = 0; i < sizeof(both) / sizeof(both[0]); i++) {
      const char *field = NULL;
      uint64_t value = 0;
      const char *reason =
         rusticl_dx9_check_context_interop(both[i].d3d9, both[i].d3d9ex,
                                           both[i].dxva, both[i].d3d10,
                                           both[i].d3d11, both[i].gl, &field,
                                           &value);
      CHECK(reason != NULL, "combination %u accepted", i);
      CHECK(field != NULL && strcmp(field, both[i].expect_field) == 0,
            "combination %u reports field %s, expected %s", i,
            field ? field : "(null)", both[i].expect_field);
   }

   /* 不含 D3D9 项的两个组合：D3D10 的纯函数按既有规则拒绝（D3D10 与 D3D11、D3D10 与非
    * 空的 OpenGL 上下文） */
   CHECK(rusticl_d3d10_check_context_interop(4, 5, 0) != NULL,
         "D3D10 + D3D11 accepted");
   CHECK(rusticl_d3d10_check_context_interop(4, 0, 6) != NULL,
         "D3D10 + OpenGL accepted");

   /* 单独一个 D3D9 或 D3D9Ex 键：通过 */
   {
      const char *field = NULL;
      uint64_t value = 0;
      CHECK(rusticl_dx9_check_context_interop(7, 0, 0, 0, 0, 0, &field,
                                              &value) == NULL,
            "a single CL_CONTEXT_ADAPTER_D3D9_KHR rejected");
      CHECK(rusticl_dx9_check_context_interop(0, 8, 0, 0, 0, 0, &field,
                                              &value) == NULL,
            "a single CL_CONTEXT_ADAPTER_D3D9EX_KHR rejected");
      /* DXVA 与非 D3D9 属性同现仍然互斥，但单独一个 DXVA 的互斥判定要通过：DXVA 不支持是
       * core/dx9.rs 里另一条判定，不是属性冲突 */
      CHECK(rusticl_dx9_check_context_interop(0, 0, 9, 0, 0, 0, &field,
                                              &value) == NULL,
            "a single CL_CONTEXT_ADAPTER_DXVA_KHR rejected as a conflict");
   }

   /* 属性的缺省值是 NULL，值为 NULL 的项等于没指定：三项全 0 通过 */
   {
      const char *field = NULL;
      uint64_t value = 0;
      CHECK(rusticl_dx9_check_context_interop(0, 0, 0, 0, 0, 0, &field,
                                              &value) == NULL,
            "no D3D9 adapter property rejected");
      CHECK(field == NULL, "no conflict reported a field");
   }
}

/* ---- 媒体表面：格式、池、平面、共享句柄与记账 --------------------------- */

/* 常量必须与 SDK、CL 头一致 */
static void
test_surface_constants(void)
{
#ifdef _WIN32
   CHECK(RUSTICL_DX9_FMT_UNKNOWN == (uint32_t)D3DFMT_UNKNOWN, "UNKNOWN %#x",
         RUSTICL_DX9_FMT_UNKNOWN);
   CHECK(RUSTICL_DX9_FMT_A8R8G8B8 == (uint32_t)D3DFMT_A8R8G8B8, "A8R8G8B8 %#x",
         RUSTICL_DX9_FMT_A8R8G8B8);
   CHECK(RUSTICL_DX9_FMT_X8R8G8B8 == (uint32_t)D3DFMT_X8R8G8B8, "X8R8G8B8 %#x",
         RUSTICL_DX9_FMT_X8R8G8B8);
   CHECK(RUSTICL_DX9_FMT_R5G6B5 == (uint32_t)D3DFMT_R5G6B5, "R5G6B5 %#x",
         RUSTICL_DX9_FMT_R5G6B5);
   CHECK(RUSTICL_DX9_FMT_A1R5G5B5 == (uint32_t)D3DFMT_A1R5G5B5, "A1R5G5B5 %#x",
         RUSTICL_DX9_FMT_A1R5G5B5);
   CHECK(RUSTICL_DX9_FMT_A4R4G4B4 == (uint32_t)D3DFMT_A4R4G4B4, "A4R4G4B4 %#x",
         RUSTICL_DX9_FMT_A4R4G4B4);
   CHECK(RUSTICL_DX9_FMT_A8 == (uint32_t)D3DFMT_A8, "A8 %#x", RUSTICL_DX9_FMT_A8);
   CHECK(RUSTICL_DX9_FMT_A2B10G10R10 == (uint32_t)D3DFMT_A2B10G10R10,
         "A2B10G10R10 %#x", RUSTICL_DX9_FMT_A2B10G10R10);
   CHECK(RUSTICL_DX9_FMT_A8B8G8R8 == (uint32_t)D3DFMT_A8B8G8R8, "A8B8G8R8 %#x",
         RUSTICL_DX9_FMT_A8B8G8R8);
   CHECK(RUSTICL_DX9_FMT_X8B8G8R8 == (uint32_t)D3DFMT_X8B8G8R8, "X8B8G8R8 %#x",
         RUSTICL_DX9_FMT_X8B8G8R8);
   CHECK(RUSTICL_DX9_FMT_G16R16 == (uint32_t)D3DFMT_G16R16, "G16R16 %#x",
         RUSTICL_DX9_FMT_G16R16);
   CHECK(RUSTICL_DX9_FMT_A16B16G16R16 == (uint32_t)D3DFMT_A16B16G16R16,
         "A16B16G16R16 %#x", RUSTICL_DX9_FMT_A16B16G16R16);
   CHECK(RUSTICL_DX9_FMT_L8 == (uint32_t)D3DFMT_L8, "L8 %#x", RUSTICL_DX9_FMT_L8);
   CHECK(RUSTICL_DX9_FMT_A8L8 == (uint32_t)D3DFMT_A8L8, "A8L8 %#x",
         RUSTICL_DX9_FMT_A8L8);
   CHECK(RUSTICL_DX9_FMT_L16 == (uint32_t)D3DFMT_L16, "L16 %#x",
         RUSTICL_DX9_FMT_L16);
   CHECK(RUSTICL_DX9_FMT_R16F == (uint32_t)D3DFMT_R16F, "R16F %#x",
         RUSTICL_DX9_FMT_R16F);
   CHECK(RUSTICL_DX9_FMT_G16R16F == (uint32_t)D3DFMT_G16R16F, "G16R16F %#x",
         RUSTICL_DX9_FMT_G16R16F);
   CHECK(RUSTICL_DX9_FMT_A16B16G16R16F == (uint32_t)D3DFMT_A16B16G16R16F,
         "A16B16G16R16F %#x", RUSTICL_DX9_FMT_A16B16G16R16F);
   CHECK(RUSTICL_DX9_FMT_R32F == (uint32_t)D3DFMT_R32F, "R32F %#x",
         RUSTICL_DX9_FMT_R32F);
   CHECK(RUSTICL_DX9_FMT_G32R32F == (uint32_t)D3DFMT_G32R32F, "G32R32F %#x",
         RUSTICL_DX9_FMT_G32R32F);
   CHECK(RUSTICL_DX9_FMT_A32B32G32R32F == (uint32_t)D3DFMT_A32B32G32R32F,
         "A32B32G32R32F %#x", RUSTICL_DX9_FMT_A32B32G32R32F);
   CHECK(RUSTICL_DX9_FMT_D24S8 == (uint32_t)D3DFMT_D24S8, "D24S8 %#x",
         RUSTICL_DX9_FMT_D24S8);
   CHECK(RUSTICL_DX9_FMT_D16 == (uint32_t)D3DFMT_D16, "D16 %#x",
         RUSTICL_DX9_FMT_D16);
   CHECK(RUSTICL_DX9_FMT_D32F_LOCKABLE == (uint32_t)D3DFMT_D32F_LOCKABLE,
         "D32F_LOCKABLE %#x", RUSTICL_DX9_FMT_D32F_LOCKABLE);
   CHECK(RUSTICL_DX9_FMT_NV12 == (uint32_t)MAKEFOURCC('N', 'V', '1', '2'),
         "NV12 %#x", RUSTICL_DX9_FMT_NV12);
   CHECK(RUSTICL_DX9_FMT_YV12 == (uint32_t)MAKEFOURCC('Y', 'V', '1', '2'),
         "YV12 %#x", RUSTICL_DX9_FMT_YV12);

   CHECK(RUSTICL_DX9_POOL_DEFAULT == (uint32_t)D3DPOOL_DEFAULT, "pool default");
   CHECK(RUSTICL_DX9_POOL_MANAGED == (uint32_t)D3DPOOL_MANAGED, "pool managed");
   CHECK(RUSTICL_DX9_POOL_SYSTEMMEM == (uint32_t)D3DPOOL_SYSTEMMEM,
         "pool systemmem");
   CHECK(RUSTICL_DX9_POOL_SCRATCH == (uint32_t)D3DPOOL_SCRATCH, "pool scratch");

   CHECK(RUSTICL_DX9_CL_R == (uint32_t)CL_R, "CL_R %#x", RUSTICL_DX9_CL_R);
   CHECK(RUSTICL_DX9_CL_RG == (uint32_t)CL_RG, "CL_RG %#x", RUSTICL_DX9_CL_RG);
   CHECK(RUSTICL_DX9_CL_RGBA == (uint32_t)CL_RGBA, "CL_RGBA %#x",
         RUSTICL_DX9_CL_RGBA);
   CHECK(RUSTICL_DX9_CL_BGRA == (uint32_t)CL_BGRA, "CL_BGRA %#x",
         RUSTICL_DX9_CL_BGRA);
   CHECK(RUSTICL_DX9_CL_UNORM_INT8 == (uint32_t)CL_UNORM_INT8, "UNORM8 %#x",
         RUSTICL_DX9_CL_UNORM_INT8);

   CHECK(RUSTICL_DX9_DXGI_B8G8R8A8_UNORM == (uint32_t)DXGI_FORMAT_B8G8R8A8_UNORM,
         "DXGI 87");
   CHECK(RUSTICL_DX9_DXGI_R8G8B8A8_UNORM == (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM,
         "DXGI 28");
   CHECK(RUSTICL_DX9_DXGI_NV12 == (uint32_t)DXGI_FORMAT_NV12, "DXGI NV12");
#endif
   CHECK(RUSTICL_DX9_GLOBAL_HANDLE_MAX == 0xffffffffull, "global handle width");
}

/* 扩展 D3D9 格式表的 16 种逐个输入，另加 NV12、YV12 与 UNKNOWN。只有 A8R8G8B8 与
 * A8B8G8R8 通过；其余各有一个原因，并在"本驱动的共享表""gallium 的线性导入表"与
 * "扩展的格式表"三种之间分开 */
static void
test_surface_format(void)
{
   static const uint32_t cl_table[] = {
      RUSTICL_DX9_FMT_R32F,        RUSTICL_DX9_FMT_R16F,
      RUSTICL_DX9_FMT_L16,         RUSTICL_DX9_FMT_A8,
      RUSTICL_DX9_FMT_L8,          RUSTICL_DX9_FMT_G32R32F,
      RUSTICL_DX9_FMT_G16R16F,     RUSTICL_DX9_FMT_G16R16,
      RUSTICL_DX9_FMT_A8L8,        RUSTICL_DX9_FMT_A32B32G32R32F,
      RUSTICL_DX9_FMT_A16B16G16R16F, RUSTICL_DX9_FMT_A16B16G16R16,
      RUSTICL_DX9_FMT_A8B8G8R8,    RUSTICL_DX9_FMT_X8B8G8R8,
      RUSTICL_DX9_FMT_A8R8G8B8,    RUSTICL_DX9_FMT_X8R8G8B8,
   };

   const char *reason;

   reason = rusticl_dx9_check_format(RUSTICL_DX9_FMT_A8R8G8B8);
   CHECK(reason == NULL, "A8R8G8B8 rejected: %s", reason != NULL ? reason : "");
   reason = rusticl_dx9_check_format(RUSTICL_DX9_FMT_A8B8G8R8);
   CHECK(reason == NULL, "A8B8G8R8 rejected: %s", reason != NULL ? reason : "");
   CHECK(rusticl_dx9_check_format(RUSTICL_DX9_FMT_NV12) == NULL, "NV12 rejected");

   for (unsigned i = 0; i < sizeof(cl_table) / sizeof(cl_table[0]); i++) {
      uint32_t format = cl_table[i];

      if (format == RUSTICL_DX9_FMT_A8R8G8B8 ||
          format == RUSTICL_DX9_FMT_A8B8G8R8)
         continue;

      reason = rusticl_dx9_check_format(format);
      CHECK(reason != NULL, "D3D9 format %#x accepted", format);
      if (reason == NULL)
         continue;

      /* A8、X8R8G8B8、A16B16G16R16 在共享表与线性格式表里都不缺，缺的是 panfrost 的
       * 线性导入表；其余的缺在本驱动的共享表 */
      if (format == RUSTICL_DX9_FMT_A8 ||
          format == RUSTICL_DX9_FMT_X8R8G8B8 ||
          format == RUSTICL_DX9_FMT_A16B16G16R16)
         CHECK(strstr(reason, "linear import table") != NULL,
               "D3D9 format %#x reason is not the linear import one: %s", format,
               reason);
      else
         CHECK(strstr(reason, "D3D9 share table") != NULL,
               "D3D9 format %#x reason is not the share table one: %s", format,
               reason);
   }

   reason = rusticl_dx9_check_format(RUSTICL_DX9_FMT_YV12);
   CHECK(reason != NULL, "YV12 accepted");
   CHECK(reason != NULL && strstr(reason, "YV12") != NULL,
         "YV12 reason does not name the format");

   reason = rusticl_dx9_check_format(RUSTICL_DX9_FMT_UNKNOWN);
   CHECK(reason != NULL, "D3DFMT_UNKNOWN accepted");
   CHECK(reason != NULL && strstr(reason, "D3D9 share table") != NULL,
         "UNKNOWN reason is not the share table one: %s",
         reason != NULL ? reason : "");

   /* 在本驱动的共享表里、也在 panfrost 的线性表里，但扩展的格式表里没有：分开写原因 */
   static const uint32_t not_in_cl_table[] = {
      RUSTICL_DX9_FMT_R5G6B5,
      RUSTICL_DX9_FMT_A1R5G5B5,
      RUSTICL_DX9_FMT_A2B10G10R10,
   };
   for (unsigned i = 0; i < sizeof(not_in_cl_table) / sizeof(not_in_cl_table[0]);
        i++) {
      reason = rusticl_dx9_check_format(not_in_cl_table[i]);
      CHECK(reason != NULL, "D3D9 format %#x accepted", not_in_cl_table[i]);
      CHECK(reason != NULL && strstr(reason, "image format table") != NULL,
            "D3D9 format %#x reason is not the format table one: %s",
            not_in_cl_table[i], reason != NULL ? reason : "");
   }

   /* A4R4G4B4 在共享表里，DXGI 115 不在线性导入表 */
   reason = rusticl_dx9_check_format(RUSTICL_DX9_FMT_A4R4G4B4);
   CHECK(reason != NULL, "A4R4G4B4 accepted");
   CHECK(reason != NULL && strstr(reason, "linear import table") != NULL,
         "A4R4G4B4 reason is not the linear import one: %s",
         reason != NULL ? reason : "");
}

/* 换出的 OpenCL 格式：A8R8G8B8 是 BGRA/UNORM8，A8B8G8R8 是 RGBA/UNORM8，
 * NV12 平面 0 是 R/UNORM8、平面 1 是 RG/UNORM8 */
static void
test_surface_cl_format(void)
{
   uint32_t order;
   uint32_t type;

   order = type = 0;
   CHECK(rusticl_dx9_cl_format(RUSTICL_DX9_FMT_A8R8G8B8, 0, &order, &type) ==
            NULL,
         "A8R8G8B8 rejected");
   CHECK(order == RUSTICL_DX9_CL_BGRA && type == RUSTICL_DX9_CL_UNORM_INT8,
         "A8R8G8B8 is order %#x type %#x", order, type);

   order = type = 0;
   CHECK(rusticl_dx9_cl_format(RUSTICL_DX9_FMT_A8B8G8R8, 0, &order, &type) ==
            NULL,
         "A8B8G8R8 rejected");
   CHECK(order == RUSTICL_DX9_CL_RGBA && type == RUSTICL_DX9_CL_UNORM_INT8,
         "A8B8G8R8 is order %#x type %#x", order, type);

   order = type = 0;
   CHECK(rusticl_dx9_cl_format(RUSTICL_DX9_FMT_NV12, 0, &order, &type) == NULL,
         "NV12 plane 0 rejected");
   CHECK(order == RUSTICL_DX9_CL_R && type == RUSTICL_DX9_CL_UNORM_INT8,
         "NV12 plane 0 is order %#x type %#x", order, type);

   order = type = 0;
   CHECK(rusticl_dx9_cl_format(RUSTICL_DX9_FMT_NV12, 1, &order, &type) == NULL,
         "NV12 plane 1 rejected");
   CHECK(order == RUSTICL_DX9_CL_RG && type == RUSTICL_DX9_CL_UNORM_INT8,
         "NV12 plane 1 is order %#x type %#x", order, type);

   /* 表外的格式不写出参 */
   order = type = 0;
   CHECK(rusticl_dx9_cl_format(RUSTICL_DX9_FMT_L8, 0, &order, &type) != NULL,
         "L8 has an OpenCL format");
   CHECK(order == 0 && type == 0, "rejected format wrote its outputs");
}

/* 平面号：NV12 取 0、1 收，2 拒；A8R8G8B8 取 0 收、1 拒 */
static void
test_surface_plane(void)
{
   CHECK(rusticl_dx9_check_plane(RUSTICL_DX9_FMT_NV12, 0) == NULL,
         "NV12 plane 0 rejected");
   CHECK(rusticl_dx9_check_plane(RUSTICL_DX9_FMT_NV12, 1) == NULL,
         "NV12 plane 1 rejected");
   CHECK(rusticl_dx9_check_plane(RUSTICL_DX9_FMT_NV12, 2) != NULL,
         "NV12 plane 2 accepted");
   CHECK(rusticl_dx9_check_plane(RUSTICL_DX9_FMT_A8R8G8B8, 0) == NULL,
         "A8R8G8B8 plane 0 rejected");
   CHECK(rusticl_dx9_check_plane(RUSTICL_DX9_FMT_A8R8G8B8, 1) != NULL,
         "A8R8G8B8 plane 1 accepted");
   CHECK(rusticl_dx9_check_plane(RUSTICL_DX9_FMT_L8, 1) != NULL,
         "L8 plane 1 accepted");
}

/* 平面宽高：NV12 平面 0 是宽 × 高、平面 1 是半宽 × 半高；其余格式是宽 × 高 */
static void
test_surface_plane_extent(void)
{
   uint32_t width = 0;
   uint32_t height = 0;

   rusticl_dx9_plane_extent(RUSTICL_DX9_FMT_NV12, 0, 1920, 1080, &width,
                            &height);
   CHECK(width == 1920 && height == 1080, "NV12 plane 0 is %ux%u", width, height);
   rusticl_dx9_plane_extent(RUSTICL_DX9_FMT_NV12, 1, 1920, 1080, &width,
                            &height);
   CHECK(width == 960 && height == 540, "NV12 plane 1 is %ux%u", width, height);
   rusticl_dx9_plane_extent(RUSTICL_DX9_FMT_A8R8G8B8, 0, 64, 64, &width,
                            &height);
   CHECK(width == 64 && height == 64, "A8R8G8B8 is %ux%u", width, height);
}

/* 池：D3DPOOL_DEFAULT 与 D3DPOOL_SYSTEMMEM 收，MANAGED 与 SCRATCH 拒 */
static void
test_surface_pool(void)
{
   CHECK(rusticl_dx9_check_surface_pool(RUSTICL_DX9_POOL_DEFAULT) == NULL,
         "D3DPOOL_DEFAULT rejected");
   CHECK(rusticl_dx9_check_surface_pool(RUSTICL_DX9_POOL_MANAGED) != NULL,
         "D3DPOOL_MANAGED accepted");
   CHECK(rusticl_dx9_check_surface_pool(RUSTICL_DX9_POOL_SYSTEMMEM) == NULL,
         "D3DPOOL_SYSTEMMEM rejected");
   CHECK(rusticl_dx9_check_surface_pool(RUSTICL_DX9_POOL_SCRATCH) != NULL,
         "D3DPOOL_SCRATCH accepted");
   /* 枚举外的取值 */
   CHECK(rusticl_dx9_check_surface_pool(4) != NULL, "pool 4 accepted");
   CHECK(rusticl_dx9_check_surface_pool(0xffffffffu) != NULL,
         "pool 0xffffffff accepted");
}

/* 共享句柄：开发板实测的 0x40000742 收；0 表示没有共享句柄、走拷贝式路径，同样收；高 32
 * 位不为 0 的拒 */
static void
test_surface_handle(void)
{
   CHECK(rusticl_dx9_check_surface_handle(0x40000742u) == NULL,
         "board handle rejected");
   CHECK(rusticl_dx9_check_surface_handle(1) == NULL, "small handle rejected");
   CHECK(rusticl_dx9_check_surface_handle(0xffffffffu) == NULL,
         "widest 32-bit handle rejected");

   CHECK(rusticl_dx9_check_surface_handle(0) == NULL, "NULL handle rejected");
   CHECK(rusticl_dx9_check_surface_handle(0x100000000ull) != NULL,
         "high part set accepted");
   CHECK(rusticl_dx9_check_surface_handle(0x4000074200000000ull) != NULL,
         "board handle with a high part accepted");

   const char *wide = rusticl_dx9_check_surface_handle(0x100000000ull);
   CHECK(wide != NULL && strstr(wide, "wider than 32 bits") != NULL,
         "the too-wide handle reason lost its wording");
}


/* 选路：什么表面走零拷贝、什么走拷贝式、什么仍不收，理由文字与选路同序 */
static void
test_surface_route(void)
{
   CHECK(RUSTICL_DX9_ROUTE_ZERO_COPY == 1, "zero copy code changed");
   CHECK(RUSTICL_DX9_ROUTE_CPU_STAGING == 3, "cpu staging code changed");
   CHECK(RUSTICL_DX9_USAGE_RENDERTARGET == 0x1u, "render target usage changed");

   /* 带共享句柄的 DEFAULT 池表面：零拷贝 */
   CHECK(rusticl_dx9_route(RUSTICL_DX9_POOL_DEFAULT, 0, 1) ==
            RUSTICL_DX9_ROUTE_ZERO_COPY,
         "shared default-pool surface did not take zero copy");
   CHECK(rusticl_dx9_route(RUSTICL_DX9_POOL_DEFAULT,
                           RUSTICL_DX9_USAGE_RENDERTARGET, 1) ==
            RUSTICL_DX9_ROUTE_ZERO_COPY,
         "shared render target did not take zero copy");

   /* 没有共享句柄的 DEFAULT 池渲染目标、以及 SYSTEMMEM 的表面：拷贝式 */
   CHECK(rusticl_dx9_route(RUSTICL_DX9_POOL_DEFAULT,
                           RUSTICL_DX9_USAGE_RENDERTARGET, 0) ==
            RUSTICL_DX9_ROUTE_CPU_STAGING,
         "render target without a handle did not take cpu staging");
   CHECK(rusticl_dx9_route(RUSTICL_DX9_POOL_SYSTEMMEM, 0, 0) ==
            RUSTICL_DX9_ROUTE_CPU_STAGING,
         "system-memory surface did not take cpu staging");
   CHECK(rusticl_dx9_route(RUSTICL_DX9_POOL_SYSTEMMEM, 0, 1) ==
            RUSTICL_DX9_ROUTE_CPU_STAGING,
         "system-memory surface with a handle did not take cpu staging");

   /* 读不回来的表面仍不收：DEFAULT 池不是渲染目标、MANAGED、SCRATCH */
   CHECK(rusticl_dx9_route(RUSTICL_DX9_POOL_DEFAULT, 0, 0) ==
            RUSTICL_DX9_ROUTE_NONE,
         "non-render-target default surface got a route");
   CHECK(rusticl_dx9_route(RUSTICL_DX9_POOL_MANAGED, 0, 0) ==
            RUSTICL_DX9_ROUTE_NONE,
         "managed surface got a route");
   CHECK(rusticl_dx9_route(RUSTICL_DX9_POOL_SCRATCH, 0, 0) ==
            RUSTICL_DX9_ROUTE_NONE,
         "scratch surface got a route");

   /* 理由文字 */
   CHECK(strstr(rusticl_dx9_route_reason(RUSTICL_DX9_POOL_DEFAULT, 0, 1),
                "global shared handle") != NULL,
         "reason for zero copy changed");
   CHECK(strstr(rusticl_dx9_route_reason(RUSTICL_DX9_POOL_SYSTEMMEM, 0, 0),
                "system-memory") != NULL,
         "reason for a system-memory surface changed");
   CHECK(strstr(rusticl_dx9_route_reason(RUSTICL_DX9_POOL_DEFAULT,
                                         RUSTICL_DX9_USAGE_RENDERTARGET, 0),
                "GetRenderTargetData") != NULL,
         "reason for a render target changed");
   CHECK(strstr(rusticl_dx9_route_reason(RUSTICL_DX9_POOL_MANAGED, 0, 0),
                "no way to read it back") != NULL,
         "reason for an unreadable surface changed");
}

/* 每像素字节与拷贝计划：行字节、行数、总字节与分块 */
static void
test_surface_copy_plan(void)
{
   struct rusticl_dx9_copy_plan plan;

   CHECK(RUSTICL_DX9_COPY_CHUNK_ROWS == 64, "chunk rows changed");

   /* 平面大小与每像素字节 */
   CHECK(rusticl_dx9_plane_bytes_per_pixel(RUSTICL_DX9_FMT_A8R8G8B8, 0) == 4,
         "A8R8G8B8 pixel size changed");
   CHECK(rusticl_dx9_plane_bytes_per_pixel(RUSTICL_DX9_FMT_A8B8G8R8, 0) == 4,
         "A8B8G8R8 pixel size changed");
   CHECK(rusticl_dx9_plane_bytes_per_pixel(RUSTICL_DX9_FMT_NV12, 0) == 1,
         "NV12 luma pixel size changed");
   CHECK(rusticl_dx9_plane_bytes_per_pixel(RUSTICL_DX9_FMT_NV12, 1) == 2,
         "NV12 chroma pixel size changed");
   CHECK(rusticl_dx9_plane_bytes_per_pixel(RUSTICL_DX9_FMT_L8, 0) == 0,
         "a format outside the table has a pixel size");

   /* A8R8G8B8 64x64：行字节 256、64 行、一块 */
   CHECK(rusticl_dx9_copy_plan(RUSTICL_DX9_FMT_A8R8G8B8, 0, 64, 64, &plan) == NULL,
         "64x64 RGB plan rejected");
   CHECK(plan.row_bytes == 256 && plan.rows == 64, "RGB plan changed");
   CHECK(plan.total_bytes == 256 * 64, "RGB total bytes changed");
   CHECK(plan.chunk_rows == 64 && plan.chunks == 1, "RGB chunks changed");

   /* NV12 平面 1（32x32、每像素 2 字节）：行字节 64 */
   CHECK(rusticl_dx9_copy_plan(RUSTICL_DX9_FMT_NV12, 1, 64, 64, &plan) == NULL,
         "NV12 chroma plan rejected");
   CHECK(plan.row_bytes == 64 && plan.rows == 32, "NV12 chroma plan changed");
   CHECK(plan.total_bytes == 64 * 32, "NV12 chroma total bytes changed");

   /* 200 行、行字节 64：按 64 行分块，共 4 块（64+64+64+8） */
   CHECK(rusticl_dx9_copy_plan(RUSTICL_DX9_FMT_NV12, 0, 64, 200, &plan) == NULL,
         "200 row plan rejected");
   CHECK(plan.chunk_rows == 64 && plan.chunks == 4, "chunks %u, want 4", plan.chunks);

   /* 拒绝：空输出、表外格式、空范围 */
   CHECK(rusticl_dx9_copy_plan(RUSTICL_DX9_FMT_A8R8G8B8, 0, 64, 64, NULL) != NULL,
         "NULL plan output accepted");
   CHECK(rusticl_dx9_copy_plan(RUSTICL_DX9_FMT_L8, 0, 64, 64, &plan) != NULL,
         "a format outside the table planned");
   CHECK(rusticl_dx9_copy_plan(RUSTICL_DX9_FMT_A8R8G8B8, 0, 0, 64, &plan) != NULL,
         "empty width planned");
}

/* 拷贝式的方向：与 D3D10 一侧同一判定 */
static void
test_copy_direction(void)
{
   CHECK(RUSTICL_DX9_MEM_READ_ONLY == 4u, "CL_MEM_READ_ONLY value changed");
   CHECK(rusticl_dx9_copy_back(0) == true, "flags 0 does not copy back");
   CHECK(rusticl_dx9_copy_back(2u) == true, "CL_MEM_WRITE_ONLY does not copy back");
   CHECK(rusticl_dx9_copy_back(4u) == false, "CL_MEM_READ_ONLY copies back");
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

/* 表面对象为空 */
static void
test_surface_object(void)
{
   CHECK(rusticl_dx9_check_surface_object((uint64_t)(uintptr_t)&failures) ==
            NULL,
         "non-NULL surface rejected");
   CHECK(rusticl_dx9_check_surface_object(0) != NULL, "NULL surface accepted");
}

/* 选路：两个返回码是 Rust 侧比对的那两个数 */
static void
test_surface_sync_path(void)
{
   CHECK(RUSTICL_DX9_PATH_USER_SYNC == 1, "user sync path code changed");
   CHECK(RUSTICL_DX9_PATH_EVENT_QUERY == 3, "event query path code changed");
   CHECK(rusticl_dx9_sync_path(true) == RUSTICL_DX9_PATH_USER_SYNC,
         "user sync context did not pick user sync");
   CHECK(rusticl_dx9_sync_path(false) == RUSTICL_DX9_PATH_EVENT_QUERY,
         "a context without user sync did not pick the event query path");
}

/* acquire 与 release 的记账：四个布尔全输入一遍，共 16 种 */
static void
test_surface_state(void)
{
   for (unsigned bits = 0; bits < 16; bits++) {
      const bool d3d9 = (bits & 1u) != 0;
      const bool acquired = (bits & 2u) != 0;
      const bool duplicate = (bits & 4u) != 0;
      const bool acquire = (bits & 8u) != 0;
      const char *reason =
         rusticl_dx9_check_state(d3d9, acquired, duplicate, acquire);
      const bool expect_reject = !d3d9 || (acquire ? (acquired || duplicate)
                                                   : (!acquired || duplicate));

      CHECK((reason != NULL) == expect_reject, "state %u (%d %d %d %d) is wrong",
            bits, d3d9, acquired, duplicate, acquire);
   }

   const char *reasons[] = {
      rusticl_dx9_check_state(false, false, false, true),
      rusticl_dx9_check_state(true, true, false, true),
      rusticl_dx9_check_state(true, false, true, true),
      rusticl_dx9_check_state(true, false, false, false),
      rusticl_dx9_check_state(true, true, true, false),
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

   CHECK(rusticl_dx9_check_state(true, true, false, false) == NULL,
         "acquired object refused release");
   CHECK(rusticl_dx9_check_state(true, false, false, true) == NULL,
         "released object refused acquire");
}

/* 适配器类型与上下文：没带适配器（单独判）、DXVA、与上下文不同都拒 */
static void
test_surface_adapter(void)
{
   CHECK(rusticl_dx9_check_surface_adapter(RUSTICL_DX9_ADAPTER_D3D9EX, false,
                                           0) != NULL,
         "a context without a D3D9 adapter accepted");
   CHECK(rusticl_dx9_check_surface_adapter(RUSTICL_DX9_ADAPTER_D3D9EX, true,
                                           RUSTICL_DX9_ADAPTER_D3D9EX) == NULL,
         "D3D9Ex surface on a D3D9Ex context rejected");
   CHECK(rusticl_dx9_check_surface_adapter(RUSTICL_DX9_ADAPTER_D3D9, true,
                                           RUSTICL_DX9_ADAPTER_D3D9EX) != NULL,
         "D3D9 surface on a D3D9Ex context accepted");
   CHECK(rusticl_dx9_check_surface_adapter(RUSTICL_DX9_ADAPTER_DXVA, true,
                                           RUSTICL_DX9_ADAPTER_D3D9EX) != NULL,
         "DXVA surface on a D3D9Ex context accepted");
}

#ifdef _WIN32
/* 隐藏窗口：不显示任何画面，只给 D3D9 设备一个 hFocusWindow。用系统预注册的 STATIC 类，
 * 不注册自己的窗口类，也不 ShowWindow */
static HWND
create_hidden_window(void)
{
   return CreateWindowA("STATIC", "", WS_POPUP, 0, 0, 64, 64, NULL, NULL, NULL,
                        NULL);
}

static void
present_params(HWND hwnd, D3DPRESENT_PARAMETERS *pp, D3DFORMAT format)
{
   memset(pp, 0, sizeof(*pp));
   pp->Windowed = TRUE;
   pp->SwapEffect = D3DSWAPEFFECT_DISCARD;
   pp->BackBufferFormat = format;
   pp->BackBufferWidth = 64;
   pp->BackBufferHeight = 64;
   pp->hDeviceWindow = hwnd;
}

/* 把 D3D9 的字符设备名转成宽字符，给 EnumDisplayDevicesW 用 */
static int
device_name_to_wide(const char *name, WCHAR *out, unsigned count)
{
   return MultiByteToWideChar(CP_ACP, 0, name, -1, out, (int)count);
}

/* 在 DXGI 的适配器表里找与 D3D9 同一块适配器：LUID 相同的项要存在，且它的 Description
 * 等于该 GDI 设备名对应的显卡名。D3D9 的适配器名是 GDI 的 "\\.\DISPLAY1" 一类，DXGI 的是
 * 显卡名：先枚举显示适配器表找 DeviceName 相同的那一项，它的 DeviceString 才是显卡名。
 * 用 DeviceName 作 EnumDisplayDevices 的 lpDevice 得到的是监视器名，不是显卡名 */
static int
dxgi_find_same_adapter(const char *device_name, const LUID *luid, char *desc_out,
                       unsigned desc_size)
{
   IDXGIFactory *factory = NULL;
   IDXGIAdapter *adapter = NULL;
   DXGI_ADAPTER_DESC dxgi_desc;
   WCHAR wide_name[64];
   DISPLAY_DEVICEW display;
   char expect_name[160] = "";
   int have_name = 0;
   int found = 0;

   if (device_name_to_wide(device_name, wide_name,
                           sizeof(wide_name) / sizeof(wide_name[0])) <= 0)
      return 0;

   memset(&display, 0, sizeof(display));
   display.cb = sizeof(display);
   for (unsigned i = 0; EnumDisplayDevicesW(NULL, i, &display, 0); i++) {
      if (wcscmp(display.DeviceName, wide_name) == 0) {
         WideCharToMultiByte(CP_ACP, 0, display.DeviceString, -1, expect_name,
                             sizeof(expect_name), NULL, NULL);
         have_name = 1;
         break;
      }
      memset(&display, 0, sizeof(display));
      display.cb = sizeof(display);
   }

   if (!have_name)
      return 0;

   if (FAILED(CreateDXGIFactory(&IID_IDXGIFactory, (void **)&factory)) ||
       factory == NULL)
      return 0;

   for (unsigned i = 0;
        factory->lpVtbl->EnumAdapters(factory, i, &adapter) == S_OK; i++) {
      char name[160] = "";

      memset(&dxgi_desc, 0, sizeof(dxgi_desc));
      adapter->lpVtbl->GetDesc(adapter, &dxgi_desc);
      WideCharToMultiByte(CP_ACP, 0, dxgi_desc.Description, -1, name,
                          sizeof(name), NULL, NULL);

      if (dxgi_desc.AdapterLuid.LowPart == luid->LowPart &&
          dxgi_desc.AdapterLuid.HighPart == luid->HighPart) {
         snprintf(desc_out, desc_size, "%s", name);
         /* 匹配只判 LUID，名字同时核对：DXGI 的适配器表里可能有同名的多块显卡
          * （本机三块同名 RTX 4070 SUPER，LUID 各不同），按名字匹配会挑错 */
         found = strcmp(name, expect_name) == 0;
         adapter->lpVtbl->Release(adapter);
         break;
      }

      adapter->lpVtbl->Release(adapter);
   }

   factory->lpVtbl->Release(factory);
   return found;
}

/* COM 一支：隐藏窗口上建 D3D9Ex 设备，rusticl_dx9_adapter_luid 取到的 LUID 要与 DXGI 里
 * 同一台适配器的 LUID 相同；再用同一台适配器上的非 Ex 设备走 D3DKMT 那一支，也要相同。
 * 建不成设备时写 SKIP 与原因 */
static void
test_com_luid(void)
{
   IDirect3D9Ex *d3d9ex = NULL;
   IDirect3DDevice9Ex *device_ex = NULL;
   IDirect3D9 *d3d9 = NULL;
   IDirect3DDevice9 *device = NULL;
   D3DDISPLAYMODE mode;
   D3DPRESENT_PARAMETERS pp;
   D3DADAPTER_IDENTIFIER9 ident;
   HWND hwnd;
   HRESULT hr;
   uint8_t luid[RUSTICL_DX9_LUID_SIZE];
   LUID expected;
   const char *reason;
   char desc[160] = "";

   hwnd = create_hidden_window();
   if (hwnd == NULL) {
      printf("SKIP: CreateWindow failed gle=%lu, the COM part is not tested; "
             "the pure checks above still ran\n",
             (unsigned long)GetLastError());
      return;
   }

   hr = Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d9ex);
   if (FAILED(hr) || d3d9ex == NULL) {
      printf("SKIP: Direct3DCreate9Ex failed hr=0x%08lx, the COM part is not "
             "tested; the pure checks above still ran\n",
             (unsigned long)hr);
      DestroyWindow(hwnd);
      return;
   }

   memset(&mode, 0, sizeof(mode));
   if (FAILED(d3d9ex->lpVtbl->GetAdapterDisplayMode(d3d9ex, D3DADAPTER_DEFAULT,
                                                    &mode)) ||
       FAILED(d3d9ex->lpVtbl->GetAdapterIdentifier(d3d9ex, D3DADAPTER_DEFAULT, 0,
                                                    &ident))) {
      printf("SKIP: the primary D3D9 adapter has no display mode, the COM part "
             "is not tested\n");
      d3d9ex->lpVtbl->Release(d3d9ex);
      DestroyWindow(hwnd);
      return;
   }

   present_params(hwnd, &pp, mode.Format);
   hr = d3d9ex->lpVtbl->CreateDeviceEx(
      d3d9ex, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
      D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, NULL,
      &device_ex);
   if (FAILED(hr) || device_ex == NULL) {
      printf("SKIP: CreateDeviceEx(HAL) failed hr=0x%08lx, the COM part is not "
             "tested\n",
             (unsigned long)hr);
      d3d9ex->lpVtbl->Release(d3d9ex);
      DestroyWindow(hwnd);
      return;
   }

   /* 先走一次持有与放开：这两个入口是 Rust 侧 D3D9AdapterRef 用的 */
   rusticl_dx9_retain_object(device_ex);
   rusticl_dx9_release_object(device_ex);

   memset(luid, 0xcc, sizeof(luid));
   reason = rusticl_dx9_adapter_luid(RUSTICL_DX9_ADAPTER_D3D9EX, device_ex,
                                     luid);
   CHECK(reason == NULL, "rusticl_dx9_adapter_luid(CL_ADAPTER_D3D9EX_KHR) failed: %s",
         reason != NULL ? reason : "");

   if (reason == NULL) {
      if (FAILED(d3d9ex->lpVtbl->GetAdapterLUID(d3d9ex, D3DADAPTER_DEFAULT,
                                                &expected))) {
         CHECK(0, "GetAdapterLUID for the expected value failed");
      } else {
         uint8_t want[RUSTICL_DX9_LUID_SIZE];

         rusticl_dx9_luid_store((uint32_t)expected.LowPart,
                                (uint32_t)expected.HighPart, want);
         CHECK(memcmp(luid, want, sizeof(want)) == 0,
               "the device LUID differs from IDirect3D9Ex::GetAdapterLUID");
         printf("D3D9Ex adapter LUID %08lx:%08lx\n",
                (unsigned long)expected.HighPart,
                (unsigned long)expected.LowPart);

         /* DXGI 里同一 LUID 的适配器，名字要与 EnumDisplayDevices 报的显卡名相同 */
         CHECK(dxgi_find_same_adapter(ident.DeviceName, &expected, desc,
                                      sizeof(desc)) == 1,
               "no DXGI adapter with the same LUID and name as D3D9 \"%s\" "
               "(closest description \"%s\")",
               ident.DeviceName, desc);
         if (desc[0] != '\0')
            printf("DXGI same adapter \"%s\"\n", desc);
      }
   }

   /* 非 Ex 设备：取不到 IDirect3D9Ex 时走 GetAdapterIdentifier 的 DeviceName 与
    * D3DKMTOpenAdapterFromGdiDisplayName。同一台适配器上，结果要与 Ex 一支相同 */
   d3d9 = Direct3DCreate9(D3D_SDK_VERSION);
   if (d3d9 != NULL) {
      present_params(hwnd, &pp, mode.Format);
      hr = d3d9->lpVtbl->CreateDevice(
         d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
         D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp,
         &device);
      if (SUCCEEDED(hr) && device != NULL) {
         uint8_t luid_plain[RUSTICL_DX9_LUID_SIZE];

         memset(luid_plain, 0xcc, sizeof(luid_plain));
         reason = rusticl_dx9_adapter_luid(RUSTICL_DX9_ADAPTER_D3D9, device,
                                           luid_plain);
         CHECK(reason == NULL,
               "rusticl_dx9_adapter_luid(CL_ADAPTER_D3D9_KHR) failed: %s",
               reason != NULL ? reason : "");
         CHECK(reason == NULL && memcmp(luid_plain, luid, sizeof(luid)) == 0,
               "the non-Ex device LUID differs from the Ex device LUID");
         device->lpVtbl->Release(device);
      } else {
         printf("SKIP: CreateDevice(HAL) failed hr=0x%08lx, the D3DKMT branch "
                "is not tested\n",
                (unsigned long)hr);
      }
      d3d9->lpVtbl->Release(d3d9);
   }

   device_ex->lpVtbl->Release(device_ex);
   d3d9ex->lpVtbl->Release(d3d9ex);
   DestroyWindow(hwnd);
}

/* COM 一支的媒体表面：在 D3D9Ex 设备上建 64×64 的共享 A8R8G8B8 离屏表面与 NV12 离屏表面，
 * 取描述与所属设备。D3D9 驱动不支持 NV12 的离屏表面时那一项 SKIP。事件查询在空设备上
 * 运行一次，C 侧的 drain 也运行一次 */
static void
test_com_surface(void)
{
   IDirect3D9Ex *d3d9ex = NULL;
   IDirect3DDevice9Ex *device = NULL;
   D3DDISPLAYMODE mode;
   D3DPRESENT_PARAMETERS pp;
   HWND hwnd;
   HRESULT hr;
   const char *reason;
   struct rusticl_dx9_surface_info info;

   hwnd = create_hidden_window();
   if (hwnd == NULL) {
      printf("SKIP: CreateWindow failed gle=%lu, the surface part is not tested\n",
             (unsigned long)GetLastError());
      return;
   }

   hr = Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d9ex);
   if (FAILED(hr) || d3d9ex == NULL) {
      printf("SKIP: Direct3DCreate9Ex failed hr=0x%08lx, the surface part is not "
             "tested\n",
             (unsigned long)hr);
      DestroyWindow(hwnd);
      return;
   }

   memset(&mode, 0, sizeof(mode));
   if (FAILED(d3d9ex->lpVtbl->GetAdapterDisplayMode(d3d9ex, D3DADAPTER_DEFAULT,
                                                    &mode))) {
      printf("SKIP: the primary D3D9 adapter has no display mode, the surface "
             "part is not tested\n");
      d3d9ex->lpVtbl->Release(d3d9ex);
      DestroyWindow(hwnd);
      return;
   }

   present_params(hwnd, &pp, mode.Format);
   hr = d3d9ex->lpVtbl->CreateDeviceEx(
      d3d9ex, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
      D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, NULL,
      &device);
   if (FAILED(hr) || device == NULL) {
      printf("SKIP: CreateDeviceEx(HAL) failed hr=0x%08lx, the surface part is "
             "not tested\n",
             (unsigned long)hr);
      d3d9ex->lpVtbl->Release(d3d9ex);
      DestroyWindow(hwnd);
      return;
   }

   /* 共享的 A8R8G8B8 离屏表面：pSharedHandle 指向一个值为 NULL 的变量，建侧写回句柄
    * [参考: ext-src\ms-win32-d3d9ex-sharing\dx9lh.md] */
   {
      HANDLE shared = NULL;
      IDirect3DSurface9 *surface = NULL;

      hr = device->lpVtbl->CreateOffscreenPlainSurfaceEx(
         device, 64, 64, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &surface, &shared, 0);
      if (FAILED(hr) || surface == NULL) {
         printf("SKIP: CreateOffscreenPlainSurfaceEx(A8R8G8B8, shared) failed "
                "hr=0x%08lx, the shared surface is not tested\n",
                (unsigned long)hr);
      } else {
         CHECK(shared != NULL, "CreateOffscreenPlainSurfaceEx wrote a NULL "
                "shared handle");
         printf("D3D9Ex shared surface handle %#llx\n",
                (unsigned long long)(uintptr_t)shared);

         memset(&info, 0, sizeof(info));
         reason = rusticl_dx9_surface_desc(surface, &info);
         CHECK(reason == NULL, "rusticl_dx9_surface_desc failed: %s",
               reason != NULL ? reason : "");
         CHECK(info.format == RUSTICL_DX9_FMT_A8R8G8B8, "format is %#x",
               info.format);
         CHECK(info.pool == RUSTICL_DX9_POOL_DEFAULT, "pool is %#x", info.pool);
         CHECK(info.width == 64 && info.height == 64, "extent is %ux%u",
               info.width, info.height);

         CHECK(rusticl_dx9_check_surface_pool(info.pool) == NULL,
               "D3DPOOL_DEFAULT rejected");
         CHECK(rusticl_dx9_check_format(info.format) == NULL,
               "A8R8G8B8 rejected");
         CHECK(rusticl_dx9_check_plane(info.format, 0) == NULL,
               "A8R8G8B8 plane 0 rejected");
         CHECK(rusticl_dx9_check_surface_handle((uint64_t)(uintptr_t)shared) ==
                  NULL,
               "the handle of the shared surface rejected");

         CHECK(rusticl_dx9_check_surface_device(surface, device) == NULL,
               "the surface was not created by the device");
         CHECK(rusticl_dx9_check_surface_object((uint64_t)(uintptr_t)surface) ==
                  NULL,
               "a non-NULL surface rejected");

         surface->lpVtbl->Release(surface);
      }
   }

   /* NV12 的离屏表面：电脑的 D3D9 驱动可能不支持这个格式，无法创建时 SKIP */
   {
      HANDLE shared = NULL;
      IDirect3DSurface9 *surface = NULL;
      uint32_t width = 0;
      uint32_t height = 0;

      hr = device->lpVtbl->CreateOffscreenPlainSurfaceEx(
         device, 64, 64, (D3DFORMAT)RUSTICL_DX9_FMT_NV12, D3DPOOL_DEFAULT,
         &surface, &shared, 0);
      if (FAILED(hr) || surface == NULL) {
         printf("SKIP: CreateOffscreenPlainSurfaceEx(NV12) failed hr=0x%08lx, "
                "the NV12 surface is not tested\n", (unsigned long)hr);
      } else {
         memset(&info, 0, sizeof(info));
         reason = rusticl_dx9_surface_desc(surface, &info);
         CHECK(reason == NULL, "rusticl_dx9_surface_desc(NV12) failed: %s",
               reason != NULL ? reason : "");
         CHECK(info.format == RUSTICL_DX9_FMT_NV12, "NV12 format is %#x",
               info.format);
         CHECK(info.pool == RUSTICL_DX9_POOL_DEFAULT, "NV12 pool is %#x",
               info.pool);
         CHECK(info.width == 64 && info.height == 64, "NV12 extent is %ux%u",
               info.width, info.height);
         CHECK(rusticl_dx9_check_format(info.format) == NULL, "NV12 rejected");
         CHECK(rusticl_dx9_check_plane(info.format, 0) == NULL,
               "NV12 plane 0 rejected");
         CHECK(rusticl_dx9_check_plane(info.format, 1) == NULL,
               "NV12 plane 1 rejected");

         rusticl_dx9_plane_extent(info.format, 0, info.width, info.height,
                                  &width, &height);
         CHECK(width == 64 && height == 64, "NV12 plane 0 is %ux%u", width,
               height);
         rusticl_dx9_plane_extent(info.format, 1, info.width, info.height,
                                  &width, &height);
         CHECK(width == 32 && height == 32, "NV12 plane 1 is %ux%u", width,
               height);

         surface->lpVtbl->Release(surface);
      }
   }

   /* 事件查询一次：Issue(D3DISSUE_END) 后轮询 GetData（带 D3DGETDATA_FLUSH） */
   {
      IDirect3DQuery9 *query = NULL;
      unsigned polls = 0;
      unsigned max_polls = 100;

      hr = device->lpVtbl->CreateQuery(device, D3DQUERYTYPE_EVENT, &query);
      CHECK(SUCCEEDED(hr) && query != NULL,
            "CreateQuery(D3DQUERYTYPE_EVENT) hr=0x%08lx", (unsigned long)hr);
      if (SUCCEEDED(hr) && query != NULL) {
         query->lpVtbl->Issue(query, D3DISSUE_END);
         do {
            hr = query->lpVtbl->GetData(query, NULL, 0, D3DGETDATA_FLUSH);
            polls++;
            if (hr == S_FALSE)
               Sleep(1);
         } while (hr == S_FALSE && polls < max_polls);

         printf("D3D9 event query: %u GetData call(s) before S_OK\n", polls);
         CHECK(hr == S_OK, "GetData on an empty device returned 0x%08lx after "
               "%u call(s)", (unsigned long)hr, polls);
         query->lpVtbl->Release(query);
      }
   }

   /* C 侧的同步状态：建、排空一次、毁 */
   {
      struct rusticl_dx9_sync *sync = NULL;
      uint32_t hresult = 0;

      reason = NULL;
      CHECK(rusticl_dx9_sync_init(device, &sync, &reason, &hresult) == 0,
            "rusticl_dx9_sync_init failed: %s hr=0x%08x",
            reason != NULL ? reason : "", (unsigned)hresult);
      if (sync != NULL) {
         hresult = 0;
         CHECK(rusticl_dx9_sync_drain(sync, &hresult) == 0,
               "rusticl_dx9_sync_drain failed hr=0x%08x", (unsigned)hresult);
         rusticl_dx9_sync_destroy(sync);
      }

      sync = NULL;
      reason = NULL;
      CHECK(rusticl_dx9_sync_init(NULL, &sync, &reason, &hresult) == -1,
            "rusticl_dx9_sync_init(NULL) accepted");
      CHECK(reason != NULL, "rusticl_dx9_sync_init(NULL) wrote no reason");
   }

   device->lpVtbl->Release(device);
   d3d9ex->lpVtbl->Release(d3d9ex);
   DestroyWindow(hwnd);
}
#endif

int
main(void)
{
   test_constants();
   test_adapter_type();
   test_adapter_set();
   test_luid_store();
   test_adapter_object();
   test_select_device();
   test_context_luid();
   test_context_interop();
   test_surface_constants();
   test_surface_format();
   test_surface_cl_format();
   test_surface_plane();
   test_surface_plane_extent();
   test_surface_pool();
   test_surface_handle();
   test_surface_route();
   test_surface_copy_plan();
   test_copy_direction();
   test_entry_wait();
   test_surface_object();
   test_surface_sync_path();
   test_surface_state();
   test_surface_adapter();

#ifdef _WIN32
   test_com_luid();
   test_com_surface();
#endif

   if (failures != 0) {
      printf("rusticl_dx9: %d failure(s)\n", failures);
      return 1;
   }

   printf("rusticl_dx9: all checks passed\n");
   return 0;
}
