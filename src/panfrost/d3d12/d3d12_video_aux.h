/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VID-D12V-AUX
 */

/*
 * 视频列表的辅助命令（模块文档 rk3588gpu-win/docs/video/d3d12-video/aux-commands/）。
 *
 * 解码与编码两张命令列表表的 pfnWriteBufferImmediate、pfnBeginQuery、pfnEndQuery、
 * pfnResolveQueryData 与 pfnSetPredication 共用本文件的五个入口。处理列表的这五
 * 项不经本文件：它背后是 3D 列表对象，表里直接装 3D 列表表的同名实现。
 *
 * 本单元做完立即写入与时间戳的结束查询：两者的效果都录进伴随段的 PanVK 命令缓冲
 * （节点 0 的伴随队列，d3d12_video_list_companion_cmdbuf），执行时由这段伴随段
 * 提交，因此写入与时间戳落在主上下文此前的工作完成之后、之后排的工作之前。解码
 * 列表的视频解码统计结束查询进延后段：工作线程等这一帧的作业、取内核判定、把
 * 32 字节写进统计堆的那一项。开始查询、汇集查询数据与设谓词三项见下面的各入口：
 * 汇集查询数据录进伴随段，设谓词记下列表上的谓词状态并把 8 字节的谓词值快照进
 * 命令池临时缓冲的一格。
 *
 * 两个入口各追加一条记录（d3d12_video_cmd.h 的种类），载荷见下面两个结构；追加
 * 在伴随段记录之后。执行器表里对应的两行按载荷写详细行：写入与时间戳已经录在
 * 伴随段的命令缓冲里，那一行不再提命令。
 *
 * 谓词的三处使用（本文件提供，供解码与编码两个包的执行一侧调用）：
 *   - 工作线程按快照判定跳过与否（d3d12_video_aux_predicate_skip）：把 8 字节
 *     快照用内部着色器 video_copy_words 拷进本段的暂存格、CPU 读回，按操作判；
 *   - 受谓词管的缓冲拷贝（编码的元数据、POC 类型 2 的片与解析的可读元数据）由
 *     工作线程在判定之后用同一个着色器做（d3d12_video_aux_copy_words_dispatch），
 *     不在伴随段里；
 *   - 推常量与组数：一个 32 位字一组，组数等于字数（d3d12_video_aux_copy_words）。
 */

#ifndef D3D12_VIDEO_AUX_H
#define D3D12_VIDEO_AUX_H

#include "d3d12_adapter.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_video_exec;
struct d3d12_video_worker;
struct d3d12_device;

/* ---- 解码与编码列表的五个入口 ---------------------------------------------- */

/* pfnWriteBufferImmediate。一次写 4 字节：目的只有 GPU 地址，经设备查找表找
 * 所在缓冲与偏移；MARKER_OUT 在写下这一项之前先录一条全局屏障；pModes 为空按
 * DEFAULT。模式取表外值、地址不是 4 字节对齐、地址不在任何建出的缓冲里、4 字节
 * 越过缓冲末尾时，写一行原因并跳过这一项，其余各项照录，列表不进入出错态。
 * Count 为 0 时只写详细行。后端缺失与后端失败按录制中的失败处理。 */
void APIENTRY
d3d12_video_aux_write_buffer_immediate(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *pParams,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *pModes);

/* pfnBeginQuery。本单元没有可开始的查询：时间戳按规范的规则在结束处写，没有
 * 开始阶段；其余类型本单元还不接受。两类都写一行原因并忽略这一次调用。 */
void APIENTRY
d3d12_video_aux_begin_query(D3D12DDI_HCOMMANDLIST hCommandList,
                            D3D12DDI_HQUERYHEAP hQueryHeap,
                            D3D12DDI_QUERY_TYPE QueryType, UINT Index);

/* pfnEndQuery。时间戳：核对堆建出、堆的类型收时间戳查询、下标在范围内，再经后端
 * 表的 cmd_write_timestamp 在伴随段上写节点 0 的时间基。视频解码统计：只收解码
 * 列表，核对堆类型、下标之后记下本列表上这条结束查询之前最近的一条 DecodeFrame
 * 记录，追加一条延后段的记录（执行时的工作见 d3d12_video_aux_exec_end_query）；
 * 之前没有 DecodeFrame 时这一项写全 0 并写一行原因。堆句柄为空、堆没建出、堆的
 * 类型不收这种查询、下标越界、查询类型不在两者之内时写一行原因并忽略。后端缺失
 * 与后端失败按录制中的失败处理。 */
void APIENTRY
d3d12_video_aux_end_query(D3D12DDI_HCOMMANDLIST hCommandList,
                          D3D12DDI_HQUERYHEAP hQueryHeap,
                          D3D12DDI_QUERY_TYPE QueryType, UINT EndIndex);

