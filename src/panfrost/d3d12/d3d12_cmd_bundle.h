/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Bundle 命令列表的命令包（模块文档 rk3588gpu-win/docs/d3d12/draw/bundles/）。
 *
 * Bundle 列表不建 PanVK 命令缓冲：录制时把每次允许的调用的参数复制成一个命令
 * 包，存在列表自己的 CPU 内存里；关闭之后由直接列表的 ExecuteBundle 按次序重
 * 放，重放调与直接列表相同的内部函数。本文件声明命令包的类型表、各类型的参数
 * 布局、各录制入口的落点（录制函数）、重放入口、Bundle 的状态与块链的接口；实
 * 现在 d3d12_cmd_bundle.c。
 *
 * 命令包按块分配：块 256 KiB、每个包按 8 字节对齐，照 vkd3d-proton 的
 * VKD3D_BUNDLE_CHUNK_SIZE 与 VKD3D_BUNDLE_COMMAND_ALIGNMENT
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/vkd3d_private.h:3620-3621]。一次录制常
 * 有上千个包，按块增长使追加的代价与包数无关；块的内存跨复位复用、销毁时一次
 * 释放。包不跨块：剩下的空间放不下时用下一块，块都放不下时新建一块，比一块大
 * 的包单独占一块。
 *
 * 命令包只存参数的副本（根常量数组、顶点缓冲视图数组在追加之前复制），不存指
 * 向调用方内存的指针：Bundle 关闭之后、重放之前应用可以改自己的数组。
 *
 * 状态由命令列表一方在建立、复位、关闭、销毁四处驱动（d3d12_cmd_list.c），状
 * 态门与直接列表相同：复位进入录制中，关闭进入已关闭（出错之后关闭也是已关
 * 闭，之后仍然复位），录制中出错进入出错。
 *
 * 文档：D12-DRAW-BNDL
 */

#ifndef D3D12_CMD_BUNDLE_H
#define D3D12_CMD_BUNDLE_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 录制入口所在的列表对象（d3d12_cmd_list.h）：录制函数只经它的公开访问器取内嵌
 * 的 Bundle 对象与出错处理，不读它的字段。 */
struct d3d12_cmd_list;

/* 变长参数的上限：顶点缓冲的槽位数与一组根常量的最大双字数，与直接列表一侧的
 * 上限相同（d3d12_cmd_bundle.c 用编译期断言与那两处核对）。录制函数按这两个数
 * 定栈上的缓冲区；调用方交来的个数超过上限时不录。 */
#define D3D12_CMD_BUNDLE_MAX_VERTEX_BUFFERS 32u
#define D3D12_CMD_BUNDLE_MAX_ROOT_CONSTANTS 64u

/* 命令包的类型表：Bundle 上允许、且本驱动在直接列表上已经实现并录成命令包的调
 * 用，每种一项。取值写进命令包的头，重放按它分派。
 *
 * 编程指南里 Bundle 上允许、而没有录成命令包的调用不占这里的取值：两项着色率与
 * SetSamplePositions 在本驱动的直接列表上也是桩。
 *
 * 光线追踪的两项（pfnSetPipelineState1 与 pfnDispatchRays）在 Bundle 上也允许
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5011]、
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5032]，它们的命令包排在类型表
 * 的末尾。
 *
 * 新增一种命令包要改两处：本枚举，以及重放一侧按类型调对应内部函数的那一处。
 * 包头与块链的处理与类型无关。 */
