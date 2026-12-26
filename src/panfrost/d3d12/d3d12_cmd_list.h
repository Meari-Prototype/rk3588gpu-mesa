/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令列表对象的对外接口（模块文档 rk3588gpu-win/docs/d3d12/commands/command-lists/）。
 *
 * 本文件声明命令列表的三个设备核心表项（下标 36～38）与命令列表表已实现的
 * 二十八项（下标 0 关闭、1 复位、4 派发、23 设谓词（声明与实现不在本文件，见
 * d3d12_cmd_predicate.h）、29 设管线状态、30 与 31、33、35、37、39、41、43、50
 * 计算根参数九项、32、34、36、38、40、42、44 图形根参数
 * 七项、48 设渲染目标、49 设标记、55 设受保护资源会话、63 设光追管线状态与
 * 64 光追派发（声明与实现在 d3d12_cmd_rays.h 与 d3d12_cmd_rays.c）；两类绘制在
 * 下标 2 与 3，声明与实现在 d3d12_cmd_draw.h 与 d3d12_cmd_draw.c；查询三项（下标
 * 20～22）在 d3d12_cmd_query.h 与 d3d12_cmd_query.c，其余项仍是桩），其余各项共用的入口（只存状态的先导、录制入口的解析、绘制一侧
 * 的解析与后端失败的回报）与派发一族的录制入口、列表内容的访问器（见文件末
 * 尾）。列表对象就地构造在运行时给的私有内存（句柄的 pDrvPrivate）里，本模
 * 块不另行分配对象本身。
 *
 * 对象内嵌根参数的三份状态（d3d12_cmd_root.h）：堆状态 struct d3d12_root_heaps
 * 与计算、图形各一份 struct d3d12_root_state。九项计算入口与七项图形入口把命
 * 令列表句柄换成各自绑定点的状态再调那里的设置函数；复位成功时先重置（回到
 * 初始）再作废（新命令缓冲里还没有绑定与推常量），两个绑定点的状态都处理，
 * 失败时状态不变。SetDescriptorHeaps 与 ClearRootArguments 两项为计算与图形
 * 绑定点共用，后者清两份根参数状态。设渲染目标（下标 48，d3d12_cmd_rt.h）
 * 把 RTV、DSV 的记录复制进列表持有的绑定快照：快照按需堆分配，复位清内容、
 * 销毁释放，对象只持指针。对象另内嵌渲染通道的状态（struct d3d12_cmd_pass，
 * d3d12_cmd_pass.h，D12-RT-PASS 的接口）：开着与否与开通道时的附件快照，两
 * 个公共解析回真之前与关闭录全屏障之前结束开着的通道，复位视为已关；显式渲染
 * 通道的状态（struct d3d12_cmd_rpass_state，d3d12_cmd_rpass.h，D12-X12-RPASS
 * 的接口）：pfnBeginRenderPass 到 pfnEndRenderPass 之间的标志、挂到管线上的
 * 两面与结束时的解析清单（深拷贝，按需分配），复位清掉、销毁释放；与输入
 * 装配的状态（struct d3d12_cmd_draw_state，d3d12_cmd_draw.h，D12-DRAW-DRAW
 * 的接口）：拓扑、索引缓冲与顶点缓冲槽的换算取值与脏位（下标 24、45、46，
 * 实现在 d3d12_cmd_draw.c），同样按需堆分配，设管线状态把图形状态置脏。
 * 对象另内嵌谓词状态（struct d3d12_cmd_predicate，d3d12_cmd_predicate.h）：设
 * 谓词时记下的 32 位解析结果，复位与销毁时清空。
 *
 * 对象另持有流输出状态（struct d3d12_cmd_so_state *，d3d12_cmd_so.h）：四个捕获
 * 窗口槽的绑定、变换反馈是否活动与活动时的计数缓冲；只有用到流输出的列表才在堆
 * 上建出这一份，复位清空、销毁时释放。
 *
 * 对象以 struct d3d12_queue_submittable（d3d12_queue.h）为首成员：D12-QUE 的
 * 提交入口把 pDrvPrivate 直接当作该结构的指针，逐张校验后把 cmdbufs 交给
 * PanVK 队列。closed 只在无错关闭后为真；录制中后端失败进入出错态、closed
 * 保持假，提交据此整批拒绝（模块文档 queues/submission/）。
 *
 * 命令缓冲的归属与两道闸（同一池一张录制中、录制中池复位被拒）在命令池一方
 * （d3d12_cmd_pool.h）：本模块复位时经 d3d12_cmd_pool_acquire 取用命令缓冲并
 * 登记，关闭时经 d3d12_cmd_pool_recording_end 结束并解除登记，销毁时经
 * d3d12_cmd_pool_release_recording 只解除登记。列表复位与销毁都不交还旧命令
 * 缓冲，池复位与池销毁是仅有的两个回收点。
 *
 * 参数校验的纯函数（建立与复位参数、四态转换表）在 d3d12_cmd_rules.h。
 *
 * 实现分在两个文件：生命周期（建、拆、复位、关闭）、选表与根参数入口在
 * d3d12_cmd_list.c；状态、录制入口的解析、出错上报与访问器在 d3d12_cmd_list_state.c，
 * 它对录制模块的调用经 d3d12_cmd_list.c 建列表时装上的钩子表。原型都在本文件与
 * 各模块的头里，调用方不必知道实现在哪一个文件。
 *
 * Bundle 列表（Type 为 D3D12DDI_COMMAND_LIST_TYPE_BUNDLE）不建 PanVK 命令缓
 * 冲：建立、复位、关闭、销毁四处转到 d3d12_cmd_bundle.c，命令包存在列表内嵌的
 * 那份 Bundle 对象里，关闭之后由直接列表的 ExecuteBundle 重放（模块文档
 * rk3588gpu-win/docs/d3d12/draw/bundles/）。两个列表用同一张命令列表表，状态门与直
 * 接列表相同。
 *
 * 文档：D12-CMD-LIST
 */

