/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 渲染目标绑定与两种清除（模块文档 rk3588gpu-win/docs/d3d12/render-targets/rt-binding/
 * 与 render-targets/clears/）。
 *
 * pfnOMSetRenderTargets（命令列表表下标 48）把 8 个颜色槽与深度模板槽的 CPU
 * 句柄换成 RTV、DSV 的 56 字节记录，整份复制进命令列表内嵌的绑定快照；只存
 * 快照，不写命令缓冲。快照里的记录带所属资源对象的地址与该 mip 的宽高
 * （d3d12_texture_view.h），渲染通道的推断、绘制与两种清除从快照取附件与
 * 尺寸，本文件不解引用资源。
 *
 * 本入口不经命令列表一方的两个公共解析（拷贝、屏障、派发等经它们取设备与
 * 命令缓冲，并在那里结束开着的渲染通道）：设渲染目标只改下一次绘制按哪个附
 * 件开通道，当前通道不受影响。按转换表核对录制态的先导是
 * d3d12_cmd_list_bind_target（d3d12_cmd_list.h），与根参数十六项共用。
 *
 * 两种清除与丢弃（文件末尾）同样不经两个公共解析：清除要落在开着的渲染通道
 * 里，公共解析会先结束它；丢弃经视图缓存造出附件视图，走与两种清除共用的记
 * 待清路径。三项都用 d3d12_cmd_list_draw_target 取设备与命令缓冲。
 *
 * 文档：D12-RT-BIND
 */

#ifndef D3D12_CMD_RT_H
#define D3D12_CMD_RT_H

#include "d3d12_adapter.h"
#include "d3d12_texture_view.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;
struct d3d12_resource;

/* 颜色槽的个数：D3D12 的同时渲染目标个数（SDK 的
 * D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT）。 */
#define D3D12_CMD_RT_MAX_RENDER_TARGETS 8u

/* OMSetRenderTargets 存进命令列表的绑定快照。rt_count 是颜色槽的个数（0～8），
 * rt 的前 rt_count 项是各槽复制来的记录，句柄为 0、核对失败与超过 8 的槽写
 * 成 56 字节全零（空槽）；has_dsv 为真时 dsv 是深度模板槽的记录。
 *
 * 快照约 520 字节，按需堆分配（首次设渲染目标时，malloc/calloc），命令列表
 * 对象只持指针：多数列表只做计算，不必每次建列表都付这一份；复位清内容不
 * 释放，销毁时释放。没有分配（从未设过渲染目标）与复位后的清零同样表示
 * "没有绑定"。 */
struct d3d12_cmd_rt_targets {
   unsigned rt_count;
   struct d3d12_texture_target_record rt[D3D12_CMD_RT_MAX_RENDER_TARGETS];
   bool has_dsv;
   struct d3d12_texture_target_record dsv;
};

/* pfnOMSetRenderTargets（下标 48，PFND3D12DDI_OM_SET_RENDER_TARGETS_0003）。
 * 录制态把句柄换算进绑定快照（还没有时先分配）；分配失败写一行原因、忽略
 * 这一次调用。已建与已关闭写一行原因、拒绝，出错态按转换表"忽略"接受（快
 * 照不动）。入口没有返回值，不调用 pfnSetErrorCb。
 *
 * RTsSingleHandleToDescriptorRange 为真时第 i 个颜色槽的句柄是首句柄加
 * i × 64（描述符增量）；为假时逐个取数组。句柄为 0 的槽位是空槽，不写原因；
 * 句柄不在 RTV 堆里写一行原因、该槽写成空记录。颜色个数超过 8 写一行原因、
 * 只存前 8 个；个数大于 0 而数组为空写一行原因、这一次调用不改快照。
 * pDepthStencilDescriptor 为空或句柄为 0 表示解除深度模板绑定；句柄不在 DSV
 * 堆里写一行原因、写成空。每次成功把整个快照清零后重写：上一次的绑定不保留。 */