/* pfnResolveQueryData。视频列表只汇集时间戳与视频解码统计两种：核对堆、堆类型
 * 与区间后录结果复制，目的须是建出的缓冲且偏移按 8 字节对齐；参数不合法写一行
 * 原因、忽略这一次调用，不进入出错态。 */
void APIENTRY
d3d12_video_aux_resolve_query_data(D3D12DDI_HCOMMANDLIST hCommandList,
                                   D3D12DDI_HQUERYHEAP hQueryHeap,
                                   D3D12DDI_QUERY_TYPE QueryType,
                                   UINT StartElement, UINT ElementCount,
                                   D3D12DDI_HRESOURCE hDrvDestinationBuffer,
                                   UINT64 DestinationOffset);

/* pfnSetPredication（解码与编码两张表）。视频单元没有命令处理器，谓词的做法与
 * 3D 列表不同：
 *   - 资源为空是清除谓词：清掉列表上的谓词状态，不录命令；
 *   - 资源非空是设谓词：核对资源是建出的缓冲且有后端缓冲、偏移按 8 字节对齐、
 *     偏移加 8 字节不越过资源的 Width、操作是 EQUAL_ZERO(0) 或 NOT_EQUAL_ZERO(1)。
 *     参数不合法时写一行原因、忽略这一次调用，列表原来的谓词不变；
 *   - 参数合格时从列表的池的临时缓冲取一格 8 字节、录一段伴随段把应用缓冲里那
 *     8 字节拷进这一格（执行到这一小段时取值，此后应用改写原缓冲不影响已设的
 *     谓词），追加一条 SET_PREDICATION 记录，并把这一格的 GPU 地址与操作记进
 *     列表：此后录的工作命令带这一份快照。
 * 处理列表的 SetPredication 装 3D 列表的实现，不经本入口。后端缺失与后端失败按
 * 录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一次）。 */

/* 一个谓词快照：列表上有谓词时录下的工作命令带这一份。active 为 0 表示这一条
 * 不受谓词管；active 非 0 时 op 是 D3D12DDI_PREDICATION_OP 的原值，value_va 是
 * 快照格（8 字节的 64 位谓词值）的 GPU 地址。快照格由 SetPredication 自己那一
 * 小段伴随段拷入，值到清除谓词之前一直有效。 */
struct d3d12_video_predicate_snapshot {
   uint32_t active;
   uint32_t op;
   uint64_t value_va;
};

void APIENTRY
d3d12_video_aux_set_predication(D3D12DDI_HCOMMANDLIST hCommandList,
                                D3D12DDI_HRESOURCE hResource,
                                UINT64 AlignedBufferOffset,
                                D3D12DDI_PREDICATION_OP Operation);

/* ---- 执行器表的两行 -------------------------------------------------------- */

/* 立即写入一条记录的载荷：count 是录下的项数，之后紧跟 count 项，按录制时的
 * 次序。dst 是目的 GPU 地址，value 是写入的四字节值，mode 是这一项的模式。 */
struct d3d12_video_aux_wbi_item {
   uint64_t dst;
   uint32_t value;
   uint32_t mode;
};

struct d3d12_video_aux_wbi_cmd {
   uint32_t count;
   uint32_t reserved;
   struct d3d12_video_aux_wbi_item items[];
};

/* 结束查询一条记录的载荷：堆对象、堆的后端查询池（写统计与汇集结果时按它传回
 * 后端表）、本列表上这条结束查询之前最近一条 DecodeFrame 记录的载荷（视频解码
 * 统计用；时间戳为 NULL）、下标与查询类型。 */
struct d3d12_video_aux_query_cmd {
   void *heap;
   void *pool;
   const void *decode_record;
   uint32_t index;
   uint32_t query_type;
};

/* 执行器表 WRITE_BUFFER_IMMEDIATE 的一行：载荷是 struct d3d12_video_aux_wbi_cmd。
 * 按载荷写一行详细行（每一项的目的、值与模式），不另提命令：写入已经录在它前面
 * 的伴随段命令缓冲里。载荷为空或项数为 0 的记录返回 E_INVALIDARG。 */
HRESULT
d3d12_video_aux_exec_write_buffer_immediate(struct d3d12_video_exec *ex,
                                            const void *payload);

/* 执行器表 END_QUERY 的一行：载荷是 struct d3d12_video_aux_query_cmd。时间戳写
 * 一行详细行（堆与下标）并成功返回，写入同样已在伴随段里；视频解码统计交一段
 * 延后段（工作线程读这一帧的结果、写统计堆的那一项）；其余类型返回 E_NOTIMPL 并
 * 写一行种类与查询类型（执行器据此停在一条并把设备置为已移除）。载荷为空回
 * E_INVALIDARG。 */
HRESULT
d3d12_video_aux_exec_end_query(struct d3d12_video_exec *ex,
                               const void *payload);

