/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_rga3_route.h -- 视频处理交给 RGA3 的判定与换算。
 *
 * 输入是一份与 D3D 无关的中立描述：每一层的格式、表面、源与目标矩形、朝向、
 * 是否逐行、要 GPU 做的滤镜与颜色换算、色彩空间与 alpha，以及输出的格式、
 * 表面、输出目标矩形、色彩空间与 alpha 填充。判定按固定次序进行，第一个不符
 * 即返回原因码，并在出参写出流号、字段名与取值；全部通过时出参带一份写表库
 * 的请求（`rga3_job`）。
 *
 * 约束：
 *   - 纯逻辑：不访问设备、不分配内存、不写日志。拒绝的原因由调用方写进日志，
 *     限频与计数也在调用方。
 *   - 只包含 C 标准头与寄存器库的公开头 rga3.h，C 与 C++ 都能包含。
 *   - 判定次序、字段名与原因短词见 rk3588gpu-win/docs/video/d3d11-video/rga-iep/design.md
 *     与 reference.md。
 */
// 文档：VID-D11V-RGA
#pragma once

#include <stdint.h>

#include "rga3.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 换不成库的色彩空间（例如 RGB 的未定义范围、表外矩阵）时的取值。库的
 * enum rga3_cs 没有计数量，取最后一个枚举值加一。 */
#define VCORE_RGA3_CS_NONE (RGA3_CS_2020_FULL + 1u)

/* 输出一侧的原因没有对应的流：出参的流号写这个值。 */
#define VCORE_RGA3_ROUTE_STREAM_OUTPUT 0xFFFFFFFFu

/* 层数上限，与视频处理器的流上限相同。 */
#define VCORE_RGA3_ROUTE_MAX_LAYERS 8u

/* 滤镜位：一层有一个可调滤镜启用且取值不是缺省时置位。 */
enum VcoreRga3RouteFilterBits {
   VCORE_RGA3_ROUTE_FILTER_BRIGHTNESS = 1u,
   VCORE_RGA3_ROUTE_FILTER_CONTRAST   = 2u,
   VCORE_RGA3_ROUTE_FILTER_HUE        = 4u,
   VCORE_RGA3_ROUTE_FILTER_SATURATION = 8u
};

/* alpha 填充模式的取值，与 D3D11 的
 * D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE 逐值相同；D3D9 一侧按同一组值
 * 传入。 */
enum VcoreRga3RouteAlphaFill {
   VCORE_RGA3_ROUTE_ALPHA_OPAQUE       = 0u,
   VCORE_RGA3_ROUTE_ALPHA_BACKGROUND   = 1u,
   VCORE_RGA3_ROUTE_ALPHA_DESTINATION  = 2u,
   VCORE_RGA3_ROUTE_ALPHA_SOURCE_STREAM = 3u
};

/* 判定结果的原因码。 */
enum VcoreRga3RouteReason {
   VCORE_RGA3_ROUTE_OK = 0,
   VCORE_RGA3_ROUTE_SWITCH,       /* 开关不允许 */
   VCORE_RGA3_ROUTE_NO_NODE,      /* 节点映射没有"RGA3" */
   VCORE_RGA3_ROUTE_DISABLED,     /* 本设备的 RGA3 路径已停用 */
   VCORE_RGA3_ROUTE_NO_LAYER,     /* 没有层，只画背景 */
   VCORE_RGA3_ROUTE_LAYERS,       /* 层数大于 2 */
   VCORE_RGA3_ROUTE_OUT_FORMAT,   /* 输出格式不在库的写侧格式里 */
   VCORE_RGA3_ROUTE_OUT_SURFACE,  /* 输出表面不可用 */
   VCORE_RGA3_ROUTE_CS,           /* 色彩空间换不成库的枚举 */
   VCORE_RGA3_ROUTE_CLIP,         /* 第 0 层的目标矩形超出输出目标矩形 */
   VCORE_RGA3_ROUTE_BACKGROUND,   /* 第 0 层的目标矩形不等于输出目标矩形 */
   VCORE_RGA3_ROUTE_DEINTERLACE,  /* 按场取行 */
   VCORE_RGA3_ROUTE_FILTER,       /* 有滤镜要 GPU 做 */
   VCORE_RGA3_ROUTE_TRANSFER,     /* 要换传输特性 */
   VCORE_RGA3_ROUTE_PRIMARIES,    /* 两侧有效原色不同 */
   VCORE_RGA3_ROUTE_IN_FORMAT,    /* 输入格式不在库的格式表里 */
   VCORE_RGA3_ROUTE_IN_SURFACE,   /* 输入表面不可用 */
   VCORE_RGA3_ROUTE_BLEND,        /* 第 0 层要混合 */
   VCORE_RGA3_ROUTE_ALPHA_FILL,   /* alpha 填充的组合库做不了 */
   VCORE_RGA3_ROUTE_LIB,          /* 库的核对不通过；原因在 lib_reason */
   VCORE_RGA3_ROUTE_REASON_COUNT
};

