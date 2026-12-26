/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令队列对象的对外接口（模块文档 rk3588gpu-win/docs/d3d12/queues/command-queues/）。
 *
 * 一个 D3D12 命令队列对应内部逻辑设备上的一条 PanVK GPU 队列与它的内核上下文。
 * 本文件声明三个设备核心表项的实现：pfnCalcPrivateCommandQueueSize、
 * pfnCreateCommandQueue（_0050）与 pfnDestroyCommandQueue，以及命令队列表的
 * pfnExecuteCommandLists。队列对象就地构造在运行时给的私有内存
 * （D3D12DDI_HCOMMANDQUEUE 的 pDrvPrivate）里，本模块不另行分配。
 *
 * 建队列的次序：纯函数头 d3d12_queue_rules.h 逐字段校验参数 → 按类型分派：解码与
 * 编码取视频事实与三类判定算出上下文组计划，计划被拒返回 E_INVALIDARG，否则经后端
 * 表的 group_create 在传输的按队列区段内一次建齐上下文组（视频上下文、三条栅栏与
 * 伴随 PanVK 队列）；处理队列与 3D、计算、复制队列同样经后端表的 queue_create 建
 * 一条 PanVK 队列 → 按实际建出的个数记两类未释放计数 → 写建成行（视频队列另写组
 * 的内容）。后端失败时返回它的 HRESULT，计数不变。
 *
 * 优先级固定按 MEDIUM 交给后端：DDI 的创建标志只有全局实时一位，1062 报 0 表示不
 * 支持全局实时队列，因此所有队列按普通优先级建（模块文档 queues/priority/）。
 *
 * 提交的次序：设备已移除时整批丢弃（计数、每台设备第一次丢弃写一行，再按认领报
 * 一次移除码）；未移除时逐张校验可提交对象（struct d3d12_queue_submittable，命令
 * 列表对象以它为首成员）→ 在队列的锁内按列表次序拼接命令缓冲 → 一次交给后端 →
 * 更新提交次数与最后一个信号点。本次调用里有带历史缓冲的列表时，先把它们按列表
 * 次序组进批量标记数据（每张一项，同一张只一项）、写各块历史缓冲的头，交给后端的
 * queue_submit_markers（模块文档 integration/etw-markers/）；一张也没有、或后端表
 * 没有这一项时走同一个 queue_submit，参数与改动前相同。拒绝、没有后端与提交失败
 * 都先把设备置为已移除，再经 pfnSetErrorCb 报一次 D3DDDIERR_DEVICEREMOVED（内存不足
 * 照旧报 E_OUTOFMEMORY、不置位）；此后只计数、不再报（模块文档
 * queues/submission/）。
 *
 * 队列对象对外不透明：字段在 d3d12_queue.c。下面的查询函数只读，供提交入口与
 * 单测使用。
 *
 * 文档：D12-QUE-QUEUE
 */

#ifndef D3D12_QUEUE_H
#define D3D12_QUEUE_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 队列对象：字段在 d3d12_queue.c，本文件只声明它的标记名。 */
struct d3d12_queue;

/* 可提交对象的魔数，取 "SUBM" 的 ASCII 值。命令列表对象以 struct
 * d3d12_queue_submittable 为首成员，pfnExecuteCommandLists 据此把命令列表换算成
 * PanVK 命令缓冲（模块文档 queues/submission/）。 */
#define D3D12_QUEUE_SUBMITTABLE_MAGIC 0x5355424Du

/* 查询堆对象（d3d12_query_heap.h）：提交入口只按指针经那里的函数认领与读取。 */
struct d3d12_query_heap;
struct d3d12_vp_hw_seg;

