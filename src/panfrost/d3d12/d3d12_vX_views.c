/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲视图的硬件描述符（模块文档 rk3588gpu-win/docs/d3d12/binding/buffer-views/）。
 *
 * 本文件按 -DPAN_ARCH=10、12、13 各编一份，符号由 d3d12_per_arch() 加后缀。
 * 四个函数填进 d3d12_vX_arch.c 的函数表，调用方经 d3d12_arch_get() 取表。
 *
 * 缓冲与空描述符的打包方式与 PanVK 的 write_buffer_desc、write_nulldesc 在
 * v9 及以后的那一支相同：都是一条 32 字节的 Buffer 或 Null。类型化缓冲交给
 * 该架构的 pan_buffer_texture_emit，与 PanVK 的 CreateBufferView 相同。
 * 格式是否支持按本架构格式表的 PAN_BIND_TEXEL_BUFFER 判定，并先排除
 * PIPE_FORMAT_NONE 与硬件格式号为 0 的项，与 PanVK 的
 * get_buffer_format_features 在没有物理设备时能做的部分相同。
 *
 * 文档：D12-BIND-BVIEW
 */

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"

#include "pan_desc.h"
#include "pan_format.h"
#include "pan_texture.h"

static_assert(sizeof(struct mali_buffer_packed) ==
                 D3D12_BIND_HW_DESCRIPTOR_BYTES,
              "buffer descriptor must be 32 bytes");
static_assert(sizeof(struct mali_null_descriptor_packed) ==
                 D3D12_BIND_HW_DESCRIPTOR_BYTES,
              "null descriptor must be 32 bytes");

void
d3d12_per_arch(pack_buffer)(uint64_t address, uint32_t size, void *out)
{
   struct mali_buffer_packed *packed = out;

   /* write_buffer_desc 只写 address 与 size。Size 是 32 位字段。v12、v13
    * 另有 Size hi，这里不写，保持缺省 0。CBV 上限 65536 字节，辅助数组
    * 不超过 1000000 个下标乘 32 字节，都放得进 32 位。 */
   pan_pack(packed, BUFFER, cfg) {
      cfg.address = address;
      cfg.size = size;
   }
}

void
d3d12_per_arch(pack_null)(void *out)
{
   struct mali_null_descriptor_packed *packed = out;

   /* 类型号 Null 的值是 0，这条描述符没有其它字段。打包结果 32 字节全为 0。 */
   pan_pack(packed, NULL_DESCRIPTOR, cfg)
      ;
}

void
d3d12_per_arch(pack_texel_buffer)(unsigned pipe_format, uint64_t address,
                                 uint32_t elements, void *out)
{
   struct pan_buffer_view bview = {
      .format = (enum pipe_format)pipe_format,
      .astc = { 0, 0 },
      .width_el = elements,
      .base = address,
      .offset = 0,
   };

   /* v9 及以后只产出一条 Buffer。步长、格式与字节数（v12、v13 含 Size hi）
    * 都由这一函数写入。调用方先用 texel_buffer_format_supported 判定格式。 */
   GENX(pan_buffer_texture_emit)(&bview, out);
}

bool
d3d12_per_arch(texel_buffer_format_supported)(unsigned pipe_format)
{
   const struct pan_format *fmt;

   if (pipe_format >= PIPE_FORMAT_COUNT)
      return false;

   /* 格式表给 NONE 标了 PAN_BIND_TEXEL_BUFFER。PanVK 在看这一位之前就把
    * NONE 判为不支持。这里同样回假，避免未指定格式被当成类型化缓冲。 */
   if (pipe_format == PIPE_FORMAT_NONE)
      return false;

   fmt = GENX(pan_format_from_pipe_format)((enum pipe_format)pipe_format);
   /* 硬件格式号为 0 表示表里没有这项。 */
   if (!fmt->hw)
      return false;
   return (fmt->bind & PAN_BIND_TEXEL_BUFFER) != 0;
}