enum d3d12_cmd_bundle_packet_type {
   D3D12_CMD_BUNDLE_PACKET_DRAW_INSTANCED = 1,
   D3D12_CMD_BUNDLE_PACKET_DRAW_INDEXED_INSTANCED = 2,
   D3D12_CMD_BUNDLE_PACKET_DISPATCH = 3,
   D3D12_CMD_BUNDLE_PACKET_EXECUTE_INDIRECT = 4,
   D3D12_CMD_BUNDLE_PACKET_IA_SET_PRIMITIVE_TOPOLOGY = 5,
   D3D12_CMD_BUNDLE_PACKET_IA_SET_VERTEX_BUFFERS = 6,
   D3D12_CMD_BUNDLE_PACKET_IA_SET_INDEX_BUFFER = 7,
   D3D12_CMD_BUNDLE_PACKET_OM_SET_BLEND_FACTOR = 8,
   D3D12_CMD_BUNDLE_PACKET_OM_SET_STENCIL_REF = 9,
   D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE = 10,
   D3D12_CMD_BUNDLE_PACKET_SET_DESCRIPTOR_HEAPS = 11,
   D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_SIGNATURE = 12,
   D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_DESCRIPTOR_TABLE = 13,
   D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_32BIT_CONSTANT = 14,
   D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_32BIT_CONSTANTS = 15,
   D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_CONSTANT_BUFFER_VIEW = 16,
   D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_SHADER_RESOURCE_VIEW = 17,
   D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_UNORDERED_ACCESS_VIEW = 18,
   D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_SIGNATURE = 19,
   D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_DESCRIPTOR_TABLE = 20,
   D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_32BIT_CONSTANT = 21,
   D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_32BIT_CONSTANTS = 22,
   D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_CONSTANT_BUFFER_VIEW = 23,
   D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_SHADER_RESOURCE_VIEW = 24,
   D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_UNORDERED_ACCESS_VIEW = 25,
   D3D12_CMD_BUNDLE_PACKET_WRITE_BUFFER_IMMEDIATE = 26,
   D3D12_CMD_BUNDLE_PACKET_OM_SET_FRONT_AND_BACK_STENCIL_REF = 27,
   D3D12_CMD_BUNDLE_PACKET_RS_SET_DEPTH_BIAS = 28,
   D3D12_CMD_BUNDLE_PACKET_IA_SET_INDEX_BUFFER_STRIP_CUT_VALUE = 29,
   D3D12_CMD_BUNDLE_PACKET_SET_VIEW_INSTANCE_MASK = 30,
   D3D12_CMD_BUNDLE_PACKET_OM_SET_DEPTH_BOUNDS = 31,
   D3D12_CMD_BUNDLE_PACKET_SET_PIPELINE_STATE1 = 32,
   D3D12_CMD_BUNDLE_PACKET_DISPATCH_RAYS = 33,
};

/* 命令包包头：类型与本包的总字节数（含头，按 8 字节对齐）。参数紧跟在头之后，
 * 长度为 size - sizeof(struct d3d12_cmd_bundle_packet)，由类型决定它的布局。 */
struct d3d12_cmd_bundle_packet {
   uint32_t type;
   uint32_t size;
};

/* ---- 各类型的参数布局 ------------------------------------------------------
 *
 * 每个结构就是命令包里包头之后的字节，按 memcpy 存取：录制一侧填好交
 * d3d12_cmd_bundle_append，重放一侧把包里交出的参数指针按类型转成它。带变长数
 * 组的类型把个数字段放在头里，数组紧随结构之后（指针取 (结构 + 1)）；这些结构
 * 的长度取 8 的整数倍，重放时数组的对齐与命令包的对齐一致。 */

/* 两类绘制的参数（pfnDrawInstanced 与 pfnDrawIndexedInstanced 各一个类型）：
 * indexed 的 vertex_offset 是带符号的顶点偏移，非索引绘制的这个字段记 0。 */
struct d3d12_cmd_bundle_draw {
   uint32_t count;
   uint32_t instance_count;
   uint32_t first;
   int32_t vertex_offset;
   uint32_t first_instance;
};

/* pfnDispatch 的三维组数。 */
struct d3d12_cmd_bundle_dispatch {
   uint32_t x;
   uint32_t y;
   uint32_t z;
};

/* pfnExecuteIndirect 的原参数：签名句柄、最大次数与两个放置。 */
struct d3d12_cmd_bundle_execute_indirect {
   D3D12DDI_HCOMMANDSIGNATURE command_signature;
   uint32_t max_command_count;
   D3D12DDIARG_BUFFER_PLACEMENT argument_buffer;
   D3D12DDIARG_BUFFER_PLACEMENT count_buffer;
};

/* 拓扑（pfnIaSetTopology）。 */
struct d3d12_cmd_bundle_ia_set_primitive_topology {
   uint32_t topology;
};

