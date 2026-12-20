/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DDI 签名条目合成 DXBC 签名部件的纯函数（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-container/）。
 *
 * DXBC 着色器交进来的是令牌流加两组 DDI 签名条目（D3D12DDIARG_SIGNATURE_ENTRY_0012，
 * 条目不带语义名）。翻译之前由本文件把条目合成 `ISG1`、`OSG1` 与外壳、域阶段的
 * `PSG1` 部件字节，容器一侧（d3d12_dxbc_container.c）把它们与令牌流装进一个
 * DXBC 容器交 dxil-spirv 的 DXBC 入口；翻译库 dxbc-spirv 按同一份格式解析
 * （Signature 类，每条目 32 字节；ISGN/OSGN/PCSG 是 24 字节的旧形式）。
 *
 * 合成规则（design.md 的"签名部件的合成"一节）：
 * - Stream、寄存器、分量类型、最小精度原样；掩码双字的位 0～3 是声明掩码
 *   （DDI Mask 的 4 个低位），位 8～11 按方向合成：输入侧（ISG1）记全部声明
 *   分量为已读，输出侧（OSG1、PSG1）记声明之外的分量为未写。
 * - 系统值：D3D10_SB_NAME 换成部件里的 D3D_NAME。1～10、23～25 与 64～70 同值；
 *   细分因子 11～22 是单个因子，部件里记成 6 个组值（四边形边 11、四边形内
 *   12、三角形边 13、三角形内 14、线细节 15、线密度 16），因子号进语义号。
 * - 语义名：系统值条目取规范名，语义号按同名条目的出现次序；像素输出签名的
 *   非系统值条目按寄存器取名（fxc 的写法：目标条目系统值记 0，名字 SV_Target、
 *   语义号 = 寄存器）；其余非系统值条目取固定的自定名 RKS，语义号 = 寄存器 × 4
 *   + 声明掩码最低一位的分量号。阶段之间按寄存器与分量对位，名字只用于翻译
 *   库内部的查找。
 *
 * 读回函数按同一份格式解析部件字节（含 fxc 写出的 ISGN/OSGN/PCSG 旧形式），
 * 供单测把合成结果与 fxc 的原部件对照。
 *
 * 纯函数，不分配内存，不写日志；拒绝写原因串（对象是 shader signature，
 * 写出字段与取值）。头文件给常量与类型，实现在 d3d12_dxbc_signature.c。
 *
 * 文档：D12-GSH-DXBC
 */

#ifndef D3D12_DXBC_SIGNATURE_H
#define D3D12_DXBC_SIGNATURE_H

#include "d3d12_adapter.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 部件标签按小端读成的 32 位值。32 字节条目的新形式（带流号与最小精度）
 * 是 ISG1、OSG1、PSG1；24 字节条目的旧形式是 ISGN、OSGN、PCSG；OSG5 是几何
 * 着色器的流输出签名，条目 28 字节（带流号、不带最小精度）。合成只写新形式，
 * 读回都收。 */
#define D3D12_ISG1_FOURCC 0x31475349u
#define D3D12_OSG1_FOURCC 0x3147534fu
#define D3D12_PSG1_FOURCC 0x31475350u
#define D3D12_ISGN_FOURCC 0x4e475349u
#define D3D12_OSGN_FOURCC 0x4e47534fu
#define D3D12_PCSG_FOURCC 0x47534350u
#define D3D12_OSG5_FOURCC 0x3547534fu

/* 一组签名条目的上限。D3D12 每阶段的输入输出寄存器是 32 个（v0～v31、
 * o0～o31），fxc 每个寄存器写一条条目；超出按参数无效拒绝。 */
#define D3D12_DXBC_SIGNATURE_MAX_ENTRIES 32u

/* 一份部件字节的容量上限：部件头 8 + 条目数与保留双字 8 + 32 条 × 32 字节
 * + 32 个名字 × 最长规范名 SV_RenderTargetArrayIndex 的 26 字节 = 1872，加
 * 4 字节对齐的补位最多 3 字节，取 1876。 */
#define D3D12_DXBC_SIGNATURE_MAX_SIZE 1876u

