/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * RGA3 写表库的公开接口：把一次二维处理请求换成 RGA3 命令段的 48 个寄存器值。
 *
 * 请求最多两层。每一层有一幅源表面、一个裁剪框、在输出矩形里的位置与尺寸、
 * 旋转与镜像、色彩空间与 alpha；输出是一幅表面、它在输出矩形里的位置与尺寸、
 * 输出色彩空间与输出 alpha 的取法。结果写进 RKG_VID_SUB_PRIV（单元 7、
 * 格式 0x500），由内核写进命令段。
 *
 * 约束：
 *   - 纯函数：不分配内存、不写日志、不读全局状态。拒绝时经 why 返回原因码、
 *     字段名与不符的取值，日志由调用方写。
 *   - 只包含 C 标准头与契约头 rk3588gpu_wddm.h，C 与 C++ 都能包含。
 *   - 原因码与字段名的写法见 rk3588gpu-win/docs/video/d3d11-video/rga-iep/reference.md；
 *     硬件事实见 rk3588gpu-win/docs/external/rk3588-video/rga3.md。
 */
#pragma once

#include <stdint.h>

#include "rk3588gpu_wddm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 格式：视频处理器的 5 种输入与 5 种输出里 RGA3 收的那些，按内存字节序命名
 * （DXGI 的值见 rga3_format_from_dxgi）。 */
enum rga3_format {
   RGA3_FMT_NONE = 0,
   RGA3_FMT_NV12,
   RGA3_FMT_YUY2,
   RGA3_FMT_B8G8R8A8,
   RGA3_FMT_B8G8R8X8,
   RGA3_FMT_R8G8B8A8,
};

/* 色彩空间：YUV 一侧按矩阵与范围分，RGB 一侧只分范围。库不把 709 全幅与
 * 2020 全幅当可用：硬件只有有限范围的 709，2020 也只有一档。 */
enum rga3_cs {
   RGA3_CS_RGB_FULL = 0,
   RGA3_CS_RGB_LIMITED,
   RGA3_CS_601_LIMITED,
   RGA3_CS_601_FULL,
   RGA3_CS_709_LIMITED,
   RGA3_CS_709_FULL,
   RGA3_CS_2020_LIMITED,
   RGA3_CS_2020_FULL,
};

/* 输出 alpha 的取法：恒为 255，或取第 0 层的逐像素 alpha。 */
enum rga3_alpha_out {
   RGA3_ALPHA_OPAQUE = 0,
   RGA3_ALPHA_SOURCE = 1,
};

/* 一幅表面。格式、地址与行距按表面的分配给，宽高按这一层的像素尺寸给。 */
struct rga3_surface {
   uint32_t format;     /* enum rga3_format */
   uint32_t y_addr;     /* 第一个平面（亮度或 RGB）在 (0,0) 处的视频地址 */
   uint32_t c_addr;     /* 第二个平面（色度）的地址；单平面格式不用 */
   uint32_t pitch;      /* 两个平面共用的行距，字节 */
   uint32_t width;      /* 这一层的像素宽 */
   uint32_t height;     /* 这一层的像素高 */
};

struct rga3_rect {
   uint32_t x;
   uint32_t y;
   uint32_t w;
   uint32_t h;
};

struct rga3_layer {
   struct rga3_surface src;
   struct rga3_rect crop;              /* 源矩形，按旋转之前的坐标 */
   struct rga3_rect dst;               /* 在输出矩形里的位置与尺寸，按输出方向 */
   uint32_t rotation;                  /* 顺时针 90 度步数 0～3 */
   uint32_t hflip;                     /* 旋转之后在输出方向上水平翻转 */
   uint32_t vflip;                     /* 旋转之后在输出方向上垂直翻转 */
   uint32_t cs;                        /* enum rga3_cs */
   uint32_t global_alpha;              /* 0～255；只对第 1 层有意义 */
   uint32_t pixel_alpha;               /* 1 = 这一层的逐像素 alpha 参与混合 */
};

struct rga3_job {
   struct rga3_layer layer[2];
   uint32_t layer_count;
   struct rga3_surface out;
   struct rga3_rect out_rect;
   uint32_t out_cs;                    /* enum rga3_cs */
   uint32_t out_alpha;                 /* enum rga3_alpha_out */
};

/* 拒绝的原因：哪一条不符、哪个字段、取值多少。field 是静态字符串。 */
struct rga3_reject {
   uint32_t reason;     /* RGA3_OK 或 RGA3_REJ_* */
   const char *field;   /* 不符的字段名；通过时为 NULL */
   uint32_t value;      /* 不符的那个取值；通过时为 0 */
};

