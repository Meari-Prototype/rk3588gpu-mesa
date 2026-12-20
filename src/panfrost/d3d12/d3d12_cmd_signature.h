/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-DINDR
 */

/*
 * 命令签名对象的对外接口（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch-indirect/）。
 *
 * 一个 D3D12 命令签名（D3D12DDI_HCOMMANDSIGNATURE）描述参数缓冲里每条间接命令的
 * 排布。本驱动收起的签名：恰好一个绘制（DRAW）、带索引绘制（DRAW_INDEXED）、派发
 * （DISPATCH）、光线追踪派发（DISPATCH_RAYS）或网格派发（DISPATCH_MESH）参数，动作
 * 参数排在最后；其余参数改列表状态（顶点与索引缓冲绑定、根常量、三种根视图、递增
 * 常量）。步长不小于一条命令的字节数且是 4 的倍数。建立的参数的类型、个数、排布与
 * 步长在 d3d12_indirect_rules.h 的纯函数里校验与算出。网格派发按图形签名建：参数是
 * 三个组数（12 字节），与派发互斥，不带顶点与索引缓冲参数；光线追踪派发的一条命令
 * 是一份 D3D12DDIARG_DISPATCH_RAYS_0054（104 字节），按光线追踪一类建，与其余动作
 * 参数互斥，同样不带顶点与索引缓冲参数。
 *
 * 签名对象存整张参数表：每个参数的类型、在一条命令里的偏移与字节数、槽号或根
 * 参数下标、目的偏移与个数，另记种类（图形、计算或光线追踪派发）、动作参数的类型
 * 与偏移、一条命令的字节数。参数表的项数决定私有内存的大小，对象就地构造在运行时给的私有
 * 内存里，上限 D3D12_INDIRECT_MAX_ARGS 项。根签名只存句柄；建签名时按根签名的
 * 布局核对改根参数的项，对象不存那份布局。
 *
 * 本文件声明三个设备核心表项的实现：pfnCalcPrivateCommandSignatureSize、
 * pfnCreateCommandSignature（_0001）与 pfnDestroyCommandSignature（下标 71～73）。
 * 签名对象只是 CPU 一侧的数据：不建后端对象，不引 PanVK 的句柄，销毁时也没有
 * 后端调用。
 *
 * 命令列表一方的 pfnExecuteIndirect（命令列表表下标 16）是同一模块的执行一侧，
 * 在 d3d12_cmd_indirect.c；它经文件末尾的只读查询取种类、步长与一条命令的字节
 * 数，按不透明指针传，不解引用对象字段。
 *
 * 签名不记五类未释放计数（销毁设备的未释放行格式不变）：建出与拆掉是否配对由
 * 单测按建成行与销毁行核对。
 */

#ifndef D3D12_CMD_SIGNATURE_H
#define D3D12_CMD_SIGNATURE_H

#include "d3d12_adapter.h"
#include "d3d12_indirect_rules.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 签名对象：字段在 d3d12_cmd_signature.c，本文件只声明它的标记名。 */
struct d3d12_cmd_signature;

/* 签名的种类：动作参数是绘制类的（绘制、带索引绘制与网格派发）为图形签名，是
 * 派发类的（派发）为计算签名，动作参数是光线追踪派发的单列一类（RAYTRACING）。
 * D3D12 规范要求一个签名要么是绘制、要么是派发；光线追踪派发归派发一类，与计算
 * 签名同一个根签名（计算根签名），单列一种是因为执行一侧要走光追管线的间接派发
 * 入口，而不是计算的间接派发入口。NONE 表示对象没有建出（查询时用）。 */
enum d3d12_cmd_signature_kind {
   D3D12_CMD_SIGNATURE_KIND_NONE = 0,
   D3D12_CMD_SIGNATURE_KIND_GRAPHICS = 1,
   D3D12_CMD_SIGNATURE_KIND_COMPUTE = 2,
   D3D12_CMD_SIGNATURE_KIND_RAYTRACING = 3,
};

/* ---- 命令签名的三个设备核心表项 -------------------------------------------- */

/* 参数个数为 arg_count 时对象的私有内存字节数：对象头部加 arg_count 个参数表项。
 * 参数个数超过 D3D12_INDIRECT_MAX_ARGS 时按上限算（建立时另按原个数拒绝）。 */
SIZE_T
d3d12_cmd_signature_private_size(uint32_t arg_count);

/* pfnCalcPrivateCommandSignatureSize。pArgs 为空时写一行原因并返回 0；否则按
 * NumArgumentDescs 算出私有内存字节数。参数是否可用由随后的
 * pfnCreateCommandSignature 判定，返回值装不下错误码。 */