/* 顶点缓冲（pfnIASetVertexBuffers）：视图数组紧随其后，个数是 view_count。 */
struct d3d12_cmd_bundle_ia_set_vertex_buffers {
   uint32_t start_slot;
   uint32_t view_count;
};

/* 索引缓冲（pfnIASetIndexBuffer）：is_null 非 0 表示 pDesc 为空（解除），此时
 * view 全零。 */
struct d3d12_cmd_bundle_ia_set_index_buffer {
   uint32_t is_null;
   uint32_t reserved; /* 让 view 保持 8 字节对齐 */
   D3D12DDI_INDEX_BUFFER_VIEW view;
};

/* 混合系数（pfnOmSetBlendFactor）。 */
struct d3d12_cmd_bundle_om_set_blend_factor {
   float factor[4];
};

/* 深度范围（pfnOMSetDepthBounds）：两个浮点按原值存，不核 NaN。 */
struct d3d12_cmd_bundle_om_set_depth_bounds {
   float min;
   float max;
};

/* 模板参考值（pfnOmSetStencilRef）。 */
struct d3d12_cmd_bundle_om_set_stencil_ref {
   uint32_t stencil_ref;
};

/* 正反两面的模板参考值（pfnOmSetFrontAndBackStencilRef）。 */
struct d3d12_cmd_bundle_om_set_front_and_back_stencil_ref {
   uint32_t front;
   uint32_t back;
};

/* 深度偏移（pfnRSSetDepthBias）：三个浮点按原值存，不核 NaN。 */
struct d3d12_cmd_bundle_rs_set_depth_bias {
   float constant_factor;
   float clamp;
   float slope_factor;
};

/* 条带切断（pfnIASetIndexBufferStripCutValue）：DDI 的原值。 */
struct d3d12_cmd_bundle_ia_set_index_buffer_strip_cut_value {
   uint32_t strip_cut_value;
};

/* 视图实例掩码（pfnSetViewInstanceMask）：32 位全存。 */
struct d3d12_cmd_bundle_set_view_instance_mask {
   uint32_t mask;
};

/* 设管线状态（pfnSetPipelineState）。 */
struct d3d12_cmd_bundle_set_pipeline_state {
   D3D12DDI_HPIPELINESTATE pipeline_state;
};

/* 设光追管线状态（pfnSetPipelineState1）：状态对象句柄按原值存，重放时由与直接
 * 列表共用的那一个入口核对对象建没建成（d3d12_cmd_rays.h），因此包里的句柄不为
 * 空也可能在重放时被拒。 */
struct d3d12_cmd_bundle_set_pipeline_state1 {
   D3D12DDI_HSTATEOBJECT_0054 state_object;
};

/* 光追派发（pfnDispatchRays）：整份 D3D12DDIARG_DISPATCH_RAYS_0054 按原值存。四块
 * 表的对齐与步长、三维线程数都不在这里核，重放时由与直接列表共用的那一个入口按规范
 * 核 [SDK: um/d3d12umddi.h]。 */
struct d3d12_cmd_bundle_dispatch_rays {
   D3D12DDIARG_DISPATCH_RAYS_0054 desc;
};

/* 设描述符堆（pfnSetDescriptorHeaps）：堆句柄数组紧随其后，个数是 heap_count。 */
struct d3d12_cmd_bundle_set_descriptor_heaps {
   uint32_t heap_count;
   uint32_t reserved; /* 让数组保持 8 字节对齐 */
};

/* 两组根签名（pfnSetGraphicsRootSignature、pfnSetComputeRootSignature）。 */
struct d3d12_cmd_bundle_set_root_signature {
   D3D12DDI_HROOTSIGNATURE root_signature;
};

/* 两组根描述符表（pfnSet*RootDescriptorTable）。 */
struct d3d12_cmd_bundle_set_root_descriptor_table {
   uint32_t root_parameter_index;
   uint32_t reserved; /* 让句柄保持 8 字节对齐 */
   D3D12DDI_GPU_DESCRIPTOR_HANDLE base_descriptor;
};

