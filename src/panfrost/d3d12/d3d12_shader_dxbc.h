/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXBC 令牌流译成 SPIR-V（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-spirv/）。
 *
 * 着色器对象只存令牌流与三组 DDI 签名条目，翻译库的 DXBC 入口（dxil-spirv 的
 * dxil_spv_parse_dxil_blob，其中的 dxbc-spirv 前端把 SM 5 的令牌流转成翻译库
 * 的模块）要的是 DXBC 容器。因此翻译前先由本文件把令牌流与合成好的签名部件
 * （d3d12_dxbc_signature.c 的产出）装进一个临时容器：头、部件表、`ISG1`、
 * `OSG1`、`PSG1`（只有外壳与域）与程序数据。容器只活一次翻译，不进着色器
 * 对象，翻译结束即释放。
 *
 * 容器取到之后的一切与 DXIL 完全相同：转换器、选项、根签名设置、四个重映射
 * 回调与结果提取都由 d3d12_shader_dxil.c 的共用部分做（d3d12_shader_dxil.h 的
 * d3d12_shader_dxil_translate_dxbc、d3d12_shader_dxil_translate_dxbc_gfx 与
 * d3d12_shader_dxil_translate_dxbc_gfx_patch）。本文件只做 DXBC 的前半段与
 * 各阶段的入口。
 *
 * 文档：D12-GSH-DBSPV
 */

#ifndef D3D12_SHADER_DXBC_H
#define D3D12_SHADER_DXBC_H

#include "d3d12_shader_dxil.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 着色器对象的内容，取其中的两组 DDI 签名条目（d3d12_shader.h）。只在不透明
 * 指针上用，定义由调用方包含 d3d12_shader.h 取得。 */
struct d3d12_shader_info;

/* 把 program 的令牌流与 info 的三组签名条目合成一个临时 DXBC 容器。
 * program 须是 d3d12_dxil_program_read 成功的结果且 bytecode 为 DXBC，token
 * 指向令牌流。info 是同一份代码建成的着色器对象的内容，签名条目可以为 0 项
 * （计算着色器的三份都是 0 项，仍写 16 字节的空部件）。外壳（3）与域（4）
 * 合成四份部件：`ISG1`、`OSG1`、`PSG1`（第三组补丁常量条目，外壳是补丁常量
 * 输出、域是输入）与程序数据；其余阶段仍是三份。容器在堆上分配，
 * 成功时 *bytes_out 指向它、*size_out 是它的字节数，调用方用
 * d3d12_shader_dxbc_free 释放；失败时二者为 NULL 与 0，reason 写出原因。
 * 成功返回 0，失败返回 -1。 */
int
d3d12_shader_dxbc_build(const struct d3d12_dxil_program *program,
                        const struct d3d12_shader_info *info,
                        void **bytes_out, unsigned *size_out,
                        char *reason, size_t reason_size);

/* 释放 d3d12_shader_dxbc_build 分配的容器。bytes 为空时不做任何事。 */
void
d3d12_shader_dxbc_free(void *bytes);

/* 把计算阶段的 DXBC 令牌流译成 SPIR-V。与 d3d12_shader_dxil_translate 同形，
 * 多带着色器对象的内容（合成容器要用两组签名条目）。两者共用同一份实现：
 * 选项、根签名设置、四个重映射回调、结果的提取与失败行都相同。
 * program 的 bytecode 不是 DXBC 时拒绝，原因写出字节码种类；种类不是计算（5）
 * 时同样拒绝。成功返回 NULL，失败返回 out->reason；out 为空时返回字面量
 * "output=NULL"。 */
const char *
d3d12_shader_dxbc_translate(const struct d3d12_dxil_program *program,
                            const struct d3d12_shader_info *info,
                            const struct d3d12_root_signature *root_signature,
                            struct d3d12_shader_dxil_output *out);

/* 把图形阶段（顶点、像素、几何）的 DXBC 令牌流译成 SPIR-V。与
 * d3d12_shader_dxil_translate_gfx 同形，多带着色器对象的内容。阶段输入输出的
 * 位置号取翻译库的缺省（合成签名部件里的寄存器与起始分量），与 DXIL 相同。
 * 两个输出选项（dual_source_blending 与 sample_count）只对像素阶段起作用。
 * 外壳与域的补丁位置偏移走下面的带 patch 入口。成功返回 NULL，失败返回
 * out->reason。 */
const char *
d3d12_shader_dxbc_translate_gfx(
   const struct d3d12_dxil_program *program,
   const struct d3d12_shader_info *info,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   struct d3d12_shader_dxil_output *out);

/* 外壳与域阶段的 DXBC 入口带补丁位置偏移（D12-GTS-TESS）：与
 * d3d12_shader_dxil_translate_gfx_patch 同形，多带着色器对象的内容（合成容器
 * 要三组签名条目，外壳与域的第三组合成 `PSG1` 部件）。域段（4）的
 * patch_location_offset_in 为 D3D12_SHADER_DXIL_PATCH_OFFSET_NONE 时拒绝；
 * 外壳段（3）翻完经 patch_location_offset_out 取出偏移。成功返回 NULL，
 * 失败返回 out->reason。 */
const char *
d3d12_shader_dxbc_translate_gfx_patch(
   const struct d3d12_dxil_program *program,
   const struct d3d12_shader_info *info,
   const struct d3d12_root_signature *root_signature,
   bool dual_source_blending, unsigned sample_count,
   unsigned patch_location_offset_in,
   unsigned *patch_location_offset_out,
   struct d3d12_shader_dxil_output *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_SHADER_DXBC_H */
