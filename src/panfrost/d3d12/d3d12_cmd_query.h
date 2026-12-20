/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-TSQ
 */

/*
 * 查询的命令列表表项与分段查询的通道钩子的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/commands/timestamp-queries/、
 * rk3588gpu-win/docs/d3d12/queries-indirect/occlusion/ 与 query-resolve/）。
 *
 * 本文件声明命令列表表的 pfnBeginQuery、pfnEndQuery（下标 20 与 21，_0003 版
 * 原型：QueryType 在下标之前）与 pfnResolveQueryData（下标 22）。三个入口都只在
 * 录制态起作用：经 d3d12_cmd_list_recording_target 或 draw_target 按转换表核对
 * 并取设备与当前命令缓冲，再经设备后端表的对应项录制（写时间戳经
 * cmd_write_timestamp 与 cmd_copy_query_results 写进堆的查询池再复制进堆的内联
 * 缓冲，开始与结束经 cmd_begin_query 与 cmd_end_query，解析经
 * cmd_copy_query_results、cmd_copy_buffer、cmd_fill_buffer 或内部计算着色器的
 * 派发）。堆按不透明指针经 d3d12_query_heap.h 的只读查询取后端池、查询个数与
 * 遮挡缓冲；目的缓冲经 d3d12_resource.h 的只读查询核对与取大小。录制中后端失败
 * 经 d3d12_cmd_list_backend_failed 进入出错态并报一次。
 *
 * 本文件实现时间戳、遮挡、二值遮挡、两种管线统计（D12_QUERY_DATA_PIPELINE_STATISTICS
 * 与 _STATISTICS1）与四种流输出统计（SO_STATISTICS_STREAM0～3）；视频解码统计归
 * 别的包，入口按"查询类型与堆不对应"写原因、忽略这一次调用。
 *
 * 分段查询（遮挡、二值遮挡与流输出统计）的堆背后没有 Vulkan 查询池
 * （d3d12_query_heap.h）：查询的结果按"段"录进命令池的虚拟查询池，列表上有两张
 * 表——活动查询（开着的查询，即还没 EndQuery 的查询）与待汇集的段。
 *
 * 后端在一个命令缓冲里同一时刻只有一个遮挡计数目标：PanVK 的
 * panvk_cmd_begin_occlusion_query 把命令缓冲状态里唯一的计数地址换成这一个查询，
 * panvk_cmd_end_occlusion_query 把它清成 MALI_OCCLUSION_MODE_DISABLED（[参考:
 * mesa src/panfrost/vulkan/csf/panvk_vX_cmd_query.c 的这两个函数]），Mali 的绘制
 * 描述里也只有一个遮挡计数地址；变换反馈查询同样每个流只有一个报告地址
 * （panvk_cmd_begin_xfb_query 写 cmd->state.gfx.xfb.query[stream]）。Vulkan 同样
 * 不允许同一命令缓冲里同类型的两个查询同时活动（VUID-vkCmdBeginQuery-queryPool-01922，
 * 带流号的查询为同一流号不得同时活动，VUID-vkCmdBeginQueryIndexedEXT-queryPool-04753
 * [参考: ext-src/vulkan-docs/chapters/queries.adoc:862-865、950-954]）。D3D12 允许
 * 同时开多个，因此开着的查询按"组"共用一段：遮挡与二值遮挡一组，四种流输出统计
 * 按流号各一组。每组任何时刻至多一段 Vulkan 查询在活动，由组里当时开着的全部查询
 * 共用。BeginQuery、EndQuery 与通道"将关"钩子只结束当前段并改集合，这一段对组里
 * 每个查询各记一项待汇集（同一池与槽、各自的堆与下标）；段只由每次绘制前调用的
 * 通道"已开"钩子开（组非空且没有在活动的段时开，多视图通道按视图掩码的位数取 N 个
 * 连续的槽，其余取一个），每一段里因此至少有一次绘制。理由：PanVK 的
 * panvk_cmd_end_occlusion_query 对段内没有绘制的查询走通道外的结束路径，那条路径
 * 在多视图通道里断言 view_mask 为 0，且只置首槽可用、其余槽在带 WAIT 的复制里
 * 等不到。一次查询从开到结束都没有被任何一段覆盖（全程在通道外，或通道里开了随即
 * 结束、中间没有绘制）时，EndQuery 在待汇集表里记一项零项（池为空）：汇集不复制，
 * 这个下标的个数为 0，query_gather 写 0，照样覆盖写这个下标。
 *
 * vkd3d-proton 的虚拟查询按"每个 D3D12 查询各自一段"开 Vulkan 查询（[参考:
 * ext-src/vkd3d-proton/libs/vkd3d/command.c:15261-15435]），依赖驱动容忍同类型
 * 查询同时活动；本驱动的后端不容忍，因此段由组共用。汇集一步照它：列表关闭与
 * 分段堆的解析之前把各段的结果复制出来、经内部计算着色器 query_gather 按目的
 * 下标与字段数求和写进堆的缓冲（[参考:
 * ext-src/vkd3d-proton/libs/vkd3d/command.c:15617-15740]）。
 *
 * 通道的"已开"钩子只挂在 d3d12_cmd_pass_open_for_binding 的两个回真出口；
 * 两处直接开的清除小通道（d3d12_cmd_rt.c 的 rt_clear_begin_pass 与
 * d3d12_cmd_pass.c 的 cmd_pass_pending_execute）不挂：清除小通道里没有经过
 * 深度模板测试的样本，遮挡计数不受影响。"将关"钩子
 * 挂在 d3d12_cmd_pass_end 调后端结束之前，两处直接开的小通道也经它结束，因此
 * 自然生效。
 */

