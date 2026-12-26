/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令列表对象的私有头（模块文档 rk3588gpu-win/docs/d3d12/commands/command-lists/）。
 *
 * 只给 d3d12_cmd_list.c（生命周期、选表与根参数入口）与 d3d12_cmd_list_state.c
 * （状态、录制入口的解析、出错上报与访问器）两个文件包含；别的模块与单测不包含
 * 它，要看对象内部只经 d3d12_cmd_list.h 与各模块头里的访问器。
 *
 * 内容：列表对象的魔数与 struct d3d12_cmd_list 本身；钩子表
 * struct d3d12_cmd_list_hooks（状态层对录制模块的调用一律经它走，实例由
 * d3d12_cmd_list.c 在建列表时装上，状态层只知道"这一步要结束、要复位"）；两个文件
 * 共用的五个小助手（static inline，都不写日志）；出错上报的两个函数（定义在
 * d3d12_cmd_list_state.c：两者都写日志、取核心层回调，只留一份定义）。
 *
 * 文档：D12-CMD-LIST
 */

#ifndef D3D12_CMD_LIST_STATE_H
#define D3D12_CMD_LIST_STATE_H

#include "d3d12_cmd_list.h"

#include "d3d12_queue.h"
#include "d3d12_cmd_root.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_rpass.h"
#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_query.h"
#include "d3d12_cmd_predicate.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 对象只存指针的类型：定义在各自的头里，本头只前置声明。 */
struct d3d12_cmd_draw_state;
struct d3d12_cmd_list_hooks;
struct d3d12_cmd_rt_targets;
struct d3d12_marker_list_state;
struct d3d12_query_heap;
struct d3d12_resource;
struct d3d12_vp_hw_seg;

/* 列表对象的魔数，取 "CLST" 的 ASCII 值。建出时置上，拆掉时清掉；销毁与查询
 * 据此判断对象是否建出。 */
#define D3D12_CMD_LIST_MAGIC 0x54534C43u

/* 列表对象：字段对模块外不透明。submit 是首成员（提交入口按它读）；cmdbuf 是
 * 当前命令缓冲，复位成功时记下，销毁时清掉；pool 是它所在的池，只在录制期间
 * 非空：复位成功时记下，关闭结束命令缓冲之后、池销毁时（池一方调
 * d3d12_cmd_list_pool_destroyed）与销毁时清掉。cmdbuf_open 表示当前命令缓冲
 * 还没有结束（关闭还没有调过后端的 cmdbuf_end），出错态的关闭据此决定是否仍要
 * 结束。 */