/* 两组单根常量（pfnSet*Root32BitConstant）。 */
struct d3d12_cmd_bundle_set_root_32bit_constant {
   uint32_t root_parameter_index;
   uint32_t src_data;
   uint32_t dest_offset;
};

/* 两组多根常量（pfnSet*Root32BitConstants）：常量数组紧随其后，个数是
 * value_count。结构长度取 8 的整数倍，数组按 4 字节对齐即可。 */
struct d3d12_cmd_bundle_set_root_32bit_constants {
   uint32_t root_parameter_index;
   uint32_t value_count;
   uint32_t dest_offset;
   uint32_t reserved;
};

/* 两组根 CBV、SRV、UAV（pfnSet*RootConstantBufferView 等六项）：类型区分三者，
 * 本结构存参数下标与 64 位地址。 */
struct d3d12_cmd_bundle_set_root_buffer_view {
   uint32_t root_parameter_index;
   uint32_t reserved; /* 让地址保持 8 字节对齐 */
   D3D12DDI_GPU_VIRTUAL_ADDRESS buffer_location;
};

/* pfnWriteBufferImmediate 的一次写入：目的地址与取值照 DDI 的
 * D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032，模式照
 * D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032（pModes 为空时记 DEFAULT）。 */
struct d3d12_cmd_bundle_write {
   D3D12DDI_GPU_VIRTUAL_ADDRESS dst;
   uint32_t value;
   uint32_t mode;
};

/* 一次 pfnWriteBufferImmediate：写入数组紧随其后，个数是 write_count。 */
struct d3d12_cmd_bundle_write_buffer_immediate {
   uint32_t write_count;
   uint32_t reserved; /* 让数组保持 8 字节对齐 */
};

/* Bundle 的三个状态。已建之后、第一次复位之前按已关闭对待：没有命令包、不能
 * 追加；命令列表一侧的"已建"状态另由 d3d12_cmd_list.h 的四态挡住录制入口。 */
enum d3d12_cmd_bundle_state {
   D3D12_CMD_BUNDLE_STATE_RECORDING = 1,
   D3D12_CMD_BUNDLE_STATE_CLOSED = 2,
   D3D12_CMD_BUNDLE_STATE_ERROR = 3,
};

/* 块链的一节：数据紧跟在头之后（一次分配），cap 是这一节能放的总字节数，used
 * 是本次录制已经放进来的字节数。定义在 .c。 */
struct d3d12_cmd_bundle_block;

/* Bundle 对象：块链与三个状态。命令列表对象内嵌一份（d3d12_cmd_list_state.h）。 */
struct d3d12_cmd_bundle {
   enum d3d12_cmd_bundle_state state;
   struct d3d12_cmd_bundle_block *first;   /* 块链的头 */
   struct d3d12_cmd_bundle_block *last;    /* 块链的尾：新块接在这里 */
   struct d3d12_cmd_bundle_block *current; /* 下一个包落在这一块：从这一块起找
                                            * 放得下的；为空表示块链没有空间 */
   uint32_t block_count;    /* 块链的块数 */
   uint32_t packet_count;   /* 本次录制以来追加的包数，复位清零 */
   uint32_t blocks_created; /* 累计建的块数，销毁时与释放的块数核对 */
   uint32_t blocks_released; /* 累计释放的块数 */
};

/* 遍历的命令包：块、块内偏移。命令包不跨块，偏移到块的 used 就换下一块。 */
struct d3d12_cmd_bundle_iterator {
   const struct d3d12_cmd_bundle *bundle;
   const struct d3d12_cmd_bundle_block *block;
   uint32_t offset;
};

/* 建立一个空的 Bundle：块链为空、状态已关闭。命令列表建立时调用一次。 */
void
d3d12_cmd_bundle_init(struct d3d12_cmd_bundle *bundle);

/* 当前状态。没有建立（空指针）时返回 0。 */
enum d3d12_cmd_bundle_state
d3d12_cmd_bundle_state(const struct d3d12_cmd_bundle *bundle);

/* 开始一次录制（命令列表复位时调用）：块链保留、每块的 used 归零、包数清零、
 * 状态进入录制中。块链为空时下一次追加新建第一块。 */