#ifndef D3D12_CMD_QUERY_H
#define D3D12_CMD_QUERY_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;
struct d3d12_device;
struct d3d12_internal_query_gather_entry;
struct d3d12_query_heap;

/* ---- 列表上的两张表（分段查询） -------------------------------------------- */

/* 组的共用段的两态：
 *   - RESET：组里没有在活动的段（通道外，或组的集合刚变、新段尚未开始）；
 *   - STARTED：组的共用段已经开始（命令缓冲里录过 cmd_begin_query）。
 * 时间戳与管线统计的查询不在这两张表里。 */
enum d3d12_cmd_query_state {
   D3D12_CMD_QUERY_STATE_RESET = 0,
   D3D12_CMD_QUERY_STATE_STARTED,
};

/* 一条活动查询：堆、下标与开始时的查询类型（组与流号按它取），以及所在组的
 * 共用段。state、pool、slot 与 slot_count 描述组的共用段，组里每条活动查询存同一
 * 份（段只在组非空时存在，组的第一条即代表这一组；列表复位清掉活动查询的个数，
 * 段随之作废）。池是命令池建出的查询池（不透明指针，遮挡组与流输出统计组各用自己
 * 的一组池），slot 是段在池里的首槽，slot_count 是段占的连续槽数：多视图通道里是
 * 视图掩码的位数（Vulkan 从首槽起按视图写下标），其余是 1；段结束时占的槽都进
 * 待汇集表。covered 记这一次查询有没有被至少一段覆盖过（待汇集表里有它的项）：
 * 没有被覆盖过的查询，EndQuery 为它记一项零项。堆只用于按 (堆, 下标) 找表项
 * 与在读回时取堆的缓冲。 */
struct d3d12_cmd_query_active {
   struct d3d12_query_heap *heap;
   uint32_t index;
   D3D12DDI_QUERY_TYPE type;
   enum d3d12_cmd_query_state state;
   void *pool;
   uint32_t slot;
   uint32_t slot_count;
   bool covered;
};

/* 一个待汇集的段：一次查询录过的一段（池与槽）与它的目的下标。汇集的次序按
 * (堆, 下标) 排序，同一下标的各段求和后覆盖写进堆缓冲的该下标。pool 为空的是
 * 零项：这次查询没有被任何一段覆盖过，汇集不为它复制，只保证这个下标被写成 0。 */
struct d3d12_cmd_query_pending {
   struct d3d12_query_heap *heap;
   uint32_t index;
   void *pool;
   uint32_t slot;
};