struct d3d12_cmd_list {
   struct d3d12_queue_submittable submit; /* 可提交对象，首成员 */
   uint32_t magic;
   struct d3d12_device *dev;
   const struct d3d12_cmd_list_hooks *hooks; /* 由建列表装上，见钩子表
                                              * （struct d3d12_cmd_list_hooks，
                                              * 本头下文） */
   enum d3d12_cmd_list_state state;
   D3D12DDI_COMMAND_LIST_FLAGS flags; /* 建立与复位参数记下、忽略 */
   UINT64 id;
   UINT node_mask;
   D3D12DDI_HRTCOMMANDLIST h_rt_command_list; /* 两个错误回调的运行时句柄 */
   void *cmdbuf_slot[1];  /* 快路径：无硬件段时 submit.cmdbufs 指向这里，不走 CPU 堆 */
   void **cmdbuf_array;   /* 有硬件段时从池 CPU 内存区分配的主线命令缓冲数组 */
   uint32_t cmdbuf_capacity; /* 快路径为 1；扩容后为 cmdbuf_array 容量 */
   const struct d3d12_vp_hw_seg **vp_hw_segs; /* 段记录指针数组，池 CPU 内存区分配 */
   uint32_t vp_hw_seg_capacity;
   bool vp_hw_in_fallback; /* 已调 seg_begin 切进后备命令缓冲，等待 seg_end */
   struct d3d12_cmd_pool *pool;
   void *cmdbuf;
   bool cmdbuf_open;
   const void *pipeline; /* 当前管线状态：pfnSetPipelineState 或
                          * pfnSetPipelineState1 存下的句柄，后设者替换前者 */
   bool pipeline_is_raytracing; /* 上面的句柄来自 pfnSetPipelineState1（光追
                                 * 状态对象），不是计算或图形管线状态 */
   const void *compute_bound; /* 当前命令缓冲里绑着的计算着色器所属的管线
                               * 状态（派发的重绑记账）：绑定成功后由派发
                               * 记下；复位取用新命令缓冲时清空；内部计算
                               * 着色器的派发助手绑了内部着色器后清空。 */
   const void *gfx_bound; /* 已交给当前命令缓冲的图形管线状态（绘制的重交记
                           * 账，d3d12_cmd_draw.h）：编译结果与状态摘要交进
                           * 当前命令缓冲成功后由绘制一侧记下；复位取用新
                           * 命令缓冲时清空，下一次绘制重新交。 */
   void *rt_bound; /* 当前命令缓冲里绑着的后端光追管线（光追派发的重绑记账，
                   * d3d12_cmd_rays.h）：绑成功后由 pfnDispatchRays 记下；复位
                   * 取用新命令缓冲时清空；空指针表示这个命令缓冲里还没有绑
                   * 过光追管线。 */
   uint32_t rt_stack; /* 与 rt_bound 一起记的栈大小（字节），0 表示这个命令
                       * 缓冲里还没有设过：要设的值与它不同就再设一次。 */
   unsigned gfx_variant; /* 与 gfx_bound 一起记的视图实例化变体下标（带实例掩
                          * 码标志的管线状态按层掩码的非空子集各编一份，绘制
                          * 按有效层掩码算出的下标取那一份）：下标不同也要重
                          * 交。单视图的管线状态恒为 0。 */
   bool error_reported;  /* 本次录制是否已经报过错 */
   struct d3d12_root_heaps root_heaps; /* 当前的两块着色器可见堆与推常量归属
                                        * （两绑定点共用，d3d12_cmd_root.h） */
   struct d3d12_root_state root_state; /* 计算绑定点的根参数状态 */
   struct d3d12_root_state gfx_root_state; /* 图形绑定点的根参数状态 */
   struct d3d12_cmd_rt_targets *rt_targets; /* 渲染目标绑定快照（d3d12_cmd_rt.h）：
                                             * 首次设渲染目标时按需分配，复位
                                             * 清内容不释放，销毁时释放；空
                                             * 指针表示还没有绑定过。 */
   struct d3d12_cmd_pass pass; /* 渲染通道状态（d3d12_cmd_pass.h）：通道开着
                                * 与否、开通道时的附件快照；快照首次开通道
                                * 时按需分配，复位清内容不释放，销毁释放。
                                * 两个公共解析回真之前与关闭录全屏障之前结
                                * 束开着的通道，复位视为已关。 */
   struct d3d12_cmd_rpass_state rpass; /* 显式渲染通道的状态（d3d12_cmd_rpass.h）：
                                        * 通道的标志与两面、结束时要做的解析清单
                                        * （深拷贝，按需分配）；复位与销毁释放清
                                        * 单，复位清状态。关闭时通道还开着按现有
                                        * 通道关闭的结束处理。 */
   struct d3d12_cmd_draw_state *draw_state; /* 输入装配的状态（d3d12_cmd_draw.h）：
                                             * 拓扑、索引缓冲与顶点缓冲槽的
                                             * 换算取值与脏位；首次存参数时
                                             * 按需分配，复位清内容不释放，
                                             * 销毁时释放；空指针表示还没有
                                             * 存过输入装配参数（绘制一侧
                                             * 按全脏对待）。 */
   struct d3d12_query_heap **query_heaps; /* 录制时用到、还没有初始化的时间戳
                                           * 查询堆（submit.query_heaps 指向
                                           * 这里）：EndQuery 与
                                           * ResolveQueryData 记下，同一个
                                           * 堆只记一次；复位清个数不释放，
                                           * 销毁时释放。 */
   uint32_t query_heap_capacity;
   const struct d3d12_resource **reserved_writes; /* 录制时作写目的的保留资源
                                                   * （submit.reserved_writes 指向
                                                   * 这里，层级 2 才记）：同一份只
                                                   * 记一次；复位清个数不释放，
                                                   * 销毁时释放。 */
   uint32_t reserved_write_capacity;
   struct d3d12_cmd_bundle bundle; /* Bundle 列表的命令包（d3d12_cmd_bundle.h）：
                                   * 建立时置空、复位清空并保留块、关闭冻结、
                                   * 销毁释放全部块。直接列表不用它。 */
   struct d3d12_cmd_query_tables query_tables; /* 遮挡查询的两张表
                                               * （d3d12_cmd_query.h）：活动查询
                                               * 与待汇集的段，另含汇集的表用
                                               * 的一块宿主机内存。首次
                                               * BeginQuery 时按需堆分配，复位
                                               * 清个数不释放，销毁时释放；随
                                               * 列表关闭与遮挡堆的解析汇集。 */
   struct d3d12_cmd_so_state *so; /* 流输出状态（d3d12_cmd_so.h）：四个捕获窗口
                                   * 槽的绑定、变换反馈是否活动与活动时的计数缓
                                   * 冲；第一次用到流输出时按需分配，复位清空、
                                   * 销毁时释放；空指针表示这条列表没有用过流输
                                   * 出。 */
   struct d3d12_cmd_predicate predicate; /* 谓词状态（d3d12_cmd_predicate.h）：
                                          * SetPredication 设下的 32 位解析结果
                                          * （命令池临时缓冲里的缓冲与偏移）；
                                          * 复位、销毁与池销毁时清空。 */
   bool rt_batch_enabled; /* 建列表时读到的 RK_D3D12_RT_BATCH 判定：1 时连续的
                           * 构建攒进下面的待建批（d3d12_rt_batch.h），0 时照
                           * 起点每份各调一次后端。 */
   struct d3d12_rt_batch *rt_batch; /* 待建批（d3d12_rt_batch.h）：第一次追加
                                     * 时按需堆分配，冲刷清空、复位丢弃、销毁释
                                     * 放；空指针表示还没有攒过构建。 */
   struct d3d12_marker_list_state *markers; /* ETW 标记的状态（d3d12_marker.h，
                                             * 模块文档 integration/etw-markers/）：
                                             * 列表带 ENABLE_MARKERS 时第一次进入
                                             * 录制按需分配，记录标记的低 32 位与
                                             * 自己的查询池、历史缓冲；资源跟着
                                             * 列表，复位只清计数，销毁时拆除。
                                             * 空指针表示还没有进入过带标记的录制。 */
};

