/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 显式渲染通道的两个入口（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/render-pass-ddi/）。
 *
 * pfnBeginRenderPass 与 pfnEndRenderPass 是表类型 20（D3D12DDI_TABLE_TYPE_0043_
 * RENDER_PASS）的两项，DDI 的 0053 版。运行时只在驱动报出扩展特性 10 并报
 * RenderPassTier=1 之后才把应用的调用交下来；本模块把它们接到
 * 现有的渲染通道推断上：显式通道与推断共用命令列表里的通道状态
 * （struct d3d12_cmd_pass，d3d12_cmd_pass.h）与渲染目标绑定快照
 * （d3d12_cmd_rt.h），开与结束走同一处后端调用。
 *
 * BeginRenderPass 的次序：公共解析（结束开着的推断通道、兑现待清）→ 规则头
 * （d3d12_rpass_rules.h）出计划、错时写原因并忽略这一次调用 → 未知标志位写一
 * 行 → 按上光栅的描述符建绑定快照并装成列表的当前绑定 → 立即开 Vulkan 渲染
 * （渲染参数由快照算出，再按计划改各附件的加载方式、清除值与深度模板的面）→
 * 记下显式状态与解析清单的深拷贝。
 *
 * EndRenderPass 的次序：公共解析（它已结束 Vulkan 渲染）→ 没有显式通道写一行
 * 原因并忽略 → 不带挂起位时按清单逐项解析（经 d3d12_cmd_resolve.c 导出的主体，
 * 不开谓词区间）→ 清空绑定快照、显式状态与清单。
 *
 * 存储一律 STORE（换算处写定），解析放在最后一次结束 Vulkan 渲染之后：显式通
 * 道中途会被屏障、查询、立即写入等断开（规范允许这些命令落在通道里
 * [参考: ext-src/DirectX-Specs/d3d/RenderPasses.md:254-300]），断开后再开只能
 * LOAD，按 DONT_CARE 存会丢掉通道里已经写进的内容
 * [参考: ext-src/DirectX-Specs/d3d/RenderPasses.md:558-582]。与 vkd3d-proton 不
 * 开 tiler_suspend_resume_relax_load_store_op 时相同
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:20850-21000]。
 *
 * 解析清单的深拷贝：规则头记的是入口参数里的指针，应用在 EndRenderPass 之前可
 * 以复用那块内存，所以清单与每项的子资源参数数组都拷一份；分配失败写一行原
 * 因、这一次不记解析（通道照开，结束时不解析）。
 *
 * 两个入口第一次调用写关键行（个数、标志、各项开始与结束类型），之后只在详细
 * 开关下写。入口没有返回值：拒绝与参数不合法写一行原因、忽略这一次调用，不进
 * 出错态；后端失败按 d3d12_cmd_list_backend_failed 处理（列表进入出错态并经
 * pfnSetCommandListErrorCb 报一次）。
 *
 * 状态内嵌在命令列表对象里（对象定义在 d3d12_cmd_list_state.h，复位与销毁在
 * d3d12_cmd_list.c）：复位清掉、销毁释放。关闭时显
 * 式通道还开着（挂起）按现有通道关闭的结束处理：结束 Vulkan 渲染，不做解析。
 *
 * 文档：D12-X12-RPASS
 */

#ifndef D3D12_CMD_RPASS_H
#define D3D12_CMD_RPASS_H

#include "d3d12_adapter.h"
#include "d3d12_rpass_rules.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;

/* 解析清单的一项：面的类别与颜色描述下标照规则头（d3d12_rpass_rules.h），
 * params 是入口参数的整份深拷贝，subresources 指向它自己的子资源参数数组（拷
 * 贝之后 params.pSubresourceParameters 指向这块内存，不指应用的原数组）。 */
struct d3d12_cmd_rpass_resolve {
   enum d3d12_rpass_aspect aspect;
   uint32_t desc_index;
   D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_PARAMETERS_0053 params;
   D3D12DDI_RENDER_PASS_ENDING_ACCESS_RESOLVE_SUBRESOURCE_PARAMETERS_0053 *subresources;
};