#ifndef D3D12_CMD_LIST_H
#define D3D12_CMD_LIST_H

#include "d3d12_adapter.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_cmd_so.h"
#include "d3d12_log.h"
#include "d3d12_vp_hw.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 命令列表对象：字段在私有头 d3d12_cmd_list_state.h（只给 d3d12_cmd_list.c 与
 * d3d12_cmd_list_state.c 包含），本文件只声明它的标记名。设备对象在
 * d3d12_device.h 定义；这里的前置声明不能省：录制入口解析的原型里首次出现的
 * struct 标记只在那个声明符内有效，省了它就会另起一个同名而不同的类型。 */
struct d3d12_cmd_list;
struct d3d12_cmd_pool;
struct d3d12_device;
struct d3d12_root_heaps;
struct d3d12_root_state;
struct d3d12_cmd_bundle;
struct d3d12_rt_batch;

/* ---- 命令列表的三个设备核心表项 ------------------------------------------- */

/* 列表对象的私有内存字节数。pfnCalcPrivateCommandListSize 返回它：对象大小只
 * 取决于本模块的结构，与列表描述无关。 */
SIZE_T
d3d12_cmd_list_private_size(void);

/* pfnCalcPrivateCommandListSize。pArgs 为空时写一行原因并返回 0；否则返回
 * d3d12_cmd_list_private_size()。参数是否可用由随后的 pfnCreateCommandList
 * 判定，返回值装不下错误码。 */
SIZE_T APIENTRY
d3d12_cmd_list_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *pArgs);

/* pfnCreateCommandList。hCommandList.pDrvPrivate 是运行时给的私有内存，
 * hRTCommandList 是这张列表的运行时句柄（两个回调都要它）。参数先按
 * d3d12_cmd_rules.h 校验（Type 收 DIRECT 与 BUNDLE 等），通过后：
 *
 * 1. 就地构造列表对象：四态里的"已建"，可提交对象的 closed 为假、
 *    cmdbuf_count 为 0；Bundle 列表另建出一份空的命令包对象
 *    （d3d12_cmd_bundle.h）。建成行第一次写关键行、之后只在详细开关下写（应用
 *    会建大量列表）。
 * 2. 经适配器的只读查询取 0 号命令列表表的运行时表句柄，调运行时的
 *    pfnSetCommandListDDITableCb(hRTCommandList, 句柄)（照微软示例驱动的
 *    做法，表号取开发板实测的 TableNum=0）。句柄为空时不调，写一行原因。
 *
 * 校验失败返回 E_INVALIDARG；hDevice 或私有内存为空返回 E_INVALIDARG。建成之后、
 * 第一次复位之前列表没有命令缓冲，此时调到的录制入口按转换表拒绝。 */
HRESULT APIENTRY
d3d12_cmd_list_create(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *pArgs,
                      D3D12DDI_HCOMMANDLIST hCommandList,
                      D3D12DDI_HRTCOMMANDLIST hRTCommandList);

/* pfnDestroyCommandList。这张列表还在录制中时经 d3d12_cmd_pool_release_recording
 * 解除目标池的登记（录制到一半的命令缓冲留在池的"已用"链表，由池复位或池
 * 销毁收尾）；已用与空闲的命令缓冲都不交还。Bundle 列表没有池与命令缓冲，只
 * 释放命令包的块。销毁行与建成行同一规则。句柄为空或对象没有建出时只写一行
 * 原因。 */
void APIENTRY
d3d12_cmd_list_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDLIST hCommandList);

/* ---- 命令列表表的五项 ------------------------------------------------------ */

