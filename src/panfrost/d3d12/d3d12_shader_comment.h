/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器注释（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）。
 *
 * 设备核心表 0109 版的第 83 项 pfnRetrieveShaderComment（DDI 26100 头第 2726～
 * 2727 行）把一条管线状态各段的说明文字交给运行时，PIX 回放用它在抓帧文件里显示
 * GPU 微码。本模块按两次调用约定交出这份文本，返回码与格式见 d3d12_shader_comment.c
 * 的文件头。
 *
 * 文本由前端拼：后端表新加的 pipeline_describe 一项只逐段取 PanVK 可执行文件的
 * 统计与反汇编，经下面 sink 的三个回调交回来；前端持有缓冲、负责换行与缩进。
 * 后端不分配前端的内存，前端也不读 PanVK 的结构。
 *
 * 管线状态各段的散列取对象里运行时给的 ShaderCodeHash 的前 8 字节，按字节次序
 * 拼成 64 位值（D3D12DDI_SHADERCACHE_HASH 是 16 字节，驱动日志里的哈希也是这一份）。
 * 段表由前端按管线状态对象的摘要与各段查询填好，经 pipeline_describe 交给后端：
 * 后端按 shader 取 PanVK 着色器对象的统计，按 name 与 hash 交回 sink。
 *
 * 反汇编只在建管线状态之前把 RK_D3D12_SHADER_ASM 设成 "1" 时才留；开关在
 * OpenAdapter12 成功之后读一次，存进本进程的一份快照（同一个进程的适配器来自同一
 * 台机器，与 d3d12_adapter_afbc_qai 记同一份的口径相同）。桥
 * （d3d12_shader_panvk.c 的两个编译项）读这份快照，经 PanVK 编译入口的
 * capture_ir 参数交下去，由 PanVK 决定要不要带
 * VK_SHADER_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_MESA。
 *
 * 本头不引 Vulkan 头与 kmod 的内部头；PanVK 一侧（src/panfrost/vulkan/）不包含它：
 * 下面三个结构在 panvk_d3d12.h 另有同形的 struct panvk_d3d12_comment_*，由桥
 * d3d12_device_panvk.c 的 d3d12_panvk_pipeline_describe 逐字段换算。
 *
 * 文档：D12-INTG-TOOL
 */

#ifndef D3D12_SHADER_COMMENT_H
#define D3D12_SHADER_COMMENT_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一条管线状态的段表最多几段：顶点、外壳、域、几何、片段（计算与图形两路共用
 * 一个缓冲）。前端的段表与桥换算 PanVK 一侧段表的栈上数组都按它定长；桥收到的
 * 段数超过它时拒绝。 */
#define D3D12_SHADER_COMMENT_STAGES 5u

/* 一条管线状态里的一段：段名（vertex、hull、domain、geometry、fragment 或
 * compute）、这一段的散列与 PanVK 着色器对象（不透明指针，后端只存与用）。段表
 * 由前端在栈上建好，只在 pipeline_describe 调用期间有效。段名表只列这五种，网格
 * 与放大段没有对应的段名。 */
struct d3d12_shader_comment_stage {
   const char *name;
   uint64_t hash;
   void *shader;
};

/* pipeline_describe 的 pipeline 参数指向本结构。stage_count 不小于 1（建成的
 * 管线状态至少有一段），stages 非空。 */
struct d3d12_shader_comment_pipeline {
   unsigned stage_count;
   const struct d3d12_shader_comment_stage *stages;
};

/* 后端交回文本的三个回调，context 是前端给的缓冲。文本一律是 ASCII、不带换行：
 * - stage 写一段的开头，前端写成 "[<name>] hash 0x<16 位散列>" 一行；
 * - stat 写一项统计，前端写成 "  <name>: <value>" 一行；
 * - assembly 写一段的反汇编：text 为 NULL 表示这一段没留反汇编（前端写一行怎样
 *   打开），非空时以 '\n' 分行的多行文本（末尾的换行可有可无，前端丢掉空行）。
 *   每个 stage 之后调用一次。 */
struct d3d12_shader_comment_sink {
   void *context;
   void (*stage)(void *context, const char *name, uint64_t hash);
   void (*stat)(void *context, const char *name, const char *value);
   void (*assembly)(void *context, const char *text);
};

/* pfnRetrieveShaderComment 的实现（定义在 d3d12_shader_comment.c）。三次拒绝
 * （Count 指针为空、管线状态句柄为空、句柄不是建成的管线状态对象）各写一行原因、
 * 返回 E_INVALIDARG，同一原因只写第一次。原型与 DDI 头的
 * PFND3D12DDI_RETRIEVE_SHADER_COMMENT_0003 逐项相同，声明与定义都写 APIENTRY。 */
HRESULT APIENTRY
d3d12_shader_comment_retrieve(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HPIPELINESTATE hPipelineState,
   WCHAR *pBuffer, SIZE_T *CharacterCountIncludingNullTerminator);

/* RK_D3D12_SHADER_ASM 的现值：恰好 "1" 时为真，其余取值（含未设）为假。读环境
 * 变量，不改快照；OpenAdapter12 读一次之后经 set 存进快照。 */
bool
d3d12_shader_comment_read_asm_switch(void);

/* 改本进程的反汇编快照。只在 OpenAdapter12 成功之后调用一次（单测另在用例里
 * 置位与清位）；桥的两个编译项只读。 */
void
d3d12_shader_comment_set_asm_capture(bool enabled);

/* 快照的现值。桥（d3d12_shader_panvk.c）在两个编译项里读它，作为 PanVK 编译入口
 * 的 capture_ir 参数交下去，决定要不要带捕获标志；PanVK 一侧不调本函数。 */
bool
d3d12_shader_comment_asm_capture_enabled(void);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_SHADER_COMMENT_H */