/* 命令列表内嵌的显式通道状态。active 为真表示有一个从 BeginRenderPass 开始、
 * 还没有 EndRenderPass 的显式通道（中途被屏障等断开 Vulkan 渲染之后仍为真，
 * 见 d3d12_cmd_pass.h 的 explicit_open）。suspending 是结束那次调用带的挂起位：
 * 挂起的结束不做解析。flags 是入口标志的原值（日志与核对用）；depth_attach 与
 * stencil_attach 是计划里挂到管线上的两面。resolves 按需堆分配，空指针表示没有
 * 要解析的项。 */
struct d3d12_cmd_rpass_state {
   bool active;
   bool suspending;
   bool depth_attach;
   bool stencil_attach;
   uint32_t flags;
   uint32_t resolve_count;
   struct d3d12_cmd_rpass_resolve *resolves;
};

/* pfnBeginRenderPass（表类型 20 的第一项，PFND3D12DDI_BEGIN_RENDER_PASS_0053）。
 * 只对图形队列的直接列表有效：Bundle 由公共解析拒绝（运行时不把这一项交给
 * Bundle），计算与拷贝列表写一行原因并忽略。规则头给的那一份计划出错时写一行
 * 原因（字段、下标与取值）并忽略这一次调用。
 *
 * 拒绝写一行原因：NumRenderTargets 超过 8、个数非 0 而描述数组为空、各开始与
 * 结束访问的类型越出 0～6、RESOLVE 而子资源个数为 0 或子数组为空（都在规则
 * 头）；未知标志位仍然开通道、只写一行。后端失败按 d3d12_cmd_list_backend_
 * failed 处理。
 *
 * 带 BIND_READ_ONLY_DEPTH（0x8）或 BIND_READ_ONLY_STENCIL（0x10）时的另一条运
 * 行时约束由本入口核（规则头只判标志）：描述符必须是该面只读的 DSV。DSV 缺对
 * 应的只读标志时写一行原因（视图、格式、DSV 的标志与要求的面），那一面不上光
 * 栅、内容保留（与未绑定相同），其余仍然开通道。 */
void APIENTRY
d3d12_cmd_list_begin_render_pass(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT NumRenderTargets,
   const D3D12DDIARG_RENDER_PASS_RENDER_TARGET_DESC_0053 *pRenderTargets,
   const D3D12DDIARG_RENDER_PASS_DEPTH_STENCIL_DESC_0053 *pDepthStencil,
   D3D12DDIARG_RENDER_PASS_FLAGS_0053 Flags);

/* pfnEndRenderPass（表类型 20 的第二项，PFND3D12DDI_END_RENDER_PASS_0053）。
 * 没有显式通道时写一行原因并忽略（不进出错态）。不带挂起位时按清单逐项解析：
 * 每一项的子资源按 SubresourceCount 逐个调 d3d12_cmd_resolve_record，Format 与
 * ResolveMode 取参数里的，SrcRect 全 0 交空指针表示整个子资源。解析不受条件
 * 渲染控制（谓词区间不开）。最后清空绑定快照、显式状态与清单。 */
void APIENTRY
d3d12_cmd_list_end_render_pass(D3D12DDI_HCOMMANDLIST hCommandList);

/* 复位命令列表时的显式通道状态收尾：释放解析清单、状态清零（新命令缓冲里没
 * 有显式通道）。state 为空时什么也不做。 */
void
d3d12_cmd_rpass_reset(struct d3d12_cmd_rpass_state *state);

/* 销毁命令列表时的显式通道状态收尾：释放解析清单并把状态清零。state 为空时
 * 什么也不做。 */
void
d3d12_cmd_rpass_cleanup(struct d3d12_cmd_rpass_state *state);

/* 命令列表内嵌的显式通道状态：两个入口与单测经它取状态。没有建出的列表回
 * 空。实现在 d3d12_cmd_list_state.c（对象字段在私有头 d3d12_cmd_list_state.h，对
 * 外不透明）。 */
struct d3d12_cmd_rpass_state *
d3d12_cmd_list_rpass_rw(struct d3d12_cmd_list *list);

const struct d3d12_cmd_rpass_state *
d3d12_cmd_list_rpass(const struct d3d12_cmd_list *list);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_RPASS_H */
