/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频命令列表对象的对外接口（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 解码与编码命令列表的对象在这里，不在 d3d12_cmd_list.c：两者的录制结果是命令
 * 分配器 CPU 内存区里的一串记录（d3d12_video_cmd.h），不是一条 PanVK 命令缓冲。
 * 处理列表不进本对象，仍由 d3d12_cmd_list.c 构造 3D 列表对象。建列表的设备核心
 * 表项按 QueueFlags 分派：解码与编码交本文件，处理留在 d3d12_cmd_list.c 并选处理
 * 列表表。
 *
 * 列表对象就地构造在运行时给的私有内存里，以可提交对象
 * （struct d3d12_queue_submittable，d3d12_queue.h）为首成员，魔数另取。命令队列
 * 的提交入口据此把句柄的 pDrvPrivate 当作可提交对象读（D12-QUE 的 T5）。四态与
 * 转换表沿用 d3d12_cmd_rules.h：已建、录制、已关闭、出错；出错态的录制入口按
 * "忽略"接受，关闭之后仍然复位。
 *
 * 伴随段的命令缓冲属于命令分配器：录制时经分配器的取用入口取一条、录、结束，
 * 关闭时结束仍开着的那一段。列表只借用这些命令缓冲，不释放、不交还；池复位与池
 * 销毁是仅有的回收点。
 *
 * 复位与关闭接的是命令列表表的同名入口（d3d12_cmd_list.c 按魔数分派），销毁接的
 * 是设备核心表的 pfnDestroyCommandList。视频解码、编码两张列表表由视频区填表，
 * 录制的各项由后续单元装上。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_LIST_H
#define D3D12_VIDEO_LIST_H

#include "d3d12_adapter.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_video_cmd.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 视频列表对象的魔数，取 "VLST" 的 ASCII 值。与 3D 列表的 "CLST" 不同：命令列表
 * 表的复位与关闭入口按它分派，提交入口也按它认出这一种可提交对象。对象的第一个
 * 字段是可提交对象、第二个是魔数，与 3D 列表对象的前两个字段同形，分派一侧因此
 * 只读同一个位置的魔数。 */
#define D3D12_VIDEO_LIST_MAGIC 0x54534C56u

/* 视频列表对象：字段在 d3d12_video_list.c，本文件只声明它的标记名。可提交对象
 * 在 d3d12_queue.h 定义，这里只前置声明（本头文件不引 PanVK 与队列一侧）。 */
struct d3d12_video_list;
struct d3d12_cmd_pool;
struct d3d12_queue_submittable;
struct d3d12_video_predicate_snapshot;

/* 对象与可提交对象。可提交对象供提交一侧（D12-QUE 的 T5）按首成员读取；本函数
 * 只读，对象没有建出时返回 NULL。 */
bool
d3d12_video_list_is_created(const struct d3d12_video_list *list);

struct d3d12_queue_submittable *
d3d12_video_list_submittable(struct d3d12_video_list *list);

/* 对象当前的状态（enum d3d12_cmd_list_state）与第一条记录。没有建出时状态返回 0、
 * 第一条记录返回 NULL。 */
enum d3d12_cmd_list_state
d3d12_video_list_state(const struct d3d12_video_list *list);

const struct d3d12_video_cmd_record *
d3d12_video_list_first_record(const struct d3d12_video_list *list);

/* 本次录制追加的记录条数（已建与复位之后为 0）。 */
uint32_t
d3d12_video_list_record_count(const struct d3d12_video_list *list);

/* 句柄指向的对象是不是视频列表（读同一个位置的魔数，不解引用其余字段）。供
 * d3d12_cmd_list.c 的三个共用入口按对象种类分派。 */
bool
d3d12_video_list_handle_is_video(D3D12DDI_HCOMMANDLIST hCommandList);

/* 列表对象的私有内存字节数。pfnCalcPrivateCommandListSize 对解码与编码列表
 * 返回它（与 3D 列表的大小取较大者）。 */
SIZE_T
d3d12_video_list_private_size(void);

/* pfnCreateCommandList 的解码与编码分支。参数先按 d3d12_cmd_rules.h 校验
 * （视频位恰有一个、Type 只收 DIRECT），通过后就地构造列表对象、记下运行时句柄，
 * 经适配器的只读查询取这一类列表表的句柄并调 pfnSetCommandListDDITableCb。建成
 * 之后没有命令缓冲、没有记录。校验失败返回 E_INVALIDARG；适配器没有这一号表的
 * 句柄时不调回调、写一行原因，列表仍然建成（运行时不会调用它的录制入口）。 */