/* 可提交对象：D12-CMD 的命令列表对象以它为首成员。magic 是上面的常量；closed
 * 由命令列表一侧在录制结束后置上；type 与 queue_flags 用于与队列配对；cmdbufs
 * 是这块内部逻辑设备上录好的 VkCommandBuffer 数组，按不透明指针存放，本模块只
 * 转交、不解引用。结构定义在本文件，命令列表对象以它为首成员。
 *
 * query_heaps 是这张列表录制时用到、录制时还没有初始化的时间戳查询堆（EndQuery
 * 与 ResolveQueryData 记下，同一个堆只记一次）。提交入口逐个认领：第一次认领到
 * 的堆在本批最前面整池复位并逐下标写一次时间戳（模块文档
 * rk3588gpu-win/docs/d3d12/commands/timestamp-queries/）。query_heap_count 为 0 时
 * query_heaps 可以为空。
 *
 * vp_hw_seg_count 与 vp_hw_segs 是视频处理列表录下的硬件段记录（没有段时为 0
 * 与 NULL）；cmdbufs 只列主线命令缓冲，段内后备命令缓冲放在各段记录里。
 *
 * reserved_writes 是这张列表录制时作写目的的保留资源（只在层级 2 记，同一份只记
 * 一次）：拷贝、解析、块拷贝与查询解析这些不要求资源带渲染目标、深度模板或无序
 * 访问标志的写入口记下，提交入口在应用的批交出之后把它们的零页也填回 0
 * （d3d12_reserved_zero_pages_clear）。reserved_write_count 为 0 时
 * reserved_writes 可以为空。 */
struct d3d12_resource;
struct d3d12_cmd_pool;

struct d3d12_queue_submittable {
   uint32_t magic;
   bool closed;
   D3D12DDI_COMMAND_LIST_TYPE type;
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags;
   uint32_t cmdbuf_count;
   void *const *cmdbufs;
   uint32_t query_heap_count;
   struct d3d12_query_heap *const *query_heaps;
   uint32_t vp_hw_seg_count;
   const struct d3d12_vp_hw_seg *const *vp_hw_segs;
   uint32_t reserved_write_count;
   const struct d3d12_resource *const *reserved_writes;
   /* 这张列表取用命令缓冲的池（复位成功时记下，Close 不清：提交入口据此把本批
    * 最后提交点记到池上；池销毁时清掉，列表销毁时也清）。Bundle 列表不用它。 */
   struct d3d12_cmd_pool *pool;
   /* 录制成功时记下所属池当时的复位世代号（d3d12_cmd_pool_reset_generation）。
    * 池被 pfnResetCommandPool 复位之后世代号前进：旧列表再被提交就是违约，
    * 提交入口整批拒绝（ISS-UMC-KMOD-T564 的 B2，见 d3d12_queue.c）。世代号取自
    * 进程内单调计数、不复用，所以池销毁之后私有内存被新池复用也不会与旧列表
    * 的世代相撞。校验经进程注册表查池，不解引用可能悬空的 submit.pool。Bundle
    * 列表与测试的假对象不用它（0；submit.pool 为空时跳过校验）。 */
   uint32_t pool_reset_gen;
   /* 这张列表已 Close 且尚未提交：Close 成功时置真并给池的已 Close 未提交计数
    * 加一，成功提交、复位列表、销毁列表或所属池复位之后清掉（ISS-UMC-KMOD-
    * T564：池复位/销毁的计数原因行用，不阻断合法的复位）。 */
   bool pool_closed_counted;
};

/* 队列对象的私有内存字节数。pfnCalcPrivateCommandQueueSize 返回它：对象大小只
 * 取决于本模块的结构，与队列描述无关。 */
SIZE_T
d3d12_queue_private_size(void);

/* pfnCalcPrivateCommandQueueSize。pArgs 为空时写一行原因并返回 0；否则返回
 * d3d12_queue_private_size()。参数是否可用由随后的 pfnCreateCommandQueue 判定，
 * 返回值装不下错误码。 */
SIZE_T APIENTRY
d3d12_queue_calc_private_size(D3D12DDI_HDEVICE hDevice,
                              const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *pArgs);

/* pfnCreateCommandQueue。hQueue.pDrvPrivate 是运行时给的私有内存，hRTQueue.handle
 * 是这条队列的运行时命令队列句柄。参数先按 d3d12_queue_rules.h 的规则校验，通过
 * 后按类型分派：解码与编码队列取视频事实与三类判定算出上下文组计划，计划被拒回
 * E_INVALIDARG 并写原因；否则经后端表的 group_create 一次建齐组，伴随 PanVK 队列
 * 就是这条队列的后端队列。处理队列与 3D、计算、复制队列经后端表的 queue_create
 * 建一条 PanVK 队列。
 *
 * 成功时把队列对象就地构造在私有内存里、按实际建出的个数记上下文与同步对象两类
 * 计数，并写一行建成行（类型、节点掩码、创建标志）；视频队列另按角色各写一行组
 * 的内容（角色、节点序、单元号、句柄与建成耗时）。校验失败返回 E_INVALIDARG；后端
 * 缺失返回 E_FAIL；后端建队列或建组失败返回它的 HRESULT，计数不变。 */
