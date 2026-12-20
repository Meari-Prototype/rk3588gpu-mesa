/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 按架构的模板的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：d3d12_vX_arch.c 按 -DPAN_ARCH=10、12、13 各编一份得到的三个函数表
 * （经 d3d12_arch_get 取表）与 d3d12_arch.h 的换算规则。用例：
 *   1. 三个架构各取一次表：表本身非空，表里的架构号与取表时的一致，名字是
 *      "v10"、"v12"、"v13" 之一且三份互不相同；五项描述符编码中除
 *      pack_sampler 的四个函数指针都非空（pack_sampler 由采样器单测核对）；
 *   2. 本前端没有编表的架构号（0、6、7、9、11、14）取表返回 NULL；
 *   3. GPU 号换算架构：开发板 Mali-G610 的 0xa8670005 得 10；v12 的 G720
 *      （0xcc800000）与 v13 的 G725（0xdd800000）各得 12、13；Midgard 的
 *      0x06000000、0x07500000 得 4、5，JM 的 G52 r1（0x74020000）得 7、
 *      G57（0x90010000）得 9 —— 这四个都取不到表；
 *   4. 适配器私有信息报的 GPU 号（开发板实测 0xa8670005，能力回答按它判架构）
 *      经换算与取表得 v10 的表；能力回答一侧的用例在 d3d12_caps_test.c，设备
 *      一侧按内核报的 GPU 号选表，用例在 d3d12_device_test.c。
 *
 * 输入说明：0xa8670005 是开发板实测的 GPU 号（原样输入）；其余 GPU 号取自
 * panfrost 的型号表（mesa 的 src/panfrost/model/pan_model.c，型号名在注释里），
 * 覆盖换算规则的每一支。本用例不建设备，不读日志。
 */
// 文档：D12-PVK-LINK

#include "d3d12_arch.h"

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

/* 架构号、架构名与换算规则的期望值，四处用例共用。 */
static const unsigned table_arches[] = {D3D12_ARCH_V10, D3D12_ARCH_V12,
                                        D3D12_ARCH_V13};

static void
case_tables(void)
{
   const struct d3d12_arch_funcs *table;
   unsigned i, j;

   for (i = 0; i < sizeof(table_arches) / sizeof(table_arches[0]); i++) {
      table = d3d12_arch_get(table_arches[i]);
      CHECK(table != NULL);
      if (!table)
         continue;
      CHECK(table->arch == table_arches[i]);
      CHECK(table->name != NULL);
      CHECK(table->pack_buffer != NULL);
      CHECK(table->pack_null != NULL);
      CHECK(table->pack_texel_buffer != NULL);
      CHECK(table->texel_buffer_format_supported != NULL);
      if (!table->name)
         continue;
      switch (table_arches[i]) {
      case D3D12_ARCH_V10:
         CHECK(strcmp(table->name(), "v10") == 0);
         break;
      case D3D12_ARCH_V12:
         CHECK(strcmp(table->name(), "v12") == 0);
         break;
      case D3D12_ARCH_V13:
         CHECK(strcmp(table->name(), "v13") == 0);
         break;
      }
      /* 三份表不是同一个对象：每份表由各自的 d3d12_vX_arch.c 定义。 */
      for (j = 0; j < i; j++)
         CHECK(table != d3d12_arch_get(table_arches[j]));
   }
}

static void
case_unsupported_arch(void)
{
   static const unsigned unsupported[] = {0, 6, 7, 9, 11, 14};
   unsigned i;

   for (i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); i++)
      CHECK(d3d12_arch_get(unsupported[i]) == NULL);
}

static void
case_gpu_id(void)
{
   /* 开发板实测的 GPU 号（Mali-G610），与 v12 的 G720、v13 的 G725。 */
   CHECK(d3d12_arch_from_gpu_id(0xa8670005u) == D3D12_ARCH_V10);
   CHECK(d3d12_arch_from_gpu_id(0xcc800000u) == D3D12_ARCH_V12);
   CHECK(d3d12_arch_from_gpu_id(0xdd800000u) == D3D12_ARCH_V13);
   /* 没有编表的架构：Midgard 的两个型号走 pan_arch 的老式号分支，JM 的
    * Bifrost 与 Valhall 按高 4 位算。 */
   CHECK(d3d12_arch_from_gpu_id(0x06000000u) == 4);
   CHECK(d3d12_arch_from_gpu_id(0x07500000u) == 5);
   CHECK(d3d12_arch_from_gpu_id(0x74020000u) == 7);
   CHECK(d3d12_arch_from_gpu_id(0x90010000u) == 9);
   CHECK(d3d12_arch_get(d3d12_arch_from_gpu_id(0x74020000u)) == NULL);
   CHECK(d3d12_arch_get(d3d12_arch_from_gpu_id(0x90010000u)) == NULL);
}

/* 适配器私有信息报的 GPU 号（开发板实测 0xa8670005）换算出 v10 的表；设备
 * 一侧按内核报的 GPU 号选表的用例在 d3d12_device_test.c。 */
static void
case_device_path(void)
{
   const unsigned arch = d3d12_arch_from_gpu_id(0xa8670005u);
   const struct d3d12_arch_funcs *table = d3d12_arch_get(arch);

   CHECK(table != NULL);
   CHECK(arch == D3D12_ARCH_V10);
   if (table)
      CHECK(strcmp(table->name(), "v10") == 0);
}

int
main(void)
{
   case_tables();
   case_unsupported_arch();
   case_gpu_id();
   case_device_path();

   printf("d3d12_arch_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