HRESULT
d3d12_video_list_create(D3D12DDI_HDEVICE hDevice,
                        const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *pArgs,
                        D3D12DDI_HCOMMANDLIST hCommandList,
                        D3D12DDI_HRTCOMMANDLIST hRTCommandList);

/* pfnDestroyCommandList 的视频分支。还在录制中时解除目标池的登记；命令缓冲不
 * 交还（留在池的"已用"链表，由池复位或池销毁收尾），记录留在池的 CPU 内存区，
 * 由池复位回收。 */
void
d3d12_video_list_destroy(D3D12DDI_HDEVICE hDevice,
                         D3D12DDI_HCOMMANDLIST hCommandList);

/* pfnResetCommandList 的视频分支。只在已建与已关闭态复位（转换表与 3D 相同）：
 * 参数只查 CommandListFlags，录制器与列表的 QueueFlags 不作比对（两边原值写进
 * 复位成功行），取录制器当时的目标池记下，不清分配器的 CPU 内存区、也不取命令
 * 缓冲。此后追加的记录从内存区的当前位置开始，上一次录制的记录内容不变，直到池
 * 复位。 */
void
d3d12_video_list_reset(D3D12DDI_HCOMMANDLIST hCommandList,
                       const D3D12DDIARG_RESETCOMMANDLIST_0040 *pArgs);

/* pfnCloseCommandList 的视频分支。录制态与出错态关闭；录制态结束时结束仍开着
 * 的那一段伴随段命令缓冲。结束命令缓冲失败时列表照样进入已关闭态，closed 保持
 * 假，错误经回调报一次。两种关闭都进入已关闭态。 */
void
d3d12_video_list_close(D3D12DDI_HCOMMANDLIST hCommandList);

/* 池销毁时由命令分配器调用：这张列表正在成段录制，命令缓冲随池一并收回。列表
 * 丢掉池与命令缓冲的指针，录制态进入出错态、不再经回调上报。 */
void
d3d12_video_list_pool_destroyed(void *list, const struct d3d12_cmd_pool *pool);

/* ---- 录制入口的公共先导 ---------------------------------------------------- */

/* 录制入口的先导：核对句柄与录制态，交出列表对象。返回 1 表示可以录制，*out
 * 写列表对象；返回 0 表示不录制，*out 写 NULL。出错态的列表返回 0 且不写原因
 * （按"忽略"接受，命令不产生效果）；已建与已关闭的列表写一行原因（entry 是
 * 入口名，调试时按它定位）。 */
int
d3d12_video_list_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                        struct d3d12_video_list **out);

/* 在分配器的 CPU 内存里追加一条记录，交出载荷的指针（按 16 字节对齐）。内存
 * 不足时置列表错误（E_OUTOFMEMORY，报一次）并返回 NULL；列表不在录制态时同样回
 * NULL，不写原因。 */
void *
d3d12_video_list_append(struct d3d12_video_list *list,
                        enum d3d12_video_cmd_kind kind, size_t bytes);

/* 把一块参数拷进分配器的 CPU 内存，交出副本（按 16 字节对齐）。失败的处理与
 * d3d12_video_list_append 相同。 */
void *
d3d12_video_list_copy(struct d3d12_video_list *list, const void *src,
                      size_t bytes);

/* 当前伴随段的 PanVK 命令缓冲。上一条记录不是伴随段时开一段新的：先结束还开着
 * 的那一段，再经分配器取一条新命令缓冲、追加一条伴随段记录。录制态之外返回 NULL；
 * 取用或结束失败时置列表错误并返回 NULL。 */
void *
d3d12_video_list_companion_cmdbuf(struct d3d12_video_list *list);

/* 列表当前最后一条记录是否为仍有余量的伴随段（下一次调用
 * d3d12_video_list_companion_cmdbuf 将复用该伴随段命令缓冲）。只读。 */
bool
d3d12_video_list_companion_is_open(const struct d3d12_video_list *list);

/* 置列表错误：本次录制只经 pfnSetCommandListErrorCb 报一次，原因行写一次（fmt
 * 组织出的串作键）。录制态之外调用不产生效果。 */
void
d3d12_video_list_fail(struct d3d12_video_list *list, HRESULT hr,
                      const char *fmt, ...);

/* 列表的队列类型：解码或编码（建列表时收下的那一个视频位，去掉附带的计算、
 * 复制位，与队列一侧的类型同一口径）。没有建出时返回 0。 */
D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_video_list_queue_type(const struct d3d12_video_list *list);

/* 列表对象所属的设备：录制入口里要进行后端调用的几项（例如伴随段的缓冲拷贝）要
 * 设备上的后端表，而 DDI 的录制入口只给命令列表，设备记在列表对象里。没有建出
 * 或空指针时返回 NULL。只读。 */
