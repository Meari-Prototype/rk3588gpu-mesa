/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 输入布局对象与顶点输入（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/input-layout/）。
 *
 * 三个设备核心表项：pfnCalcPrivateElementLayoutSize、pfnCreateElementLayout 与
 * pfnDestroyElementLayout。参数结构取自 DDI 的设备核心表 0109：
 * D3D12DDIARG_CREATEELEMENTLAYOUT_0010（元素表指针、元素数与库引用）
 * [SDK: um/d3d12umddi.h]，元素是 D3D12DDIARG_INPUT_ELEMENT_DESC
 * （槽位、偏移、格式、分类、实例步进率与输入寄存器号）[SDK: um/d3d12umddi.h]。
 * 元素没有语义名，只有输入寄存器号。
 *
 * 对象复制元素表：元素数与逐项的两个 32 位字段、格式与分类原样保存，私有内存的
 * 字节数是对象头加元素数乘元素大小，两者都在 pfnCalcPrivateElementLayoutSize 与
 * 建立入口用同一个函数算。对象只记建成标记与设备对象指针，不翻译、不建后端
 * 对象；图形管线状态在建立时取元素表的副本翻成 Vulkan 的顶点输入（
 * d3d12_vertex_input_vk.h），那时运行时的元素表可能已经释放。
 *
 * 建立入口不判元素的取值，也不判库引用：只在参数为空、元素数越过上限或元素表为空
 * 而元素数非 0（没法复制）时经 pfnSetErrorCb 报 E_INVALIDARG 并写一行原因。开发板
 * 实测运行时对这类报告移除设备，因此其余规则都留到建图形管线状态时判。成功的
 * 对象计入设备的存活输入布局数。
 *
 * 本头另有两个纯函数，供图形管线状态使用：
 * - d3d12_element_layout_validate 是合法性规则，只由顶点输入翻译调用；
 * - d3d12_element_layout_vertex_key_inputs 按顶点着色器的输入签名填阶段链接
 *   算出的变体键的顶点输入表。位置号取输入寄存器号，与阶段链接的规则一致。
 *
 * 文档：D12-GSH-INPUT
 */

#ifndef D3D12_ELEMENT_LAYOUT_H
#define D3D12_ELEMENT_LAYOUT_H

#include "d3d12_adapter.h"
#include "d3d12_gfx_shader_key.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一个输入布局的元素数上限，也是 D3D 顶点着色器的输入寄存器上限。 */
#define D3D12_ELEMENT_LAYOUT_MAX_ELEMENTS 32u

/* 输入槽上限：D3D12 的输入装配有 32 个槽（D3D11 是 16 个）。 */
#define D3D12_ELEMENT_LAYOUT_MAX_SLOTS 32u

/* 元素表的 AlignedByteOffset 取这个值时，偏移由前一元素算出。 */
#define D3D12_ELEMENT_LAYOUT_APPEND 0xffffffffu

/* 原因串的上限。最长的一项写出元素序号、字段名与两个元素的原值。 */
#define D3D12_ELEMENT_LAYOUT_REASON_MAX 256

/* 输入布局对象。不透明：前端只持有指针，元素表经查询函数取用。 */
struct d3d12_element_layout;

/* 对象里的元素表，交给顶点输入翻译与日志。elements 指向对象里的副本，对象保持
 * 有效时它才有效；调用方不释放、不改写它。 */
struct d3d12_element_layout_info {
   unsigned count;
   const D3D12DDIARG_INPUT_ELEMENT_DESC *elements;
   D3D12DDI_LIBRARY_REFERENCE_0010 library; /* 建立时的库引用原值 */
};

/* 私有内存的字节数：对象头加 NumElements 个元素。参数为空或元素数越过上限时
 * 返回 0。 */
SIZE_T
d3d12_element_layout_private_size(
   const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *pArgs);

/* pfnCalcPrivateElementLayoutSize 的实现，同 d3d12_element_layout_private_size：
 * 只回大小，不判元素的取值。 */
SIZE_T APIENTRY
d3d12_element_layout_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *pArgs);

/* pfnCreateElementLayout 的实现。复制元素表与库引用、写建成行（元素数与逐元素
 * 一行）、把设备的存活输入布局数加一。没法复制时先写一行原因，再报告
 * E_INVALIDARG。 */
VOID APIENTRY
d3d12_element_layout_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *pArgs,
   D3D12DDI_HELEMENTLAYOUT hLayout);

/* pfnDestroyElementLayout 的实现。对象头里有建成标记时把计数减一；没有标记时
 * 只写一行原因，不改计数。 */
VOID APIENTRY
d3d12_element_layout_destroy(D3D12DDI_HDEVICE hDevice,
                             D3D12DDI_HELEMENTLAYOUT hLayout);

/* 取对象里的元素表。对象为空或没有建成标记时返回假，out 不动。 */
bool
d3d12_element_layout_get_info(const struct d3d12_element_layout *layout,
                              struct d3d12_element_layout_info *out);

/* 元素表的合法性规则。接受时返回 NULL；拒绝时把原因写进 reason（元素序号、
 * 字段名与原值）并返回这一类拒绝的原因键（字符串常量）。elements 为空而
 * count 为 0 时接受（没有输入布局的管线）；count 越过上限、elements 为空而
 * count 非 0、槽位与分类越界、按顶点而步进率非 0、同一槽位内分类或步进率不
 * 一致、偏移加元素尺寸越过 32 位时拒绝。 */
const char *
d3d12_element_layout_validate(const D3D12DDIARG_INPUT_ELEMENT_DESC *elements,
                              unsigned count, char *reason,
                              size_t reason_size);

/* 由顶点着色器的输入签名填变体键的顶点输入表：一项签名条目一项，位置号取
 * 输入寄存器号（用户语义），分量号取掩码里最低的置位，系统值的位置号与分量号
 * 记 0。返回写入的项数；signature 为空或 count 为 0 时返回 0，count 超过
 * table_size 时只写 table_size 项并返回该值。翻译库按同一规则定顶点输入的位置
 * 号（DXIL 元数据的起始行，即输入寄存器号），顶点输入翻译按寄存器从这张表取
 * 位置号，两侧因此对上。 */
unsigned
d3d12_element_layout_vertex_key_inputs(
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *signature, unsigned count,
   struct d3d12_gfx_shader_io *table, unsigned table_size);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_ELEMENT_LAYOUT_H */