/* pfnCloseCommandList（下标 0）。录制态关闭：先经后端表的 cmd_barrier 录一条
 * 全局屏障（源 ALL_COMMANDS 与 MEMORY_WRITE；目的 ALL_COMMANDS|HOST 与
 * MEMORY_READ|MEMORY_WRITE|HOST_READ：两批命令之间资源状态退回 COMMON，前一
 * 批的写对后一批与 CPU 可见），再经 d3d12_cmd_pool_recording_end 结束命令
 * 缓冲，都成功时置 closed。后端失败进入出错态，经
 * pfnSetCommandListErrorCb(hRTCommandList, hr) 报一次（closed 保持假，提交
 * 据此整批拒绝），命令缓冲仍结束。出错态的关闭不录屏障、命令缓冲还没结束时
 * 仍调结束，closed 保持假。两种关闭都进入已关闭态、不再持有池指针，之后可以
 * 复位重新录制。已建与已关闭态的关闭按转换表拒绝，写一行原因。Bundle 列表的
 * 关闭不出命令缓冲、也不录全局屏障：命令包留到重放，状态同样进入已关闭。 */
void APIENTRY
d3d12_cmd_list_close(D3D12DDI_HCOMMANDLIST hCommandList);

/* pfnResetCommandList（下标 1，_0040）。只在已建与已关闭态复位（出错的列表
 * 关闭之后同样可以复位）：参数先按 d3d12_cmd_rules.h 复核（只查
 * CommandListFlags；录制器与列表的 QueueFlags 不作比对，两边原值写进复位
 * 成功行），再经 d3d12_cmd_pool_acquire 从录制器当时的目标池取用命令缓冲并
 * 开始录制。入口没有返回值：录制中（录制态与出错态）复位、录制器没有目标池、
 * 参数不合格或取用失败时写一行原因，并经
 * pfnSetCommandListErrorCb(hRTCommandList, hr) 把 E_FAIL（录制中复位）、
 * E_INVALIDARG 或后端的 HRESULT 交给运行时，状态不变（复位没有发生）。成功时
 * 进入录制态，错误标记清零，可提交对象的 cmdbufs 指向当前命令缓冲、
 * cmdbuf_count 为 1；旧命令缓冲留在池的"已用"链表。
 *
 * Bundle 列表的复位不取命令缓冲：录制器与目标池只写进关键行（运行时会为
 * Bundle 分配器设池），命令包对象回到空、块保留，状态同样进入录制态。 */
void APIENTRY
d3d12_cmd_list_reset(D3D12DDI_HCOMMANDLIST hCommandList,
                     const D3D12DDIARG_RESETCOMMANDLIST_0040 *pArgs);

/* pfnSetPipelineState（下标 29）。录制态存管线状态句柄；出错态按转换表忽略；
 * 其余状态拒绝。句柄为空时写一行原因并清掉已存的指针；句柄是不是建成的计算
 * 管线状态在派发时用管线状态的只读查询核对（d3d12_pipeline.h），存下的不是
 * 建成对象时派发写原因、跳过。与 pfnSetPipelineState1（d3d12_cmd_rays.h）共用
 * 当前管线状态：设了其中一个之后，另一个设的替换它。 */
void APIENTRY
d3d12_cmd_list_set_pipeline_state(D3D12DDI_HCOMMANDLIST hCommandList,
                                  D3D12DDI_HPIPELINESTATE hPipelineState);

/* pfnSetMarker（下标 49）。按转换表先核对状态：录制态时，本次录制记标记的列表
 * 记下标记的低 32 位，有历史缓冲时在自己的时间戳查询池上写下标为 2 + 已记个数的
 * 时间戳（d3d12_marker.h，模块文档 integration/etw-markers/）；已满或高位不同时
 * 只计数，每张列表第一次写一行原因。本次录制不记标记时（判定为关、列表不带
 * ENABLE_MARKERS）与本模块改动前一样写一行后忽略。 */
void APIENTRY
d3d12_cmd_list_set_marker(D3D12DDI_HCOMMANDLIST hCommandList, UINT64 marker);

/* pfnSetProtectedResourceSession（下标 55）。空句柄接受且不写日志；非空句柄
 * 写一行带句柄值的原因并置列表错误 E_NOTIMPL。Bundle 与非录制态由公共录制
 * 入口按现有规则拒绝。 */
void APIENTRY
d3d12_cmd_list_set_protected_resource_session(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession);

/* ---- 命令列表表的九项：计算根参数 ------------------------------------------ */

/* 下标 30、31、33、35、37、39、41、43、50。各项先按转换表核对录制态（出错态
 * 忽略，其余拒绝），再把命令列表句柄换成对象内嵌的两份状态，调用
 * d3d12_cmd_root.h 里 D12-BIND 的设置函数；参数的校验、写原因与忽略都在那
 * 一侧，这里不重复。九项都不写命令缓冲，也不经过后端表。 */

/* pfnSetDescriptorHeaps（下标 30，_0003）。堆状态两绑定点共用。 */
void APIENTRY
d3d12_cmd_list_set_descriptor_heaps(D3D12DDI_HCOMMANDLIST hCommandList,
                                    UINT NumDescriptorHeaps,
                                    D3D12DDI_HDESCRIPTORHEAP *pDescriptorHeaps);