/* 一幅表面。地址是这一块分配在 (0,0) 处的 32 位视频地址；宽高是这一层的
 * 像素尺寸，`height` 可以是对齐高度（解码表面）。 */
struct vcore_rga3_surf {
   uint32_t valid;    /* 1 = 已分配且可交给视频映射 */
   uint32_t linear;   /* 1 = 光栅（线性）排布 */
   uint32_t y_addr;   /* 第一个平面（亮度或 RGB）的地址 */
   uint32_t c_addr;   /* 第二个平面（色度）的地址；单平面格式为 0 */
   uint32_t pitch;    /* 行距，字节 */
   uint32_t width;    /* 这一层的像素宽 */
   uint32_t height;   /* 这一层的像素高 */
};

/* 一层输入。`src` 与 `dst` 都按左、上、右、下四个数给出：源是输入表面的像素、
 * 旋转之前；目标是输出表面的坐标、旋转之后。 */
struct vcore_rga3_route_layer {
   uint32_t index;           /* 流号：D3D 流数组的下标 */
   uint32_t dxgi_format;     /* DXGI_FORMAT 的原值 */
   uint32_t has_alpha;       /* 1 = 格式带 alpha 通道 */
   struct vcore_rga3_surf surf;
   int32_t  src[4];
   int32_t  dst[4];
   uint32_t rotation;        /* 顺时针 90 度步数 0～3 */
   uint32_t hflip;           /* 旋转之后在输出方向水平翻转 */
   uint32_t vflip;           /* 旋转之后在输出方向垂直翻转 */
   uint32_t progressive;     /* 0 = 按场取行 */
   uint32_t filters;         /* 要 GPU 做的滤镜位，取 VcoreRga3RouteFilterBits */
   uint32_t transfer;        /* 1 = 要 GPU 换传输特性 */
   uint32_t primaries_differ;/* 1 = 两侧有效原色不同 */
   uint32_t cs;              /* enum rga3_cs；换不成时 VCORE_RGA3_CS_NONE */
   float    plane_alpha;     /* 平面 alpha */
   uint32_t pixel_alpha;     /* 1 = 逐像素 alpha 参与混合 */
};

/* 一次判定的中立描述。`node` 是节点映射里单元 7 的节点序，0 表示没有节点；
 * `disabled` 是本设备的 RGA3 路径已停用的标志。`target` 是输出目标矩形，
 * 已裁到输出表面内。`alpha_fill` 取 VcoreRga3RouteAlphaFill；`alpha_stream`
 * 是 SOURCE_STREAM 指定的流号；`background_alpha_one` 为 1 表示背景 alpha
 * 是 1。 */
struct vcore_rga3_route_in {
   uint32_t allowed;
   uint32_t node;
   uint32_t disabled;
   uint32_t layer_count;
   struct vcore_rga3_route_layer layer[VCORE_RGA3_ROUTE_MAX_LAYERS];
   uint32_t out_dxgi_format;
   uint32_t out_has_alpha;
   uint32_t out_cs;          /* enum rga3_cs；换不成时 VCORE_RGA3_CS_NONE */
   struct vcore_rga3_surf out_surf;
   int32_t  target[4];
   uint32_t alpha_fill;
   uint32_t alpha_stream;
   uint32_t background_alpha_one;
};

/* 判定的出参。通过时 reason 为 VCORE_RGA3_ROUTE_OK、field 为 NULL、job
 * 填满；不通过时 job 不作数。LIB 的原因码另写在 lib_reason，字段名与取值
 * 取库的出参。`stream` 是出问题的层所在的流号，输出一侧的原因写
 * VCORE_RGA3_ROUTE_STREAM_OUTPUT。 */
struct vcore_rga3_route_out {
   uint32_t reason;
   uint32_t lib_reason;
   uint32_t stream;
   uint32_t value;
   const char *field;
   struct rga3_job job;
};

/* 按固定次序判定一份中立描述，通过时填一份库的请求。返回原因码，与出参的
 * reason 相同。 */
uint32_t vcore_rga3_route(const struct vcore_rga3_route_in *in,
                          struct vcore_rga3_route_out *out);

/* 原因码的短词：通过时回 "ok"，表外的取值为 "unknown"。LIB 回 "lib"，
 * 调用方再把库的短词接在后面写成 "lib-<库短词>"。 */
const char *vcore_rga3_route_text(uint32_t reason);

#ifdef __cplusplus
}
#endif