/* 读回条目的名字缓冲字节数。最长的规范名是 SV_RenderTargetArrayIndex（25 字节
 * 加结尾 0）；读回遇到更长的名字按损坏拒绝。 */
#define D3D12_DXBC_SIGNATURE_NAME_MAX 32u

/* 拒绝原因串的上限。调用方读取 result->reason，不另行分配。 */
#define D3D12_DXBC_SIGNATURE_REASON_MAX 384

/* 拒绝原因与产出大小的载体。reason 为 NULL 表示成功。 */
struct d3d12_dxbc_signature_result {
   size_t size; /* 写出：部件字节数（含 8 字节部件头） */
   char reason_text[D3D12_DXBC_SIGNATURE_REASON_MAX];
   const char *reason;
};

/* 读回的一条签名条目。字段与部件字节一一对应，名字是条目的语义名。 */
struct d3d12_dxbc_sig_entry {
   unsigned stream;         /* 流号：旧形式（ISGN/OSGN/PCSG）读成 0 */
   unsigned semantic_index; /* 语义号 */
   unsigned system_value;   /* 部件里的 D3D_NAME */
   unsigned component_type; /* D3D10_SB_REGISTER_COMPONENT_TYPE 的取值 */
   int register_index;      /* 寄存器号；-1 表示无寄存器（SV_Depth 一类） */
   unsigned mask;           /* 位 0～3 声明掩码，位 8～11 使用掩码 */
   unsigned min_precision;  /* D3D11_SB_OPERAND_MIN_PRECISION 的取值；旧形式读成 0 */
   char name[D3D12_DXBC_SIGNATURE_NAME_MAX];
};

/* 把一组 DDI 签名条目合成一份部件字节（8 字节部件头加数据）。chunk_fourcc
 * 取 ISG1、OSG1 或 PSG1；kind 是版本令牌高 16 位的种类（0 像素、1 顶点、
 * 2 几何、3 外壳、4 域、5 计算），像素输出条目的取名规则按它分路。buf 有
 * cap 字节可写；count 为 0 时写出空部件。成功返回 0，result->size 是部件
 * 字节数；失败返回 -1，result->reason 指向原因串。result 不得为空；buf
 * 为空、或 entries 为空而条目数非 0 时按拒绝处理。 */
int d3d12_dxbc_signature_write(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries,
                               unsigned count, unsigned chunk_fourcc,
                               unsigned kind, unsigned char *buf, size_t cap,
                               struct d3d12_dxbc_signature_result *result);

/* 一组 DDI 签名条目的语义名与语义号，规则与 d3d12_dxbc_signature_write 写进
 * 部件字节的完全相同。names 是 count 项、每项 D3D12_DXBC_SIGNATURE_NAME_MAX
 * 字节，indexes 是 count 项语义号；条目数为 0 时两个输出都不写。
 * d3d12_dxbc_signature_write 按这一份名字写部件字节，翻译库从合成出来的签名
 * 部件里读到的就是这些名字。chunk_fourcc 取 ISG1、OSG1 或 PSG1；kind 的含义同上。成功返回 0，失败返回
 * -1（result->reason 指向原因串）。 */
int d3d12_dxbc_signature_names(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries,
                               unsigned count, unsigned chunk_fourcc,
                               unsigned kind,
                               char names[][D3D12_DXBC_SIGNATURE_NAME_MAX],
                               unsigned *indexes,
                               struct d3d12_dxbc_signature_result *result);

/* 读回一份部件字节。buf 起 size 字节须是完整的一份部件（部件头里的大小与
 * size 相符）；标签收 ISGN、OSGN、ISG1、OSG1、PSG1、PCSG 与 OSG5，按标签
 * 取条目字节数（24 或 32）。entries 有 cap 条的空间；名字放不进 32 字节时
 * 按损坏拒绝。成功返回 0，*count_out 是条目数；失败返回 -1，result->reason
 * 指向原因串。 */
int d3d12_dxbc_signature_read(const unsigned char *buf, size_t size,
                              struct d3d12_dxbc_sig_entry *entries,
                              unsigned cap, unsigned *count_out,
                              struct d3d12_dxbc_signature_result *result);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DXBC_SIGNATURE_H */