void APIENTRY
d3d12_cmd_list_om_set_render_targets(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT NumRenderTargetDescriptors,
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pRenderTargetDescriptors,
   BOOL RTsSingleHandleToDescriptorRange,
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDepthStencilDescriptor);

/* 绑定快照的可写指针：本入口写它。没有建出的列表回空；建出但还没有设过
 * 渲染目标的列表也回空（快照还没有分配）。 */
struct d3d12_cmd_rt_targets *
d3d12_cmd_list_rt_targets_rw(struct d3d12_cmd_list *list);

/* 按描述符建一份绑定快照并装成列表的当前绑定（设渲染目标与显式渲染通道共用
 * 这一处建法）：快照还没有分配时先分配（分配失败写一行原因、回假，这一次调用
 * 不改快照），再整份清零、填 count 个颜色槽与深度模板槽。count 已由调用方截到
 * D3D12_CMD_RT_MAX_RENDER_TARGETS 之内，个数非 0 时 color_handles 非空；
 * single_handle_range 为真时第 i 个槽取首句柄加 i × 64（首句柄为 0 时每个槽都
 * 是空槽，不写原因），为假时逐个取数组。句柄为 0 的槽是空槽、记录保持全零；句
 * 柄不在对应类型的堆里写一行原因、该槽写成空记录。depth_stencil_handle 为空或
 * 句柄为 0 表示不绑深度模板。成功时写一行详细行（个数、单句柄范围与有没有深
 * 度模板）并回真。 */
bool
d3d12_cmd_rt_targets_fill(struct d3d12_cmd_list *list, const char *entry,
                          UINT count,
                          const D3D12DDI_CPU_DESCRIPTOR_HANDLE *color_handles,
                          BOOL single_handle_range,
                          const D3D12DDI_CPU_DESCRIPTOR_HANDLE *depth_stencil_handle);

/* 清空绑定快照（显式渲染通道结束时用：RTV、DSV 不传播出通道）：快照已分配时
 * 整份清零，没有分配时什么也不做。内存不释放，下一次设渲染目标或开通道复用。 */
void
d3d12_cmd_rt_targets_clear(struct d3d12_cmd_list *list);

/* 登记分配出的快照（首次设渲染目标时由 d3d12_cmd_rt.c 调用）：列表对象从
 * 此持有它，销毁时释放。list 没有建出时不登记。 */
void
d3d12_cmd_list_rt_targets_set(struct d3d12_cmd_list *list,
                              struct d3d12_cmd_rt_targets *targets);

/* 绑定快照的只读指针，供单测与渲染通道的推断、绘制核对。空指针与上面同义：
 * 没有建出，或建出但还没有设过渲染目标（没有绑定）。 */
const struct d3d12_cmd_rt_targets *
d3d12_cmd_list_rt_targets(const struct d3d12_cmd_list *list);

/* ---- 两种清除（D12-RT-CLEAR） ---------------------------------------------- */

/* pfnClearRenderTargetView（下标 7，PFND3D12DDI_CLEAR_RENDER_TARGET_VIEW_0003）。
 * 颜色按 RTV 格式的数值类别换算：浮点、UNORM、SNORM 交浮点原值，UINT、SINT 按
 * 每通道位宽钳位（d3d12_draw_rules.h 的 d3d12_draw_clear_color）。
 *
 * 通道开着且该视图是附件（绑定快照的颜色槽里有同一个视图句柄）时，经后端表的
 * cmd_clear_attachments 在通道内清，附件下标取该槽位；整视图时补一个整幅矩形。
 * 否则先结束开着的通道，再开一个只含该视图的小通道：没有矩形时用 LOAD_OP_CLEAR，
 * 有矩形时用 LOAD 加 cmd_clear_attachments，随即结束。矩形与该 mip 尺寸求交，
 * 空矩形跳过；全部为空时什么也不做。整视图且视图不是开着的通道的附件时，清除
 * 记为待清（d3d12_cmd_pass.h），在下一个绑定了该视图的渲染通道里以
 * LOAD_OP_CLEAR 开；带矩形的清除与通道内清不变。
 *
 * 拒绝写一行原因、忽略这一次调用：句柄为 0、句柄不在 RTV 堆里、记录全零、
 * 颜色数组为空、格式不是可清的非压缩颜色格式、有矩形而矩形数组为空。录制中
 * 后端缺失与失败按后端失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一
 * 次）。入口没有返回值。 */