/* 原因码。短词是原因码的文本形式（rga3_reason_text），日志与单测用它。 */
#define RGA3_OK               0u    /* 通过："ok" */
#define RGA3_REJ_LAYERS       1u    /* 层数不是 1 或 2："layers" */
#define RGA3_REJ_FORMAT       2u    /* 格式不支持，或输出侧不收这个格式："format" */
#define RGA3_REJ_PITCH        3u    /* 行距不是 16 的倍数、超过 32768 字节或小于宽 × 每像素字节："pitch" */
#define RGA3_REJ_ADDRESS      4u    /* 地址为 0、不是 16 字节对齐或不小于 0xFFE00000："address" */
#define RGA3_REJ_RECT         5u    /* 矩形为空或越出所在表面："rect" */
#define RGA3_REJ_SIZE         6u    /* 宽高超出硬件范围："size" */
#define RGA3_REJ_PARITY       7u    /* 4:2:0 的矩形不是偶数，或 4:2:2 的起点与宽不是偶数："parity" */
#define RGA3_REJ_ALIGN        8u    /* 输出矩形起点的字节偏移不是 16 的倍数："align" */
#define RGA3_REJ_ALPHA        9u    /* alpha 的取值或组合不可用："alpha" */
#define RGA3_REJ_ROTATION     10u   /* 4:2:2 的源要旋转："rotation" */
#define RGA3_REJ_SCALE        11u   /* 缩小或放大超过 8 倍："scale" */
#define RGA3_REJ_CSC_MODE     12u   /* 需要的色彩转换没有对应的硬件模式："csc-mode" */
#define RGA3_REJ_RGB_RANGE    13u   /* 需要 RGB 有限范围，硬件没有："rgb-range" */
#define RGA3_REJ_CSC_SAME_DOMAIN 14u /* 同一域的两侧色彩空间不同："csc-same-domain" */
#define RGA3_REJ_TABLE        15u   /* 生成的写表没有通过本地的整表核对："table" */

/* DXGI 格式 → 本库的格式；不支持的取值回 RGA3_FMT_NONE。 */
uint32_t rga3_format_from_dxgi(uint32_t dxgi_format);

/* 逐项核对请求。通过回 RGA3_OK；不通过回第一个不符的原因码，why 给出字段名
 * 与取值。why 可省。核对次序见 rk3588gpu-win/docs/video/d3d11-video/rga-iep/design.md。 */
uint32_t rga3_check(const struct rga3_job *job, struct rga3_reject *why);

/* 核对请求并按结果写表。通过回 RGA3_OK 并填满 table（48 条，偏移升序）；
 * 不通过回原因码，table 的内容不作数。why 可省。 */
uint32_t rga3_build(const struct rga3_job *job, RKG_VID_SUB_PRIV *table,
                    struct rga3_reject *why);

/* 原因码的短词；表外的取值回 "unknown"，RGA3_OK 回 "ok"。 */
const char *rga3_reason_text(uint32_t reason);

/* ---- 内部函数：本库各源文件与主机单测使用，调用方不调用 ---- */

/* 色度采样。 */
#define RGA3_CHROMA_NONE   0u
#define RGA3_CHROMA_420    1u
#define RGA3_CHROMA_422    2u

/* 硬件约束：行距上限、地址上限、输入与输出的尺寸范围。尺寸取厂商驱动的
 * 取值；与手册、主线驱动的差别见 rk3588gpu-win/docs/external/rk3588-video/rga3.md。 */
#define RGA3_MAX_PITCH      32768u
#define RGA3_ADDRESS_LIMIT  0xFFE00000u
#define RGA3_IN_MIN_W       68u
#define RGA3_IN_MIN_H       2u
#define RGA3_IN_MAX_W       8176u
#define RGA3_IN_MAX_H       8176u
#define RGA3_OUT_MIN_W      68u
#define RGA3_OUT_MIN_H      2u
#define RGA3_OUT_MAX_W      8128u
#define RGA3_OUT_MAX_H      8128u

/* 表面是三处之一：输出、第 0 层、第 1 层。字段名按它取。 */
#define RGA3_SIDE_OUT      0u
#define RGA3_SIDE_LAYER0   1u
#define RGA3_SIDE_LAYER1   2u

/* 一种格式的事实：域、采样、每像素字节、平面数、alpha，以及读侧与写侧四个
 * 寄存器字段的取值（像素格式、存放方式、像素交换、YC 交换）。写侧不收这个
 * 格式时 wr_supported 为 0，其余写侧字段为 0。 */
struct rga3_format_info {
   uint32_t format;        /* enum rga3_format */
   uint32_t yuv;           /* 1 = YUV 域 */
   uint32_t chroma;        /* RGA3_CHROMA_* */
   uint32_t bpp;           /* 每像素字节 */
   uint32_t planes;        /* 平面数 */
   uint32_t has_alpha;
   uint32_t rd_pic;
   uint32_t rd_layout;
   uint32_t rd_swap;
   uint32_t rd_yc;
   uint32_t wr_supported;
   uint32_t wr_pic;
   uint32_t wr_layout;
   uint32_t wr_swap;
   uint32_t wr_yc;
};

/* 取一种格式的事实。支持回 1；表外的取值回 0，info 不动。info 可省。 */
uint32_t rga3_format_get(uint32_t format, struct rga3_format_info *info);

/* 记下原因并回它。why 可省。 */
uint32_t rga3_reject_set(struct rga3_reject *why, uint32_t reason,
                         const char *field, uint32_t value);

/* 核对一幅表面：格式、行距、地址，次序照设计文档。out 为 1 时是输出侧，
 * 还要求写侧收这个格式。side 取 RGA3_SIDE_*，决定字段名。 */
uint32_t rga3_surface_check(const struct rga3_surface *surf, uint32_t side,
                            uint32_t out, struct rga3_reject *why);

/* 由 48 个值写表：values 按偏移升序，values[0] 给 0x100。头取单元 7、格式
 * 0x500、条目数 48；九个地址寄存器值非 0 时置 RKG_VID_REG_F_IOVA。写好后
 * 按单元 7 做一次本地整表核对，不通过回 RGA3_REJ_TABLE。 */
uint32_t rga3_table_write(const uint32_t *values, RKG_VID_SUB_PRIV *table,
                          struct rga3_reject *why);

#ifdef __cplusplus
}
#endif