struct d3d12_device *
d3d12_video_list_device(const struct d3d12_video_list *list);

/* 列表的录制目标池：SetPredication 的快照格从池的临时缓冲里分配，因此录制一侧要
 * 取得池。没有建出、没有池或池已销毁时返回 NULL。只读。 */
struct d3d12_cmd_pool *
d3d12_video_list_pool(const struct d3d12_video_list *list);

/* ---- 列表上的谓词 ---------------------------------------------------------- */

/* 把"当前有谓词"的录制状态记在列表上：op 是 D3D12DDI_PREDICATION_OP 的原值，
 * value_va 是快照格（命令池临时缓冲里那 8 字节）的 GPU 地址。此后录的工作命令带
 * 这一份快照（D3D12_VIDEO_CMD_DECODE_FRAME 与 _ENCODE_FRAME 的载荷里），直到清除
 * 谓词、复位列表、关闭列表或池销毁。列表没有建出时什么也不做。 */
void
d3d12_video_list_set_predicate(struct d3d12_video_list *list, uint32_t op,
                               uint64_t value_va);

/* 清除列表上的谓词（pfnSetPredication 的资源为空、复位、关闭与池销毁都走这里）。 */
void
d3d12_video_list_clear_predicate(struct d3d12_video_list *list);

/* 列表上当前的谓词快照（struct d3d12_video_predicate_snapshot，d3d12_video_aux.h）。
 * 没有谓词时 active 写 0、其余写 0；out 为空时什么也不做。录制入口用它填记录，
 * 只读。 */
void
d3d12_video_list_predicate(const struct d3d12_video_list *list,
                           struct d3d12_video_predicate_snapshot *out);

/* ---- 三张视频命令列表表的公共项与永久桩 ------------------------------------ */

/* 解码与编码两张表的公共项，以及受保护会话与列表一级的永久桩（三张视频命令列表表
 * 共用），实现在 d3d12_video_list_cmds.c，由视频区（d3d12_video_area.c）装表。三张
 * 表的成员原型各不相同，声明照 WDK 头的成员类型逐项写；实现文件也包含本头，签名
 * 与 WDK 成员类型都由编译期核对（装表处的赋值核成员类型）。 */
void APIENTRY
d3d12_video_list_cmd_close(D3D12DDI_HCOMMANDLIST hCommandList);
void APIENTRY
d3d12_video_list_cmd_reset(D3D12DDI_HCOMMANDLIST hCommandList,
                           const D3D12DDIARG_RESETCOMMANDLIST_0040 *pArgs);
void APIENTRY
d3d12_video_list_cmd_discard_resource(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HRESOURCE hDrvResource,
   const D3D12DDIARG_DISCARD_RESOURCE_0003 *pArgs);
void APIENTRY
d3d12_video_list_cmd_set_marker(D3D12DDI_HCOMMANDLIST hCommandList,
                                UINT64 marker);
void APIENTRY
d3d12_video_list_cmd_resource_barrier(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
   const D3D12DDIARG_RESOURCE_BARRIER_0022 *pBarriers);
void APIENTRY
d3d12_video_list_cmd_barrier(D3D12DDI_HCOMMANDLIST hCommandList,
                             UINT32 NumBarriers,
                             const D3D12DDIARG_BARRIER_0094 *pBarriers);
void APIENTRY
d3d12_video_list_cmd_set_protected_resource_session(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession);
HRESULT APIENTRY
d3d12_video_list_cmd_initialize_video_extension_command(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOEXTENSIONCOMMAND_0063 hDrvVideoExtensionCommand,
   const void *pInitializationParameters,
   SIZE_T InitializationParametersSizeInBytes);
HRESULT APIENTRY
d3d12_video_list_cmd_execute_video_extension_command(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOEXTENSIONCOMMAND_0063 hDrvVideoExtensionCommand,
   const void *pExecutionParameters,
   SIZE_T ExecutionParametersSizeInBytes);
void APIENTRY
d3d12_video_list_cmd_estimate_motion(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOMOTIONESTIMATOR_0053 hDrvMotionEstimator,
   const D3D12DDI_VIDEO_MOTION_ESTIMATOR_OUTPUT_0053 *pOutputArguments,
   const D3D12DDI_VIDEO_MOTION_ESTIMATOR_INPUT_0053 *pInputArguments);
void APIENTRY
d3d12_video_list_cmd_resolve_video_motion_vector_heap(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDI_RESOLVE_VIDEO_MOTION_VECTOR_HEAP_OUTPUT_0060 *pOutputArguments,
   const D3D12DDI_RESOLVE_VIDEO_MOTION_VECTOR_HEAP_INPUT_0053 *pInputArguments);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_LIST_H */
