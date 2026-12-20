/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 顶点缓冲描述符里那一段可取字节的算法：从资源宽度里减掉绑定偏移，不减成负数。
 *
 * Valhall 的顶点缓冲描述符（`Buffer` 描述符的 Size 字段）按这个宽度装，
 * 着色器侧的取数与 IA 的取数都看它 [参考: src/panfrost/genxml/v10.xml 的
 * "Buffer" 与 pan_cmdstream.c 的 panfrost_emit_vertex_buffers]。绑定偏移是
 * 应用给的（D3D11 的 IASetVertexBuffers 的 pOffsets[i]、gallium 的
 * pipe_vertex_buffer.buffer_offset），可以比资源本身还大：D3D11 只在
 * 绘制时按缓冲大小判越界、不拦绑定的偏移 [参考: D3D11.3 功能规范 8.19.2
 * "Addressing Bounds"]。减出负数再装进 32 位字段就是一个接近 4 GiB 的大小，
 * 硬件据此认为整段都可取——越界取数会打到缓冲之外别的东西上，落到未映射页就是
 * 页错误（本仓读数：WebGL CTS 的 out-of-bounds-array-buffers 那一页的
 * x-t484-page-oob-array-buffers/page-klog.txt，着色器侧读未映射页）。
 *
 * 因此夹到 0：偏移越界时这一段取不到任何字节。
 *
 * 纯函数，只依赖标准头；驱动与 pan_vb_range_test.c 用同一份。
 */
// 文档：D3D-GAL-PANF

#ifndef PAN_VB_RANGE_H
#define PAN_VB_RANGE_H

#include <stdint.h>

/* 顶点缓冲描述符里写进去的字节数：资源宽度减绑定偏移，偏移越过宽度时为 0。
 * 超过 32 位时取 UINT32_MAX（描述符的 Size 只有 32 位）。 */
static inline uint32_t
pan_vb_desc_size(uint64_t width0, uint32_t offset)
{
   if (width0 <= offset)
      return 0;

   const uint64_t n = width0 - offset;

   return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

/* 属性描述符的地址基数：资源基址加绑定偏移（偏移越界时仍按原值算，地址由
 * pan_vb_desc_size 的 0 兜住：大小为 0 的描述符取不到字节）。 */
static inline uint64_t
pan_vb_attr_base(uint64_t base, uint32_t offset)
{
   return base + (uint64_t)offset;
}

#endif /* PAN_VB_RANGE_H */