/* 执行器表 RESOLVE_QUERY_DATA 的一行（d3d12_video_aux.c 解析一节的执行一侧）。载荷
 * 的形状只在录制与执行两处使用（都在 d3d12_video_aux.c），结构不对外声明，这里按
 * const void * 收。汇集的复制已经录在它前面的伴随段命令缓冲里，执行时只写一行详细
 * 行并成功返回；载荷为空返回 E_INVALIDARG。 */
HRESULT
d3d12_video_aux_exec_resolve_query_data(struct d3d12_video_exec *ex,
                                        const void *payload);

/* ---- 设谓词的记录与工作线程一侧的三处使用 -------------------------------- */

/* SET_PREDICATION 一条记录的载荷：应用谓词值的 GPU 地址、快照格的 GPU 地址与
 * 操作。拷贝已经录在它前面的伴随段命令缓冲里（应用缓冲的那 8 字节 → 快照格），
 * 执行时不再提命令，只写一行详细行。 */
struct d3d12_video_aux_predicate_cmd {
   uint64_t value_va;
   uint64_t slot_va;
   uint32_t op;
   uint32_t pad;
};

/* 执行器表 SET_PREDICATION 的一行：载荷是 struct d3d12_video_aux_predicate_cmd。
 * 写一行详细行并成功返回：快照已经录在伴随段里。载荷为空返回 E_INVALIDARG。 */
HRESULT
d3d12_video_aux_exec_set_predication(struct d3d12_video_exec *ex,
                                     const void *payload);

/* 拷 bytes 字节所需的 32 位字数：向上取整到 4 的倍数（0 字节返回 0）。 */
uint32_t
d3d12_video_aux_copy_words(uint64_t bytes);

/* 在打开的命令缓冲上派发 video_copy_words，把 src 起的整字拷到 dst：一个调用
 * 拷一个字，组数取 (字数,1,1)。源与目的须按 4 字节对齐、地址不为 0；bytes 为 0
 * 时只写一行详细行、不派发。失败写一行原因并返回后端交回的 HRESULT（参数本身不
 * 合法时返回 E_INVALIDARG）。给工作线程的 W 专用队列与编码的受管拷贝用。
 *
 * 整字拷写不了末尾的 1～3 字节：bytes 要按 4 向下取整后传进来（或传 4 的倍数），
 * 否则末字会写到 bytes 之后。目的缓冲的余量放不下进位后的末字时，调用方不要把
 * 这一趟缩短了事：应用读到的会是截断的片。把这一帧按拷贝失败处理（元数据写错误
 * 位，见 d3d12_video_enc_exec.c 的 enc_exec_copy_out）。 */
HRESULT
d3d12_video_aux_copy_words_dispatch(struct d3d12_device *dev, void *cmdbuf,
                                     uint64_t src, uint64_t dst, uint64_t bytes,
                                     const char *what);

/* 工作线程上的谓词判定：快照不 active 时返回 0（不跳过）。active 时取本段的暂存
 * 格，经 W 专用队列把快照格里的 8 字节用 video_copy_words 拷进暂存格、CPU 读回，
 * 按操作判：EQUAL_ZERO 且值为 0、或 NOT_EQUAL_ZERO 且值非 0 时返回 1（跳过）。
 * 任一后端步骤失败时写一行原因并返回 0：谓词读不到时不猜，按"没有谓词"执行这一
 * 条。dev 是这条队列的设备（W 专用队列上的命令要后端表），what 是调用方那一条
 * 的名字（"decode frame" 等），只进日志。 */
int
d3d12_video_aux_predicate_skip(struct d3d12_video_worker *w,
                               struct d3d12_device *dev,
                               const struct d3d12_video_predicate_snapshot *snap,
                               const char *what);

/* ---- 只供单测 -------------------------------------------------------------- */

struct rkgpu_video_dec_result;   /* 主仓库契约头里的解码结果（56 字节） */

/* 接下来的 count 项内核解码结果读取按次序各交回 result[0..count-1]（返回 0 = 内核
 * 给了这一项；Found 为 0 也按内核的回答处理），取完之后恢复读内核；result 为空
 * 或 count 为 0 时清零。用例按 0xE0B 出参的格式与开发板实测读数构造每一项。 */
void
d3d12_video_aux_set_test_dec_result(const struct rkgpu_video_dec_result *result,
                                    unsigned count);

/* 接下来的 count 次谓词判定按次序各把 values[0..count-1] 直接写进本段的暂存格，
 * 代替"GPU 把快照格拷进来"那一步：假后端的缓冲拷贝不搬字节，用例因此这样给出这
 * 一次的 64 位谓词值；values 为空或 count 为 0 时恢复由 GPU 拷入。拷贝的录制与
 * 提交仍然做，判定的操作数逻辑不变。 */
void
d3d12_video_aux_set_test_predicate_value(const uint64_t *values, unsigned count);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_AUX_H */
