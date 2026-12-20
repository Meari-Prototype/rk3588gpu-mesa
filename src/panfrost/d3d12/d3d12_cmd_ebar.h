/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-X12-EBAR
 */

/*
 * 增强屏障的对外接口（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/enhanced-barriers/）。
 *
 * 本文件声明命令列表表的 pfnBarrier（下标 68，_0094 版原型）。入口只在录制态
 * 起作用：经 d3d12_cmd_list_dispatch_target 按转换表核对并取列表、设备与当前
 * 命令缓冲，逐项判定之后把合法项的四个掩码合成一条全局屏障交设备后端表的
 * cmd_barrier。判定与换算在纯函数头 d3d12_ebar_rules.h：同步按列表所属队列换成
 * 阶段、访问换成访问，布局按列表的队列类型核对，子资源区间按纹理的 mip、层与
 * 平面数核对，拆分对的两侧各按一半处理。本驱动不跟踪布局，LayoutBefore 不与
 * 当前布局比对；丢弃（TEXTURE_BARRIER_FLAG_DISCARD）在交完合成屏障之后处理：
 * 直接列表上带 RT 或 DS 标志的纹理逐个子资源记为待清零，计算与复制列表上有 AFBC
 * 头部者写一次原因。录制中后端失败经 d3d12_cmd_list_backend_failed 进入出错态并
 * 报一次。
 */

#ifndef D3D12_CMD_EBAR_H
#define D3D12_CMD_EBAR_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* pfnBarrier（命令列表表下标 68，_0094 版原型）。NumBarriers 个屏障项逐个判定，
 * 一项被拒不影响其余项；合法的项按四个掩码并入合成，最后合成条数非 0 时经后端
 * 表的 cmd_barrier 录一条全局屏障。判定规则：
 *
 * - Type（D3D12DDI_BARRIER_TYPE 的 0～3）：表外的取值写一行原因、跳过该项。
 * - 资源：纹理与缓冲两类屏障的资源须是建出的对象，且类别与屏障类型相符（纹理
 *   屏障要纹理，缓冲屏障要缓冲），否则写一行原因、跳过该项；区间屏障的资源可
 *   以为空。
 * - 拆分：SyncBefore 与 SyncAfter 都是 SPLIT 写一行原因、跳过该项；全局屏障的
 *   任一侧为 SPLIT 同样跳过；SyncAfter 为 SPLIT 的项不录（详细行记
 *   "split begin, deferred"）；SyncBefore 为 SPLIT 的项源阶段按全部阶段、源访问
 *   仍然换算。
 * - 同步换成阶段、访问换成访问：表外的位按最宽处理（同步整项按全部阶段、访问
 *   按内存读写），视频位换成 0，光线追踪位换成 0 且不写原因；NO_ACCESS 与别的
 *   访问位同置、Sync NONE 与 Access NO_ACCESS 配对不符各写一次原因，仍然换算。
 * - 纹理：LayoutBefore 与 LayoutAfter 各查一次是否认识、是否与列表的队列类型相
 *   符，不符写一行原因、仍然并入；子资源区间越界写一行原因、仍然并入。纹理的
 *   mip 级数、层数与平面数按建立时的描述算。
 * - 区间屏障：固定按全部阶段的内存写到读写；Flags 里 ATOMIC_COPY、ACQUIRE、
 *   RELEASE 之外的位写一行原因、仍然并入。
 *
 * NumBarriers 为 0 什么也不录；pBarriers 为空而 NumBarriers 非 0 写一行原因、
 * 整次跳过。参数不合法只跳过这一次调用或这一项，不进入出错态；后端缺失或
 * cmd_barrier 失败进入出错态并经 pfnSetCommandListErrorCb 报一次。 */
void APIENTRY
d3d12_cmd_list_barrier(D3D12DDI_HCOMMANDLIST hCommandList, UINT32 NumBarriers,
                       const D3D12DDIARG_BARRIER_0094 *pBarriers);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_EBAR_H */
