/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令池与命令录制器对象的对外接口（模块文档 rk3588gpu-win/docs/d3d12/commands/allocators/）。
 *
 * 一个 D3D12 命令分配器（0040 起）对应两个对象：命令池提供录制用的命令缓冲，
 * 命令录制器指向录制目标的命令池。本文件声明八个设备核心表项的实现：
 * 命令池的 pfnCalcPrivateCommandPoolSize、pfnCreateCommandPool（_0040）、
 * pfnDestroyCommandPool 与 pfnResetCommandPool，录制器的
 * pfnCalcPrivateCommandRecorderSize、pfnCreateCommandRecorder（_0040）、
 * pfnDestroyCommandRecorder 与 pfnCommandRecorderSetCommandPoolAsTarget。
 * 池与录制器对象就地构造在运行时给的私有内存（句柄的 pDrvPrivate）里，本模块
 * 不另行分配对象本身；命令缓冲的登记结点从进程堆分配，随池销毁释放。
 *
 * 命令缓冲属于池（design.md"命令缓冲的归属"）：池记"已用"与"空闲"两条单链表，
 * 取用时先取空闲的、没有时经后端分配新的；列表复位与销毁都不交还旧命令缓冲，
 * 池复位与池销毁是仅有的两个回收点。同一个池同一时间只供一张正在录制的列表。
 * 分配器与录制中的列表由应用外部同步，本模块不加锁。
 *
 * 命令列表一方（d3d12_cmd_list.c，命令列表对象模块）复位时经本文件末尾的三个
 * 入口取目标池、取用命令缓冲并登记、结束录制并解除登记。参数校验的纯函数在
 * d3d12_cmd_rules.h；录制器没有目标池是对象状态，由命令列表一方按本文件的查询
 * 判定后拒绝。
 *
 * 视频命令列表（d3d12_video_list.h）不录进 PanVK 命令缓冲，只有伴随段取用一条：
 * 取用与解除登记走本文件的 d3d12_cmd_pool_acquire_video 与
 * d3d12_cmd_pool_release_recording_video，池销毁时经
 * d3d12_video_list_pool_destroyed 通知它。解码与编码列表的记录与参数块存在池的
 * CPU 内存区里（见下面的"CPU 内存区"）。
 *
 * 临时缓冲：池另持有驱动自建的堆分块，供命令录制期间写入 GPU 参数（带计数缓冲
 * 的间接执行按计数改写参数）。每块 64 KiB，比一块大的请求单独给一块；块上经后端
 * 建一个覆盖整块的 `VkBuffer`。分配是线性的，池复位时回到起点，池销毁时释放
 * （design.md"临时缓冲"）。
 *
 * 遮挡查询池（虚拟查询）：池另持有两组 Vulkan 查询池，每组每池 256 个槽，供命令
 * 列表把一次查询拆成跨渲染通道的若干段时各占一个槽（模块文档
 * rk3588gpu-win/docs/d3d12/queries-indirect/occlusion/）。两组按查询种类分开：遮挡查询
 * 一组，流输出统计查询一组（VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT）。槽
 * 按池的次序线性给出，当前池给完之后新建一池；池复位时各组查询池在主机上整池复位，
 * 池销毁时逐一拆掉。
 *
 * 文档：D12-CMD-ALLOC
 */

#ifndef D3D12_CMD_POOL_H
#define D3D12_CMD_POOL_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 池与录制器对象：字段在 d3d12_cmd_pool.c，本文件只声明它们的标记名。命令
 * 列表对象在 d3d12_cmd_list_state.h（生命周期在 d3d12_cmd_list.c）：池登记正在录
 * 制的列表，并在池销毁时经 d3d12_cmd_list_pool_destroyed（d3d12_cmd_list_state.c）
 * 通知它。 */
struct d3d12_cmd_list;
struct d3d12_cmd_pool;
struct d3d12_cmd_recorder;
struct d3d12_device;

/* ---- 命令池的四个设备核心表项 --------------------------------------------- */

/* 池对象的私有内存字节数。pfnCalcPrivateCommandPoolSize 返回它：对象大小只取决
 * 于本模块的结构，与池描述无关。 */
SIZE_T
d3d12_cmd_pool_private_size(void);