/* 列表上的两张表与汇集用的一块宿主机内存：
 *   - active：活动查询，按 BeginQuery 的次序追加，EndQuery 与关闭时删去；
 *   - pending：待汇集的段，按段结束的次序追加（一段对组里每条查询各一项），
 *     汇集后清空；
 *   - gather_entries：最近一次汇集上传的表（d3d12_internal_shader.h 的
 *     struct d3d12_internal_query_gather_entry，一项 16 字节）。留在列表里只为
 *     复用这块内存：后端的 cmd_update_buffer 在录制时同步复制，表的内容在调用
 *     返回后即可失效。
 * 三块内存都按需堆分配：复位清个数不释放，销毁释放。命令列表对象在运行时给
 * 的固定大小私有内存里，两张表按需增长（每张表项分别 48 与 32 字节）；组的共用段存在活动查询的
 * 表项里，不另占列表对象的内存。 */
struct d3d12_cmd_query_tables {
   struct d3d12_cmd_query_active *active;
   uint32_t active_count;
   uint32_t active_capacity;
   struct d3d12_cmd_query_pending *pending;
   uint32_t pending_count;
   uint32_t pending_capacity;
   struct d3d12_internal_query_gather_entry *gather_entries;
   uint32_t gather_entry_capacity;
};

/* ---- 命令列表表的三个查询入口 ---------------------------------------------- */

/* pfnBeginQuery（下标 20，_0003 版原型）。时间戳查询没有开始阶段：QueryType 为
 * TIMESTAMP 时写一行原因、忽略；两类管线统计经后端表的 cmd_begin_query 在一个
 * 下标上录一次开始（precise 假、reset 真：在命令缓冲里先复位这一个下标，取的
 * 是堆自己的查询池；取用录制目标时结束打开着的通道）；分段查询（遮挡、二值遮挡
 * 与四种流输出统计）只收同类的堆，处理见文件头注释：类型与堆不对应、下标越界、
 * 该 (堆, 下标) 已经活动，各写一行原因、忽略；否则结束所在组的共用段、把这次查询
 * 加进组；不在这里开段，段由下一次绘制前的"通道已开"钩子开。流输出统计的组按
 * 流号（查询类型减 STREAM0）分，槽取自命令池的变换反馈查询池。堆为空或没有建出时写一行原因、跳过。 */
void APIENTRY
d3d12_cmd_list_begin_query(D3D12DDI_HCOMMANDLIST hCommandList,
                           D3D12DDI_HQUERYHEAP hQueryHeap,
                           D3D12DDI_QUERY_TYPE QueryType, UINT StartIndex);

/* pfnEndQuery（下标 21，_0003 版原型）。QueryType 为 TIMESTAMP 时按
 * d3d12_cmd_query_timestamp_end 录三步：cmd_write_timestamp（"先复位这一个查询再
 * 写时间戳"，阶段固定 ALL_COMMANDS，PanVK 一侧做）、cmd_copy_query_results（这一
 * 个下标复制进内联缓冲的第 EndIndex 项）、一道传输屏障；两类管线统计经 cmd_end_query 在一个下标上录一次结束（不复位）。
 * 两类都在取用录制目标时结束打开着的通道。EndIndex 越过堆的 Count 写一行原因、
 * 忽略。分段查询在本列表里找不到活动查询时写一行原因、忽略，否则结束所在组
 * （按开始时记下的类型）的共用段（组里每条查询各进一项待汇集）；这次查询没有被
 * 任何一段覆盖过时在待汇集表里记一项零项（池为空，汇集写 0）；随后把它移出组，
 * 不在这里开新段。 */
void APIENTRY
d3d12_cmd_list_end_query(D3D12DDI_HCOMMANDLIST hCommandList,
                         D3D12DDI_HQUERYHEAP hQueryHeap,
                         D3D12DDI_QUERY_TYPE QueryType, UINT EndIndex);