HRESULT APIENTRY
d3d12_queue_create(D3D12DDI_HDEVICE hDevice,
                   const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *pArgs,
                   D3D12DDI_HCOMMANDQUEUE hQueue,
                   D3D12DDI_HRTCOMMANDQUEUE hRTQueue);

/* pfnDestroyCommandQueue。经后端表拆队列：视频队列经 group_destroy 按建立的相反
 * 次序拆（伴随队列 → 三条栅栏 → 视频上下文逆序），其余队列经 queue_destroy 拆
 * PanVK 队列。两类计数各减一，写一行销毁行（提交次数与最后一个信号点）。设备已
 * 移除时把这一点告诉后端（视频队列作 skip_wait），据此跳过等最后一个信号点；
 * queue_destroy 交回 DXGI_ERROR_DEVICE_REMOVED 或 DXGI_ERROR_WAIT_TIMEOUT 时把
 * 设备置为已移除（超时说明队列已不再完成：拆队列最多等 10 秒）。拆队列属 NoErrors
 * 一类，不调 pfnSetErrorCb。hQueue 为空或对象没有建出时只写一行原因，不改计数。 */
void APIENTRY
d3d12_queue_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDQUEUE hQueue);

/* pfnExecuteCommandLists。hQueue 是建出的队列对象；Count 为 0 时什么都不做，
 * 不提交、不推进完成时间线。
 *
 * 设备已移除（本设备的移除标志已置位，或后端 device_lost 查询为真）时整批丢弃，
 * 不校验列表、不交给后端：丢弃的批数加一，每台设备第一次丢弃写一行，再按认领报
 * 一次 D3DDDIERR_DEVICEREMOVED，认领失败的只计数。
 *
 * 未移除时逐张校验可提交对象（句柄非空、魔数、已关闭、DIRECT、队列类型与队列相
 * 同、命令缓冲数组与条数一致），任一张不合格时整批不交，写一行第几张、字段与取
 * 值；Count 非 0 而列表数组为空、没有队列后端时同样整批不交。这三类都先把设备置
 * 为已移除（记录第一次置位的入口与原因种类），再按认领报一次
 * D3DDDIERR_DEVICEREMOVED。合格时按列表次序拼接命令缓冲，在队列的锁内认领各列表
 * 记下的查询堆（d3d12_query_heap_claim_init，同一个堆在所有队列上只认领到一次），
 * 把认领到的堆的后端查询池与命令缓冲一次交给后端，后端在本批最前面初始化这些
 * 池；后端失败（含初始化失败）时按 d3d12_removed_submit_report 折算：内存不足报
 * E_OUTOFMEMORY、不置位，其余置位后按认领报一次 D3DDDIERR_DEVICEREMOVED；提交
 * 次数与最后一个点不前进。本次调用里有带历史缓冲的列表时（模块文档
 * integration/etw-markers/），同一处先组批量标记数据、写历史缓冲头，再调后端的
 * queue_submit_markers；没有时与改动前一样调 queue_submit。
 *
 * 主机内存不足以拼接命令缓冲或认领名单时只报 E_OUTOFMEMORY，不置位、不认领。经
 * pfnSetErrorCb 只报这两种：本 DDI 属于可能内存不足的一类，运行时把其余错误码当
 * 作驱动的关键错误并移除设备（d3d12_queue.c 的 report_error）。回报都在队列锁
 * 外。 */
void APIENTRY
d3d12_queue_execute_command_lists(D3D12DDI_HCOMMANDQUEUE hQueue, UINT Count,
                                  const D3D12DDI_HCOMMANDLIST *pCommandLists);

/* 队列对象是否已经建出（成功返回过 S_OK）。空指针返回 false。 */
bool
d3d12_queue_is_created(const struct d3d12_queue *queue);

/* 建队列时收下的 QueueFlags、运行时命令队列句柄与后端交回的队列。queue 为空或
 * 没有建出时分别返回 0 与 NULL。 */
D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_queue_flags(const struct d3d12_queue *queue);

void *
d3d12_queue_rt_handle(const struct d3d12_queue *queue);

void *
d3d12_queue_backend_queue(const struct d3d12_queue *queue);

