/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 翻译库 dxil-spirv 的接入检查（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：subprojects/dxil-spirv 编出的静态库，经 dxil_spirv_c.h 的 C 接口。
 * 本测试不接收系统或硬件传入的结构。核对的是链接进来的那一份库：
 *   1. dxil_spv_get_version 的主版本与次版本是 2 与 77，补丁号不限；
 *   2. dxil_spv_converter_supports_option 对七个选项都返回真。
 * 选项取值取自头文件里的枚举，不是另行设想的整数。这七个选项是翻译物理存储
 * 缓冲、绑定与子组时要用的；本测试仅核对库识别它们，不翻译着色器。
 */
// 文档：D12-DXIL-DXSPV

#include "dxil_spirv_c.h"

#include <stdio.h>

static int fails;

static void
check_version(void)
{
   unsigned major = 0, minor = 0, patch = 0;

   dxil_spv_get_version(&major, &minor, &patch);
   printf("dxil_spv_get_version: %u.%u.%u\n", major, minor, patch);
   if (major != DXIL_SPV_API_VERSION_MAJOR || minor != DXIL_SPV_API_VERSION_MINOR) {
      fprintf(stderr,
              "FAIL version %u.%u.%u, header is %u.%u.%u\n",
              major, minor, patch,
              DXIL_SPV_API_VERSION_MAJOR,
              DXIL_SPV_API_VERSION_MINOR,
              DXIL_SPV_API_VERSION_PATCH);
      fails++;
   }
}

struct option_case {
   dxil_spv_option option;
   const char *name;
};

static void
check_options(void)
{
   static const struct option_case cases[] = {
      { DXIL_SPV_OPTION_PHYSICAL_STORAGE_BUFFER, "PHYSICAL_STORAGE_BUFFER" },
      { DXIL_SPV_OPTION_SSBO_ALIGNMENT, "SSBO_ALIGNMENT" },
      { DXIL_SPV_OPTION_SCALAR_BLOCK_LAYOUT, "SCALAR_BLOCK_LAYOUT" },
      { DXIL_SPV_OPTION_BINDLESS_TYPED_BUFFER_OFFSETS, "BINDLESS_TYPED_BUFFER_OFFSETS" },
      { DXIL_SPV_OPTION_BINDLESS_OFFSET_BUFFER_LAYOUT, "BINDLESS_OFFSET_BUFFER_LAYOUT" },
      { DXIL_SPV_OPTION_PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING, "PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING" },
      { DXIL_SPV_OPTION_SUBGROUP_PROPERTIES, "SUBGROUP_PROPERTIES" },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      dxil_spv_bool ok = dxil_spv_converter_supports_option(cases[i].option);

      printf("option %s (%u): %u\n",
             cases[i].name, (unsigned)cases[i].option, (unsigned)ok);
      if (ok != DXIL_SPV_TRUE) {
         fprintf(stderr, "FAIL option %s (%u) returned %u\n",
                 cases[i].name, (unsigned)cases[i].option, (unsigned)ok);
         fails++;
      }
   }
}

int
main(void)
{
   check_version();
   check_options();
   printf("d3d12_dxil_spirv_smoke_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