/* pfnSetComputeRootSignature（下标 31）。空句柄表示取消当前根签名。 */
void APIENTRY
d3d12_cmd_list_set_compute_root_signature(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HROOTSIGNATURE hRootSignature);

/* pfnSetComputeRootDescriptorTable（下标 33）。只存原始 GPU 句柄。 */
void APIENTRY
d3d12_cmd_list_set_compute_root_descriptor_table(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor);

/* pfnSetComputeRoot32BitConstant（下标 35，单个）。 */
void APIENTRY
d3d12_cmd_list_set_compute_root_32bit_constant(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex, UINT SrcData,
   UINT DestOffsetIn32BitValues);

/* pfnSetComputeRoot32BitConstants（下标 37，_0003，多个）。 */
void APIENTRY
d3d12_cmd_list_set_compute_root_32bit_constants(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   UINT Num32BitValuesToSet, const void *pSrcData,
   UINT DestOffsetIn32BitValues);

/* pfnSetComputeRootConstantBufferView（下标 39）。 */
void APIENTRY
d3d12_cmd_list_set_compute_root_constant_buffer_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

/* pfnSetComputeRootShaderResourceView（下标 41）。 */
void APIENTRY
d3d12_cmd_list_set_compute_root_shader_resource_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

/* pfnSetComputeRootUnorderedAccessView（下标 43）。 */
void APIENTRY
d3d12_cmd_list_set_compute_root_unordered_access_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

/* ---- 命令列表表的七项：图形根参数 ------------------------------------------ */

/* 下标 32、34、36、38、40、42、44。先导与核对规则与计算根参数九项相同（同一
 * 个 d3d12_cmd_list_bind_target），把命令列表句柄换成对象内嵌的堆状态与图形绑
 * 定点的根参数状态，调 d3d12_cmd_root.h 的通用设置函数并交出图形入口名；参数
 * 的校验、写原因与忽略都在那一侧，这里不重复。七项都不写命令缓冲，也不经过
 * 后端表。原型与对应的计算入口相同。 */

/* pfnSetGraphicsRootSignature（下标 32）。空句柄表示取消当前根签名。图形绑定
 * 点与计算绑定点的根参数状态互不相干。 */
void APIENTRY
d3d12_cmd_list_set_graphics_root_signature(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HROOTSIGNATURE hRootSignature);

/* pfnSetGraphicsRootDescriptorTable（下标 34）。只存原始 GPU 句柄。 */
void APIENTRY
d3d12_cmd_list_set_graphics_root_descriptor_table(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor);

/* pfnSetGraphicsRoot32BitConstant（下标 36，单个）。 */
void APIENTRY
d3d12_cmd_list_set_graphics_root_32bit_constant(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex, UINT SrcData,
   UINT DestOffsetIn32BitValues);

/* pfnSetGraphicsRoot32BitConstants（下标 38，_0003，多个）。 */
void APIENTRY
d3d12_cmd_list_set_graphics_root_32bit_constants(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   UINT Num32BitValuesToSet, const void *pSrcData,
   UINT DestOffsetIn32BitValues);

/* pfnSetGraphicsRootConstantBufferView（下标 40）。 */
void APIENTRY
d3d12_cmd_list_set_graphics_root_constant_buffer_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

/* pfnSetGraphicsRootShaderResourceView（下标 42）。 */
void APIENTRY
d3d12_cmd_list_set_graphics_root_shader_resource_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

/* pfnSetGraphicsRootUnorderedAccessView（下标 44）。 */
void APIENTRY
d3d12_cmd_list_set_graphics_root_unordered_access_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation);

/* pfnClearRootArguments（下标 50）。清推常量与表句柄并标脏，根签名与两块堆
 * 不动。计算与图形两个绑定点的根参数状态都清。 */
void APIENTRY
d3d12_cmd_list_clear_root_arguments(D3D12DDI_HCOMMANDLIST hCommandList);

/* ---- 命令列表表其余各项共用的入口 ------------------------------------------ */

/* 下面四个解析函数（bind、recording、dispatch、draw）与设管线状态、设标记共用
 * d3d12_cmd_list_state.c 里同一份状态解析：取对象 → 按转换表核对录制态 → 出错态
 * 静默返回 → 按需结束开着的渲染通道。四个函数只在"结束不结束渲染通道"与"交出
 * 什么"上不同。拒绝行以 entry 开头，"只写第一次"的调用点也是 entry：不同入口
 * 以同一原因被拒时各写一行（日志模块按 entry 与原因的内容计数）。 */

/* 只存状态的录制入口：根参数十六项与渲染目标绑定（d3d12_cmd_rt.h）等只把参数
 * 存进列表内嵌状态的入口共用。按转换表核对录制态并交出列表对象本身（不取设备
 * 与命令缓冲，不写命令缓冲）；entry 是入口名，写进日志行开头。不经两个公共
 * 解析：这些入口不影响当前命令缓冲与开着的渲染通道。
 *
 * 句柄为空或对象没有建出时写一行原因、回空；已建与已关闭写一行原因、回空；
 * 出错态按转换表"忽略"接受（状态与已存的内容都不动）、不写行、回空。只有
 * 录制态回列表对象（非空）。 */