/* pfnCalcPrivateCommandPoolSize。pArgs 为空时写一行原因并返回 0；否则返回
 * d3d12_cmd_pool_private_size()。PoolFlags 是否可用由随后的 pfnCreateCommandPool
 * 判定，返回值装不下错误码。 */
SIZE_T APIENTRY
d3d12_cmd_pool_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *pArgs);

/* pfnCreateCommandPool。hPool.pDrvPrivate 是运行时给的私有内存。参数先按
 * d3d12_cmd_rules.h 校验（PoolFlags 只收 NONE），通过后经后端表的 cmd_pool_create
 * 在内部逻辑设备上建 PanVK 命令池。
 *
 * 成功时把池对象就地构造在私有内存里（两条链表为空、没有正在录制的列表），并写
 * 一行建成行。校验失败返回 E_INVALIDARG；后端缺失返回 E_FAIL；后端建池失败回它的
 * HRESULT，并再调一次后端的 cmd_pool_destroy 收尾（后端对空池什么也不做），使
 * 后端的建与拆调用总是成对。池不记五类未释放计数：建拆次数由单测按后端调用
 * 核对相等。 */
HRESULT APIENTRY
d3d12_cmd_pool_create(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *pArgs,
                      D3D12DDI_HCOMMANDPOOL_0040 hPool);

/* pfnDestroyCommandPool。经后端表拆 PanVK 命令池（连带收回全部命令缓冲），拆掉
 * 临时缓冲的块与全部遮挡查询池，释放链表结点，写一行销毁行（累计取用与复位
 * 次数）。有列表正在录制时照样销毁：先经
 * d3d12_cmd_list_pool_destroyed 通知这张列表丢掉池与命令缓冲的指针，命令缓冲
 * 由后端随池一并收回。以本池为目标的录制器的目标一并清空，此后这些录制器复位
 * 列表时按"没有目标池"拒绝。池销毁之后列表与录制器都不再持有池指针。hPool 为
 * 空或对象没有建出时只写一行原因。 */
void APIENTRY
d3d12_cmd_pool_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDPOOL_0040 hPool);

/* pfnResetCommandPool。有列表正在录制时写一行原因、不复位；否则经后端表的
 * cmd_pool_reset 复位 PanVK 命令池（flags 0，CS 流块由 PanVK 池自带的内存池
 * 复用），把"已用"链表整体移入"空闲"链表，再把各个遮挡查询池在主机上整池复位
 * （下次取槽从第一个池的第 0 槽开始）。后端复位失败时写一行原因，两条链表与
 * 各查询池都不动。hPool 为空或对象没有建出时只写一行原因。
 *
 * 提交完成点未完成时复位被闸住（推迟到点完成，见下面的"提交完成点闸"）。复位
 * 一经受理（含被闸推迟）池的复位世代号前进、已 Close 未提交的计数清零：此前
 * 录制的列表此后提交按违约拒绝（d3d12_cmd_pool_generation_current）。池里有已
 * Close 未提交的列表不阻断合法复位（它们随复位作废），只在复位受理时写一行计数
 * 原因（关键行一次，之后详细行）。 */
void APIENTRY
d3d12_cmd_pool_reset(D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDPOOL_0040 hPool);

/* ---- 命令录制器的四个设备核心表项 ----------------------------------------- */

/* 录制器对象的私有内存字节数。 */
SIZE_T
d3d12_cmd_recorder_private_size(void);

/* pfnCalcPrivateCommandRecorderSize。pArgs 为空时写一行原因并返回 0。 */
SIZE_T APIENTRY
d3d12_cmd_recorder_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *pArgs);

/* pfnCreateCommandRecorder。参数先按 d3d12_cmd_rules.h 校验（QueueFlags 是三类
 * 位的非空组合、RecorderFlags 只收 NONE），通过后只记 QueueFlags 的原值：录制器不建后端对象，目标池由
 * pfnCommandRecorderSetCommandPoolAsTarget 事后改。写一行建成行。 */
HRESULT APIENTRY
d3d12_cmd_recorder_create(D3D12DDI_HDEVICE hDevice,
                          const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *pArgs,
                          D3D12DDI_HCOMMANDRECORDER_0040 hRecorder);

/* pfnDestroyCommandRecorder。从目标池的录制器链表上摘下（池销毁时不再碰这块
 * 私有内存），写一行销毁行。录制器不持有后端对象，目标池不受影响。 */