SIZE_T APIENTRY
d3d12_cmd_signature_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *pArgs);

/* pfnCreateCommandSignature。hSignature.pDrvPrivate 是运行时给的私有内存。参数先
 * 按 d3d12_indirect_rules.h 的纯函数校验（动作参数恰好一个且在最后、改根参数的项
 * 与根签名的下标类型范围相符、步长不小于一条命令的字节数且是 4 的倍数、NodeMask
 * 只收 0 与 1），通过后把签名对象就地构造在私有内存里（记下种类、动作参数、步长、
 * 根签名句柄与整张参数表），并写一行建成行（含状态参数的个数）。
 *
 * 校验失败按错误结构返回 E_INVALIDARG。签名一侧没有后端对象，因此没有后端失败与
 * 失败收尾。 */
HRESULT APIENTRY
d3d12_cmd_signature_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *pArgs,
   D3D12DDI_HCOMMANDSIGNATURE hSignature);

/* pfnDestroyCommandSignature。把对象清掉并写一行销毁行。hSignature 为空或对象
 * 没有建出时只写一行原因。 */
void APIENTRY
d3d12_cmd_signature_destroy(D3D12DDI_HDEVICE hDevice,
                            D3D12DDI_HCOMMANDSIGNATURE hSignature);

/* ---- 查询（只读，供单测与执行一方使用） ------------------------------------- */

/* 签名对象是否已经建出（成功返回过 S_OK）。空指针返回 false。 */
bool
d3d12_cmd_signature_is_created(const struct d3d12_cmd_signature *sig);

/* 参数缓冲里每条命令的字节步长（建立时收下的 ByteStride）。没有建出时返回 0。 */
uint32_t
d3d12_cmd_signature_byte_stride(const struct d3d12_cmd_signature *sig);

/* 一条命令的参数字节数（参数表最后一项的偏移加它的大小）。没有建出时返回 0。 */
uint32_t
d3d12_cmd_signature_command_bytes(const struct d3d12_cmd_signature *sig);

/* 签名的种类。没有建出时返回 D3D12_CMD_SIGNATURE_KIND_NONE。 */
enum d3d12_cmd_signature_kind
d3d12_cmd_signature_kind(const struct d3d12_cmd_signature *sig);

/* 动作参数的类型（D3D12DDI_INDIRECT_ARGUMENT_TYPE 的取值）与它在一条命令里的
 * 偏移。没有建出时都返回 0，调用方先经 is_created 判断对象是否建出。 */
uint32_t
d3d12_cmd_signature_action_type(const struct d3d12_cmd_signature *sig);

uint32_t
d3d12_cmd_signature_action_offset(const struct d3d12_cmd_signature *sig);

/* 参数表的项数。没有建出时返回 0。 */
uint32_t
d3d12_cmd_signature_arg_count(const struct d3d12_cmd_signature *sig);

/* 参数表第 index 项，写进 out；index 越界或对象没有建出时返回 false，out 不动。 */
bool
d3d12_cmd_signature_arg(const struct d3d12_cmd_signature *sig, unsigned index,
                        struct d3d12_indirect_arg_entry *out);

/* 建立时收下的根签名句柄的 pDrvPrivate（可以为空）。没有建出时返回 NULL。 */
void *
d3d12_cmd_signature_root_signature(const struct d3d12_cmd_signature *sig);

/* 签名是否改列表状态（参数表里除动作参数以外还有项目）。执行一侧按它判断这种
 * 签名是否已能执行。没有建出时返回 false。 */
bool
d3d12_cmd_signature_changes_state(const struct d3d12_cmd_signature *sig);

/* 签名改写的顶点缓冲槽：第 n 位为 1 表示槽 n 有参数。执行一侧据此按"已绑定"
 * 处理这些槽。没有建出时返回 0。 */
uint32_t
d3d12_cmd_signature_vb_slot_mask(const struct d3d12_cmd_signature *sig);

/* 签名是否带索引缓冲参数（最多一个，多层签名各一个）。没有建出时返回 false。 */
bool
d3d12_cmd_signature_has_index_buffer(const struct d3d12_cmd_signature *sig);

/* 签名是否带递增常量参数（最多一个）。没有建出时返回 false。 */
bool
d3d12_cmd_signature_has_incrementing_constant(
   const struct d3d12_cmd_signature *sig);

/* ---- 执行一侧的命令列表表项 ------------------------------------------------ */