void
d3d12_cmd_bundle_begin_recording(struct d3d12_cmd_bundle *bundle);

/* 录制中出错（命令列表进入出错态时调用）：此后不能追加，已经录进的包保留。
 * 关闭进入已关闭，之后仍然复位。 */
void
d3d12_cmd_bundle_fail(struct d3d12_cmd_bundle *bundle);

/* 关闭：状态进入已关闭。录制中与出错态都可以关闭，命令包保留到下一次复位。 */
void
d3d12_cmd_bundle_close(struct d3d12_cmd_bundle *bundle);

/* 销毁：释放块链的全部块，状态进入已关闭、计数清零。可以重复调用。 */
void
d3d12_cmd_bundle_destroy(struct d3d12_cmd_bundle *bundle);

/* 追加一个命令包：长度是参数的字节数（可以为 0），参数按副本存下。成功回真。
 *
 * 只在录制中追加：其余状态写一行原因、回假，Bundle 不变。主机内存不足或长度
 * 大到取整溢出时写一行原因、回假，Bundle 不变（调用方按后端失败处理）。 */
bool
d3d12_cmd_bundle_append(struct d3d12_cmd_bundle *bundle,
                        enum d3d12_cmd_bundle_packet_type type,
                        const void *data, uint32_t length);

/* 遍历：begin 定位到第一块；next 交出下一个包的头与参数（参数的字节数是
 * packet->size - sizeof(*packet)），遍历完回假。*out_packet 与 *out_data 指向
 * Bundle 自己的内存，下一次追加可能让它失效，重放期间不追加。 */
void
d3d12_cmd_bundle_iterate_begin(const struct d3d12_cmd_bundle *bundle,
                               struct d3d12_cmd_bundle_iterator *it);

bool
d3d12_cmd_bundle_iterate_next(struct d3d12_cmd_bundle_iterator *it,
                              const struct d3d12_cmd_bundle_packet **out_packet,
                              const void **out_data);

/* ---- 各录制入口的落点 ------------------------------------------------------
 *
 * Bundle 列表上允许的每一类调用各有一个录制函数：命令列表一侧的入口取出列表对
 * 象之后调用它，回真表示这一次调用是录进 Bundle 的，入口直接返回；回假表示列表
 * 不是 Bundle，入口继续走直接列表的原有路径。参数在这里复制进命令包，调用方
 * 的数组在返回后可以改。
 *
 * 追加失败（主机内存不足、包长溢出）由 d3d12_cmd_bundle_append 写原因，这里按
 * 直接列表的后端失败同一处理：列表与 Bundle 进入出错态，这一次调用不录。参数
 * 不合法（计数超出本驱动的上限、数组为空之类）写一次原因、不录，也不进出错态：
 * 与直接列表上"写原因、忽略这一次调用"同一口径。
 *
 * 录制不看列表内的状态（根签名、管线状态、拓扑等）：Bundle 不维护这些状态，重
 * 放时按调用方列表的状态逐条校验。调用方的根签名、根参数与资源绑定由 Bundle 继
 * 承；管线状态、图元拓扑与视图实例掩码不继承（见下面重放一节）。 */

/* 两类绘制。indexed 为真时 first 是首索引、vertex_offset 是带符号的顶点偏移。 */
bool
d3d12_cmd_bundle_record_draw(struct d3d12_cmd_list *list, bool indexed,
                             uint32_t count, uint32_t instance_count,
                             uint32_t first, int32_t vertex_offset,
                             uint32_t first_instance);

bool
d3d12_cmd_bundle_record_dispatch(struct d3d12_cmd_list *list, uint32_t x,
                                 uint32_t y, uint32_t z);

bool
d3d12_cmd_bundle_record_execute_indirect(
   struct d3d12_cmd_list *list, D3D12DDI_HCOMMANDSIGNATURE hCommandSignature,
   UINT max_command_count, D3D12DDIARG_BUFFER_PLACEMENT argument_buffer,
   D3D12DDIARG_BUFFER_PLACEMENT count_buffer);

bool
d3d12_cmd_bundle_record_ia_set_primitive_topology(
   struct d3d12_cmd_list *list, D3D12DDI_PRIMITIVE_TOPOLOGY topology);