void APIENTRY
d3d12_cmd_recorder_destroy(D3D12DDI_HDEVICE hDevice,
                           D3D12DDI_HCOMMANDRECORDER_0040 hRecorder);

/* pfnCommandRecorderSetCommandPoolAsTarget。改录制器的目标池。池句柄为空按清除
 * 目标处理（写详细行）；池没有建出时写一行原因、保持原目标；其余记下目标池、
 * 把录制器挂到目标池的录制器链表上（从旧目标池的链表上摘下）并写一行详细行。
 * 录制器或池的对象校验同建拆入口。 */
void APIENTRY
d3d12_cmd_recorder_set_command_pool_as_target(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDRECORDER_0040 hRecorder,
   D3D12DDI_HCOMMANDPOOL_0040 hPool);

/* ---- 提交完成点闸（ISS-UMC-KMOD-T564） ------------------------------------ */

/* 队列在后端提交成功后调用（d3d12_queue.c 的 pfnExecuteCommandLists 成功处）：
 * 按队列键 queue（真设备是稳定提交点槽地址，不随后端队列销毁悬空；单测假队列
 * 指针）记下本池的最后提交点 point（同一队列键只保留最大的点）。池复位、取用与
 * 销毁据此判断 GPU 是否还可能读池里的命令缓冲。pool、queue 为空或 point 为 0 时
 * 不记；池已销毁（私有内存被复用的旧列表指针）时找不到记录、不碰内存。 */
void
d3d12_cmd_pool_note_submit(struct d3d12_cmd_pool *pool, void *queue,
                           uint64_t point);

/* 拆队列时调用（后端队列交给后端拆之前，进程门）：等本设备各池在 queue_key（真
 * 设备是稳定提交点槽地址）上记下的最大提交点完成（skip_wait 为真即设备已移除时
 * 不等），再清掉这些记录。清掉之后池的复位与销毁不会再访问即将释放的后端队列。 */
void
d3d12_cmd_pool_forget_queue(struct d3d12_device *dev, void *queue_key,
                            bool skip_wait, const char *entry);

/* ---- 复位世代号与已 Close 未提交计数（ISS-UMC-KMOD-T564 的 B2） ----------- */

/* 池当前的复位世代号：命令列表录制成功时记进 submit.pool_reset_gen。池建出与
 * 每次 pfnResetCommandPool 被受理（含点闸推迟）时从进程内单调计数取新值，不复用
 * （池销毁之后私有内存被新池复用也与旧列表的世代不同）。pool 为空或没有建出时
 * 返回 0。 */
uint32_t
d3d12_cmd_pool_reset_generation(const struct d3d12_cmd_pool *pool);

/* 提交入口逐张列表的世代校验：池仍在进程注册表且当前世代号等于 recorded_gen
 * 返回真；池没有建出、已销毁（已摘注册表，含私有内存被复用的旧列表指针）或池
 * 在录制之后被复位过返回假。只经注册表查池，不解引用 list->submit.pool。 */
bool
d3d12_cmd_pool_generation_current(const struct d3d12_cmd_pool *pool,
                                  uint32_t recorded_gen);

/* 已 Close 未提交列表的计数：列表 Close 成功能提交且挂了池时调用 closed_add；
 * 成功提交、复位该列表、销毁该列表时调用 closed_drop（带录制时的世代号）。池
 * 复位过之后旧列表的那一份已随复位清零：closed_drop 看到世代不符只减自己、不
 * 碰新计数。池已销毁（不在注册表）时两者都不碰内存。计数只用于复位/销毁的
 * 计数原因行，不阻断合法复位。 */
void
d3d12_cmd_pool_closed_add(struct d3d12_cmd_pool *pool);

void
d3d12_cmd_pool_closed_drop(struct d3d12_cmd_pool *pool, uint32_t recorded_gen);

/* 单测只读：池上已 Close 未提交的列表计数；没有建出返回 0。 */
uint32_t
d3d12_cmd_pool_closed_unsubmitted(const struct d3d12_cmd_pool *pool);

/* 单测用的注入：拆池等提交点的时限（毫秒），0 恢复缺省 D3D12_CMD_POOL_WAIT_MS。
 * 驱动代码不使用。 */