struct d3d12_cmd_list *
d3d12_cmd_list_bind_target(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry);

/* 只存状态的入口在绑定之外还要设备对象时的取用（d3d12_cmd_list_bind_target
 * 交出的列表对象经它取设备）：输入装配三项的地址换算要设备对象上的 GPU 地址
 * 查找表（d3d12_va_map.h）。没有建出的列表回空。 */
struct d3d12_device *
d3d12_cmd_list_bind_device(const struct d3d12_cmd_list *list);

/* 录制入口的解析：命令列表表里向命令缓冲写入的其余各项（拷贝、屏障、查询、
 * 派发、立即写入等，实现在各自的模块文件里）经它按转换表核对录制态，并取设备
 * 与当前命令缓冲；entry 是入口名，写进日志行开头（例如 "pfnCopyBufferRegion"）。
 * 回真之前结束开着的渲染通道（d3d12_cmd_pass.h）：写入命令缓
 * 冲的命令不能落在通道里；随后冲刷待建批（d3d12_cmd_list_rt_batch_flush）。构建
 * 入口不用这个入口，用下面的 d3d12_cmd_list_build_target（不冲刷待建批）。
 *
 * 句柄为空或对象没有建出时写一行原因、回假；状态按转换表核对：已建与已关闭
 * 写一行原因、回假；出错态按转换表"忽略"接受（状态与已存的指针都不动）、
 * 不写行、回假。只有录制态回真，*out_dev 与 *out_cmdbuf 交出设备对象与当前
 * 命令缓冲（都非空）；回真之前的通道结束失败（后端失败，列表进入出错态）回
 * 假。 */
bool
d3d12_cmd_list_recording_target(D3D12DDI_HCOMMANDLIST hCommandList,
                                const char *entry,
                                struct d3d12_device **out_dev,
                                void **out_cmdbuf);

/* 构建入口的解析：与 d3d12_cmd_list_recording_target 同一规则与日志写法（回
 * 真之前结束开着的渲染通道），并且与 d3d12_cmd_list_dispatch_target 一样交出
 * 列表对象本身。唯一分别是不冲刷待建批：pfnBuildRaytracingAccelerationStructure
 * 用它取列表，连续的构建要能攒进同一批（RK_D3D12_RT_BATCH 为 1 时，见
 * d3d12_cmd_list_rt_batch_flush）。 */
struct d3d12_cmd_list *
d3d12_cmd_list_build_target(D3D12DDI_HCOMMANDLIST hCommandList,
                            const char *entry, struct d3d12_device **out_dev,
                            void **out_cmdbuf);

/* 构建入口的待建批（d3d12_rt_batch.h）。成立时由 RK_D3D12_RT_BATCH 打开：建
 * 命令列表时读一次环境变量，取值存进列表对象。 */
bool
d3d12_cmd_list_rt_batch_enabled(const struct d3d12_cmd_list *list);

/* 取列表上待建批的可写指针；还没有建出时在堆上建一份空批（主机内存不足时回
 * 空，原因由调用方按自己的入口名写出）。 */
struct d3d12_rt_batch *
d3d12_cmd_list_rt_batch_rw(struct d3d12_cmd_list *list);

/* 把列表的待建批一次交给后端（n 份只调一次 cmd_rt_build），之后清空批。entry
 * 是触发冲刷的入口名（写进日志行开头），reason 是冲刷原因（入口名或
 * d3d12_rt_batch.h 的 "type change"/"range overlap"/"batch full"）。批为空时
 * 什么也不做、返回 S_OK。列表不在录制态或没有命令缓冲时不录、丢弃批、返回 S_OK。
 * 后端失败经 d3d12_cmd_list_backend_failed 报一次并回那个 HRESULT（批同样丢
 * 弃）；调用方不再报。 */
HRESULT
d3d12_cmd_list_rt_batch_flush(struct d3d12_cmd_list *list, const char *entry,
                              const char *reason);

/* 录制入口的后端失败：按转换表进入出错态，并经 pfnSetCommandListErrorCb 报一次
 * （每张列表每次录制只报一次，此后不再报；closed 保持假，提交据此整批拒绝）。
 * hCommandList 为空或对象没有建出时写一行原因，其余不动。 */
void
d3d12_cmd_list_backend_failed(D3D12DDI_HCOMMANDLIST hCommandList, HRESULT hr);

struct d3d12_query_heap;

/* 记下列表用到的时间戳查询堆（EndQuery 与 ResolveQueryData 在录进命令缓冲
 * 之前调用，照 vkd3d-proton 的 d3d12_command_list_track_query_heap）。堆已经认领
 * 过初始化时不记；同一个堆在一次录制里只记一次。记下的堆经可提交对象的
 * query_heaps 交给提交入口，复位时清空。entry 是入口名，写进日志行开头。
 *
 * 回真表示已记下或不必记；主机内存不足时写一行原因、回假，调用方按后端失败
 * 处理（d3d12_cmd_list_backend_failed，E_OUTOFMEMORY）。列表没有建出时写一行
 * 原因、回假。 */
