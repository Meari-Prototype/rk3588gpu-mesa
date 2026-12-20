/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲视图硬件编码的单测（meson test，套件 d3d12，名称
 * D12-BIND-BVIEW (encode v10)、v12、v13）。
 *
 * 本文件按 -DPAN_ARCH=10、12、13 各编一份。每份经 d3d12_arch_get(PAN_ARCH)
 * 取本架构的函数表，编出描述符，再用本架构的 genxml 解包，核对类型、地址、
 * 字节数、步长与格式。v12、v13 另核 Size hi。空描述符核对 32 字节全为 0。
 * 不支持的格式由 texel_buffer_format_supported 回假。
 *
 * 输入：0xa8670005 是开发板实测的 GPU 号，换算得架构 10。0x102000000 是假
 * 运行时的地址起点，描述符堆单测使用同一取值。限制：开发板尚无视图的实收
 * 参数。pipe 格式的未指定值是 PIPE_FORMAT_NONE。
 * 文档：D12-BIND-BVIEW
 */

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"

#include "pan_format.h"

#include "util/format/u_format.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                    \
         fails++;                                                              \
      }                                                                        \
   } while (0)

static const struct d3d12_arch_funcs *
funcs_for_this_arch(void)
{
   return d3d12_arch_get(PAN_ARCH);
}

static void
case_table(void)
{
   const struct d3d12_arch_funcs *funcs = funcs_for_this_arch();

   CHECK(funcs != NULL);
   if (!funcs)
      return;
   CHECK(funcs->arch == PAN_ARCH);
   CHECK(funcs->pack_buffer != NULL);
   CHECK(funcs->pack_null != NULL);
   CHECK(funcs->pack_texel_buffer != NULL);
   CHECK(funcs->texel_buffer_format_supported != NULL);
   /* 开发板实测的 GPU 号。本板是 v10，三份单测都核这一次换算。 */
   CHECK(d3d12_arch_from_gpu_id(0xa8670005u) == D3D12_ARCH_V10);
#if PAN_ARCH == 10
   CHECK(d3d12_arch_get(d3d12_arch_from_gpu_id(0xa8670005u)) == funcs);
#endif
}

/* 解包一条 Buffer。size_hi 仅 v12、v13 有这个字段，本测试的字节数都放得进
 * 32 位，因此高位为 0。 */
static void
expect_buffer(const void *raw, uint64_t address, uint32_t size,
              enum mali_buffer_type buffer_type, uint32_t stride,
              uint32_t memory_format)
{
   pan_unpack((const struct mali_buffer_packed *)raw, BUFFER, desc);

   CHECK(desc.type == MALI_DESCRIPTOR_TYPE_BUFFER);
   CHECK(desc.buffer_type == buffer_type);
   CHECK(desc.address == address);
   CHECK(desc.size == size);
#if PAN_ARCH >= 12
   CHECK(desc.size_hi == 0);
#endif
   CHECK(desc.stride == stride);
   CHECK(desc.conversion.memory_format == memory_format);
   CHECK(desc.conversion.raw == false);
}

static void
case_null(void)
{
   const struct d3d12_arch_funcs *funcs = funcs_for_this_arch();
   uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
   uint8_t zeros[D3D12_BIND_HW_DESCRIPTOR_BYTES];

   if (!funcs || !funcs->pack_null)
      return;
   memset(raw, 0xa5, sizeof(raw));
   funcs->pack_null(raw);
   memset(zeros, 0, sizeof(zeros));
   CHECK(memcmp(raw, zeros, sizeof(raw)) == 0);

   pan_unpack((const struct mali_null_descriptor_packed *)raw, NULL_DESCRIPTOR,
              nul);
   CHECK(nul.type == MALI_DESCRIPTOR_TYPE_NULL);
}