void
d3d12_cmd_pool_set_wait_ms_for_test(unsigned ms);

/* ---- 命令列表一方用的入口 ------------------------------------------------- */

/* 录制器当前的目标池。录制器没有建出或没有目标池时返回 NULL：命令列表一方复位时
 * 先取它，取不到写原因、拒绝复位。目标池销毁之后返回 NULL：池销毁时清掉以它为
 * 目标的录制器的目标。 */
struct d3d12_cmd_pool *
d3d12_cmd_recorder_target_pool(const struct d3d12_cmd_recorder *recorder);

/* 录制器建出时收下的 QueueFlags；没有建出时返回 0。 */
D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_cmd_recorder_queue_flags(const struct d3d12_cmd_recorder *recorder);

/* 取用命令缓冲并开始录制（pfnResetCommandList 时由命令列表一方调用）。
 *
 * 池里已有另一张正在录制的列表时写一行原因、返回 E_INVALIDARG，链表不变；否则
 * 先取"空闲"链表的第一个句柄交给后端复用，没有时由后端分配新的；后端
 * cmdbuf_acquire 失败（含开始录制失败）时返回它的 HRESULT，刚取出的空闲句柄
 * 放回空闲链表、"已用"链表不变。成功时把命令缓冲移入"已用"链表、记下正在录制
 * 的列表（recording_list，池销毁时经 d3d12_cmd_list_pool_destroyed 通知它），并经
 * *out_cmdbuf 交回句柄。pool 为空或没有建出时写一行原因、返回 E_FAIL；
 * out_cmdbuf 与 recording_list 为空时写一行原因、返回 E_INVALIDARG（登记为空
 * 会让"同一池一张录制中"与"录制中复位被拒"两道闸静默失效）。 */
HRESULT
d3d12_cmd_pool_acquire(struct d3d12_cmd_pool *pool,
                       struct d3d12_cmd_list *recording_list,
                       void **out_cmdbuf);

/* 结束正在录制的命令缓冲并解除登记（pfnCloseCommandList 时由命令列表一方
 * 调用；此前命令列表一方已把关闭前的屏障录进命令缓冲）。经后端表的 cmdbuf_end
 * 结束录制；命令缓冲留在"已用"链表，等池复位回收。后端结束失败回它的
 * HRESULT（命令列表一方进入出错态），登记同样解除。cmdbuf 为空或 pool 没有
 * 建出时写一行原因、返回 E_FAIL 或 E_INVALIDARG。 */
HRESULT
d3d12_cmd_pool_recording_end(struct d3d12_cmd_pool *pool, void *cmdbuf);

/* 只解除"正在录制的列表"登记，不调后端（命令列表销毁时调用：销毁不交还命令
 * 缓冲，录制到一半的命令缓冲留在"已用"链表，由池复位或池销毁收尾）。登记的
 * 不是这张列表（含登记已清）时只写一行详细行，链表不变。 */
void
d3d12_cmd_pool_release_recording(struct d3d12_cmd_pool *pool,
                                 struct d3d12_cmd_list *recording_list);

/* 视频列表一方用的取用入口：登记的是视频列表对象（解码与编码列表，不是 3D 列表
 * 对象）。池同样只供一张正在录制的列表；池销毁时经 d3d12_video_list_pool_destroyed
 * 通知它丢掉池与命令缓冲的指针。取用与结束的规则、链表与后端调用与
 * d3d12_cmd_pool_acquire、d3d12_cmd_pool_recording_end 相同。 */
HRESULT
d3d12_cmd_pool_acquire_video(struct d3d12_cmd_pool *pool, void *recording_owner,
                             void **out_cmdbuf);

/* 视频列表一方用的解除登记：只清"正在录制的列表"，不调后端（视频列表销毁与
 * 复位时调用）。登记的与参数相同才清，否则只写一行详细行。 */
void
d3d12_cmd_pool_release_recording_video(struct d3d12_cmd_pool *pool,
                                       void *recording_owner);

/* ---- CPU 内存区 ------------------------------------------------------------ */