bool
d3d12_cmd_list_track_query_heap(D3D12DDI_HCOMMANDLIST hCommandList,
                                const char *entry,
                                struct d3d12_query_heap *heap);

struct d3d12_resource;

/* 记下列表写到的保留资源（层级 2 的零页清零用，d3d12_reserved.h 的
 * d3d12_reserved_zero_pages_clear）。不要求渲染目标、深度模板或无序访问标志的写
 * 入口（缓冲拷贝、整资源拷贝、纹理区域拷贝、解析、块拷贝的写入方与查询解析的目的
 * 缓冲）在参数核对通过、录进命令缓冲之前调用；经描述符写的入口不调，那类资源按
 * 标志选中。resource 不是保留资源、设备层级低于 2 或列表没有建出时不记、回真；同
 * 一份资源在一次录制里只记一次。记下的资源经可提交对象的 reserved_writes 交给提交
 * 入口，复位时清空。
 *
 * 主机内存不足时写一行原因，列表进入出错态并经 pfnSetCommandListErrorCb 报
 * E_OUTOFMEMORY，回假：调用方不再录这条命令、直接返回（关闭之后提交整批拒绝）。 */
bool
d3d12_cmd_list_track_reserved_write(D3D12DDI_HCOMMANDLIST hCommandList,
                                    const char *entry,
                                    const struct d3d12_resource *resource);

struct d3d12_cmd_query_tables;

/* 取得列表上的流输出状态（d3d12_cmd_so.h）：四个捕获窗口槽的绑定、变换反馈是否
 * 活动与活动时的计数缓冲。这份状态只有用到流输出的列表才有，第一次用时由
 * d3d12_cmd_list_so_state_allocate 在堆上建出；还没有建出时回空，out_list 一并交
 * 回列表对象（列表没有建出时也写空）。不写日志、不分配。状态的内容由流输出一侧
 * （d3d12_cmd_so.c）增删，复位清空、销毁时释放。 */
struct d3d12_cmd_so_state *
d3d12_cmd_list_so_state_rw(D3D12DDI_HCOMMANDLIST hCommandList,
                           struct d3d12_cmd_list **out_list);

/* 取列表上的流输出状态，还没有建出时在堆上建一份（全零：四个槽未绑定、变换反馈
 * 未活动）。列表没有建出或主机内存不足时回空（原因由调用方按自己的入口名写出，
 * 分配失败按后端失败处理）。 */
struct d3d12_cmd_so_state *
d3d12_cmd_list_so_state_allocate(D3D12DDI_HCOMMANDLIST hCommandList);

/* 取得列表上的遮挡查询两张表（d3d12_cmd_query.h）：活动查询与待汇集的段，
 * 另含汇集的表用的一块宿主机内存。out_list 非空时一并交回列表对象本身（"通道
 * 已开"钩子取命令池要用；调用方不需要时传 NULL）。列表没有建出时回空，out_list
 * 写空；不写日志，原因行由调用方按自己的入口名写出。表的内容由查询一侧
 * （d3d12_cmd_query.c）增删，复位只清个数、销毁时释放。 */
struct d3d12_cmd_query_tables *
d3d12_cmd_list_query_tables(D3D12DDI_HCOMMANDLIST hCommandList,
                            struct d3d12_cmd_list **out_list);

/* ---- 派发一族的录制入口与列表内容的访问器（D12-CMD-DISP） ------------------ */

/* 派发的录制入口：按转换表核对录制态（与 d3d12_cmd_list_recording_target 同一
 * 规则与日志写法），交出列表对象本身（非空）与设备、当前命令缓冲。派发要读
 * 列表里存下的管线状态、经 d3d12_root_apply_compute 上传两份根参数状态（要写
 * 它们），并在后端失败时经 d3d12_cmd_list_backend_failed 进入出错态；这些都
 * 指向列表对象，返回 NULL 时调用方不再往下走。回真之前结束开着的渲染通道（与
 * d3d12_cmd_list_recording_target 同一规则），结束失败返回 NULL。 */
struct d3d12_cmd_list *
d3d12_cmd_list_dispatch_target(D3D12DDI_HCOMMANDLIST hCommandList,
                               const char *entry, struct d3d12_device **out_dev,
                               void **out_cmdbuf);

/* 列表当前设置的管线状态（pfnSetPipelineState 或 pfnSetPipelineState1 存下的
 * 句柄，后设者替换前者，可能为空）。只读。是不是建成的计算管线状态由调用方经
 * d3d12_pipeline.h 的只读查询核对；是不是建成的图形管线状态由绘制一侧经
 * d3d12_pipeline_gfx.h 的只读查询核对。 */
const void *
d3d12_cmd_list_pipeline(const struct d3d12_cmd_list *list);