/* pfnResolveQueryData（下标 22）。收时间戳、遮挡、二值遮挡、四种流输出统计与两类
 * 管线统计；StartElement 起的 ElementCount 个结果按一项结果的字节数
 * （d3d12_query_rules.h 的 d3d12_query_result_size：时间戳与遮挡 8、流输出统计
 * 16、管线统计 88、管线统计 1 112）复制到目的缓冲的 DestinationOffset 处：
 *
 *   - 时间戳：按 d3d12_cmd_query_timestamp_resolve 经 cmd_copy_buffer 把堆的内联
 *     缓冲 [StartElement × 8, (StartElement + ElementCount) × 8) 复制进目的缓冲，
 *     随后一道传输读到传输写的屏障；没有结束过的下标因建堆清零而得 0。
 *   - 两类管线统计：经后端表的 cmd_copy_query_results（步长是一项结果的
 *     字节数）；管线统计 1 先把目的区间经 cmd_fill_buffer 填 0，屏障之后按 112
 *     字节的步长复制，每项只写前 88 字节，放大与网格着色器的三项留 0。
 *   - 遮挡与流输出统计：先 d3d12_cmd_query_gather 把本列表里尚未汇集的段按字段
 *     求和写进堆的缓冲，再经 cmd_copy_buffer 把堆缓冲的一段整段复制进目的缓冲
 *     （一项 8 或 16 字节）。
 *   - 二值遮挡：先汇集，再派发内部计算着色器 query_binary 把每项的非 0 归成 1，
 *     前后各一次屏障。
 *
 * StartElement 加 ElementCount 越过堆的 Count（按 64 位算）、目的不是建出的
 * 缓冲、DestinationOffset 不是 8 的倍数或 DestinationOffset 加"一项结果的字节
 * 数 × ElementCount"越过目的缓冲（按 64 位算）各写一行原因、跳过；ElementCount
 * 为 0 什么也不录。 */
void APIENTRY
d3d12_cmd_list_resolve_query_data(D3D12DDI_HCOMMANDLIST hCommandList,
                                  D3D12DDI_HQUERYHEAP hQueryHeap,
                                  D3D12DDI_QUERY_TYPE QueryType,
                                  UINT StartElement, UINT ElementCount,
                                  D3D12DDI_HRESOURCE hDrvDestinationBuffer,
                                  UINT64 DestinationOffset);

/* ---- 时间戳的结束与解析（3D 列表与视频列表共用） ---------------------------- */

/* 设备后端表有没有时间戳结束（resolve 为假：cmd_write_timestamp、
 * cmd_copy_query_results 与 cmd_barrier）或解析（resolve 为真：cmd_copy_buffer
 * 与 cmd_barrier）要用的各项。dev 或后端表为空回假。 */
bool
d3d12_cmd_query_timestamp_backend_ready(const struct d3d12_device *dev,
                                        bool resolve);

/* 录一次时间戳的结束：cmd_write_timestamp（堆的查询池、下标 index）→
 * cmd_copy_query_results（同一池、同一下标、1 项、步长 8，目的为堆的内联缓冲的
 * index × 8）→ cmd_barrier（传输写 → 传输读写），成功后在堆的"已结束"位图里记下
 * 这个下标。heap 是建出的时间戳堆，index 已由调用方核对在范围内，后端各项已由
 * d3d12_cmd_query_timestamp_backend_ready 核对。失败时回那一步的 HRESULT（堆没有
 * 查询池或内联缓冲时返回 E_FAIL），*out_step 写失败的那一步（英文短语，调用方写进
 * 原因行），之后的步骤不录。不写日志。 */
HRESULT
d3d12_cmd_query_timestamp_end(struct d3d12_device *dev, void *cmdbuf,
                              struct d3d12_query_heap *heap, uint32_t index,
                              const char **out_step);

/* 录一次时间戳的解析：cmd_copy_buffer（源是堆的内联缓冲的 start × 8 起
 * count × 8 字节，目的是 dst_buffer 的 dst_offset，含资源的放置偏移）→
 * cmd_barrier（传输读 → 传输写）。区间、目的与后端各项已由调用方核对。区间里有
 * 本进程从没有录过结束的下标时写一行原因（同一原因只写第一次；entry 与 list 只
 * 用于这一行），仍然录制。失败时回那一步的 HRESULT，*out_step 写失败的那一步。 */