static void
case_pack_buffer(void)
{
   const struct d3d12_arch_funcs *funcs = funcs_for_this_arch();
   /* 0x102000000 是假运行时的地址起点。65536 是 CBV 的字节上限，256 是
    * CBV 的对齐。32 是辅助数组一个下标的字节数。 */
   static const struct {
      uint64_t address;
      uint32_t size;
   } cases[] = {
      { 0, 0 },
      { 0x102000000ull, 256 },
      { 0x102000000ull, 65536 },
      { 0x102010000ull, 32 },
      { 0x102000040ull, 0xffffffffu },
   };
   unsigned i;

   if (!funcs || !funcs->pack_buffer)
      return;
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];

      memset(raw, 0xa5, sizeof(raw));
      funcs->pack_buffer(cases[i].address, cases[i].size, raw);
      expect_buffer(raw, cases[i].address, cases[i].size,
                    MALI_BUFFER_TYPE_SIMPLE, 0, 0);
   }
}

static void
case_texel(void)
{
   const struct d3d12_arch_funcs *funcs = funcs_for_this_arch();
   /* 元素个数 2^27 是类型化缓冲的元素上限。乘上 16 字节后是 2^31，仍放得进
    * Buffer 的 32 位 Size。 */
   static const struct {
      enum pipe_format format;
      uint32_t elements;
   } cases[] = {
      { PIPE_FORMAT_R32_FLOAT, 1 },
      { PIPE_FORMAT_R32_UINT, 4 },
      { PIPE_FORMAT_R8G8B8A8_UNORM, 16 },
      { PIPE_FORMAT_R32G32B32A32_FLOAT, 1u << 27 },
   };
   const uint64_t address = 0x102000000ull;
   unsigned i;

   if (!funcs || !funcs->pack_texel_buffer)
      return;
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      unsigned stride = util_format_get_blocksize(cases[i].format);
      uint64_t bytes = (uint64_t)cases[i].elements * stride;
      uint32_t hw;

      CHECK(bytes <= 0xffffffffu);
      CHECK(funcs->texel_buffer_format_supported(cases[i].format));
      hw = GENX(pan_format_from_pipe_format)(cases[i].format)->hw;
      memset(raw, 0xa5, sizeof(raw));
      funcs->pack_texel_buffer(cases[i].format, address, cases[i].elements,
                              raw);
      expect_buffer(raw, address, (uint32_t)bytes, MALI_BUFFER_TYPE_STRUCTURE,
                    stride, hw);
   }
}

static void
case_format_supported(void)
{
   const struct d3d12_arch_funcs *funcs = funcs_for_this_arch();

   if (!funcs || !funcs->texel_buffer_format_supported)
      return;
   /* 未指定。格式表给它标了 texel 位，判定函数仍回假。 */
   CHECK(funcs->texel_buffer_format_supported(PIPE_FORMAT_NONE) == false);
   CHECK(funcs->texel_buffer_format_supported(PIPE_FORMAT_R32_FLOAT) == true);
   CHECK(funcs->texel_buffer_format_supported(PIPE_FORMAT_R32_UINT) == true);
   CHECK(funcs->texel_buffer_format_supported(PIPE_FORMAT_R32G32B32A32_FLOAT) ==
         true);
   CHECK(funcs->texel_buffer_format_supported(PIPE_FORMAT_R8G8B8A8_UNORM) ==
         true);
   /* v7 起 32 位 NORM 不再作为 texel 缓冲。深度与压缩格式表里没有这一位。 */
   CHECK(funcs->texel_buffer_format_supported(PIPE_FORMAT_R32_UNORM) == false);
   CHECK(funcs->texel_buffer_format_supported(PIPE_FORMAT_Z32_FLOAT) == false);
   CHECK(funcs->texel_buffer_format_supported(PIPE_FORMAT_DXT1_RGB) == false);
   CHECK(funcs->texel_buffer_format_supported(PIPE_FORMAT_COUNT) == false);
   CHECK(funcs->texel_buffer_format_supported(0xffffffffu) == false);
}

int
main(void)
{
   case_table();
   case_null();
   case_pack_buffer();
   case_texel();
   case_format_supported();

   printf("d3d12_views_test_v%u: %s (%d checks failed)\n", (unsigned)PAN_ARCH,
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