/* pfnExecuteIndirect（命令列表表下标 16）。签名须是建出的对象。按次序：
 *
 * 1. 按签名的种类取录制目标：图形签名经 d3d12_cmd_list_draw_target（不结束开着的
 *    渲染通道，命令落在通道里）；派发签名、光线追踪派发签名与还没建出的签名经
 *    d3d12_cmd_list_dispatch_target（先结束通道）。Bundle 上签名句柄只按不透明
 *    指针存下，不读它，按派发一侧取目标（Bundle 没有要结束的通道）。
 * 2. Bundle 上把签名、最大次数与两个放置录成一个命令包。
 * 3. 签名不是建出的对象时写一行原因、跳过。
 * 4. 签名改列表状态时按签名算出补丁表（d3d12_cmd_istat.c）：图形签名（含网格派发）
 *    按列表的图形根签名换算，经覆盖过的绘制前准备之后交 cmd_draw_indirect_state
 *    （网格派发给 cmd_draw_mesh_indirect_state）；计算签名按列表的计算根签名换算，
 *    在计算准备之后交 cmd_dispatch_indirect_state。每条命令要改的根参数、顶点与索引
 *    缓冲由 PanVK 在 CPU 上逐条展开时写进它自己的块。
 * 5. MaxCommandCount 为 0 什么也不做。
 * 6. 参数缓冲与计数缓冲各取自 D3D12DDIARG_BUFFER_PLACEMENT（资源句柄加偏移）。
 *    计数缓冲的资源句柄为空表示没有计数缓冲。两者须是建出的缓冲、后端缓冲非空，
 *    偏移按 4 字节对齐，偏移加所需字节数不回绕且不超资源的 Width。参数缓冲要
 *    (MaxCommandCount - 1) × 步长 + 一条命令的字节数（执行一侧读到的最后一个
 *    字节），计数缓冲要 4 字节。
 * 7. 不改状态的图形签名（DRAW、DRAW_INDEXED 与 DISPATCH_MESH）：经
 *    d3d12_cmd_draw_prepare（d3d12_cmd_draw.h）核对并刷新绘制前的状态，再一次后端表
 *    的间接绘制入口把条数与计数交给 PanVK，在 GPU 上循环：DRAW 与 DRAW_INDEXED 是
 *    cmd_draw_indirect，DISPATCH_MESH 是 cmd_draw_mesh_indirect（有计数缓冲时是
 *    cmd_draw_mesh_indirect_count）。indexed 由动作参数的类型决定（DRAW_INDEXED 为
 *    真），偏移是后端缓冲里的偏移（缓冲基址加 ArgumentBuffer 的偏移，计数缓冲同理）。
 *    网格派发要求列表上是网格管线，否则写原因跳过。
 * 8. 派发签名：核对列表的管线状态与根签名摘要四项（与派发同一套核对）。不改状态的
 *    签名没有计数缓冲时展开 MaxCommandCount 次 cmd_dispatch_indirect，每次读参数
 *    缓冲里偏移为 ArgumentBuffer 偏移加 i × 步长的 12 字节；有计数缓冲时先经命令池
 *    的临时缓冲（d3d12_cmd_pool_scratch）分配 MaxCommandCount × 12 字节，经内部计算
 *    着色器 indirect_count 按计数改写（其余条写 0,0,0），一条屏障（着色器写到间接读）
 *    之后从临时缓冲展开同样的条数，每次偏移为临时缓冲偏移加 i × 12。改状态的签名
 *    同样在改写与计算准备之后交 cmd_dispatch_indirect_state，派发参数的起点是每条
 *    命令的动作参数。展开之前上传根参数并绑定管线状态的编译结果（有计数缓冲时在内部
 *    着色器之后）。
 * 9. 光线追踪派发签名：列表的当前管线状态须是 pfnSetPipelineState1 设的光追管线
 *    状态对象（不是时写一行原因、跳过）。有计数缓冲时先经内部计算着色器
 *    indirect_rays_count 把前 min(计数, MaxCommandCount) 条整份（104 字节）改写进
 *    命令池的临时缓冲、其余条写 0，一条屏障（着色器写到间接读与光追着色器读）之后从
 *    临时缓冲展开；光追准备（上传计算根参数到光追绑定点、绑管线、设栈大小）在改写
 *    之后做一次。逐条录后端表的 cmd_trace_rays_indirect2，偏移为缓冲起点加 i × 步长
 *    加动作参数偏移。
 *
 * 参数不合法写一行原因、忽略这一次调用，不进入出错态；后端的缺失与失败按录制中
 * 的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一次）。 */
void APIENTRY
d3d12_cmd_list_execute_indirect(D3D12DDI_HCOMMANDLIST hCommandList,
                                D3D12DDI_HCOMMANDSIGNATURE hCommandSignature,
                                UINT MaxCommandCount,
                                D3D12DDIARG_BUFFER_PLACEMENT ArgumentBuffer,
                                D3D12DDIARG_BUFFER_PLACEMENT CountBuffer);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_SIGNATURE_H */