/* pfnSetPipelineState1 存下的光追状态对象：写进与上面同一个槽位，并把来源记为
 * 光追。pfnSetPipelineState 存句柄时把来源改回计算或图形，因此两个入口后设者
 * 替换前者（规范规定两者共用"当前管线状态"）。 */
void
d3d12_cmd_list_set_raytracing_pipeline_state(struct d3d12_cmd_list *list,
                                            const void *state_object);

/* 当前管线状态来自 pfnSetPipelineState1 时交出那个状态对象，否则回空（没有设
 * 管线状态，或设的是计算、图形管线状态）。pfnDispatchRays 据此拒绝。 */
const void *
d3d12_cmd_list_raytracing_pipeline(const struct d3d12_cmd_list *list);

/* 当前命令缓冲里绑着的后端光追管线与设过的栈大小（光追派发的重绑记账）：绑管线
 * 一项成功之后记下管线，设栈大小一项成功之后记下字节数；复位取用新命令缓冲时
 * 两者清空（新命令缓冲里没有绑定与栈大小）。管线的空指针表示还没有绑过；栈大小
 * 的 0 表示还没有设过。 */
void *
d3d12_cmd_list_rt_bound(const struct d3d12_cmd_list *list);

uint32_t
d3d12_cmd_list_rt_stack(const struct d3d12_cmd_list *list);

void
d3d12_cmd_list_rt_bound_set(struct d3d12_cmd_list *list, void *pipeline);

void
d3d12_cmd_list_rt_stack_set(struct d3d12_cmd_list *list, uint32_t stack_size);

/* 绘制一侧的解析：两类绘制经它按转换表核对录制态并取设备与当前命令缓冲，交出
 * 列表对象本身（非空）。与 d3d12_cmd_list_dispatch_target 同一规则与日志写法，
 * 但不结束开着的渲染通道：绘制落在通道里。回假（出错态、
 * 已建与已关闭、没有建出）时调用方不再往下走。 */
struct d3d12_cmd_list *
d3d12_cmd_list_draw_target(D3D12DDI_HCOMMANDLIST hCommandList,
                           const char *entry, struct d3d12_device **out_dev,
                           void **out_cmdbuf);

/* 已交给当前命令缓冲的图形管线状态（绘制的重交记账）：绘制一侧
 * 把管线状态的编译结果与状态摘要交进当前命令缓冲成功之后记下管线状态与视图
 * 实例化的变体下标；复位取用新命令缓冲时清空（新命令缓冲里没有绑定与状态），
 * 下一次绘制重新交。两者任一与这次绘制要交的不同都重交。单视图的管线状态
 * 变体下标恒为 0。 */
const void *
d3d12_cmd_list_gfx_bound(const struct d3d12_cmd_list *list);

unsigned
d3d12_cmd_list_gfx_variant(const struct d3d12_cmd_list *list);

void
d3d12_cmd_list_gfx_bound_set(struct d3d12_cmd_list *list,
                             const void *pipeline, unsigned variant);

/* 各绑定点的根参数状态的可写指针：d3d12_root_apply_compute、
 * d3d12_root_apply_graphics 与作废入口要写它们。没有建出时回空；只读的三份
 * 在下面供单测核对。 */
struct d3d12_root_heaps *
d3d12_cmd_list_root_heaps_rw(struct d3d12_cmd_list *list);

struct d3d12_root_state *
d3d12_cmd_list_root_state_rw(struct d3d12_cmd_list *list);

struct d3d12_root_state *
d3d12_cmd_list_gfx_root_state_rw(struct d3d12_cmd_list *list);

/* 当前命令缓冲里绑着的计算着色器所属的管线状态（重绑的记账，派发一族共用）：派发把编译结果绑定成功之后记下管线状态；复位取用新命令
 * 缓冲时清空（新命令缓冲里没有绑定）；内部计算着色器的派发助手绑了内部
 * 着色器之后清空，下一次派发重新绑应用的着色器。 */
const void *
d3d12_cmd_list_compute_bound(const struct d3d12_cmd_list *list);

void
d3d12_cmd_list_compute_bound_set(struct d3d12_cmd_list *list,
                                 const void *pipeline);

/* 列表当前的命令池：只在录制期间非空（复位成功时从录制器当时的目标池取得，
 * 关闭结束命令缓冲之后清空，池销毁时由池一方清空）。间接执行经它从池的临时
 * 缓冲分配按计数改写后的参数（d3d12_cmd_pool.h 的 d3d12_cmd_pool_scratch）。
 * 只读。 */
struct d3d12_cmd_pool *
d3d12_cmd_list_pool(const struct d3d12_cmd_list *list);

/* 一张列表本次录制的标记数据（提交一侧用，模块文档
 * integration/etw-markers/）：建列表时的运行时命令列表句柄、第一个标记的高
 * 32 位、已记下的标记个数、各项低 32 位的数组、历史缓冲的分配句柄与映射指针，
 * 以及"本次录制是否带历史缓冲"。lows 在列表对象里，只有 count 项有效；映射
 * 指针是历史缓冲整块的 CPU 映射，提交前写 16 字节的头（d3d12_marker_header）。
 * 没有建出时回假；列表没有进入过带标记的录制时 out 全零、history 为假。 */