HRESULT
d3d12_cmd_query_timestamp_resolve(struct d3d12_device *dev, void *cmdbuf,
                                  const struct d3d12_query_heap *heap,
                                  uint32_t start, uint32_t count,
                                  void *dst_buffer, uint64_t dst_offset,
                                  const char *entry, const void *list,
                                  const char **out_step);

/* ---- 二值遮挡解析的推常量 ---------------------------------------------- */

struct d3d12_internal_query_binary_push;

/* 二值遮挡解析的推常量块（d3d12_internal_shader.h 的
 * d3d12_internal_query_binary_push）：src 是遮挡堆缓冲里首个要解析的项的 GPU
 * 地址（堆地址加 8 × start），dst 是目的缓冲里首个写出的项的 GPU 地址（资源
 * 的 GPU 地址加 dest_offset），count 是解析的项数。8 × start 按 64 位算，不会
 * 回绕；区间是否越过堆与目的缓冲由调用方核对。纯函数：不读列表、不写日志。 */
void
d3d12_cmd_query_binary_push(uint64_t heap_address, uint64_t dest_address,
                            uint64_t dest_offset, uint32_t start,
                            uint32_t count,
                            struct d3d12_internal_query_binary_push *out_push);

/* ---- 渲染通道的两个钩子（d3d12_cmd_pass.c 调用） --------------------------- */

/* "通道已开"：通道开成之后调用；绘制一侧每次绘制前的开通道请求（绑定相同、通道
 * 已经开着时同样）都调用，段只在这里开。对每个非空的组，共用段没有开始时从命令池
 * 取槽（槽数按通道的视图掩码）并开始；已经开始的不动。没有活动查询时什么也不录。失败按后端失败处理（进入出错态并报
 * 一次）并回假，调用方按开通道失败处理。 */
bool
d3d12_cmd_query_pass_open(D3D12DDI_HCOMMANDLIST hCommandList,
                          struct d3d12_device *dev, void *cmdbuf);

/* "通道将关"：通道结束之前调用。每组已经开始的共用段结束，组里每条查询各进一项
 * 待汇集；其余不动。没有活动查询时什么也不录。失败按后端失败处理并回假，通道保持
 * 开着。 */
bool
d3d12_cmd_query_pass_close(D3D12DDI_HCOMMANDLIST hCommandList,
                           struct d3d12_device *dev, void *cmdbuf);

/* 关闭列表时收尾（d3d12_cmd_list_close 在兑现待清之后、全局屏障之前调用）：
 * 各组的共用段结束，还活动（没有 EndQuery）的查询按 EndQuery 的规则结束并写一行原因
 * （"query ... was not ended before close"），随后汇集。list、dev 与 cmdbuf 是
 * 关闭一方记下的列表对象、设备与当前命令缓冲。失败按后端失败处理并回假。 */
bool
d3d12_cmd_query_close(D3D12DDI_HCOMMANDLIST hCommandList,
                      struct d3d12_cmd_list *list, struct d3d12_device *dev,
                      void *cmdbuf, const char *entry);

/* 把待汇集的段汇集进各分段堆的缓冲（列表关闭时与分段堆的解析之前调用，见本文件
 * 文件头注释）。待汇集表为空时什么也不做。步骤：按 (堆, 下标) 排序 → 每段经
 * cmd_copy_query_results 按该堆一项结果的字节数（遮挡 8、流输出统计 16）复制进
 * 命令池临时缓冲的一段（同一池连续的槽合成一次）→ 经 cmd_update_buffer 上传汇集
 * 表 → 屏障（传输写 → 计算读）→ 按堆各派发一次 query_gather（推常量的 field_count
 * 取该堆的字段数）→ 屏障（计算写 → 传输读写与计算读写）→ 清空待汇集表。失败按
 * 后端失败处理并回假。 */
bool
d3d12_cmd_query_gather(D3D12DDI_HCOMMANDLIST hCommandList,
                       struct d3d12_cmd_list *list, struct d3d12_device *dev,
                       void *cmdbuf, const char *entry);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_QUERY_H */
