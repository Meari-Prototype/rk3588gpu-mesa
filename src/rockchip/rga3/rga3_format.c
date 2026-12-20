/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * 格式表、DXGI 格式的换算与一幅表面的核对。
 *
 * 每种格式在两侧各取四个寄存器字段：像素格式、存放方式、像素交换、YC 交换。
 * 写侧不全收：YUY2 只能作输入。R8G8B8A8 在写侧用格式 6（内存字节序 B、G、R、A）
 * 加像素交换 1，因为硬件写侧没有 RGBA 的格式号。取值与依据见
 * rk3588gpu-win/docs/external/rk3588-video/rga3.md 的"格式与字节序"一节。
 *
 * 表面的核对次序是格式、行距、亮度地址、色度地址：第一个不符即返回，出参给出
 * 该字段的名字与取值。
 */

#include <stddef.h>

#include "rga3.h"
#include "rga3_regs.h"

static const struct rga3_format_info rga3_formats[] = {
   { RGA3_FMT_NV12,      1u, RGA3_CHROMA_420, 1u, 2u, 0u,
     0u, RGA3_LAYOUT_SEMI_PLANAR, 0u, 0u, 1u,
     0u, RGA3_LAYOUT_SEMI_PLANAR, 0u, 0u },
   { RGA3_FMT_YUY2,      1u, RGA3_CHROMA_422, 2u, 1u, 0u,
     1u, RGA3_LAYOUT_INTERLEAVED, 0u, 1u, 0u,
     0u, 0u, 0u, 0u },
   { RGA3_FMT_B8G8R8A8,  0u, RGA3_CHROMA_NONE, 4u, 1u, 1u,
     6u, RGA3_LAYOUT_INTERLEAVED, 0u, 0u, 1u,
     6u, RGA3_LAYOUT_INTERLEAVED, 0u, 0u },
   { RGA3_FMT_B8G8R8X8,  0u, RGA3_CHROMA_NONE, 4u, 1u, 0u,
     6u, RGA3_LAYOUT_INTERLEAVED, 0u, 0u, 1u,
     6u, RGA3_LAYOUT_INTERLEAVED, 0u, 0u },
   { RGA3_FMT_R8G8B8A8,  0u, RGA3_CHROMA_NONE, 4u, 1u, 1u,
     8u, RGA3_LAYOUT_INTERLEAVED, 0u, 0u, 1u,
     6u, RGA3_LAYOUT_INTERLEAVED, 1u, 0u },
};

RKGPU_W_STATIC_ASSERT (sizeof(rga3_formats) / sizeof(rga3_formats[0]) == RGA3_FMT_R8G8B8A8,
                       "the format table has one entry per enum value");

/* 表面三处的字段名。下标与 RGA3_SIDE_* 一致，第二维是格式、行距、亮度地址、
 * 色度地址。拒绝时出参的 field 指向这里，所以是静态字符串。 */
static const char *const rga3_surface_fields[3][4] = {
   { "out.format", "out.pitch", "out.y", "out.c" },
   { "layer0.format", "layer0.pitch", "layer0.y", "layer0.c" },
   { "layer1.format", "layer1.pitch", "layer1.y", "layer1.c" },
};

uint32_t
rga3_reject_set (struct rga3_reject *why, uint32_t reason, const char *field,
                 uint32_t value)
{
   if (why != NULL) {
      why->reason = reason;
      why->field = field;
      why->value = value;
   }
   return reason;
}

uint32_t
rga3_format_get (uint32_t format, struct rga3_format_info *info)
{
   uint32_t i;

   for (i = 0u; i < sizeof(rga3_formats) / sizeof(rga3_formats[0]); i++) {
      if (rga3_formats[i].format == format) {
         if (info != NULL)
            *info = rga3_formats[i];
         return 1u;
      }
   }
   return 0u;
}

uint32_t
rga3_format_from_dxgi (uint32_t dxgi_format)
{
   switch (dxgi_format) {
   case 103u: return RGA3_FMT_NV12;
   case 107u: return RGA3_FMT_YUY2;
   case 87u:  return RGA3_FMT_B8G8R8A8;
   case 88u:  return RGA3_FMT_B8G8R8X8;
   case 28u:  return RGA3_FMT_R8G8B8A8;
   default:   return RGA3_FMT_NONE;
   }
}

uint32_t
rga3_surface_check (const struct rga3_surface *surf, uint32_t side,
                    uint32_t out, struct rga3_reject *why)
{
   struct rga3_format_info info;
   const char *const *names;

   /* 越界的 side 按输出侧取字段名：内部调用只给三处之一。 */
   if (side > RGA3_SIDE_LAYER1)
      side = RGA3_SIDE_OUT;
   names = rga3_surface_fields[side];

   if (surf == NULL)
      return rga3_reject_set(why, RGA3_REJ_FORMAT, names[0], RGA3_FMT_NONE);
   if (rga3_format_get(surf->format, &info) == 0u ||
       (out != 0u && info.wr_supported == 0u))
      return rga3_reject_set(why, RGA3_REJ_FORMAT, names[0], surf->format);
   if ((surf->pitch & 15u) != 0u || surf->pitch > RGA3_MAX_PITCH ||
       surf->pitch < surf->width * info.bpp)
      return rga3_reject_set(why, RGA3_REJ_PITCH, names[1], surf->pitch);
   if (surf->y_addr == 0u || (surf->y_addr & 15u) != 0u ||
       surf->y_addr >= RGA3_ADDRESS_LIMIT)
      return rga3_reject_set(why, RGA3_REJ_ADDRESS, names[2], surf->y_addr);
   /* 半平面的色度地址与亮度地址同样核；单平面格式不用 c_addr。 */
   if (info.planes == 2u &&
       (surf->c_addr == 0u || (surf->c_addr & 15u) != 0u ||
        surf->c_addr >= RGA3_ADDRESS_LIMIT))
      return rga3_reject_set(why, RGA3_REJ_ADDRESS, names[3], surf->c_addr);
   return rga3_reject_set(why, RGA3_OK, NULL, 0u);
}

const char *
rga3_reason_text (uint32_t reason)
{
   switch (reason) {
   case RGA3_OK:                     return "ok";
   case RGA3_REJ_LAYERS:             return "layers";
   case RGA3_REJ_FORMAT:             return "format";
   case RGA3_REJ_PITCH:              return "pitch";
   case RGA3_REJ_ADDRESS:            return "address";
   case RGA3_REJ_RECT:               return "rect";
   case RGA3_REJ_SIZE:               return "size";
   case RGA3_REJ_PARITY:             return "parity";
   case RGA3_REJ_ALIGN:              return "align";
   case RGA3_REJ_ALPHA:              return "alpha";
   case RGA3_REJ_ROTATION:           return "rotation";
   case RGA3_REJ_SCALE:              return "scale";
   case RGA3_REJ_CSC_MODE:           return "csc-mode";
   case RGA3_REJ_RGB_RANGE:          return "rgb-range";
   case RGA3_REJ_CSC_SAME_DOMAIN:    return "csc-same-domain";
   case RGA3_REJ_TABLE:              return "table";
   default:                          return "unknown";
   }
}