void APIENTRY
d3d12_cmd_list_clear_render_target_view(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, const FLOAT ColorRGBA[4],
   UINT NumRects, const D3D12DDI_RECT *pRects);

/* pfnClearDepthStencilView（下标 8，PFND3D12DDI_CLEAR_DEPTH_STENCIL_VIEW_0003）。
 * ClearFlags 的 1 清深度、2 清模板，其它位写原因、整次忽略；0 没有要清的面，
 * 同样写原因忽略。格式没有模板平面而请求模板面时写原因、跳过模板面；DSV 的只
 * 读标志盖住要清的面时这一面写原因、跳过。其余与颜色清除相同：通道开着且该视
 * 图是附件时通道内清（aspect 位按要清的面），否则开一个只含该视图的小通道，
 * 只挂要清的面。整视图且视图不是开着的通道的附件时，清除记为待清
 * （d3d12_cmd_pass.h），在下一个绑定了该视图的渲染通道里以 LOAD_OP_CLEAR 开；
 * 带矩形的清除与通道内清不变。 */
void APIENTRY
d3d12_cmd_list_clear_depth_stencil_view(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE ViewCPUHandle, UINT ClearFlags, FLOAT Depth,
   UINT8 Stencil, UINT NumRects, const D3D12DDI_RECT *pRects);

/* pfnDiscardResource（下标 9，PFND3D12DDI_DISCARD_RESOURCE_0003）。带
 * ALLOW_RENDER_TARGET 或 ALLOW_DEPTH_STENCIL 的纹理的整子资源丢弃（pArgs 为
 * 空，或矩形 0 条）按清零处理：逐个子资源经视图缓存取出该子资源的 RTV 或
 * DSV 视图（无类型资源在格式族里选第一个可作该类附件的有类型成员），交给两
 * 种清除共用的 rt_clear_record——通道开着且该子资源是附件时通道内清，整视图
 * 记为待清（d3d12_cmd_pass.h），在下一个绑定了该视图的渲染通道里以
 * LOAD_OP_CLEAR 开。丢弃之后内容本就未定义，清成 0 符合规则；清零同时把放置
 * 纹理可能共用的内存上的 AFBC 头部写成有效。带矩形的丢弃不是整子资源、其它
 * 资源（缓冲与不带这两个标志的纹理）不是可清附件：都什么也不录，只写详细
 * 行。pArgs 为空表示整个资源的全部子资源。 */
void APIENTRY
d3d12_cmd_list_discard_resource(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HRESOURCE hDrvResource,
   const D3D12DDIARG_DISCARD_RESOURCE_0003 *pArgs);

/* 增强屏障一侧的丢弃（D12-X12-EBAR）：为资源的一个子资源记一次清零，与
 * pfnDiscardResource 的逐子资源循环走同一个静态助手（视图格式按资源算，面位与
 * 槽位的规则只有一份）。列表、设备与当前命令缓冲照 pfnDiscardResource 调
 * d3d12_cmd_list_draw_target，不结束开着的渲染通道；列表不在录制态时回假。资源
 * 与子资源下标在范围之内由调用方保证（增强屏障的区间核对已做过）；视图格式选不
 * 出时写一行原因、回假。回真表示这一子资源已记为待清或在开着的通道里清。 */
bool
d3d12_cmd_rt_discard_subresource(D3D12DDI_HCOMMANDLIST hCommandList,
                                 struct d3d12_resource *resource,
                                 unsigned subresource, const char *entry);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_RT_H */
