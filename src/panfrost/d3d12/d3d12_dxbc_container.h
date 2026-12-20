/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXBC 容器合成的纯函数（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-container/）。
 *
 * 着色器对象只存 DXBC 的令牌流与两组 DDI 签名条目；翻译之前由本文件把
 * 令牌流与签名部件（d3d12_dxbc_signature.c 的产出）装进一个临时的 DXBC
 * 容器交翻译库的 DXBC 入口（dxil_spv_parse_dxil_blob）。容器不存进着色器
 * 对象，翻译结束即释放。头里的摘要写 DDI 建着色器时给的 ShaderCodeHash；
 * 翻译库解析容器时不核对摘要（dxbc-spirv 的 parseHeader 只核 FourCC、
 * 总大小与部分表的范围，validateHash 不在解析路径上）。
 *
 * 纯函数，不分配内存，不写日志；拒绝写原因串（对象是 shader container，
 * 写出字段与取值）。头文件给常量与类型，实现在 d3d12_dxbc_container.c。
 *
 * 文档：D12-GSH-DXBC
 */

#ifndef D3D12_DXBC_CONTAINER_H
#define D3D12_DXBC_CONTAINER_H

#include "d3d12_dxbc_signature.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 头里的摘要字节数。DDI 的 ShaderCodeHash 是 D3D12DDI_SHADERCACHE_HASH
 * 的 16 字节数组（d3d12umddi.h）。 */
#define D3D12_DXBC_CONTAINER_HASH_SIZE 16u

/* 拒绝原因串的上限。调用方读取 result->reason，不另行分配。 */
#define D3D12_DXBC_CONTAINER_REASON_MAX 384

/* 合成容器装得下的令牌流上限，与识别（d3d12_dxbc_program.h）对 DXIL 部分
 * 声明长度的上限一致；签名部件各占一份 D3D12_DXBC_SIGNATURE_MAX_SIZE。 */
#define D3D12_DXBC_CONTAINER_TOKEN_MAX (64u * 1024u * 1024u)

/* 合成容器的大小上限：头 32 字节、最多 4 项的部分偏移表、三份签名部件
 * （部件字节自带部件头）、程序数据部分的部件头与令牌流上限。调用方按它
 * 备缓冲。 */
#define D3D12_DXBC_CONTAINER_MAX_SIZE                                         \
   (32u + 4u * 4u + 3u * D3D12_DXBC_SIGNATURE_MAX_SIZE + 8u +                 \
    D3D12_DXBC_CONTAINER_TOKEN_MAX)

/* 合成输入。三组签名部件是 d3d12_dxbc_signature_write 的产出（部件头加
 * 数据，条目数为 0 时也是一份 16 字节的空部件）；patch_signature 只有外壳
 * 与域阶段才有，其余阶段为 NULL 与 0。hash 为 NULL 时头里的摘要写 16 个
 * 0（与 DXIL 程序读法对 NULL 摘要的做法相同）。 */
struct d3d12_dxbc_container_build {
   const unsigned char *token;             /* 程序数据（令牌流） */
   unsigned token_size;                    /* 令牌流字节数（4 的倍数） */
   const unsigned char *input_signature;   /* ISG1 部件字节 */
   unsigned input_signature_size;
   const unsigned char *output_signature;  /* OSG1 部件字节 */
   unsigned output_signature_size;
   const unsigned char *patch_signature;   /* PSG1 部件字节；没有时为 NULL */
   unsigned patch_signature_size;
   const unsigned char *hash;              /* DDI 的 ShaderCodeHash；可空 */
};

/* 合成的结果。reason 为 NULL 表示成功，size 是容器总字节数；否则指向
 * reason_text。 */
struct d3d12_dxbc_container_result {
   size_t size;
   char reason_text[D3D12_DXBC_CONTAINER_REASON_MAX];
   const char *reason;
};

/* 把令牌流与三组签名部件合成一个 DXBC 容器。buf 有 cap 字节可写。程序数据
 * 的部分标签按令牌流的主版本取：SM 5 写 `SHEX`，SM 4 写 `SHDR`（fxc 的
 * 写法，翻译库两种都认）。部件次序是 ISG1、OSG1、PSG1（有则加）、程序数据。
 * 成功返回 0，result->size 是容器总字节数；失败返回 -1，result->reason
 * 指向原因串。in 与 result 不得为空。 */
int d3d12_dxbc_container_write(const struct d3d12_dxbc_container_build *in,
                               unsigned char *buf, size_t cap,
                               struct d3d12_dxbc_container_result *result);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DXBC_CONTAINER_H */