/* 视图个数由调用方按本驱动的上限截好（与直接列表同一个上限）。 */
bool
d3d12_cmd_bundle_record_ia_set_vertex_buffers(
   struct d3d12_cmd_list *list, const char *entry, UINT start_slot, UINT count,
   const D3D12DDI_VERTEX_BUFFER_VIEW *views);

/* pDesc 为空是解除索引缓冲，照样录成一个包。 */
bool
d3d12_cmd_bundle_record_ia_set_index_buffer(
   struct d3d12_cmd_list *list, const D3D12DDI_INDEX_BUFFER_VIEW *pDesc);

bool
d3d12_cmd_bundle_record_om_set_blend_factor(
   struct d3d12_cmd_list *list, const FLOAT factor[4]);

bool
d3d12_cmd_bundle_record_om_set_depth_bounds(struct d3d12_cmd_list *list,
                                            FLOAT min, FLOAT max);

bool
d3d12_cmd_bundle_record_om_set_stencil_ref(struct d3d12_cmd_list *list,
                                           UINT stencil_ref);

bool
d3d12_cmd_bundle_record_om_set_front_and_back_stencil_ref(
   struct d3d12_cmd_list *list, UINT front, UINT back);

bool
d3d12_cmd_bundle_record_rs_set_depth_bias(struct d3d12_cmd_list *list,
                                          FLOAT constant_factor, FLOAT clamp,
                                          FLOAT slope_factor);

bool
d3d12_cmd_bundle_record_ia_set_index_buffer_strip_cut_value(
   struct d3d12_cmd_list *list,
   D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE strip_cut_value);

/* 视图实例掩码。Bundle 不继承调用方的掩码（重放开始前把调用方的掩码置 0），Bundle
 * 里设过的值在重放之后留在调用方，没有设过时调用方留在 0。
 * [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:190-195] */
bool
d3d12_cmd_bundle_record_set_view_instance_mask(struct d3d12_cmd_list *list,
                                               uint32_t mask);

bool
d3d12_cmd_bundle_record_set_pipeline_state(
   struct d3d12_cmd_list *list, D3D12DDI_HPIPELINESTATE hPipelineState);

/* 个数为 0 是空操作，不录；数组为空而个数非 0 写一次原因、不录。 */
bool
d3d12_cmd_bundle_record_set_descriptor_heaps(
   struct d3d12_cmd_list *list, const char *entry, UINT count,
   const D3D12DDI_HDESCRIPTORHEAP *heaps);

/* 两组根签名与七个根参数入口。graphics 区分绑定点，type 区分根参数的种类
 * （描述符表、单常量、多常量与三种视图）。 */
bool
d3d12_cmd_bundle_record_root_signature(struct d3d12_cmd_list *list,
                                       bool graphics,
                                       D3D12DDI_HROOTSIGNATURE hRootSignature);

bool
d3d12_cmd_bundle_record_root_descriptor_table(
   struct d3d12_cmd_list *list, bool graphics, UINT root_parameter_index,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE base_descriptor);

bool
d3d12_cmd_bundle_record_root_32bit_constant(struct d3d12_cmd_list *list,
                                            bool graphics,
                                            UINT root_parameter_index,
                                            UINT src_data, UINT dest_offset);

/* 常量数组按个数复制；个数超过本驱动的上限时写一次原因、不录。 */
bool
d3d12_cmd_bundle_record_root_32bit_constants(
   struct d3d12_cmd_list *list, const char *entry, bool graphics,
   UINT root_parameter_index, UINT value_count, const void *data,
   UINT dest_offset);

bool
d3d12_cmd_bundle_record_root_buffer_view(
   struct d3d12_cmd_list *list, enum d3d12_cmd_bundle_packet_type type,
   UINT root_parameter_index, D3D12DDI_GPU_VIRTUAL_ADDRESS buffer_location);

/* 写入数组按个数复制，模式按 DEFAULT 补齐（与直接列表把空 pModes 当 DEFAULT
 * 相同）。 */
