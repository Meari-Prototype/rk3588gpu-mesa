/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-GTS-SO
 */

/*
 * 流输出在命令列表上的状态、pfnSOSetTargets 与三个录制钩子的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/gs-tess-so/stream-output/）。
 *
 * 流输出的声明随带流输出的着色器对象交来，建管线状态时换成流输出表并挂在对象上
 * （d3d12_pipeline_gfx.h 的 d3d12_pipeline_gfx_stream_output）；本文件只管捕获
 * 窗口：四个缓冲槽的绑定（D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW）、变换反馈的开始
 * 与结束，以及填充大小所在的计数缓冲。
 *
 * 变换反馈只在渲染通道内活动。绘制的公共准备在绑定管线状态之后调
 * d3d12_cmd_so_prepare_draw：管线状态有流输出表项而变换反馈未活动时绑四个槽
 * （未绑定的槽传空句柄，后端按大小 0 绑定）并带计数缓冲开始；管线状态没有流输出
 * 表项而变换反馈活动时结束。结束的另外两个时机是换管线状态之前
 * （d3d12_cmd_so_before_pipeline_change，Vulkan 不许在变换反馈活动时绑着色器）与
 * 通道将关（d3d12_cmd_so_pass_close，d3d12_cmd_pass_end 在遮挡查询的钩子之前
 * 调）。同一通道里结束之后再开始不结束渲染通道、不录计数屏障：PanVK 的结束与
 * 开始在同一条命令流上读写同一组偏移槽与计数缓冲，次序由那条命令流保证，与
 * vkd3d-proton 在结束之后结束渲染通道不同（[参考:
 * ext-src/vkd3d-proton/libs/vkd3d/command.c:7660-7662]）。
 *
 * 未绑定的槽按大小 0 绑定，不绑 16 字节的空缓冲：后者把数据写进空缓冲，违反
 * "有声明而未绑定的缓冲按已满处理"（[参考:
 * ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:13209-13211]）。
 *
 * 后端失败（绑定、开始与结束三项）按 d3d12_cmd_list_backend_failed 进入出错态，
 * 这一次绘制不录。三个钩子在没有流输出的绘制上不调后端、不写日志。
 *
 * 列表上的状态挂在命令列表对象上（d3d12_cmd_list.h 的
 * d3d12_cmd_list_so_state_rw）：只有设过捕获窗口或绘制过带流输出的管线状态的列表
 * 才有这份状态，第一次用时在堆上按需建出；复位清空、销毁时释放。
 */

#ifndef D3D12_CMD_SO_H
#define D3D12_CMD_SO_H

#include "d3d12_adapter.h"
#include "d3d12_so_rules.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;
struct d3d12_device;

/* ---- 列表上的状态 ---------------------------------------------------------- */

/* 一个捕获窗口槽。buffer 是放窗口的堆的后端缓冲句柄（PanVK 的 VkBuffer），空表示
 * 未绑定；offset 是地址在堆里的字节偏移，size 是截到堆末尾与 32 位之后的窗口
 * 字节数。counter 是填充大小所在的计数缓冲，空表示这个槽不带计数缓冲（从 0 写、
 * 结束不写回）；counter_offset 是它的字节偏移。 */
struct d3d12_cmd_so_slot {
   void *buffer;
   uint64_t offset;
   uint64_t size;
   void *counter;
   uint64_t counter_offset;
};

/* 列表上的流输出状态：四个槽的绑定、变换反馈是否活动，以及活动时交下去的四个
 * 计数缓冲（结束按这一组写回，与槽上后来设的绑定无关）。 */
struct d3d12_cmd_so_state {
   struct d3d12_cmd_so_slot slots[D3D12_SO_MAX_BUFFERS];
   bool active;
   void *active_counters[D3D12_SO_MAX_BUFFERS];
   uint64_t active_counter_offsets[D3D12_SO_MAX_BUFFERS];
};

/* 清空状态：四个槽解绑、变换反馈记为未活动。命令列表复位与销毁时调用（复位取
 * 用的新命令缓冲里没有绑定，也没有开始过变换反馈）。state 为空时不动作。 */
void
d3d12_cmd_so_reset(struct d3d12_cmd_so_state *state);

/* ---- 命令列表表的 pfnSOSetTargets（下标 47） -------------------------------- */

/* pfnSOSetTargets。设捕获窗口，是设状态的入口，不结束开着的渲染通道。判定次序：
 *
 * 1. Bundle：允许清单已拒（这一项不在 Bundle 上允许的入口里），解析写原因之后
 *    什么也不录。
 * 2. StartSlot 不小于 4，或 StartSlot + NumViews（按 64 位算）大于 4：写原因，
 *    整次忽略。
 * 3. 变换反馈活动：先结束（写回旧的计数缓冲），状态改为未活动。
 * 4. pViews 为空：解除 [StartSlot, StartSlot + NumViews) 的绑定。
 * 5. 逐槽：BufferLocation 为 0 或 SizeInBytes 为 0 时解除绑定；BufferLocation
 *    不是 4 的倍数或不在任何建成的缓冲里时写原因、解除绑定；大小截到
 *    min(SizeInBytes, 堆的剩余字节数, UINT32_MAX)，截过时写一行原因；
 *    BufferFilledSizeLocation 为 0、不是 4 的倍数或查不到时写原因，这个槽不带
 *    计数缓冲。
 *
 * 同一原因只写第一次。绑定写一行详细日志。 */
void APIENTRY
d3d12_cmd_list_so_set_targets(D3D12DDI_HCOMMANDLIST hCommandList, UINT StartSlot,
                              UINT NumViews,
                              const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *pViews);

/* ---- 三个录制钩子 ---------------------------------------------------------- */

/* 换管线状态之前（绘制准备在绑着色器之前调）：变换反馈活动时结束。回假表示后端
 * 失败、列表已进入出错态，调用方不录这一次的绑定与绘制；回真表示没有活动或已经
 * 结束。 */
bool
d3d12_cmd_so_before_pipeline_change(D3D12DDI_HCOMMANDLIST hCommandList,
                                    const char *entry,
                                    struct d3d12_device *dev, void *cmdbuf);

/* 绘制准备（绑定管线状态之后、拓扑之前调）。pipeline 是这一次绘制用的图形管线
 * 状态：有流输出表项而变换反馈未活动时绑四个槽并带计数缓冲开始，没有流输出表项
 * 而变换反馈活动时结束。回假表示后端失败（列表已进入出错态），这一次绘制不录；
 * 没有流输出的绘制不调后端，回真。 */
bool
d3d12_cmd_so_prepare_draw(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                          struct d3d12_cmd_list *list, struct d3d12_device *dev,
                          void *cmdbuf, const void *pipeline);

/* 通道将关（d3d12_cmd_pass_end 在遮挡查询的钩子之前调）：变换反馈活动时结束。
 * 回假表示后端失败、通道保持开着（调用方按开通道失败处理）；回真表示没有活动或
 * 已经结束。 */
bool
d3d12_cmd_so_pass_close(D3D12DDI_HCOMMANDLIST hCommandList,
                        struct d3d12_device *dev, void *cmdbuf);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_SO_H */
