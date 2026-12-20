/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 单测用的 SM 5 GEMM 计算着色器：运行时现编，不在仓库里存二进制。
 *
 * 应用交给 D3D12 运行时的 SM 5 DXBC（例如 DirectML 的算子着色器）由运行时经
 * dxilconv 转成 DXIL 再交驱动；DXBC 的 udiv 指令转成 DXIL 的 UDiv 运算
 * （dx.op.binaryWithTwoOuts，商与余数两个结果），这条路径 dxc 编不出来。本模块
 * 照这条路径现做一份输入：本文件自写的分块矩阵乘 HLSL 经本机的 fxc
 * （d3dcompiler_47.dll 的 D3DCompile，cs_5_0）编成 DXBC 容器，再经本机的
 * dxilconv.dll（IDxbcConverter::Convert）转出 DXIL 容器，取其中 DXIL 部分的
 * 数据即驱动在 pfnCreateComputeShader 收到的程序。两个 DLL 都随 Windows 提供
 * （System32），不随本项目分发。
 *
 * 着色器的形状：工作组 16×8×1；u0～u3 四个原始 UAV（A、B、C 与一个计数器）；
 * b0 的常量缓冲不超过 60 个双字（配一个 60 个根常量的根签名）；两段各 2048 字节
 * 的组共享内存；组号经无符号除法与取余拆成块的行与列（fxc 编成 udiv）。
 */

#ifndef D3D12_TEST_GEMM_H
#define D3D12_TEST_GEMM_H

#include <stddef.h>

#define D3D12_TEST_GEMM_HASH_BYTES 16u

struct d3d12_test_gemm {
   /* fxc 写出的 DXBC 容器（cs_5_0，带 SHEX 部件）。 */
   unsigned char *dxbc;
   size_t dxbc_size;
   /* dxilconv 转出的 DXIL 程序，从程序头开始（cs_6_0）。 */
   unsigned char *dxil;
   size_t dxil_size;
   /* DXBC 容器头的 16 字节摘要，单测拿它当 ShaderCodeHash。 */
   unsigned char hash[D3D12_TEST_GEMM_HASH_BYTES];
   /* hash 的 32 位小写十六进制串。 */
   char hash_hex[2 * D3D12_TEST_GEMM_HASH_BYTES + 1];
};

/* 编出并转出一份 GEMM。成功返回 1，out 的两块内存由 d3d12_test_gemm_free 释放。
 * 本机缺 d3dcompiler_47.dll 或 dxilconv.dll、编译或转换失败时返回 0，why 写一行
 * 原因（不带换行），out 清零；调用方据此把依赖它的用例记为跳过。 */
int d3d12_test_gemm_build(struct d3d12_test_gemm *out, char *why,
                          size_t why_size);

void d3d12_test_gemm_free(struct d3d12_test_gemm *gemm);

/* DXBC 容器里名为 fourcc 的部件：找到时 *data 指向部件数据、*size 为数据字节数，
 * 返回 1；没有或容器越界返回 0。 */
int d3d12_test_dxbc_find_part(const unsigned char *container, size_t size,
                              const char fourcc[4], const unsigned char **data,
                              unsigned *part_size);

#endif /* D3D12_TEST_GEMM_H */
