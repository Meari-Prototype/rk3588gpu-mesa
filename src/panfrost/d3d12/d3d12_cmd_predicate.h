/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-QRY-PRED
 */

/*
 * 谓词（pfnSetPredication 与谓词区间）的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/queries-indirect/predication/）。
 *
 * pfnSetPredication（命令列表表下标 23，PFND3D12DDI_SET_PREDICATION）把应用缓冲
 * 里的一段 64 位值按操作解析成 32 位，解析结果留在命令池的临时缓冲里（0 表示其
 * 后的命令不执行）。解析在录制时录进命令缓冲，因此 GPU 执行到这条命令时取值，
 * 之后应用再改写原缓冲不影响已设的谓词（快照）。
 *
 * 两个区间函数给被预测的录制入口开与关谓词：入口取到录制目标、处理过 Bundle 与
 * 核完参数之后调 begin，入口自己的命令录完之后调 end。谓词的状态在命令列表对象
 * 里（struct d3d12_cmd_predicate，d3d12_cmd_list_state.h 的字段），直接、计算、复制三
 * 类列表都收；Bundle 随调用方的谓词，自己不设（Bundle 上的 SetPredication 由
 * 运行时丢弃，本驱动也写一行原因拒绝）。
 *
 * 谓词不开时区间函数不调后端，各入口录进命令缓冲的内容与没有谓词时逐条相同。
 */

#ifndef D3D12_CMD_PREDICATE_H
#define D3D12_CMD_PREDICATE_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_cmd_list;
struct d3d12_device;

/* 命令列表内嵌的谓词状态。
 *
 * active 为假表示列表没有谓词（直接列表开始时没有谓词）；为真时 buffer 与
 * offset 是命令池临时缓冲里那份 32 位解析结果（后端缓冲与其中的偏移），区间函
 * 数把它交给后端表的 cmd_set_predicate。复位与销毁时清空。 */
struct d3d12_cmd_predicate {
   bool active;
   void *buffer;
   uint64_t offset;
};

/* pfnSetPredication（下标 23）。hResource 为空是清除谓词：核录制态之后清掉列表
 * 的状态，不结束开着的渲染通道、不录命令，只在详细开关下写一行。
 *
 * hResource 非空是设谓词：先按录制入口的解析（d3d12_cmd_list_dispatch_target，
 * 与 recording_target 同一份规则）核录制态、结束开着的渲染通道并兑现待清，再逐
 * 项核对参数（资源是建出的缓冲且有后端缓冲、
 * AlignedBufferOffset 是 8 的倍数、偏移加 8 字节不回绕且不越过资源的 Width、
 * Operation 是 EQUAL_ZERO(0) 或 NOT_EQUAL_ZERO(1)）。任一项不合格写一行原因、
 * 忽略这一次调用，列表原来的谓词不变，不进入出错态。
 *
 * 参数合格时从命令池取 4 字节临时缓冲，经内部计算着色器 predicate_resolve 把
 * 资源起点的 GPU 地址加 AlignedBufferOffset 处的 64 位值按操作解析成 32 位，再
 * 录一条屏障（计算着色器写到条件渲染读），把这 4 字节记为列表的谓词。后端缺失
 * 与后端失败按录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一
 * 次）。设谓词第一次写一行关键行，之后只在详细开关下写。
 *
 * 复制列表上的内部计算派发由 PanVK 一侧的 D3D12 入口决定能否录制；录不进时写一
 * 行原因并按录制中的失败处理。 */
void APIENTRY
d3d12_cmd_list_set_predication(D3D12DDI_HCOMMANDLIST hCommandList,
                               D3D12DDI_HRESOURCE hResource,
                               UINT64 AlignedBufferOffset,
                               D3D12DDI_PREDICATION_OP Operation);

/* 谓词区间的开始：列表不是 Bundle 且已有谓词时，经后端表的 cmd_set_predicate 把
 * 那份 32 位解析结果设上，cover_meta 决定拷贝、清除与解析经的 meta 操作是否同样
 * 受控。回真表示已设上（调用方在结束处把回值交回 end）；列表没有谓词、是
 * Bundle 或后端失败时回假，后端失败已经按 d3d12_cmd_list_backend_failed 处理。
 * 没有谓词时不调后端。 */
bool
d3d12_cmd_predicate_begin(struct d3d12_cmd_list *list,
                          D3D12DDI_HCOMMANDLIST hCommandList,
                          struct d3d12_device *dev, void *cmdbuf,
                          bool cover_meta);

/* 谓词区间的结束：begun 为真时经后端表的 cmd_set_predicate 清掉谓词（空缓冲）；
 * 为假时什么也不做。后端失败按 d3d12_cmd_list_backend_failed 处理。 */
void
d3d12_cmd_predicate_end(D3D12DDI_HCOMMANDLIST hCommandList,
                        struct d3d12_device *dev, void *cmdbuf, bool begun);

/* 列表上有没有谓词（复位与销毁之后为假）。给录制入口决定是否走谓词那一支，不调
 * 后端。list 没有建出时回假。 */
bool
d3d12_cmd_predicate_active(const struct d3d12_cmd_list *list);

/* 命令列表内嵌的谓词状态（实现在 d3d12_cmd_list_state.c：对象字段对外不透明）。
 * 读写指针给设谓词与单测；只读指针对区间函数；清空给复位与销毁。list 没有建出
 * 时读写指针回空，清空什么也不做。 */
struct d3d12_cmd_predicate *
d3d12_cmd_list_predicate_rw(struct d3d12_cmd_list *list);

const struct d3d12_cmd_predicate *
d3d12_cmd_list_predicate(const struct d3d12_cmd_list *list);

void
d3d12_cmd_list_predicate_clear(struct d3d12_cmd_list *list);

/* ---- 单测的接口（驱动代码不调用） ------------------------------------------ */

/* 最近一次解析请求的推常量与解析结果的位置：src 是谓词值的地址，dst 是解析结果
 * 的 GPU 地址，invert 是 0 或 1；buffer 与 offset 是解析结果所在的后端缓冲与其中
 * 的偏移（区间交给后端的同一份）。没有解析过时回假。 */
struct d3d12_cmd_predicate_resolve {
   uint64_t src;
   uint64_t dst;
   uint32_t invert;
   void *buffer;
   uint64_t offset;
};

bool
d3d12_cmd_predicate_resolve_for_test(
   struct d3d12_cmd_predicate_resolve *out_resolve);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_PREDICATE_H */