/* ---- 钩子表 ---------------------------------------------------------------- */

/* 状态层对录制模块的调用。状态、解析与访问器在 d3d12_cmd_list_state.c，核心文件
 * （命令池、谓词、内部着色器、标记、队列、视频处理等）经它们取列表；它们若点名调
 * 用渲染通道、显式通道、待建批、命令包与绘制的函数，录制模块就经状态层被拉进同一
 * 个调用环。所以这几步一律经列表对象上的这张表走：表的实例在 d3d12_cmd_list.c，
 * 建列表时（pfnCreateCommandList 清零之后、写魔数之前）装进 list->hooks，此后不再
 * 改；销毁不清它（魔数已清）。字段的签名与被调函数逐字相同，调用点不判空：只会走到
 * 已建出的列表。各模块的复位语义留在各自的文件里，状态层只知道"在这一步要做"。 */
struct d3d12_cmd_list_hooks {
   /* d3d12_cmd_pass_end（d3d12_cmd_pass.c）：end_pass 为真的解析与硬件段换命令缓冲之前结束开着的通道。 */
   bool (*pass_end)(struct d3d12_cmd_pass *pass, D3D12DDI_HCOMMANDLIST hCommandList,
                    struct d3d12_device *dev, void *cmdbuf);
   /* d3d12_cmd_pass_flush_pending（d3d12_cmd_pass.c）：紧接上一项之后兑现全部待清。 */
   bool (*pass_flush_pending)(struct d3d12_cmd_pass *pass, D3D12DDI_HCOMMANDLIST hCommandList,
                              struct d3d12_device *dev, void *cmdbuf);
   /* d3d12_cmd_pass_reset（d3d12_cmd_pass.c）：换命令缓冲之后与池销毁时，渲染通道视为已关。 */
   void (*pass_reset)(struct d3d12_cmd_pass *pass);
   /* d3d12_cmd_rpass_reset（d3d12_cmd_rpass.c）：池销毁时清显式渲染通道的状态与解析清单。 */
   void (*rpass_reset)(struct d3d12_cmd_rpass_state *state);
   /* d3d12_rt_batch_clear（d3d12_cmd_rtas.c）：待建批交出之后、丢弃时与池销毁时清空批。 */
   void (*rt_batch_clear)(struct d3d12_rt_batch *batch);
   /* d3d12_cmd_bundle_fail（d3d12_cmd_bundle.c）：Bundle 列表进入出错态时命令包跟着进入出错态。 */
   void (*bundle_fail)(struct d3d12_cmd_bundle *bundle);
   /* d3d12_cmd_draw_dirty_graphics（d3d12_cmd_draw.c）：换命令缓冲之后把输入装配的图形状态置脏。 */
   void (*draw_dirty_graphics)(struct d3d12_cmd_list *list);
};