/* 队列的上下文组（解码与编码队列才有）：建组时经后端表 group_create 交回的组，
 * 其余队列为 NULL。提交与拆队列的路径按它取伴随队列与三条栅栏；返回的指针在队列
 * 拆掉之前有效，调用方不释放它。队列为空或没有建出时返回 NULL。 */
void *
d3d12_queue_video_group(const struct d3d12_queue *queue);

/* 提交次数与最后一个信号点。建出之后、第一次提交之前都是 0；提交入口在队列的
 * 锁内更新这两个字段（模块文档 queues/submission/）。 */
uint64_t
d3d12_queue_submissions(const struct d3d12_queue *queue);

uint64_t
d3d12_queue_last_point(const struct d3d12_queue *queue);

/* 把本设备的提交点提供者注册给内部 PanVK 逻辑设备（私有 BO 延迟释放表与 BO
 * 缓存用，见 panvk_priv_bo_retire.h）：点取各非视频队列原子发布的 last_point，键
 * 是设备级稳定槽的地址（不随后端队列销毁悬空），完成判据直读该队列的完成时间线
 * （无内核、不取提交锁）。建设备时逻辑设备建成之后调一次；只给真 PanVK 后端
 * 注册（单测假后端不注册）。 */
struct d3d12_device;
void
d3d12_queue_install_points_provider(struct d3d12_device *dev);

/* 按提交点键判一个点是否完成（稳定槽键；单测假后端的假键回退假的
 * queue_point_done 替身）：S_OK = 已完成（含槽已 GONE/FREE），S_FALSE = 未完成，
 * 其余 = 后端查询失败。生产路径直读槽里存下的完成时间线，纯 CPU、不进内核。 */
HRESULT
d3d12_queue_point_done_key(struct d3d12_device *dev, const void *key,
                           uint64_t point);

/* 等本设备全部非视频队列的当前最后提交点完成（最多 timeout_ms 毫秒；全完成/
 * 没有可查入口回 true，超时回 false）。应用堆销毁前调用。 */
bool
d3d12_queue_wait_all_points(struct d3d12_device *dev, unsigned timeout_ms);

/* 提交点提供者（d3d12_queue_install_points_provider 注册给 panvk 私有 BO 延迟
 * 释放表的两个回调）的只读测试入口：直接走同一对 d3d12_retire_points /
 * d3d12_retire_point_done。点表每项与 panvk 的 struct panvk_retire_point 同布局
 * （key 是设备级稳定槽的地址，不随后端队列销毁失效；point 是该队列最后提交点）。
 * 只供单测，驱动代码不使用。 */
struct d3d12_retire_point {
   const void *key;
   uint64_t point;
};

unsigned
d3d12_queue_retire_points_for_test(struct d3d12_device *dev,
                                   struct d3d12_retire_point *out,
                                   unsigned max);

bool
d3d12_queue_retire_point_done_for_test(struct d3d12_device *dev,
                                       const void *key, uint64_t point);

/* Blt 呈现的中转资源挂在队列上（d3d12_present_staging.c 读写，队列模块不解释）：
 * 回答槽的地址，队列为空或没有建出时返回 NULL。拆队列时在后端等到最后一个提交点
 * 之后经 d3d12_present_staging_release_queue 释放。 */
void **
d3d12_queue_present_staging_slot(struct d3d12_queue *queue);

/* 呈现要的两项句柄：队列内核上下文的运行时 HANDLE 与组的硬件队列（模块文档
 * rk3588gpu-win/docs/d3d12/present/flip-present/）。翻页呈现的 pfnPresent 把它们填进呈现回调的
 * 两个出参。
 *
 * 只读查询：不改队列对象的字段，也不改内核的组状态，经后端表的 queue_present_handles
 * 转给 PanVK 一侧。三个输出先清零：out_rt_context 为队列的运行时上下文（设备不是
 * 经 D3D 运行时回调建的时候为空），out_has_hw_queue 为假时 out_hw_queue 写 0（系统
 * 没有打开硬件调度，或组没有队列记录）。
 *
 * 建出的队列返回 S_OK；队列为空、没有建出或后端没有这一项时返回 E_FAIL，三个输出
 * 保持清零（原因由 PanVK 一侧或本函数写出）。 */
HRESULT
d3d12_queue_present_handles(const struct d3d12_queue *queue,
                            void **out_rt_context, uint64_t *out_hw_queue,
                            bool *out_has_hw_queue);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_QUEUE_H */