/* 视频命令列表的记录与参数块从池的 CPU 内存区分配（d3d12_video_cmd.h 规定记录
 * 的形状）。分配是线性的，块大小 64 KiB；放不下一块的请求单独给一块，大小为请求
 * 按 64 KiB 取整后的值。交给调用方的地址按 16 字节对齐。
 *
 * 校验：pool 没有建出返回 NULL；bytes 为 0、align 不是 1～16 的 2 的幂返回 NULL，两者
 * 都写一行对象、字段与取值。内存不足返回 NULL 并写一行原因。失败时不给地址。
 *
 * 池复位把 64 KiB 的块回到起点、释放单独的大块，下次分配从第一块 64 KiB 的起点
 * 重新开始；池销毁释放全部块。池复位之后，复位之前交出的记录与参数块不再有效
 * （调用方在池复位之前不回收，与此一致）。分配器与录制中的列表由应用外部同步，
 * 本入口不加锁。 */
void *
d3d12_cmd_pool_cpu_alloc(struct d3d12_cmd_pool *pool, size_t bytes,
                         size_t align);

/* CPU 内存区的块数与本次复位以来交出的字节数。没有建出时返回 0；池复位之后字节数
 * 为 0。单测按它们核对跨块、复位复用与销毁后的归零。 */
uint32_t
d3d12_cmd_pool_cpu_block_count(const struct d3d12_cmd_pool *pool);

uint64_t
d3d12_cmd_pool_cpu_bytes(const struct d3d12_cmd_pool *pool);

/* 单测用的注入：fail 非 0 时下一次 CPU 内存分配返回 NULL（只影响一次），之后恢复
 * 正常。驱动代码不使用。 */
void
d3d12_cmd_pool_cpu_alloc_fail_for_test(struct d3d12_cmd_pool *pool, int fail);

/* ---- 临时缓冲 -------------------------------------------------------------- */

/* 从池的临时缓冲里分配一段，供录制期间写入 GPU 参数。分配是线性的：块内按
 * 请求的对齐向上取整之后接着上次的末尾。当前块放不下时新建一块 64 KiB 的；
 * 请求大于 64 KiB 时单独给一块，大小为请求按 64 KiB 取整后的值，整块只归这次
 * 请求。复位之后那一块已经空闲，同一请求再来时复用它，容量不够时才新建。
 * 返回的 buffer 是块上的 `VkBuffer`，offset 是段在该缓冲里的偏移，
 * gpu_address 是段的 GPU 地址（块地址加偏移）。
 *
 * 校验：pool 没有建出返回 E_FAIL；size 为 0、align 不是 1～65536 的 2 的幂、
 * size 大到取整溢出、输出指针为空返回 E_INVALIDARG，三者都写一行对象、字段与
 * 取值。建块失败回后端的 HRESULT（堆无法创建时回 heap_create 的），建缓冲失败时
 * 拆掉刚建的堆并返回它的 HRESULT。失败时三个输出都写 0。
 *
 * 池复位把每块的已用长度回到 0，下次分配从第一块 64 KiB 的起点重新开始；池销毁
 * 先拆缓冲、再拆堆、最后释放块结点。分配器与录制中的列表由应用外部同步，本
 * 入口不加锁。 */
HRESULT
d3d12_cmd_pool_scratch(struct d3d12_cmd_pool *pool, uint64_t size, uint64_t align,
                       void **out_buffer, uint64_t *out_offset,
                       uint64_t *out_gpu_address);

/* ---- 遮挡查询池与流输出统计查询池（虚拟查询） ------------------------------ */

/* 每个查询池的槽数：256 个。一条列表的遮挡查询段数一般是几十到几百，取
 * 256 使常见的列表只建一池；一池用完时新建一池。两种种类各自按这个槽数建池。 */
#define D3D12_CMD_QUERY_POOL_SLOTS 256u

