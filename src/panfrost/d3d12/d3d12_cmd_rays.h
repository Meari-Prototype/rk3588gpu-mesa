/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT
 */

/*
 * 光线追踪两个命令列表表项的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/advanced/raytracing/）。
 *
 * 本文件声明命令列表表的 pfnSetPipelineState1（下标 63）与 pfnDispatchRays（下标
 * 64），原型与 DDI 的 0054 版相同：设光追管线一项收命令列表句柄与状态对象句柄，
 * 光追派发一项收命令列表句柄与描述指针
 * [SDK: um/d3d12umddi.h 的 pfnSetPipelineState1 与 pfnDispatchRays]。
 *
 * 两个入口都只改列表的状态或往当前命令缓冲里录命令，没有返回值：拒绝时写一行
 * 原因、忽略这一次调用，不进入出错态；后端失败按录制中的失败处理（进入出错态并
 * 经 pfnSetCommandListErrorCb 报一次）。两者共用列表的"当前管线状态"（与
 * pfnSetPipelineState 同一个槽位，后设者替换前者
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5004-5024]）。
 *
 * Bundle 上的录制由录制入口的允许清单与命令包一侧处理（d3d12_cmd_bundle.h）：
 * 本文件的入口经 d3d12_cmd_list_bind_target 核对录制态，Bundle 上的处理不在本
 * 文件。
 *
 * 光追派发时的绑定点是 Vulkan 的光追绑定点：四套描述符集与推常量经
 * d3d12_root_apply_raytracing 交上去（D3D12 的光追用计算根签名），再绑管线、设
 * 栈大小、录一次 TraceRays，次序照 vkd3d-proton 的
 * d3d12_command_list_update_raygen_pipeline 与 d3d12_command_list_DispatchRays
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:7470-7563]、
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:21882-21945]。
 */

#ifndef D3D12_CMD_RAYS_H
#define D3D12_CMD_RAYS_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;
struct d3d12_device;

/* 设光追管线状态一项的录制，供 Bundle 重放与 pfnSetPipelineState1 共用：list
 * 是已核对过录制态的列表。句柄为空、或对象不是建成的光追管线状态时写一行原因
 * （对象、字段与取值）、不改当前管线状态。 */
void
d3d12_cmd_rays_set_pipeline_state(
   struct d3d12_cmd_list *list, D3D12DDI_HSTATEOBJECT_0054 hStateObject);

/* 光追派发的录制，供 Bundle 重放与 pfnDispatchRays 共用：list、dev 与 cmdbuf 由
 * 调用方按 d3d12_cmd_list_dispatch_target 取出。核对与录制的次序见
 * d3d12_cmd_rays.c 的文件头。 */
void
d3d12_cmd_rays_dispatch(D3D12DDI_HCOMMANDLIST hCommandList,
                        struct d3d12_cmd_list *list, struct d3d12_device *dev,
                        void *cmdbuf,
                        const D3D12DDIARG_DISPATCH_RAYS_0054 *pDesc);

/* ---- 光追的准备（pfnDispatchRays 与间接光追派发共用） ---------------------- */

/* 光追准备三步的结果：列表当前的光追管线状态对象、这条状态对象的后端管线、它的
 * 第 3 套（静态采样器集合）与栈大小（状态对象里的当前值，已按 32 位截断）。三者
 * 都按不透明指针传，前端不解引用。 */
struct d3d12_cmd_rays_target {
   const void *state_object;
   void *pipeline;
   void *static_sampler_set;
   uint32_t stack_size;
};

/* 光追准备的第 1 步：核对列表的当前管线状态是 pfnSetPipelineState1 设的、建成的
 * 光追管线状态对象，成功时把状态对象、后端管线、第 3 套与栈大小写进 out 并回真。
 * 没有设光追管线状态、对象没有建成标记、后端管线为空时写一行原因（命令列表、
 * 当前管线状态、状态对象与它的类型）并回假。
 *
 * signature 非空表示调用方是间接光追派发（pfnExecuteIndirect 的一支）：原因行里
 * 另写出"签名带 DISPATCH_RAYS 参数"。同一原因只写第一次，两条路各用一次计数。
 *
 * 间接派发先做这一步（第 2、3 步放在计数改写之后），直接派发三步连着做。 */
bool
d3d12_cmd_rays_pipeline(const char *entry, struct d3d12_cmd_list *list,
                        const void *signature,
                        struct d3d12_cmd_rays_target *out);

/* 光追准备的第 2、3 步：把计算根签名的根参数（四套集合与推常量）上传到 Vulkan 的
 * 光追绑定点（d3d12_root_apply_raytracing），再绑 target 那条管线、按需要在同一
 * 命令缓冲上设一次栈大小（绑了新管线之后必设，同一管线下列里的值不同再设一次，
 * 记账在列表的 rt_bound 与 rt_stack）。成功回真；没有计算根签名、后端缺这两项或
 * 后端失败时写一行原因并回假（后端的缺失与失败另报列表错误，进入出错态）。
 *
 * 间接派发在计数改写之后调它一次：内部着色器绑过自己的管线、作废过根参数状态，
 * 改写之后必须重做这三步（列表的光追重绑记账由调用方在改写之后清空）。 */
bool
d3d12_cmd_rays_prepare(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                       struct d3d12_cmd_list *list, struct d3d12_device *dev,
                       void *cmdbuf,
                       const struct d3d12_cmd_rays_target *target);

/* pfnSetPipelineState1（下标 63）。录制态核对之后把状态对象存为当前管线状态
 * （替换计算或图形的那个），下一次派发、绘制或光追派发重绑。 */
void APIENTRY
d3d12_cmd_list_set_pipeline_state1(D3D12DDI_HCOMMANDLIST hCommandList,
                                   D3D12DDI_HSTATEOBJECT_0054 hStateObject);

/* pfnDispatchRays（下标 64）。按次序：
 *
 * 1. 按转换表核对录制态、结束开着的渲染通道并取设备与当前命令缓冲
 *    （d3d12_cmd_list_dispatch_target）。
 * 2. 当前管线状态是建成的光追管线状态；不是时写一行原因、不录。
 * 3. 规范核对（Raytracing.md 5026-5110）：四块表的起点对齐 64 字节、三块表的
 *    记录步长是 32 的倍数且不超过 4096、三维之积不超过 2^30。不符时写一行原因
 *    （字段与取值）、不录。
 * 4. 任一维为 0 时不录、不写原因（规范规定不发线程）。
 * 5. 计算根签名的根参数经 d3d12_root_apply_raytracing 上传；没有设计算根签名时
 *    写一行原因、不录。
 * 6. 当前命令缓冲里绑着的不是这条光追管线时经后端表的 cmd_bind_rt_pipeline 绑
 *    定，栈大小与这个命令缓冲里设过的不相同时经 cmd_set_rt_stack_size 设一次
 *    （状态对象的当前值）。
 * 7. 经后端表的 cmd_trace_rays 录一次 TraceRays。
 *
 * 5 到 7 步的后端缺失与失败按录制中的失败处理（进入出错态、经
 * pfnSetCommandListErrorCb 报一次），不录剩下的命令。这三步抽在
 * d3d12_cmd_rays_prepare 里，与间接光追派发共用（后者先 d3d12_cmd_rays_pipeline
 * 核对状态、再改写计数，最后调它）。 */
void APIENTRY
d3d12_cmd_list_dispatch_rays(D3D12DDI_HCOMMANDLIST hCommandList,
                             const D3D12DDIARG_DISPATCH_RAYS_0054 *pDesc);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_RAYS_H */