/* ---- 两个文件共用的小助手 -------------------------------------------------- */

/* 列表复位、池销毁与建立共用的主线/硬件段重置：回到单槽 cmdbuf_slot[1] 快路径，
 * 不走堆释放（分段数组来自池的线性 CPU 内存区）。 */
static inline void
cmd_list_reset_segments(struct d3d12_cmd_list *list, void *first_cmdbuf)
{
   list->cmdbuf_slot[0] = first_cmdbuf;
   list->cmdbuf_array = NULL;
   list->cmdbuf_capacity = 1u;
   list->submit.cmdbufs = list->cmdbuf_slot;
   list->submit.cmdbuf_count = first_cmdbuf != NULL ? 1u : 0u;
   list->vp_hw_segs = NULL;
   list->vp_hw_seg_capacity = 0u;
   list->submit.vp_hw_segs = NULL;
   list->submit.vp_hw_seg_count = 0u;
   list->vp_hw_in_fallback = false;
}

/* 日志行里的状态名。 */
static inline const char *
cmd_list_state_name(enum d3d12_cmd_list_state state)
{
   switch (state) {
   case D3D12_CMD_LIST_STATE_CREATED:
      return "created";
   case D3D12_CMD_LIST_STATE_RECORDING:
      return "recording";
   case D3D12_CMD_LIST_STATE_CLOSED:
      return "closed";
   case D3D12_CMD_LIST_STATE_ERROR:
      return "error";
   }
   return "unknown";
}

/* 对象校验：句柄非空且对象建出。调用方对没有建出的对象写一行原因后返回。 */
static inline struct d3d12_cmd_list *
cmd_list_from_handle(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_cmd_list *list = (struct d3d12_cmd_list *)hCommandList.pDrvPrivate;

   return list != NULL && list->magic == D3D12_CMD_LIST_MAGIC ? list : NULL;
}

/* 这张列表是不是 Bundle。建出的对象只按建立时收下的 Type 判断。 */
static inline bool
cmd_list_is_bundle(const struct d3d12_cmd_list *list)
{
   return list != NULL &&
          list->submit.type == D3D12DDI_COMMAND_LIST_TYPE_BUNDLE;
}

/* 句柄指向的私有内存开头的魔数，写进"没有建出"一行；私有内存为空时写 0。 */
static inline unsigned
cmd_list_magic_of(D3D12DDI_HCOMMANDLIST hCommandList)
{
   const struct d3d12_cmd_list *list =
      (const struct d3d12_cmd_list *)hCommandList.pDrvPrivate;

   return list != NULL ? (unsigned)list->magic : 0;
}

/* ---- 出错上报（定义在 d3d12_cmd_list_state.c） ------------------------------- */

/* 经核心层回调把列表的错误交给运行时（pfnSetCommandListErrorCb，
 * D3D12DDI_HRTCOMMANDLIST 加 HRESULT）。回调缺失时只写一行原因：本档没有核心
 * 层回调表，运行时也收不到错误。复位阶段的失败（d3d12_cmd_list.c）直接调它。 */
void
d3d12_cmd_list_report_error(const struct d3d12_cmd_list *list, HRESULT hr);

/* 进入出错态（转换表：录制态的后端失败接受，出错态的重复失败被拒即无事）。
 * Bundle 列表的命令包经钩子表跟着进入出错态。每张列表每次录制只报一次：报过就
 * 不再调回调。 */
void
d3d12_cmd_list_enter_error(struct d3d12_cmd_list *list, HRESULT hr);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_LIST_STATE_H */