/* 取一个查询槽，供命令列表开始一段查询（命令列表一方在开始一段时调用）。kind
 * 是查询种类：D3D12_QUERY_KIND_OCCLUSION 取遮挡那一组的槽，
 * D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM 取流输出统计那一组的槽。两组各自
 * 有一条池链表与各自的分配位置，互不影响。
 *
 * 槽按组的次序线性给出：当前池的 256 个槽给完之后，经后端表的 query_pool_create
 * 新建一个同种类的池（256 个槽、统计位 0），在主机上整池复位（query_pool_reset，
 * 首下标 0、个数 256），再从它的第 0 槽给出。池复位之后各组从自己的第一个池的
 * 第 0 槽重新开始（见 d3d12_cmd_pool_reset）。
 *
 * 建池与整池复位失败时写一行对象、字段与取值（池、种类、首下标 0、个数 256），
 * 回后端的 HRESULT：建池失败时池不进池的链表，整池复位失败时拆掉刚建的池，两种
 * 失败之后下次取用都重试建池。pool 没有建出、kind 不是上面两种返回 E_FAIL 或
 * E_INVALIDARG；两个输出指针为空返回 E_INVALIDARG，三者都写一行原因。失败时两个
 * 输出都写 0。
 *
 * out_backend_pool 交回宿主的 Vulkan 查询池（不透明指针），out_index 交回槽在
 * 该池里的下标。分配器与录制中的列表由应用外部同步，本入口不加锁。
 */
HRESULT
d3d12_cmd_pool_query_slot(struct d3d12_cmd_pool *pool, uint32_t kind,
                          void **out_backend_pool, uint32_t *out_index);

/* 取 count 个同一池里连续的查询槽（多视图通道里的分段查询按视图数占 N 个连续
 * 的槽：Vulkan 规定多视图的查询结果从首槽起按视图写下标）。kind 与出错规则同
 * d3d12_cmd_pool_query_slot，另两条：count 为 0 或大于一池的槽数回
 * E_INVALIDARG；当前池剩下的槽放不下这一段时新建一池、从它的第 0 槽给出（一段
 * 的槽不跨池）。out_index 交回首槽的下标，这一段占 out_index 起的 count 个槽。
 * 分配器与录制中的列表由应用外部同步，本入口不加锁。 */
HRESULT
d3d12_cmd_pool_query_slot_run(struct d3d12_cmd_pool *pool, uint32_t kind,
                              uint32_t count, void **out_backend_pool,
                              uint32_t *out_index);

/* 某一组查询池的个数、本次复位以来给出的槽数（kind 同
 * d3d12_cmd_pool_query_slot）。没有建出或 kind 不是那两种时返回 0；池复位之后
 * 槽数为 0。复位时某一个查询池的主机复位失败，两组的分配位置与槽数都不动（没
 * 复位成的槽不能再用，下次池复位重试）；失败写一行原因。单测按这两个数核对跨池、
 * 复位复用与销毁后的归零。 */
uint32_t
d3d12_cmd_pool_query_pool_count(const struct d3d12_cmd_pool *pool, uint32_t kind);

uint32_t
d3d12_cmd_pool_query_slots(const struct d3d12_cmd_pool *pool, uint32_t kind);

/* ---- 查询（只读，供命令列表一方与单测使用） -------------------------------- */

/* 池对象是否已经建出（成功返回过 S_OK）。空指针返回 false。 */
bool
d3d12_cmd_pool_is_created(const struct d3d12_cmd_pool *pool);

/* 空闲与已用两条链表的条数。没有建出时返回 0。 */
uint32_t
d3d12_cmd_pool_free_count(const struct d3d12_cmd_pool *pool);

uint32_t
d3d12_cmd_pool_used_count(const struct d3d12_cmd_pool *pool);

/* 正在录制的列表；没有时返回 NULL。 */
struct d3d12_cmd_list *
d3d12_cmd_pool_recording_list(const struct d3d12_cmd_pool *pool);

/* 池是否有一次被提交完成点闸推迟的复位还没补做；没有建出时返回 false。 */
bool
d3d12_cmd_pool_reset_pending(const struct d3d12_cmd_pool *pool);

/* 池上记着的提交点条数（每后端队列至多一项）；没有建出时返回 0。 */
uint32_t
d3d12_cmd_pool_point_count(const struct d3d12_cmd_pool *pool);

/* 临时缓冲：块的条数、本次复位以来交出的字节数。没有建出时返回 0；复位之后字节数
 * 为 0。单测按它们核对跨块、复位复用与销毁后的归零。 */
uint32_t
d3d12_cmd_pool_scratch_block_count(const struct d3d12_cmd_pool *pool);

uint64_t
d3d12_cmd_pool_scratch_bytes(const struct d3d12_cmd_pool *pool);

/* 录制器是否已经建出。空指针返回 false。 */
bool
d3d12_cmd_recorder_is_created(const struct d3d12_cmd_recorder *recorder);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_POOL_H */
