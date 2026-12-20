/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 预编译内核头部的主机单测。
 *
 * 细分、几何着色器、查询与间接绘制用的内核是预先编好的（libpan_shaders_v10.c）。
 * 每个内核是一个 uint32_t 数组：开头是 struct bifrost_precompiled_kernel_info
 * （整个 struct pan_shader_info，其后是工作组的三维大小与二进制字节数），紧接着是
 * 二进制。驱动（panvk_vX_precomp_cache.c 的 panvk_get_precompiled_locked）按本
 * 次构建里这个结构体的布局读头部，二进制从 sizeof(头部) 处开始。
 *
 * 构建时用的预编译产物可以是预先生成、随仓库存放的一份（-Dpan-precomp-dir），
 * 它是按生成时的结构体布局写的。之后若改了 struct pan_shader_info 的大小或字段
 * 次序，驱动就从错位的地方读工作组大小与二进制字节数，上传二进制时越界读主机内存，
 * 进程以访问违例退出，没有驱动错误行；只在第一次用到预编译内核的绘制上出现（例如
 * 带曲面细分的绘制）。
 *
 * 本测试按驱动的同一算法读每个 v10 内核的头部，核对：
 *   - 阶段是计算，工作组三维都在 1～1024 之间、乘积不超过 1024；
 *   - 二进制字节数非 0、是 4 的倍数、不超过 1 MiB；
 *   - 细分三角形域内核（PANLIB_TESS_TRI）与查询结果拷贝内核的读数与产物文件里
 *     数出来的相同：头部 510 个字，二进制 41344 与 1536 字节，工作组 64×1×1 与
 *     1×1×1。二进制字节数 =（产物里该内核数组声明的字数 − 头部字数）× 4，例如
 *     panlib_tess_tri_0_default[10846] 得 (10846 − 510) × 4 = 41344；头部最后四个
 *     字是工作组三维与二进制字节数，可与算出的值对照。
 *   单测编进的是构建目录配置时 -Dpan-precomp-dir 所指目录里的那份产物（构建目录的
 *   meson-info/intro-buildoptions.json 存着该值）；读数与期望不符时，先核对这个
 *   选项指向的是否为与本源码对应的产物。预编译内核源码或编译器改动后重出产物，
 *   须按同一算法重算这两个期望值。
 * 不建设备，不发命令。
 */
// 文档：VK-CMD-COMP

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "compiler/shader_enums.h"
#include "bifrost/bifrost_compile.h"
#include "libpan_shaders_v10.h"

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

/* 与 panvk_get_precompiled_locked 相同的读法 */
static const struct bifrost_precompiled_kernel_info *
kernel_info(unsigned program)
{
   return (const struct bifrost_precompiled_kernel_info *)
      libpan_shaders_default_v10[program];
}

static void
check_sane(unsigned program)
{
   const struct bifrost_precompiled_kernel_info *k = kernel_info(program);
   if (k == NULL)
      return;

   const unsigned x = k->local_size_x, y = k->local_size_y,
                  z = k->local_size_z;
   const bool dims_ok = x >= 1 && x <= 1024 && y >= 1 && y <= 1024 &&
                        z >= 1 && z <= 1024 && (uint64_t)x * y * z <= 1024;

   CHECK(k->info.stage == MESA_SHADER_COMPUTE && dims_ok &&
            k->binary_size > 0 && k->binary_size % 4 == 0 &&
            k->binary_size <= (1u << 20),
         "program %u: stage=%d local=%ux%ux%u binary_size=%u "
         "(sizeof(struct bifrost_precompiled_kernel_info)=%zu)",
         program, (int)k->info.stage, x, y, z, k->binary_size,
         sizeof(struct bifrost_precompiled_kernel_info));
}

static void
check_known(const char *name, unsigned program, unsigned header_words,
            unsigned binary_size, unsigned lx, unsigned ly, unsigned lz)
{
   const struct bifrost_precompiled_kernel_info *k = kernel_info(program);
   CHECK(k != NULL, "%s: program %u missing", name, program);
   if (k == NULL)
      return;

   CHECK(sizeof(*k) == header_words * 4,
         "%s: sizeof(struct bifrost_precompiled_kernel_info)=%zu, the "
         "precompiled kernels were written with %u bytes",
         name, sizeof(*k), header_words * 4);
   CHECK(k->binary_size == binary_size && k->local_size_x == lx &&
            k->local_size_y == ly && k->local_size_z == lz,
         "%s: binary_size=%u local=%ux%ux%u, want %u and %ux%ux%u", name,
         k->binary_size, k->local_size_x, k->local_size_y, k->local_size_z,
         binary_size, lx, ly, lz);
}

int
main(void)
{
   for (unsigned p = 0; p < LIBPAN_SHADERS_NUM_PROGRAMS; p++)
      check_sane(p);

   check_known("tess_tri", PANLIB_TESS_TRI, 510, 41344, 64, 1, 1);
   check_known("copy_ts_query_result", PANLIB_COPY_TS_QUERY_RESULT, 510,
               1536, 1, 1, 1);

   if (failures) {
      printf("panvk_precomp_info: %d failure(s)\n", failures);
      return 1;
   }

   printf("panvk_precomp_info: %u programs ok\n", LIBPAN_SHADERS_NUM_PROGRAMS);
   return 0;
}