bool
d3d12_cmd_bundle_record_write_buffer_immediate(
   struct d3d12_cmd_list *list, const char *entry, UINT count,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *pParams,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *pModes);

/* 光线追踪两项的录制：设光追管线状态存状态对象句柄，光追派发存整份描述。句柄的
 * 有效性与描述的对齐、步长、三维之积都在重放时由与直接列表共用的入口核对，这里
 * 只核描述是否为空（为空时写一行原因、不录：没有描述的包重放时无事可做）。 */
bool
d3d12_cmd_bundle_record_set_pipeline_state1(
   struct d3d12_cmd_list *list, D3D12DDI_HSTATEOBJECT_0054 hStateObject);

bool
d3d12_cmd_bundle_record_dispatch_rays(
   struct d3d12_cmd_list *list, const D3D12DDIARG_DISPATCH_RAYS_0054 *pDesc);

/* ---- 重放：直接列表的 pfnExecuteBundle（命令列表表下标 15） ----------------- */

/* 在直接列表上按次序重放 Bundle 的命令包：每条包调与直接列表相同的内部函数
 * （各入口跳过录制判断之后的那一段），参数与次序与录制时相同。重放不改 Bundle
 * 本身，同一个 Bundle 可以被多次执行、被多张直接列表执行。
 *
 * Bundle 不继承调用方的管线状态、图元拓扑与视图实例掩码。管线状态这一项由运行时
 * 落实：运行时把建列表时给的管线状态（没有给时是它自己建的缺省初始状态）录成
 * Bundle 里的包，重放照办。开始重放时另把调用方的拓扑置为未定义、视图实例掩码置
 * 0；深度范围不在执行开始时重置，Bundle 里没有设界限的绘制继承调用方的值。
 * Bundle 里没有设拓扑时其中的绘制按未设拒绝。重放之后的状态留在调用方，什么
 * 都不恢复：管线状态、根签名与根参数、顶点与索引缓冲、混合系数、深度范围、模板
 * 参考值、深度偏移与条带切断是 Bundle 里最后设的值，视图实例掩码在 Bundle 里设过
 * 时是 Bundle 的值、没有设过时是 0。
 * 依据：
 * [参考: ext-src/ms-win32-direct3d12/desktop-src/direct3d12/managing-graphics-pipeline-state-in-direct3d-12.md:54-58]
 *
 * SetDescriptorHeaps 重放时与调用方当前的堆比较，不同时写一行原因、跳过这一条
 * （编程指南要求 Bundle 的堆与调用方的堆相同）。
 *
 * 光线追踪的两项重放时经直接列表的两个入口（d3d12_cmd_rays.h）：设光追管线状态
 * 写与设管线状态同一个当前管线状态槽位（后设者替换前者），光追派发结束开着的渲染
 * 通道、上传计算根参数、按需绑管线与设栈大小之后录一次 TraceRays。核对与拒绝都由
 * 那一侧做，判据与直接列表上的调用逐条相同。
 *
 * 调用方是 Bundle、或被执行的对象不是建出的已关闭 Bundle 时写一行原因、不重放。
 * 命令包里出现本版本没有的类型时写一行原因并停止重放（不跳过、不当作无害继续：
 * 之后的状态与录制时不再一致）。 */
void APIENTRY
d3d12_cmd_bundle_execute(D3D12DDI_HCOMMANDLIST hCommandList,
                         D3D12DDI_HCOMMANDLIST hBundle);

/* ---- 查询（只读，供单测使用） ---------------------------------------------- */

/* 块链的块数、本次录制以来的包数、累计建与释放的块数。没有建立时返回 0。销毁之
 * 后块数为 0，累计的两个计数保留（核对建的块都释放了）。 */
uint32_t
d3d12_cmd_bundle_block_count(const struct d3d12_cmd_bundle *bundle);

uint32_t
d3d12_cmd_bundle_packet_count(const struct d3d12_cmd_bundle *bundle);

uint32_t
d3d12_cmd_bundle_blocks_created(const struct d3d12_cmd_bundle *bundle);

uint32_t
d3d12_cmd_bundle_blocks_released(const struct d3d12_cmd_bundle *bundle);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_BUNDLE_H */