struct d3d12_cmd_list_marker_view {
   D3D12DDI_HRTCOMMANDLIST h_rt_command_list;
   UINT32 high;             /* 第一个记下标记的高 32 位；没有标记时为 0 */
   UINT32 count;            /* 已记下的标记个数 */
   const UINT32 *lows;      /* count 项标记低 32 位；没有标记时为 NULL */
   D3DKMT_HANDLE allocation; /* 历史缓冲的核心层分配句柄 */
   const void *map;         /* 历史缓冲的 CPU 映射 */
   bool history;            /* 本次录制带历史缓冲 */
};

bool
d3d12_cmd_list_marker_view(const struct d3d12_cmd_list *list,
                           struct d3d12_cmd_list_marker_view *out);

/* 列表建立时收下的 QueueFlags 原值（D3D12DDIARG_CREATE_COMMAND_LIST_0040）。
 * 屏障按它定列表所属队列的着色器阶段（d3d12_barrier_rules.h）。没有建出时
 * 返回 0。 */
D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_cmd_list_queue_flags(const struct d3d12_cmd_list *list);

/* 命令池销毁时，池一方对登记为"正在录制"的列表调用（d3d12_cmd_pool_destroy）。
 * 列表丢掉池与当前命令缓冲的指针（命令缓冲随池一并收回）、渲染通道视为已关；
 * 录制态的列表进入出错态，不经 pfnSetCommandListErrorCb 上报（应用违反了分配器
 * 的生命周期，vkd3d-proton 在同一处只清指针、不报错
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:2635-2642]），写一行原因。
 * 此后的录制入口按出错态忽略，关闭不再结束命令缓冲，销毁不再读池对象，复位从
 * 录制器当时的目标池重新取用。list 没有建出时写一行原因，什么也不改。 */
void
d3d12_cmd_list_pool_destroyed(struct d3d12_cmd_list *list,
                              const struct d3d12_cmd_pool *pool);

/* ---- 查询（只读，供单测使用） ---------------------------------------------- */

/* 列表对象是否已经建出（成功返回过 S_OK）。空指针返回 false。 */
bool
d3d12_cmd_list_is_created(const struct d3d12_cmd_list *list);

/* 列表的当前状态（d3d12_cmd_rules.h 的四态）。没有建出时返回 0。 */
enum d3d12_cmd_list_state
d3d12_cmd_list_state(const struct d3d12_cmd_list *list);

/* 对象内嵌的堆状态与计算、图形各一份根参数状态（d3d12_cmd_root.h）。只读，
 * 供单测核对十六项根参数入口把参数交到了各自绑定点的状态、复位把三份清零。
 * 没有建出时回空。 */
const struct d3d12_root_heaps *
d3d12_cmd_list_root_heaps(const struct d3d12_cmd_list *list);

const struct d3d12_root_state *
d3d12_cmd_list_root_state(const struct d3d12_cmd_list *list);

const struct d3d12_root_state *
d3d12_cmd_list_gfx_root_state(const struct d3d12_cmd_list *list);

/* 这张列表是不是 Bundle（建立时收下的 Type 为
 * D3D12DDI_COMMAND_LIST_TYPE_BUNDLE）。空指针返回 false。 */
bool
d3d12_cmd_list_is_bundle(const struct d3d12_cmd_list *list);

/* Bundle 列表的命令包对象（d3d12_cmd_bundle.h）：录制入口向它追加命令包，重放
 * 遍历它。不是 Bundle、或没有建出时回空。 */
struct d3d12_cmd_bundle *
d3d12_cmd_list_bundle_rw(struct d3d12_cmd_list *list);

/* ---- 视频处理硬件段（d3d12_vp_hw.c 调用） ---------------------------------- */

/* 在列表上开启一段视频处理硬件段：从池 CPU 内存区分配段记录（含拷贝变长载荷）
 * 并扩容主线/段数组，结束当前主线命令缓冲、取一个后备命令缓冲设为当前并经
 * out_cmdbuf 交回；每次切换命令缓冲清空按命令缓冲记的状态，查询堆与列表级状态
 * 保留，失败按后端失败处理。 */
HRESULT
d3d12_cmd_list_vp_hw_seg_begin(D3D12DDI_HCOMMANDLIST hCommandList,
                               enum d3d12_vp_hw_kind kind, const void *proc,
                               const void *rec, size_t bytes,
                               void **out_cmdbuf);

/* 结束当前硬件段的后备命令缓冲，取一个新的主线命令缓冲挂回主线数组并设为当前。 */
HRESULT
d3d12_cmd_list_vp_hw_seg_end(D3D12DDI_HCOMMANDLIST hCommandList);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_LIST_H */
