/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-LIST
 */

/*
 * 命令列表对象的实现（模块文档 rk3588gpu-win/docs/d3d12/commands/command-lists/）。
 *
 * 本文件实现命令列表的三个设备核心表项与命令列表表已实现的二十二项（关闭、
 * 复位、设管线状态、设标记、设受保护资源会话、计算根参数九项、图形根参数七项
 * 与设渲染目标）。设谓词（下标 23）的入口在 d3d12_cmd_predicate.c，谓词状态在
 * 本文件的对象里，经文件末的访问器交给它。
 * 列表对象就地构造在运行时给的私有内存里，以可提交对象
 * （struct d3d12_queue_submittable，d3d12_queue.h）为首成员：D12-QUE 的提交
 * 入口把句柄的 pDrvPrivate 直接当作可提交对象读，closed 为假或 cmdbufs 与条
 * 数不符的列表整批拒绝。派发（d3d12_cmd_dispatch.c）经文件末尾的派发入口取
 * 列表对象：读存下的管线状态、经 d3d12_root_apply_compute 上传可写的根参数状
 * 态、按重绑的记账决定要不要重新绑编译结果；绘制（d3d12_cmd_draw.c）以同一写法经
 * d3d12_root_apply_graphics 上传图形绑定点的状态。
 *
 * 对象内嵌根参数的三份状态（d3d12_cmd_root.h，D12-BIND 留下的接口）：堆状态
 * struct d3d12_root_heaps 与计算、图形各一份 struct d3d12_root_state；另持有
 * 渲染目标绑定快照（struct d3d12_cmd_rt_targets，d3d12_cmd_rt.h，D12-RT-BIND
 * 的接口）——快照约 520 字节，按需堆分配（首次设渲染目标时），对象只持指
 * 针，多数只做计算的列表不必付这一份；与渲染通道的状态（struct
 * d3d12_cmd_pass，d3d12_cmd_pass.h，D12-RT-PASS 的接口）：通道开着与否与开
 * 通道时的附件快照，快照同样按需堆分配；与输入装配的状态（struct
 * d3d12_cmd_draw_state，d3d12_cmd_draw.h，D12-DRAW-DRAW 的接口）：拓扑、索引
 * 缓冲与顶点缓冲槽的换算取值与脏位，同样按需堆分配（首次存参数时）。计算根
 * 参数九项（下标 30、31、33、35、37、39、41、43、50）与图形根参数七项（下标
 * 32、34、36、38、40、42、44）只把命令列表句柄换成各自绑定点的状态再调那里
 * 的设置函数，参数校验与写原因都在那一侧；设渲染目标（下标 48）把 RTV、DSV
 * 的记录复制进这份快照（实现在 d3d12_cmd_rt.c）；设管线状态（下标 29）存句
 * 柄并把图形状态置脏（d3d12_cmd_draw.h）；输入装配三项（下标 24、45、46，
 * 实现在 d3d12_cmd_draw.c）把换算后的取值存进输入装配的状态；两者与
 * SetDescriptorHeaps 共用只存状态的先导 d3d12_cmd_list_bind_target，
 * ClearRootArguments 为计算与图形绑定点共用，后者清两份根参数状态。复位成功
 * 时先重置（回到初始）再作废（新命令缓冲里还没有绑定与推常量），两个绑定点
 * 都处理，绑定快照清内容不释放（新一次录制里没有绑定渲染目标），输入装配的
 * 状态清内容并置全脏（新命令缓冲里没有拓扑与绑定），渲染通道视为已关（新命
 * 令缓冲里没有通道），复位失败时状态不变。
 *
 * 四态与转换（design.md"状态转换"，表在 d3d12_cmd_rules.h，规则照
 * vkd3d-proton）：已建、录制、已关闭、出错。复位只在已建与已关闭态接受，录制
 * 中（录制态与出错态）的复位被拒并经回调报 E_FAIL；录制入口（设管线状态、设
 * 标记、计算根参数九项、图形根参数七项与设渲染目标）只在录制态起作用，出错态
 * 按"忽略"接受；关闭在录制态与出错态都结束命令缓冲并进入已关闭态，只有无错
 * 关闭置 closed，出错的列表 closed 保持假、提交据此整批拒绝，之后仍然复位、
 * 重新录制。
 *
 * 命令缓冲的归属在命令池一方（d3d12_cmd_pool.c）：复位经 d3d12_cmd_pool_acquire
 * 从录制器当时的目标池取用并登记；关闭经 d3d12_cmd_pool_recording_end 结束并
 * 解除登记；销毁经 d3d12_cmd_pool_release_recording 只解除登记。列表复位与销毁
 * 都不交还旧命令缓冲——D3D12 允许列表执行之后、GPU 完成之前立即复位。
 *
 * Bundle 列表（Type 为 BUNDLE）的四步转到命令包对象（d3d12_cmd_bundle.h）：建
 * 立时置空，复位时清空并保留块，关闭时冻结，销毁时释放全部块；不取命令缓冲，
 * 也不建后端的命令缓冲。状态门与直接列表相同（复位只在已建与已关闭态接受，出
 * 错态关闭进入已关闭态之后可以复位），因此 Bundle 的四处与直接列表共用同一份
 * 转换表。四处与复位时的录制器目标池各写一行关键行（前缀 "bundle create"、
 * "bundle set pool"、"bundle reset"、"bundle close"、"bundle destroy"），供开
 * 发板核对运行时对 Bundle 的调用次序。
 *
 * 建列表时经适配器的只读查询取 0 号命令列表表的运行时表句柄（开发板实测
 * TableNum=0），调运行时的 pfnSetCommandListDDITableCb 选表（照微软示例驱动的
 * 做法，模块文档 platform.md）。处理列表（QueueFlags 的 VIDEO_PROCESS 位）也
 * 在本文件构造 3D 列表对象，选表换成处理列表表；解码与编码列表是另一种对象
 * （d3d12_video_list.c，记录存在分配器的 CPU 内存里），建、拆、复位、关闭按
 * QueueFlags 或对象魔数分派到那一边。设备存活期间持有适配器对象的一个引用
 * （d3d12_adapter.c），运行时先调 CloseAdapter 之后这次查询读到的对象仍然有效
 * （模块文档 loading/device/）。
 *
 * 文件末尾还有命令列表表其余各项共用的入口（d3d12_cmd_list.h）：只存状态的
 * 先导（按转换表核对录制态并交出列表对象）、它的设备取用（输入装配的地址换
 * 算要设备上的查找表）、录制入口的解析（按转换表核对录制态并交出设备与当前
 * 命令缓冲）与后端失败的回报，根参数十六项、设渲染目标、输入装配三项、拷贝、
 * 屏障、查询、派发等各项的实现经它们取本对象，不在各自的文件里重复状态核对。
 * 两个公共解析回真之前结束开着的渲染通道（渲染通道的推断在
 * d3d12_cmd_pass.c）：拷贝、屏障、派发、立即写入与时间戳等写
 * 入命令缓冲的命令不能落在通道里；关闭在录全屏障之前结束，复位视为已关。
 *
 * 错误回报：复位阶段的失败与录制中的后端失败都经运行时的
 * pfnSetCommandListErrorCb(hRTCommandList, hr) 交给运行时；录制中的失败每张
 * 列表每次录制只报一次，出错态保持到关闭。每个拒绝写出对象、字段与取值，同一
 * 原因只在第一次出现时写出、之后计数（tasks/process.md 第 4 节）。
 *
 * 待建批（RK_D3D12_RT_BATCH 为 1 时的光追构建，d3d12_rt_batch.h）：列表持有一
 * 份（第一次追加时按需堆分配）。别的写命令缓冲的入口在交出列表之前冲刷（构建
 * 入口自己取列表时不冲刷，见 d3d12_cmd_list_build_target），Close 在结束通道与
 * 兑现待清之后、全屏障之前冲刷，Reset 与池销毁丢弃，销毁时释放。
 *
 * ETW 标记（d3d12_marker.h，模块文档 integration/etw-markers/）：带
 * ENABLE_MARKERS 的直接列表在建成与每次复位时按判定按需建自己的时间戳查询池与
 * 历史缓冲（进入录制时清计数并写开始时间戳），pfnSetMarker 记低位并写时间戳，
 * 关闭时写结束时间戳并一次拷进历史缓冲，销毁时按相反次序拆除。不带标记的列表
 * 与判定为关时逐字节与改动前相同。标记数据经 d3d12_cmd_list_marker_view 交给
 * 提交入口。
 */

#include "d3d12_cmd_list.h"

#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_query.h"
#include "d3d12_cmd_root.h"
#include "d3d12_cmd_rpass.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_cmd_so.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_marker.h"
#include "d3d12_query_heap.h"
#include "d3d12_queue.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_rt_batch.h"
#include "d3d12_video_list.h"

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

/* 列表复位、池销毁与建立共用的主线/硬件段重置：回到单槽 cmdbuf_slot[1] 快路径，
 * 不走堆释放（分段数组来自池的线性 CPU 内存区）。 */
static void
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

/* 换命令缓冲之后清空按命令缓冲记的状态，查询堆与列表级状态保留。 */
static void
cmd_list_invalidate_cmdbuf_state(struct d3d12_cmd_list *list)
{
   list->compute_bound = NULL;
   list->gfx_bound = NULL;
   list->gfx_variant = 0u;
   list->rt_bound = NULL;
   list->rt_stack = 0u;
   d3d12_cmd_root_invalidate(&list->root_heaps, &list->root_state);
   d3d12_cmd_root_invalidate(&list->root_heaps, &list->gfx_root_state);
   d3d12_cmd_pass_reset(&list->pass);
   if (list->draw_state != NULL) {
      d3d12_cmd_draw_dirty_graphics(list);
      list->draw_state->ds_write_set = false;
      list->draw_state->vaf_set = false;
      list->draw_state->scissor_area_width = 0u;
      list->draw_state->scissor_area_height = 0u;
   }
}

/* 日志行里的状态名。 */
static const char *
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
static struct d3d12_cmd_list *
cmd_list_from_handle(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_cmd_list *list = (struct d3d12_cmd_list *)hCommandList.pDrvPrivate;

   return list != NULL && list->magic == D3D12_CMD_LIST_MAGIC ? list : NULL;
}

/* 这张列表是不是 Bundle。建出的对象只按建立时收下的 Type 判断。 */
static bool
cmd_list_is_bundle(const struct d3d12_cmd_list *list)
{
   return list != NULL &&
          list->submit.type == D3D12DDI_COMMAND_LIST_TYPE_BUNDLE;
}

/* 句柄指向的私有内存开头的魔数，写进"没有建出"一行；私有内存为空时写 0。 */
static unsigned
cmd_list_magic_of(D3D12DDI_HCOMMANDLIST hCommandList)
{
   const struct d3d12_cmd_list *list =
      (const struct d3d12_cmd_list *)hCommandList.pDrvPrivate;

   return list != NULL ? (unsigned)list->magic : 0;
}

/* 经核心层回调把列表的错误交给运行时（pfnSetCommandListErrorCb，
 * D3D12DDI_HRTCOMMANDLIST 加 HRESULT）。回调缺失时只写一行原因：本档没有核心
 * 层回调表，运行时也收不到错误。 */
static void
cmd_list_report_error(const struct d3d12_cmd_list *list, HRESULT hr)
{
   if (list->dev->um_callbacks.pfnSetCommandListErrorCb != NULL)
      list->dev->um_callbacks.pfnSetCommandListErrorCb(
         list->h_rt_command_list, hr);
   else
      D3D12_LOG_ONCE("no pfnSetCommandListErrorCb",
                     "pfnSetCommandListErrorCb: cannot report HRESULT 0x%08lx "
                     "for command list %p: the core layer callback table has "
                     "no pfnSetCommandListErrorCb",
                     (unsigned long)hr, (const void *)list);
}

/* 进入出错态（转换表：录制态的后端失败接受，出错态的重复失败被拒即无事）。
 * 每张列表每次录制只报一次：报过就不再调回调。 */
static void
cmd_list_enter_error(struct d3d12_cmd_list *list, HRESULT hr)
{
   enum d3d12_cmd_list_state next;

   if (!d3d12_cmd_list_transition(list->state, D3D12_CMD_LIST_EVENT_FAIL, &next))
      return;
   list->state = next;
   /* Bundle 列表的命令包跟着进入出错态：此后的追加被拒，已经录进的包保留。 */
   if (cmd_list_is_bundle(list))
      d3d12_cmd_bundle_fail(&list->bundle);
   if (!list->error_reported) {
      list->error_reported = true;
      D3D12_LOG_ONCE("command list error reported",
                     "pfnSetCommandListErrorCb: command list %p entered the "
                     "error state: HRESULT 0x%08lx, closed stays false",
                     (void *)list, (unsigned long)hr);
      cmd_list_report_error(list, hr);
   }
}

/* 这张列表是不是解码或编码列表（两种用 d3d12_video_list.c 的对象）。处理列表
 * 不在此列：它由本文件的 3D 列表对象承载、只选处理列表表。 */
static bool
cmd_list_queue_is_video_frame(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   D3D12DDI_COMMAND_QUEUE_FLAGS type = d3d12_queue_flags_type(queue_flags);

   return type == D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE ||
          type == D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE;
}

SIZE_T
d3d12_cmd_list_private_size(void)
{
   return sizeof(struct d3d12_cmd_list);
}

SIZE_T APIENTRY
d3d12_cmd_list_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *pArgs)
{
   (void)hDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null list desc",
                     "pfnCalcPrivateCommandListSize: invalid argument: pArgs "
                     "is NULL, return 0");
      return 0;
   }
   /* 解码与编码列表用视频列表对象（d3d12_video_list.c）。运行时同一个描述既问
    * 大小又用同一块内存建对象：两个对象取较大者，建哪一类都装得下。处理列表与
    * 3D、计算、复制列表仍用本文件的 3D 对象，大小不变。 */
   if (cmd_list_queue_is_video_frame(pArgs->QueueFlags)) {
      SIZE_T list_bytes = d3d12_cmd_list_private_size();
      SIZE_T video_bytes = d3d12_video_list_private_size();

      return list_bytes > video_bytes ? list_bytes : video_bytes;
   }
   return d3d12_cmd_list_private_size();
}

HRESULT APIENTRY
d3d12_cmd_list_create(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *pArgs,
                      D3D12DDI_HCOMMANDLIST hCommandList,
                      D3D12DDI_HRTCOMMANDLIST hRTCommandList)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_cmd_list *list;
   struct d3d12_cmd_rules_error err;
   D3D12DDI_HRTTABLE table;
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_type;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateCommandList: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hCommandList.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null list private memory",
                     "pfnCreateCommandList: invalid argument: "
                     "hCommandList.pDrvPrivate is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }

   /* 按 QueueFlags 的类型分派：解码与编码列表交 d3d12_video_list.c（记录存在
    * 分配器的 CPU 内存里），处理列表留在本文件（3D 列表对象、选处理列表表）。 */
   if (pArgs != NULL && cmd_list_queue_is_video_frame(pArgs->QueueFlags))
      return d3d12_video_list_create(hDevice, pArgs, hCommandList,
                                     hRTCommandList);

   list = (struct d3d12_cmd_list *)hCommandList.pDrvPrivate;
   /* 先清零：失败路径上运行时可能仍会调 pfnDestroyCommandList，零值让它什么
    * 也不做。 */
   memset(list, 0, sizeof(*list));

   if (!d3d12_cmd_list_desc_valid(pArgs, &err)) {
      /* 以原因短语作键：同一字段可能有多种原因（Type 的两种、QueueFlags 的
       * 四种），各写第一次；同一原因才只写第一次、之后计数。 */
      D3D12_LOG_ONCE(err.reason,
                     "pfnCreateCommandList: command list desc rejected: "
                     "%s=%llu (%s), return HRESULT 0x%08lx",
                     err.field, err.value, err.reason, (unsigned long)err.hr);
      return err.hr;
   }

   list->magic = D3D12_CMD_LIST_MAGIC;
   list->dev = dev;
   list->state = D3D12_CMD_LIST_STATE_CREATED;
   list->flags = pArgs->CommandListFlags;
   list->id = pArgs->ID;
   list->node_mask = pArgs->NodeMask;
   list->h_rt_command_list = hRTCommandList;
   list->submit.magic = D3D12_QUEUE_SUBMITTABLE_MAGIC;
   list->submit.closed = false;
   list->submit.type = pArgs->Type;
   list->submit.queue_flags = pArgs->QueueFlags;
   cmd_list_reset_segments(list, NULL);
   /* Bundle 列表的命令包对象：块链为空、没有包。直接列表也用这一份内存，只是
    * 不往里追加。 */
   d3d12_cmd_bundle_init(&list->bundle);

   /* RK_D3D12_RT_BATCH（d3d12_rt_batch.h）：建列表时读一次，取值存进列表对象
    * 并写一行关键行（第一次写，之后详细开关打开时写）。未设与空串取缺省值
    * D3D12_RT_BATCH_DEFAULT（1）；长度超出缓冲或不是 "0"/"1" 的原文同样取缺省值，
    * 并写出原文与改用的值。"0" 是起点的立即录。 */
   {
      char text[32];
      DWORD n;
      bool invalid = false;
      uint8_t value = (uint8_t)D3D12_RT_BATCH_DEFAULT;

      n = GetEnvironmentVariableA("RK_D3D12_RT_BATCH", text, sizeof(text));
      if ((size_t)n >= sizeof(text)) {
         text[0] = '\0';
         invalid = true;
      } else if (n == 0) {
         text[0] = '\0';
      }
      if (!invalid)
         value = d3d12_rt_batch_parse_env(text, &invalid);
      list->rt_batch_enabled = value != 0;
      if (invalid) {
         d3d12_log_first("pfnCreateCommandList", "rt batch invalid",
                         "pfnCreateCommandList: command list %p: "
                         "RK_D3D12_RT_BATCH=\"%.31s\" invalid (want 0 or 1), "
                         "using %u",
                         (void *)list, text, (unsigned)D3D12_RT_BATCH_DEFAULT);
      } else {
         d3d12_log_first("pfnCreateCommandList",
                         list->rt_batch_enabled ? "rt batch 1" : "rt batch 0",
                         "pfnCreateCommandList: command list %p: "
                         "RK_D3D12_RT_BATCH=%u",
                         (void *)list, list->rt_batch_enabled ? 1u : 0u);
      }
   }

   /* 建列表时选表：3D、计算与复制列表取适配器在填表时记下的 0 号命令列表表
    * （开发板实测 TableNum=0）；处理列表取处理列表表。表句柄都经适配器的只读
    * 查询取得。设备存活期间持有适配器对象的一个引用，运行时先关适配器之后这里
    * 只读查询表句柄仍然有效。句柄为空时不调回调、写一行原因。 */
   queue_type = d3d12_queue_flags_type(pArgs->QueueFlags);
   table = queue_type == D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS
              ? d3d12_adapter_video_list_table(dev->adapter, queue_type)
              : d3d12_adapter_command_list_table(dev->adapter, 0);
   if (table.handle != NULL) {
      if (dev->um_callbacks.pfnSetCommandListDDITableCb != NULL) {
         dev->um_callbacks.pfnSetCommandListDDITableCb(hRTCommandList, table);
         d3d12_log_verbose("pfnCreateCommandList: command list %p: DDI table "
                           "%p set via pfnSetCommandListDDITableCb",
                           (void *)list, table.handle);
      } else {
         D3D12_LOG_ONCE("no pfnSetCommandListDDITableCb",
                        "pfnCreateCommandList: cannot set the DDI table %p "
                        "for command list %p: the core layer callback table "
                        "has no pfnSetCommandListDDITableCb",
                        table.handle, (void *)list);
      }
   } else {
      D3D12_LOG_ONCE("no command list table handle",
                     "pfnCreateCommandList: the adapter %p has no command "
                     "list table handle for table 0, pfnSetCommandListDDITableCb"
                     " is not called for command list %p",
                     dev->adapter, (void *)list);
   }

   /* 建成行按队列类型各写第一次：三类列表收到的 QueueFlags 原值都留在日志
    * 里。 */
   d3d12_log_first("pfnCreateCommandList",
                   d3d12_queue_created_key(pArgs->QueueFlags),
                   "pfnCreateCommandList: command list %p "
                   "created: type %u, queue flags 0x%x, "
                   "flags 0x%x, node mask 0x%x, id %llu",
                   (void *)list, (unsigned)pArgs->Type,
                   (unsigned)pArgs->QueueFlags,
                   (unsigned)pArgs->CommandListFlags,
                   pArgs->NodeMask,
                   (unsigned long long)pArgs->ID);

   /* Bundle 列表另写一行关键行：Bundle 建立得少，开发板上要从这一行对上运行时
    * 建分配器与列表的次序，以及"没有建 PanVK 命令缓冲"这一事实。 */
   if (cmd_list_is_bundle(list)) {
      d3d12_log_first("pfnCreateCommandList", "bundle",
                      "bundle create: list %p, queue flags 0x%x, flags 0x%x, "
                      "node mask 0x%x, id %llu, created, no command buffer",
                      (void *)list, (unsigned)pArgs->QueueFlags,
                      (unsigned)pArgs->CommandListFlags, pArgs->NodeMask,
                      (unsigned long long)pArgs->ID);
   }

   /* 带 ENABLE_MARKERS 的直接列表在建成时就把自己的查询池与历史缓冲建出来（还
    * 没有命令缓冲，开始时间戳留到第一次复位时写）；其余列表按判定只记一行原因
    * 或什么都不做。Bundle 列表没有命令缓冲、也不由本入口录制，不参与标记。 */
   if (!cmd_list_is_bundle(list))
      d3d12_marker_begin(&list->markers, dev, list, "pfnCreateCommandList",
                         list->flags, NULL);
   return S_OK;
}

void APIENTRY
d3d12_cmd_list_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_cmd_list *list;

   (void)hDevice;
   /* 解码与编码列表是另一种对象（d3d12_video_list.c）：按同一个位置的魔数分派
    * 到那一边的销毁。 */
   if (d3d12_video_list_handle_is_video(hCommandList)) {
      d3d12_video_list_destroy(hDevice, hCommandList);
      return;
   }
   list = cmd_list_from_handle(hCommandList);

   if (list == NULL) {
      D3D12_LOG_ONCE("command list not created",
                     "pfnDestroyCommandList: command list %p was not created "
                     "(magic 0x%08x), the command list is not destroyed",
                     hCommandList.pDrvPrivate,
                     cmd_list_magic_of(hCommandList));
      return;
   }

   /* 还在录制中时解除目标池的登记；命令缓冲不交还（留在池的"已用"链表，由
    * 池复位或池销毁收尾）。pool 只在录制期间非空，池销毁时由池一方清空，因此
    * 这里的池一定还在。Bundle 列表没有池与命令缓冲，只释放命令包的块。 */
   if (list->pool != NULL)
      d3d12_cmd_pool_release_recording(list->pool, list);

   if (cmd_list_is_bundle(list)) {
      d3d12_cmd_bundle_destroy(&list->bundle);
      d3d12_log_first("pfnDestroyCommandList", "bundle",
                      "bundle destroy: list %p, %u blocks created, %u blocks "
                      "released",
                      (void *)list,
                      (unsigned)d3d12_cmd_bundle_blocks_created(&list->bundle),
                      (unsigned)d3d12_cmd_bundle_blocks_released(&list->bundle));
   }

   /* ETW 标记的资源（d3d12_marker.h）：有资源时依次驱逐一次、拆缓冲、拆内嵌
    * 堆、拆查询池，最后释放状态本身。 */
   d3d12_marker_list_destroy(list->dev, list, list->markers);
   list->markers = NULL;

   d3d12_log_first("pfnDestroyCommandList", "destroyed",
                   "pfnDestroyCommandList: command list %p "
                   "destroyed",
                   (void *)list);

   /* 谓词状态在魔数清掉之前清空：清空的入口按魔数判断列表是否建出，魔数先清掉
    * 之后就不再动这份状态。 */
   d3d12_cmd_list_predicate_clear(list);
   d3d12_cmd_so_reset(list->so);
   free(list->so);
   list->so = NULL;
   list->magic = 0;
   list->state = (enum d3d12_cmd_list_state)0;
   list->pool = NULL;
   list->cmdbuf = NULL;
   cmd_list_reset_segments(list, NULL);
   list->submit.cmdbufs = NULL;
   list->submit.closed = false;
   list->pipeline = NULL;
   list->pipeline_is_raytracing = false;
   list->compute_bound = NULL;
   list->gfx_bound = NULL;
   list->gfx_variant = 0;
   list->rt_bound = NULL;
   list->rt_stack = 0;
   d3d12_rt_batch_destroy(&list->rt_batch);
   memset(&list->root_heaps, 0, sizeof(list->root_heaps));
   memset(&list->root_state, 0, sizeof(list->root_state));
   memset(&list->gfx_root_state, 0, sizeof(list->gfx_root_state));
   free(list->rt_targets);
   list->rt_targets = NULL;
   free(list->draw_state);
   list->draw_state = NULL;
   free(list->query_heaps);
   list->query_heaps = NULL;
   list->query_heap_capacity = 0;
   list->submit.query_heaps = NULL;
   list->submit.query_heap_count = 0;
   free(list->reserved_writes);
   list->reserved_writes = NULL;
   list->reserved_write_capacity = 0;
   list->submit.reserved_writes = NULL;
   list->submit.reserved_write_count = 0;
   free(list->query_tables.active);
   list->query_tables.active = NULL;
   list->query_tables.active_count = 0;
   list->query_tables.active_capacity = 0;
   free(list->query_tables.pending);
   list->query_tables.pending = NULL;
   list->query_tables.pending_count = 0;
   list->query_tables.pending_capacity = 0;
   free(list->query_tables.gather_entries);
   list->query_tables.gather_entries = NULL;
   list->query_tables.gather_entry_capacity = 0;
   d3d12_cmd_rpass_cleanup(&list->rpass);
   d3d12_cmd_pass_cleanup(&list->pass);
}

void APIENTRY
d3d12_cmd_list_reset(D3D12DDI_HCOMMANDLIST hCommandList,
                     const D3D12DDIARG_RESETCOMMANDLIST_0040 *pArgs)
{
   struct d3d12_cmd_list *list;
   const struct d3d12_cmd_recorder *recorder;
   struct d3d12_cmd_pool *pool;
   struct d3d12_cmd_rules_error err;
   enum d3d12_cmd_list_state next;
   void *cmdbuf = NULL;
   HRESULT hr;

   /* 解码与编码列表的复位只记目标池、不取命令缓冲（d3d12_video_list.c）。 */
   if (d3d12_video_list_handle_is_video(hCommandList)) {
      d3d12_video_list_reset(hCommandList, pArgs);
      return;
   }
   list = cmd_list_from_handle(hCommandList);

   if (list == NULL) {
      D3D12_LOG_ONCE("command list not created",
                     "pfnResetCommandList: command list %p was not created "
                     "(magic 0x%08x), the reset is rejected",
                     hCommandList.pDrvPrivate,
                     cmd_list_magic_of(hCommandList));
      return;
   }

   /* 转换表：只在已建与已关闭态复位（出错的列表关闭之后同样是已关闭态）。
    * 录制态与出错态都还在录制中：复位被拒，经回调报 E_FAIL，与 vkd3d-proton
    * 的 Reset 对录制中的列表返回 E_FAIL 相同
    * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:7262-7266]。入口没有
    * 返回值，不报运行时就不知道复位没有发生。 */
   if (!d3d12_cmd_list_transition(list->state, D3D12_CMD_LIST_EVENT_RESET,
                                  &next)) {
      D3D12_LOG_ONCE("reset rejected by state",
                     "pfnResetCommandList: command list %p is %s, the reset "
                     "is rejected, report HRESULT 0x%08lx",
                     (void *)list, cmd_list_state_name(list->state),
                     (unsigned long)E_FAIL);
      cmd_list_report_error(list, E_FAIL);
      return;
   }

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null reset desc",
                     "pfnResetCommandList: invalid argument: pArgs is NULL, "
                     "the reset is rejected");
      cmd_list_report_error(list, E_INVALIDARG);
      return;
   }

   /* Bundle 列表不取 PanVK 命令缓冲：命令包存在列表自己的内存里。状态门与参数
    * 校验与直接列表相同；录制器与它的目标池不参与取用，只写进关键行——运行时
    * 为 Bundle 分配器也设目标池，这一行让开发板上看得出它到底设没设。 */
   if (cmd_list_is_bundle(list)) {
      const struct d3d12_cmd_recorder *bundle_recorder =
         (const struct d3d12_cmd_recorder *)
            pArgs->hDrvCommandRecorder.pDrvPrivate;
      struct d3d12_cmd_pool *bundle_pool = NULL;

      if (!d3d12_cmd_list_reset_valid(pArgs, &err)) {
         D3D12_LOG_ONCE(err.reason,
                        "pfnResetCommandList: bundle list %p: reset desc "
                        "rejected: %s=%llu (%s), the reset is rejected",
                        (void *)list, err.field, err.value, err.reason);
         cmd_list_report_error(list, err.hr);
         return;
      }
      if (d3d12_cmd_recorder_is_created(bundle_recorder))
         bundle_pool = d3d12_cmd_recorder_target_pool(bundle_recorder);

      d3d12_cmd_bundle_begin_recording(&list->bundle);
      list->error_reported = false;
      list->flags = pArgs->CommandListFlags;
      list->submit.closed = false;
      list->state = next;

      d3d12_log_first("pfnResetCommandList", "bundle set pool",
                      "bundle set pool: list %p, recorder %p, pool %p",
                      (void *)list, (const void *)bundle_recorder,
                      (void *)bundle_pool);
      d3d12_log_first("pfnResetCommandList", "bundle reset",
                      "bundle reset: list %p: packets 0, blocks %u kept, "
                      "recording, command list QueueFlags=0x%x",
                      (void *)list,
                      (unsigned)d3d12_cmd_bundle_block_count(&list->bundle),
                      (unsigned)list->submit.queue_flags);
      return;
   }

   /* 录制器：句柄为空或对象没有建出，取不到目标池，同一行原因。 */
   recorder = (const struct d3d12_cmd_recorder *)
      pArgs->hDrvCommandRecorder.pDrvPrivate;
   if (!d3d12_cmd_recorder_is_created(recorder)) {
      D3D12_LOG_ONCE("reset recorder not created",
                     "pfnResetCommandList: command list %p: command recorder "
                     "%p was not created, the reset is rejected",
                     (void *)list, (void *)recorder);
      cmd_list_report_error(list, E_INVALIDARG);
      return;
   }
   pool = d3d12_cmd_recorder_target_pool(recorder);
   if (pool == NULL) {
      D3D12_LOG_ONCE("recorder has no target pool",
                     "pfnResetCommandList: command list %p: command recorder "
                     "%p has no target command pool, the reset is rejected",
                     (void *)list, (const void *)recorder);
      cmd_list_report_error(list, E_INVALIDARG);
      return;
   }

   /* 复位参数：只查 CommandListFlags（d3d12_cmd_rules.h）。录制器与列表的
    * QueueFlags 不作比对，两边的原值写进复位成功行。 */
   if (!d3d12_cmd_list_reset_valid(pArgs, &err)) {
      D3D12_LOG_ONCE(err.reason,
                     "pfnResetCommandList: command list %p: reset desc "
                     "rejected: %s=%llu (%s), the reset is rejected",
                     (void *)list, err.field, err.value, err.reason);
      cmd_list_report_error(list, err.hr);
      return;
   }

   /* 取用命令缓冲并开始录制：同一池已在给另一张列表录制时在这里被拒。失败时
    * 状态不变（复位没有发生），错误经回调交给运行时。 */
   hr = d3d12_cmd_pool_acquire(pool, list, &cmdbuf);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("command buffer acquire failed",
                     "pfnResetCommandList: command list %p: command pool %p "
                     "did not serve a command buffer, the reset is rejected: "
                     "HRESULT 0x%08lx",
                     (void *)list, (void *)pool, (unsigned long)hr);
      cmd_list_report_error(list, hr);
      return;
   }

   /* 旧命令缓冲不交还：留在池的"已用"链表，等池复位回收。新命令缓冲里没有
    * 绑定：派发的重绑记账清空，下一次派发重新绑管线状态的编译结果。 */
   list->pool = pool;
   list->cmdbuf = cmdbuf;
   cmd_list_reset_segments(list, cmdbuf);
   list->submit.closed = false;
   /* 新命令缓冲里还没有查询命令：记下的查询堆清个数，内存留给下一次录制。 */
   list->submit.query_heap_count = 0;
   /* 记下的保留资源写目的同样清个数：新一次录制还没有写任何资源。 */
   list->submit.reserved_write_count = 0;
   /* 遮挡查询的两张表同样清个数不释放：上一次录制里没有 EndQuery 的查询与
    * 没有汇集的段随旧命令缓冲一起作废（旧命令缓冲不再提交）。 */
   list->query_tables.active_count = 0;
   list->query_tables.pending_count = 0;
   list->cmdbuf_open = true;
   list->error_reported = false;
   list->compute_bound = NULL;
   /* 新命令缓冲里没有光追管线的绑定与栈大小：光追的重绑记账清空，下一次
    * pfnDispatchRays 重新绑并重设栈大小。待建批属于旧命令缓冲：复位丢弃
    * （d3d12_rt_batch.h）。 */
   list->rt_bound = NULL;
   list->rt_stack = 0;
   d3d12_rt_batch_clear(list->rt_batch);
   /* 新命令缓冲里没有图形管线状态的绑定与状态：重交记账（管线状态与视图实例
    * 化变体下标）清空，下一次绘制重新交（d3d12_cmd_draw.h）。复位失败的路径
    * 走不到这里。 */
   list->gfx_bound = NULL;
   list->gfx_variant = 0;
   list->flags = pArgs->CommandListFlags;
   list->state = next;

   /* ETW 标记（d3d12_marker.h）：判定为开、这次复位带 ENABLE_MARKERS 时清计数
    * 与高位，还没有资源就按需建，有了就在新命令缓冲上写开始时间戳。复位参数里
    * 的 CommandListFlags 决定这一次录不记标记，与建列表时的不必相同。 */
   d3d12_marker_begin(&list->markers, list->dev, list, "pfnResetCommandList",
                      list->flags, cmdbuf);

   /* 根参数状态跟着复位走（d3d12_cmd_root.h）：先重置回初始；取用的新命令
    * 缓冲里还没有绑定与推常量，再作废一次，下一次派发与绘制前全部重新上传。
    * 两个绑定点的状态与共用的堆状态、推常量归属都处理。渲染目标的绑定快照
    * 清内容不释放（d3d12_cmd_rt.h）：新一次录制里没有绑定渲染目标，下一次
    * 设渲染目标复用这份内存。复位失败的路径不走到这里，各份状态保持原样。 */
   d3d12_cmd_root_reset(&list->root_heaps, &list->root_state);
   d3d12_cmd_root_invalidate(&list->root_heaps, &list->root_state);
   d3d12_cmd_root_reset(&list->root_heaps, &list->gfx_root_state);
   d3d12_cmd_root_invalidate(&list->root_heaps, &list->gfx_root_state);
   if (list->rt_targets != NULL)
      memset(list->rt_targets, 0, sizeof(*list->rt_targets));
   /* 输入装配的状态跟着复位走（d3d12_cmd_draw.h）：内容清零、三个脏位置上
    * （新命令缓冲里没有拓扑与绑定，绘制前全部重刷）。状态还没有分配时什么
    * 也不做（没有存过参数的列表按全脏对待）。复位失败的路径走不到这里。 */
   d3d12_cmd_draw_reset(list->draw_state);
   /* 渲染通道视为已关：新命令缓冲里没有通道，开通道时的附件
    * 快照清内容不释放（下一次开通道复用这份内存）。显式通道的状态同样清掉：
    * 新命令缓冲里没有显式通道，解析清单释放。复位失败的路径走不到这里，通道
    * 状态保持原样。 */
   d3d12_cmd_pass_reset(&list->pass);
   d3d12_cmd_rpass_reset(&list->rpass);
   /* 直接列表开始时没有谓词（谓词不被直接列表继承）：谓词清空。 */
   d3d12_cmd_list_predicate_clear(list);
   /* 新命令缓冲里没有捕获窗口的绑定，也没有开始过变换反馈：流输出状态清空
    * （d3d12_cmd_so.h）。复位失败的路径走不到这里。 */
   d3d12_cmd_so_reset(list->so);

   /* 复位成功行按列表的队列类型各写第一次：运行时给每类列表的录制器什么
    * QueueFlags，从这一行的两个原值读出。 */
   d3d12_log_first(
      "pfnResetCommandList", d3d12_queue_created_key(list->submit.queue_flags),
      "pfnResetCommandList: command list %p: command buffer %p acquired from "
      "command pool %p, recording, recorder QueueFlags=0x%x, command list "
      "QueueFlags=0x%x",
      (void *)list, cmdbuf, (void *)pool,
      (unsigned)d3d12_cmd_recorder_queue_flags(recorder),
      (unsigned)list->submit.queue_flags);
}

void APIENTRY
d3d12_cmd_list_close(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_cmd_list *list;
   enum d3d12_cmd_list_state next;
   HRESULT hr;

   /* 解码与编码列表关闭的是记录与伴随段命令缓冲（d3d12_video_list.c）。 */
   if (d3d12_video_list_handle_is_video(hCommandList)) {
      d3d12_video_list_close(hCommandList);
      return;
   }
   list = cmd_list_from_handle(hCommandList);

   if (list == NULL) {
      D3D12_LOG_ONCE("command list not created",
                     "pfnCloseCommandList: command list %p was not created "
                     "(magic 0x%08x), the close is rejected",
                     hCommandList.pDrvPrivate,
                     cmd_list_magic_of(hCommandList));
      return;
   }

   /* 转换表：录制态与出错态关闭（照 vkd3d-proton 的 Close：无论录制中有没有
    * 出错都结束命令缓冲、离开录制，出错时向运行时回错误
    * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:6880-6911]；本驱动的错误
    * 在出错时已经经回调报过一次）。已建与已关闭的关闭被拒并写一行原因。 */
   if (!d3d12_cmd_list_transition(list->state, D3D12_CMD_LIST_EVENT_CLOSE,
                                  &next)) {
      D3D12_LOG_ONCE("close rejected by state",
                     "pfnCloseCommandList: command list %p is %s, the close "
                     "is rejected",
                     (void *)list, cmd_list_state_name(list->state));
      return;
   }

   /* Bundle 列表的关闭不结束命令缓冲、也不录全局屏障：命令包留在 Bundle 对象
    * 里等重放。状态与直接列表相同——录制态关闭置 closed，出错态关闭保持假，
    * 两者都进入已关闭态、之后仍然复位。 */
   if (cmd_list_is_bundle(list)) {
      bool clean = list->state == D3D12_CMD_LIST_STATE_RECORDING;

      d3d12_cmd_bundle_close(&list->bundle);
      list->submit.closed = clean;
      list->state = next;
      d3d12_log_first("pfnCloseCommandList",
                      clean ? "bundle" : "bundle after error",
                      "bundle close: list %p: %u packets, %u blocks, "
                      "closed=%u",
                      (void *)list,
                      (unsigned)d3d12_cmd_bundle_packet_count(&list->bundle),
                      (unsigned)d3d12_cmd_bundle_block_count(&list->bundle),
                      clean ? 1u : 0u);
      return;
   }

   /* 命令缓冲还没有结束时结束它（池销毁时命令缓冲已随池收回，cmdbuf_open
    * 为假）。 */
   if (list->cmdbuf_open) {
      /* 关闭录全屏障之前结束开着的渲染通道：出错态的关闭也
       * 结束——开着通道结束命令缓冲是无效的。结束失败按后端失败处理（进入
       * 出错态并报一次），全屏障的录制条件随后按状态判：出错态不再往命令
       * 缓冲里写屏障。 */
      d3d12_cmd_pass_end(&list->pass, hCommandList, list->dev, list->cmdbuf);

      /* 待清在全屏障之前兑现；出错态不再录命令，待清丢掉。兑现失败时列表
       * 进出错态，下面的全屏障随之跳过。 */
      if (list->state == D3D12_CMD_LIST_STATE_RECORDING)
         d3d12_cmd_pass_flush_pending(&list->pass, hCommandList, list->dev,
                                      list->cmdbuf);
      else
         d3d12_cmd_pass_drop_pending(&list->pass);

      /* 待建批在这一批命令与关闭的全屏障之前一次交出（关闭是冲刷点之一，
       * d3d12_rt_batch.h）。出错态或命令缓冲已收回时丢弃，不录。 */
      if (list->state == D3D12_CMD_LIST_STATE_RECORDING)
         d3d12_cmd_list_rt_batch_flush(list, "pfnCloseCommandList",
                                       "pfnCloseCommandList");
      else
         d3d12_rt_batch_clear(list->rt_batch);

      /* 关闭时还活动（没有 EndQuery）的遮挡查询按 EndQuery 的规则结束，随后
       * 把各段汇集进各堆的缓冲：解析常录在另一张列表里，段的结果必须在这里
       * 先写进堆。失败按后端失败处理（进入出错态并报一次），下面的全屏障随之
       * 跳过；出错态的关闭不再录。 */
      if (list->state == D3D12_CMD_LIST_STATE_RECORDING)
         d3d12_cmd_query_close(hCommandList, list, list->dev, list->cmdbuf,
                               "pfnCloseCommandList");

      /* 历史缓冲（d3d12_marker.h，模块文档 integration/etw-markers/）：这次录制
       * 记过标记时写结束时间戳、一次复制进历史缓冲、再录一条传输屏障。失败按
       * 后端失败处理，命令缓冲仍然结束（提交整批拒绝）。没有记过标记时什么也
       * 不录。 */
      if (list->state == D3D12_CMD_LIST_STATE_RECORDING) {
         hr = d3d12_marker_list_end(list->dev, list, list->markers,
                                    list->cmdbuf);
         if (FAILED(hr))
            cmd_list_enter_error(list, hr);
      }

      if (list->state == D3D12_CMD_LIST_STATE_RECORDING) {
         bool have_barrier = list->dev->backend != NULL &&
                             list->dev->backend->cmd_barrier != NULL;

         /* 关闭前的全局屏障：源 ALL_COMMANDS 与
          * MEMORY_WRITE；目的 ALL_COMMANDS|HOST 与
          * MEMORY_READ|MEMORY_WRITE|HOST_READ。失败进入出错态，命令缓冲仍
          * 结束，closed 保持假。 */
         hr = have_barrier
                 ? list->dev->backend->cmd_barrier(
                      list->dev, list->cmdbuf,
                      D3D12_CMD_STAGE_ALL_COMMANDS,
                      D3D12_CMD_ACCESS_MEMORY_WRITE,
                      D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST,
                      D3D12_CMD_ACCESS_MEMORY_READ |
                         D3D12_CMD_ACCESS_MEMORY_WRITE |
                         D3D12_CMD_ACCESS_HOST_READ)
                 : E_FAIL;
         if (!have_barrier) {
            D3D12_LOG_ONCE("no command barrier backend",
                           "pfnCloseCommandList: this build has no command "
                           "backend, the closing barrier for command list %p "
                           "is not recorded, return E_FAIL (0x80004005)",
                           (void *)list);
         } else if (FAILED(hr)) {
            D3D12_LOG_ONCE("backend command barrier failed",
                           "pfnCloseCommandList: command list %p: backend "
                           "cmd_barrier returned HRESULT 0x%08lx",
                           (void *)list, (unsigned long)hr);
         }
         if (FAILED(hr))
            cmd_list_enter_error(list, hr);
      }

      /* 仍结束命令缓冲：出错态也不再录命令，但命令缓冲要结束。
       * 结束只做一次：失败时进入出错态，命令缓冲留给池复位回收。结束之后
       * 列表不再持有池指针（照 vkd3d-proton 关闭时清 list->allocator
       * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:6896-6901]）：池只在
       * 录制期间被列表引用，此后池先于列表销毁时，列表销毁不读池对象。 */
      hr = d3d12_cmd_pool_recording_end(list->pool, list->cmdbuf);
      list->cmdbuf_open = false;
      list->pool = NULL;
      if (FAILED(hr))
         cmd_list_enter_error(list, hr);
   }

   /* 命令缓冲已随池收回（cmdbuf_open 为假）的关闭同样不留待清：上面没有兑
    * 现到的路径在这里丢掉，已兑现或已丢弃的表已空，这是空操作。 */
   d3d12_cmd_pass_drop_pending(&list->pass);

   /* 离开录制：无错时置 closed（提交据此接受）；出错时 closed 保持假，提交
    * 据此整批拒绝，之后仍然复位、重新录制。 */
   if (list->state == D3D12_CMD_LIST_STATE_RECORDING) {
      list->submit.closed = true;
      d3d12_log_verbose("pfnCloseCommandList: command list %p closed: "
                        "command buffer %p",
                        (void *)list, list->cmdbuf);
   } else {
      d3d12_log_verbose("pfnCloseCommandList: command list %p closed after "
                        "an error: command buffer %p, closed stays false",
                        (void *)list, list->cmdbuf);
   }
   /* 下一状态取开头查表的结果：录制态与出错态关闭都进入已关闭态，中途进入
    * 出错态不改变它。 */
   list->state = next;
}

void APIENTRY
d3d12_cmd_list_set_pipeline_state(D3D12DDI_HCOMMANDLIST hCommandList,
                                  D3D12DDI_HPIPELINESTATE hPipelineState)
{
   /* 只存状态的录制入口：录制态存下；出错态忽略（状态与已存的指针都不动）；
    * 其余拒绝。 */
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetPipelineState");

   if (list == NULL)
      return;

   /* Bundle：句柄录成命令包，列表自己的状态不动（重放时落到调用方的列表
    * 上）。 */
   if (d3d12_cmd_bundle_record_set_pipeline_state(list, hPipelineState))
      return;

   /* 图形状态置脏（d3d12_cmd_draw.h）：管线状态影响条带切断
    * 的判定与要刷新的顶点绑定集合，设或清都要在下一次绘制前重刷。状态还没
    * 有分配时不动作（没有存过输入装配参数的列表没有已刷新的状态，按全脏对
    * 待）。深度偏移与条带切断两项"自上一次换管线状态以来设过"同时清为假：
    * 绘制一侧回到取管线状态的值（VulkanOn12.md"再设同一个管线状态
    * 又回到 A"）。 */
   d3d12_cmd_draw_pipeline_changed(list);
   d3d12_cmd_draw_dirty_graphics(list);

   /* 句柄为空写原因并清掉：句柄是不是建成的计算管线状态在派发时用管线状态的
    * 只读查询核对（d3d12_pipeline.h），存下的不是建成对象时派发写原因、跳过。 */
   list->pipeline_is_raytracing = false;
   if (hPipelineState.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null pipeline state handle",
                     "pfnSetPipelineState: command list %p: hPipelineState is "
                     "NULL, the pipeline state is cleared",
                     (void *)list);
      list->pipeline = NULL;
      return;
   }

   list->pipeline = hPipelineState.pDrvPrivate;
   d3d12_log_verbose("pfnSetPipelineState: command list %p: pipeline state %p",
                     (void *)list, hPipelineState.pDrvPrivate);
}

void APIENTRY
d3d12_cmd_list_set_marker(D3D12DDI_HCOMMANDLIST hCommandList, UINT64 marker)
{
   /* 录制态按状态核对后的两种路：列表本次录制记标记（活跃）时记下低 32 位、
    * 有历史缓冲时写时间戳；否则与改动前一样写一行后忽略。出错态忽略（不写
    * 行）；其余拒绝。 */
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetMarker");

   if (list == NULL)
      return;

   if (list->markers != NULL && list->markers->active) {
      /* 标记要写时间戳进命令缓冲：先把待建批交出（通道开着时批必空，不用结束
       * 通道）。冲刷失败时列表进出错态，这一行标记不再写。 */
      if (!list->pass.open)
         d3d12_cmd_list_rt_batch_flush(list, "pfnSetMarker", "pfnSetMarker");
      if (list->state != D3D12_CMD_LIST_STATE_RECORDING)
         return;
      d3d12_marker_list_marker(list->dev, list, list->markers, list->cmdbuf,
                               marker);
      return;
   }

   /* 标记功能不可用（判定为关、列表没有 ENABLE_MARKERS 或状态分配失败）：每台
    * 设备第一次写一行、之后只在详细开关下写。 */
   d3d12_log_first("pfnSetMarker", "ignored",
                   "pfnSetMarker: command list %p: marker 0x%llx ignored",
                   (void *)list, (unsigned long long)marker);
}

void APIENTRY
d3d12_cmd_list_set_protected_resource_session(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession)
{
   struct d3d12_cmd_list *list = d3d12_cmd_list_bind_target(
      hCommandList, "pfnSetProtectedResourceSession");

   if (list == NULL)
      return;

   /* 本驱动不报内容保护，空句柄表示后续不访问受保护资源，接受且不写日志。 */
   if (hProtectedResourceSession.pDrvPrivate == NULL)
      return;

   /* 非空会话没有可设置的内容保护：写出句柄值并置列表错误，同一张列表的本次
    * 录制只报第一次；出错态的后续调用由录制入口静默忽略。 */
   D3D12_LOG_ONCE("protected resource session",
                  "pfnSetProtectedResourceSession: command list %p: "
                  "hProtectedResourceSession=%p is not supported: this driver "
                  "reports no content protection",
                  (void *)list, hProtectedResourceSession.pDrvPrivate);
   d3d12_cmd_list_backend_failed(hCommandList, E_NOTIMPL);
}

/* ---- 录制入口共用的解析：取列表、核对状态、Bundle 的允许清单 -------------- */

/* Bundle 上允许、且本驱动在直接列表上已实现的录制入口（编程指南
 * recording-command-lists-and-bundles.md 的调用表：Bundle 一列为 Valid）。
 *
 * 表中其余入口在 Bundle 上被运行时丢弃，本驱动在 cmd_list_record_target 里写一
 * 次原因、不录：清除、拷贝、丢弃、屏障、解析、谓词、两种查询、SOSetTargets、
 * 设渲染目标、视口与裁剪框、设标记、清根参数等。表里有而本驱动在直接列表上还
 * 是桩的（两项着色率与 SetSamplePositions）不到这里：桩入口本身不录命令。
 *
 * 光线追踪的两项也在表里（pfnSetPipelineState1 与 pfnDispatchRays）：编程指南的
 * 调用表与光线追踪规范写明两者在 Bundle 上可用
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5011]、
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5032]。两个入口在核对录制态之
 * 后先交 d3d12_cmd_bundle.h 的录制函数录成命令包（d3d12_cmd_rays.c），不是
 * Bundle 时才落到直接列表的录制。 */
static bool
cmd_list_entry_on_bundle(const char *entry)
{
   static const char *const allowed[] = {
      "pfnDrawInstanced",
      "pfnDrawIndexedInstanced",
      "pfnDispatch",
      "pfnExecuteIndirect",
      "pfnIaSetTopology",
      "pfnIASetVertexBuffers",
      "pfnIASetIndexBuffer",
      "pfnOmSetBlendFactor",
      "pfnOMSetDepthBounds",
      "pfnOmSetStencilRef",
      "pfnOmSetFrontAndBackStencilRef",
      "pfnRSSetDepthBias",
      "pfnIASetIndexBufferStripCutValue",
      "pfnSetViewInstanceMask",
      "pfnSetPipelineState",
      "pfnSetDescriptorHeaps",
      "pfnSetGraphicsRootSignature",
      "pfnSetGraphicsRootDescriptorTable",
      "pfnSetGraphicsRoot32BitConstant",
      "pfnSetGraphicsRoot32BitConstants",
      "pfnSetGraphicsRootConstantBufferView",
      "pfnSetGraphicsRootShaderResourceView",
      "pfnSetGraphicsRootUnorderedAccessView",
      "pfnSetComputeRootSignature",
      "pfnSetComputeRootDescriptorTable",
      "pfnSetComputeRoot32BitConstant",
      "pfnSetComputeRoot32BitConstants",
      "pfnSetComputeRootConstantBufferView",
      "pfnSetComputeRootShaderResourceView",
      "pfnSetComputeRootUnorderedAccessView",
      "pfnWriteBufferImmediate",
      "pfnSetPipelineState1",
      "pfnDispatchRays",
   };
   size_t i;

   for (i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
      if (strcmp(entry, allowed[i]) == 0)
         return true;
   }
   return false;
}

/* 录制入口的状态解析，四个对外解析函数（d3d12_cmd_list.h）与设管线状态、设
 * 标记共用这一份：取对象 → 按转换表核对录制态 → 出错态静默返回 → end_pass 为
 * 真时结束开着的渲染通道 → flush_batch 为真时把待建批一次交出（构建入口自己
 * 取列表时不冲刷，见 d3d12_cmd_list_build_target）。拒绝行以调用方交来的入口
 * 名开头，"只写第一次"的调用点也取入口名：不同入口以同一原因被拒时各写一行，
 * 日志里看得出是哪个入口。 */
static struct d3d12_cmd_list *
cmd_list_record_target(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                       bool end_pass, bool flush_batch)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);
   enum d3d12_cmd_list_state next;
   HRESULT hr;

   if (entry == NULL)
      entry = "command list entry";
   if (list == NULL) {
      d3d12_log_once(entry, "command list not created",
                     "%s: command list %p was not created (magic 0x%08x), "
                     "the call is rejected",
                     entry, hCommandList.pDrvPrivate,
                     cmd_list_magic_of(hCommandList));
      return NULL;
   }

   /* 转换表：已建与已关闭的录制入口被拒；出错态按"忽略"接受，下一状态不是
    * 录制态，调用方看回值就知道这一次调用没有产生效果，不写行。 */
   if (!d3d12_cmd_list_transition(list->state, D3D12_CMD_LIST_EVENT_RECORD,
                                  &next)) {
      d3d12_log_once(entry, "rejected by state",
                     "%s: command list %p is %s, the call is rejected",
                     entry, (void *)list, cmd_list_state_name(list->state));
      return NULL;
   }
   if (next != D3D12_CMD_LIST_STATE_RECORDING)
      return NULL;

   /* Bundle 上只接受编程指南允许的入口：其余入口运行时本来就丢弃，本驱动在这
    * 里写一次原因（同一入口只写第一次）后按"不录"返回。Bundle 不建命令缓冲，
    * 下面结束通道、兑现待清与冲刷待建批三步对它没有意义，允许的入口也在这一步
    * 之前返回。 */
   if (cmd_list_is_bundle(list) && !cmd_list_entry_on_bundle(entry)) {
      d3d12_log_once(entry, "not allowed on a bundle",
                     "%s: bundle command list %p: this call is not allowed on "
                     "a bundle (the runtime drops it), nothing is recorded",
                     entry, (void *)list);
      return NULL;
   }

   /* 写入命令缓冲的命令不能落在渲染通道里：回列表之前结束开着
    * 的通道。结束失败（后端失败，列表进出错态）回空，调用方不再往下走。 */
   if (end_pass && !d3d12_cmd_pass_end(&list->pass, hCommandList, list->dev,
                                       list->cmdbuf))
      return NULL;
   /* 写入命令缓冲的命令之前兑现全部待清（d3d12_cmd_pass.h）：被清的子资源
    * 要被这条命令读或写时，清除必须已经落在它之前。兑现失败（后端失败，列表
    * 进出错态）回空。 */
   if (end_pass && !d3d12_cmd_pass_flush_pending(&list->pass, hCommandList,
                                                 list->dev, list->cmdbuf))
      return NULL;
   /* 待建批在别的写命令缓冲的命令之前一次交出（RK_D3D12_RT_BATCH 为 1 时才
    * 非空；d3d12_rt_batch.h）。绘制的解析（end_pass 为假）不结束通道：通道
    * 开着时开通道的那一步已经冲刷过批，此刻批必空，这里只在通道没开时冲刷。
    * 冲刷失败（后端失败，列表进出错态）回空。 */
   if (flush_batch && (end_pass || !list->pass.open)) {
      hr = d3d12_cmd_list_rt_batch_flush(list, entry, entry);
      if (FAILED(hr))
         return NULL;
   }
   return list;
}

/* 只存状态的录制入口：不结束渲染通道，不取设备与命令缓冲。 */
struct d3d12_cmd_list *
d3d12_cmd_list_bind_target(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry)
{
   return cmd_list_record_target(hCommandList, entry, false, false);
}

/* 只存状态的入口在绑定之外还要设备对象时的取用（d3d12_cmd_list.h）：输入装
 * 配的地址换算要设备上的查找表。list 为空或没有建出回空。 */
struct d3d12_device *
d3d12_cmd_list_bind_device(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->dev;
}

void APIENTRY
d3d12_cmd_list_set_descriptor_heaps(D3D12DDI_HCOMMANDLIST hCommandList,
                                    UINT NumDescriptorHeaps,
                                    D3D12DDI_HDESCRIPTORHEAP *pDescriptorHeaps)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetDescriptorHeaps");

   if (list == NULL)
      return;
   /* Bundle：两块堆的句柄录成命令包，Bundle 自己不保存堆状态（编程指南要求
    * Bundle 的堆与调用方的堆相同，核对在重放一侧）。 */
   if (d3d12_cmd_bundle_record_set_descriptor_heaps(
          list, "pfnSetDescriptorHeaps", NumDescriptorHeaps,
          pDescriptorHeaps))
      return;
   d3d12_cmd_set_descriptor_heaps(&list->root_heaps, &list->root_state,
                                  NumDescriptorHeaps, pDescriptorHeaps);
}

void APIENTRY
d3d12_cmd_list_set_compute_root_signature(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetComputeRootSignature");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_signature(list, false, hRootSignature))
      return;
   d3d12_cmd_set_compute_root_signature(&list->root_heaps, &list->root_state,
                                        hRootSignature);
}

void APIENTRY
d3d12_cmd_list_set_compute_root_descriptor_table(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetComputeRootDescriptorTable");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_descriptor_table(
          list, false, RootParameterIndex, BaseDescriptor))
      return;
   d3d12_cmd_set_compute_root_descriptor_table(&list->root_heaps,
                                               &list->root_state,
                                               RootParameterIndex,
                                               BaseDescriptor);
}

void APIENTRY
d3d12_cmd_list_set_compute_root_32bit_constant(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex, UINT SrcData,
   UINT DestOffsetIn32BitValues)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetComputeRoot32BitConstant");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_32bit_constant(
          list, false, RootParameterIndex, SrcData, DestOffsetIn32BitValues))
      return;
   d3d12_cmd_set_compute_root_32bit_constant(&list->root_heaps,
                                             &list->root_state,
                                             RootParameterIndex, SrcData,
                                             DestOffsetIn32BitValues);
}

void APIENTRY
d3d12_cmd_list_set_compute_root_32bit_constants(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   UINT Num32BitValuesToSet, const void *pSrcData,
   UINT DestOffsetIn32BitValues)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetComputeRoot32BitConstants");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_32bit_constants(
          list, "pfnSetComputeRoot32BitConstants", false, RootParameterIndex,
          Num32BitValuesToSet, pSrcData, DestOffsetIn32BitValues))
      return;
   d3d12_cmd_set_compute_root_32bit_constants(&list->root_heaps,
                                              &list->root_state,
                                              RootParameterIndex,
                                              Num32BitValuesToSet, pSrcData,
                                              DestOffsetIn32BitValues);
}

void APIENTRY
d3d12_cmd_list_set_compute_root_constant_buffer_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetComputeRootConstantBufferView");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_buffer_view(
          list,
          D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_CONSTANT_BUFFER_VIEW,
          RootParameterIndex, BufferLocation))
      return;
   d3d12_cmd_set_compute_root_constant_buffer_view(&list->root_heaps,
                                                   &list->root_state,
                                                   RootParameterIndex,
                                                   BufferLocation);
}

void APIENTRY
d3d12_cmd_list_set_compute_root_shader_resource_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList,
                          "pfnSetComputeRootShaderResourceView");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_buffer_view(
          list,
          D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_SHADER_RESOURCE_VIEW,
          RootParameterIndex, BufferLocation))
      return;
   d3d12_cmd_set_compute_root_shader_resource_view(&list->root_heaps,
                                                   &list->root_state,
                                                   RootParameterIndex,
                                                   BufferLocation);
}

void APIENTRY
d3d12_cmd_list_set_compute_root_unordered_access_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList,
                          "pfnSetComputeRootUnorderedAccessView");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_buffer_view(
          list,
          D3D12_CMD_BUNDLE_PACKET_SET_COMPUTE_ROOT_UNORDERED_ACCESS_VIEW,
          RootParameterIndex, BufferLocation))
      return;
   d3d12_cmd_set_compute_root_unordered_access_view(&list->root_heaps,
                                                    &list->root_state,
                                                    RootParameterIndex,
                                                    BufferLocation);
}

/* ---- 命令列表表的七项：图形根参数 ------------------------------------------ */

/* 七项把命令列表句柄换成堆状态与图形绑定点的根参数状态，调通用设置函数并交
 * 出图形入口名。入口名进日志行首，与计算入口同一写法。 */
void APIENTRY
d3d12_cmd_list_set_graphics_root_signature(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetGraphicsRootSignature");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_signature(list, true, hRootSignature))
      return;
   d3d12_cmd_set_root_signature(&list->root_heaps, &list->gfx_root_state,
                                "pfnSetGraphicsRootSignature", hRootSignature);
}

void APIENTRY
d3d12_cmd_list_set_graphics_root_descriptor_table(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE BaseDescriptor)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetGraphicsRootDescriptorTable");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_descriptor_table(
          list, true, RootParameterIndex, BaseDescriptor))
      return;
   d3d12_cmd_set_root_descriptor_table(&list->root_heaps,
                                       &list->gfx_root_state,
                                       "pfnSetGraphicsRootDescriptorTable",
                                       RootParameterIndex, BaseDescriptor);
}

void APIENTRY
d3d12_cmd_list_set_graphics_root_32bit_constant(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex, UINT SrcData,
   UINT DestOffsetIn32BitValues)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetGraphicsRoot32BitConstant");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_32bit_constant(
          list, true, RootParameterIndex, SrcData, DestOffsetIn32BitValues))
      return;
   d3d12_cmd_set_root_32bit_constant(&list->root_heaps, &list->gfx_root_state,
                                     "pfnSetGraphicsRoot32BitConstant",
                                     RootParameterIndex, SrcData,
                                     DestOffsetIn32BitValues);
}

void APIENTRY
d3d12_cmd_list_set_graphics_root_32bit_constants(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   UINT Num32BitValuesToSet, const void *pSrcData,
   UINT DestOffsetIn32BitValues)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnSetGraphicsRoot32BitConstants");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_32bit_constants(
          list, "pfnSetGraphicsRoot32BitConstants", true, RootParameterIndex,
          Num32BitValuesToSet, pSrcData, DestOffsetIn32BitValues))
      return;
   d3d12_cmd_set_root_32bit_constants(&list->root_heaps, &list->gfx_root_state,
                                      "pfnSetGraphicsRoot32BitConstants",
                                      RootParameterIndex, Num32BitValuesToSet,
                                      pSrcData, DestOffsetIn32BitValues);
}

void APIENTRY
d3d12_cmd_list_set_graphics_root_constant_buffer_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList,
                          "pfnSetGraphicsRootConstantBufferView");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_buffer_view(
          list,
          D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_CONSTANT_BUFFER_VIEW,
          RootParameterIndex, BufferLocation))
      return;
   d3d12_cmd_set_root_constant_buffer_view(&list->root_heaps,
                                           &list->gfx_root_state,
                                           "pfnSetGraphicsRootConstantBufferView",
                                           RootParameterIndex, BufferLocation);
}

void APIENTRY
d3d12_cmd_list_set_graphics_root_shader_resource_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList,
                          "pfnSetGraphicsRootShaderResourceView");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_buffer_view(
          list,
          D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_SHADER_RESOURCE_VIEW,
          RootParameterIndex, BufferLocation))
      return;
   d3d12_cmd_set_root_shader_resource_view(&list->root_heaps,
                                           &list->gfx_root_state,
                                           "pfnSetGraphicsRootShaderResourceView",
                                           RootParameterIndex, BufferLocation);
}

void APIENTRY
d3d12_cmd_list_set_graphics_root_unordered_access_view(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT RootParameterIndex,
   D3D12DDI_GPU_VIRTUAL_ADDRESS BufferLocation)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList,
                          "pfnSetGraphicsRootUnorderedAccessView");

   if (list == NULL)
      return;
   if (d3d12_cmd_bundle_record_root_buffer_view(
          list,
          D3D12_CMD_BUNDLE_PACKET_SET_GRAPHICS_ROOT_UNORDERED_ACCESS_VIEW,
          RootParameterIndex, BufferLocation))
      return;
   d3d12_cmd_set_root_unordered_access_view(&list->root_heaps,
                                            &list->gfx_root_state,
                                            "pfnSetGraphicsRootUnorderedAccessView",
                                            RootParameterIndex, BufferLocation);
}

void APIENTRY
d3d12_cmd_list_clear_root_arguments(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_cmd_list *list =
      d3d12_cmd_list_bind_target(hCommandList, "pfnClearRootArguments");

   if (list == NULL)
      return;
   /* 两个绑定点的根参数状态都清：共用项的原型没有绑定点参数（d3d12_cmd_root.h
    * 的 d3d12_cmd_clear_root_arguments）。 */
   d3d12_cmd_clear_root_arguments(&list->root_heaps, &list->root_state);
   d3d12_cmd_clear_root_arguments(&list->root_heaps, &list->gfx_root_state);
}

/* ---- 命令列表表其余各项共用的入口 ------------------------------------------ */

bool
d3d12_cmd_list_recording_target(D3D12DDI_HCOMMANDLIST hCommandList,
                                const char *entry,
                                struct d3d12_device **out_dev,
                                void **out_cmdbuf)
{
   return d3d12_cmd_list_dispatch_target(hCommandList, entry, out_dev,
                                         out_cmdbuf) != NULL;
}

void
d3d12_cmd_list_backend_failed(D3D12DDI_HCOMMANDLIST hCommandList, HRESULT hr)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);

   if (list == NULL) {
      D3D12_LOG_ONCE("backend failure to a list not created",
                     "command list %p was not created (magic 0x%08x), the "
                     "backend failure is not reported",
                     hCommandList.pDrvPrivate,
                     cmd_list_magic_of(hCommandList));
      return;
   }
   cmd_list_enter_error(list, hr);
}

bool
d3d12_cmd_list_track_query_heap(D3D12DDI_HCOMMANDLIST hCommandList,
                                const char *entry,
                                struct d3d12_query_heap *heap)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);
   uint32_t i;

   if (list == NULL) {
      D3D12_LOG_ONCE("query heap tracked on a list not created",
                     "%s: command list %p was not created (magic 0x%08x), "
                     "query heap %p is not tracked",
                     entry, hCommandList.pDrvPrivate,
                     cmd_list_magic_of(hCommandList), (void *)heap);
      return false;
   }

   /* 已经认领过初始化的堆不再记（照 vkd3d-proton 的
    * d3d12_command_list_track_query_heap）；同一张列表里重复用到的堆只记一次。 */
   if (!d3d12_query_heap_needs_init(heap))
      return true;
   for (i = 0; i < list->submit.query_heap_count; i++) {
      if (list->query_heaps[i] == heap)
         return true;
   }

   if (list->submit.query_heap_count == list->query_heap_capacity) {
      uint32_t capacity = list->query_heap_capacity == 0
                             ? 4 : list->query_heap_capacity * 2;
      struct d3d12_query_heap **grown;

      grown = realloc(list->query_heaps, (size_t)capacity * sizeof(*grown));
      if (grown == NULL) {
         D3D12_LOG_ONCE("no host memory for the query heap list",
                        "%s: command list %p: cannot track query heap %p: no "
                        "host memory for %u entries, HRESULT 0x%08lx",
                        entry, (void *)list, (void *)heap, capacity,
                        (unsigned long)E_OUTOFMEMORY);
         return false;
      }
      list->query_heaps = grown;
      list->query_heap_capacity = capacity;
      list->submit.query_heaps = grown;
   }
   list->query_heaps[list->submit.query_heap_count++] = heap;
   return true;
}

bool
d3d12_cmd_list_track_reserved_write(D3D12DDI_HCOMMANDLIST hCommandList,
                                    const char *entry,
                                    const struct d3d12_resource *resource)
{
   struct d3d12_cmd_list *list;
   uint32_t i;

   /* 只有层级 2 才在交出之后清零页（层级 1 的 NULL 块读写未定义），其余层级与普通
    * 资源都不记。层级取设备上缓存的判定，每次只读一个原子量。句柄的合法性由入口
    * 随后的核对判定，这里只对建出的资源取字段。 */
   if (!d3d12_resource_is_created(resource) || !d3d12_reserved_is(resource))
      return true;
   list = cmd_list_from_handle(hCommandList);
   if (list == NULL)
      return true;
   if (d3d12_reserved_tiled_tier(list->dev) < D3D12DDI_TILED_RESOURCES_TIER_2)
      return true;
   for (i = 0; i < list->submit.reserved_write_count; i++) {
      if (list->reserved_writes[i] == resource)
         return true;
   }

   if (list->submit.reserved_write_count == list->reserved_write_capacity) {
      uint32_t capacity = list->reserved_write_capacity == 0
                             ? 4 : list->reserved_write_capacity * 2;
      const struct d3d12_resource **grown;

      grown = realloc((void *)list->reserved_writes,
                      (size_t)capacity * sizeof(*grown));
      if (grown == NULL) {
         /* 不静默丢掉记录：丢掉时这份资源的零页在交出之后不清，此后 NULL 块读到
          * 写进去的数据。列表进入出错态，关闭之后提交整批拒绝。 */
         D3D12_LOG_ONCE("no host memory for the reserved write list",
                        "%s: command list %p: cannot record reserved resource "
                        "%p as a write destination: no host memory for %u "
                        "entries, HRESULT 0x%08lx",
                        entry, (void *)list, (const void *)resource, capacity,
                        (unsigned long)E_OUTOFMEMORY);
         cmd_list_enter_error(list, E_OUTOFMEMORY);
         return false;
      }
      list->reserved_writes = grown;
      list->reserved_write_capacity = capacity;
      list->submit.reserved_writes = grown;
   }
   list->reserved_writes[list->submit.reserved_write_count++] = resource;
   return true;
}

/* ---- 派发一族的录制入口与列表内容的访问器（D12-CMD-DISP） ------------------ */

struct d3d12_cmd_list *
d3d12_cmd_list_dispatch_target(D3D12DDI_HCOMMANDLIST hCommandList,
                               const char *entry, struct d3d12_device **out_dev,
                               void **out_cmdbuf)
{
   struct d3d12_cmd_list *list =
      cmd_list_record_target(hCommandList, entry, true, true);

   if (list == NULL)
      return NULL;
   *out_dev = list->dev;
   *out_cmdbuf = list->cmdbuf;
   return list;
}

struct d3d12_cmd_list *
d3d12_cmd_list_build_target(D3D12DDI_HCOMMANDLIST hCommandList,
                            const char *entry, struct d3d12_device **out_dev,
                            void **out_cmdbuf)
{
   /* 与派发同一规则，但不冲刷待建批：构建入口自己要把这一份攒进批（d3d12_rt_batch.h）。 */
   struct d3d12_cmd_list *list =
      cmd_list_record_target(hCommandList, entry, true, false);

   if (list == NULL)
      return NULL;
   *out_dev = list->dev;
   *out_cmdbuf = list->cmdbuf;
   return list;
}

bool
d3d12_cmd_list_rt_batch_enabled(const struct d3d12_cmd_list *list)
{
   return d3d12_cmd_list_is_created(list) && list->rt_batch_enabled;
}

struct d3d12_rt_batch *
d3d12_cmd_list_rt_batch_rw(struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   if (list->rt_batch == NULL)
      list->rt_batch = d3d12_rt_batch_create();
   return list->rt_batch;
}

HRESULT
d3d12_cmd_list_rt_batch_flush(struct d3d12_cmd_list *list, const char *entry,
                              const char *reason)
{
   struct d3d12_rt_build_args infos[D3D12_RT_BATCH_MAX];
   struct d3d12_rt_batch *batch;
   uint32_t count;
   uint32_t i;
   HRESULT hr;

   if (list == NULL || list->rt_batch == NULL || list->rt_batch->count == 0)
      return S_OK;
   batch = list->rt_batch;
   count = batch->count;

   /* 命令缓冲已不在可录状态（出错态、池销毁、关闭之后再复位之前）：批里的
    * 构建不能录进任何缓冲，丢弃。 */
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING || !list->cmdbuf_open ||
       list->cmdbuf == NULL) {
      d3d12_rt_batch_clear(batch);
      return S_OK;
   }
   if (list->dev == NULL || list->dev->backend == NULL ||
       list->dev->backend->cmd_rt_build == NULL) {
      D3D12_LOG_ONCE("no rt build backend for batch",
                     "%s: command list %p: this build has no raytracing "
                     "backend, %u pending raytracing build(s) are dropped, "
                     "report E_FAIL (0x80004005)",
                     entry != NULL ? entry : "command list entry", (void *)list,
                     (unsigned)count);
      d3d12_rt_batch_clear(batch);
      cmd_list_enter_error(list, E_FAIL);
      return E_FAIL;
   }

   /* 后端一次收 n 份：参数数组从批里逐份复制到栈上（args 里的 desc 与
    * postbuilds 仍指向批自己的存储，后端在调用期间读）。 */
   for (i = 0; i < count; i++)
      infos[i] = batch->entries[i].args;

   if (entry == NULL)
      entry = "command list entry";
   if (reason == NULL)
      reason = entry;
   d3d12_log("%s: command list %p: %u raytracing build(s) recorded in one call "
             "(%s)",
             entry, (void *)list, (unsigned)count, reason);

   hr = list->dev->backend->cmd_rt_build(list->dev, list->cmdbuf, count, infos);
   d3d12_rt_batch_clear(batch);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend batch build failed",
                     "%s: command list %p: backend cmd_rt_build returned "
                     "HRESULT 0x%08lx for %u raytracing build(s), the batch is "
                     "dropped",
                     entry, (void *)list, (unsigned long)hr, (unsigned)count);
      cmd_list_enter_error(list, hr);
      return hr;
   }
   return S_OK;
}

const void *
d3d12_cmd_list_pipeline(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->pipeline;
}

void
d3d12_cmd_list_set_raytracing_pipeline_state(struct d3d12_cmd_list *list,
                                            const void *state_object)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   /* 与计算、图形的管线状态同一个槽位：后设者替换前者。 */
   list->pipeline = state_object;
   list->pipeline_is_raytracing = true;
}

const void *
d3d12_cmd_list_raytracing_pipeline(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list) || !list->pipeline_is_raytracing)
      return NULL;
   return list->pipeline;
}

void *
d3d12_cmd_list_rt_bound(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->rt_bound;
}

uint32_t
d3d12_cmd_list_rt_stack(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return 0;
   return list->rt_stack;
}

void
d3d12_cmd_list_rt_bound_set(struct d3d12_cmd_list *list, void *pipeline)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   list->rt_bound = pipeline;
}

void
d3d12_cmd_list_rt_stack_set(struct d3d12_cmd_list *list, uint32_t stack_size)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   list->rt_stack = stack_size;
}

struct d3d12_cmd_list *
d3d12_cmd_list_draw_target(D3D12DDI_HCOMMANDLIST hCommandList,
                           const char *entry, struct d3d12_device **out_dev,
                           void **out_cmdbuf)
{
   /* 不结束开着的渲染通道：绘制落在通道里，这是与派发、拷贝
    * 等录制入口的唯一分别。 */
   struct d3d12_cmd_list *list =
      cmd_list_record_target(hCommandList, entry, false, true);

   if (list == NULL)
      return NULL;
   *out_dev = list->dev;
   *out_cmdbuf = list->cmdbuf;
   return list;
}

const void *
d3d12_cmd_list_gfx_bound(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->gfx_bound;
}

unsigned
d3d12_cmd_list_gfx_variant(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return 0;
   return list->gfx_variant;
}

void
d3d12_cmd_list_gfx_bound_set(struct d3d12_cmd_list *list,
                             const void *pipeline, unsigned variant)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   list->gfx_bound = pipeline;
   list->gfx_variant = variant;
}

struct d3d12_root_heaps *
d3d12_cmd_list_root_heaps_rw(struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return &list->root_heaps;
}

struct d3d12_root_state *
d3d12_cmd_list_root_state_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->root_state;
}

struct d3d12_root_state *
d3d12_cmd_list_gfx_root_state_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->gfx_root_state;
}

const void *
d3d12_cmd_list_compute_bound(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->compute_bound;
}

void
d3d12_cmd_list_compute_bound_set(struct d3d12_cmd_list *list,
                                 const void *pipeline)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   list->compute_bound = pipeline;
}

struct d3d12_cmd_pool *
d3d12_cmd_list_pool(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->pool;
}

D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_cmd_list_queue_flags(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return (D3D12DDI_COMMAND_QUEUE_FLAGS)0;
   return list->submit.queue_flags;
}

bool
d3d12_cmd_list_marker_view(const struct d3d12_cmd_list *list,
                           struct d3d12_cmd_list_marker_view *out)
{
   if (out == NULL)
      return false;
   memset(out, 0, sizeof(*out));
   if (!d3d12_cmd_list_is_created(list))
      return false;
   out->h_rt_command_list = list->h_rt_command_list;
   if (list->markers == NULL || !list->markers->active)
      return true;
   out->high = (UINT32)list->markers->record.high;
   out->count = list->markers->record.count;
   out->lows = list->markers->record.low;
   out->allocation = list->markers->allocation;
   out->map = list->markers->map;
   out->history = list->markers->history;
   return true;
}

void
d3d12_cmd_list_pool_destroyed(struct d3d12_cmd_list *list,
                              const struct d3d12_cmd_pool *pool)
{
   if (!d3d12_cmd_list_is_created(list)) {
      D3D12_LOG_ONCE("pool destroyed for a list not created",
                     "pfnDestroyCommandPool: command pool %p was recording for "
                     "command list %p, which was not created, nothing is "
                     "cleared", (const void *)pool, (void *)list);
      return;
   }

   /* 命令缓冲随池一并收回：列表丢掉池与命令缓冲的指针，可提交对象不再列出
    * 命令缓冲；开着的渲染通道一并视为已关（它的命令在这条命令缓冲里）。 */
   list->pool = NULL;
   list->cmdbuf = NULL;
   list->cmdbuf_open = false;
   cmd_list_reset_segments(list, NULL);
   list->submit.closed = false;
   d3d12_cmd_pass_reset(&list->pass);
   /* 显式通道的解析清单在这条命令缓冲里的命令之后：随命令缓冲一并作废。 */
   d3d12_cmd_rpass_reset(&list->rpass);
   /* 谓词的解析结果在这条命令缓冲里的池临时缓冲区里：随命令缓冲一并作废。 */
   d3d12_cmd_list_predicate_clear(list);
   /* 待建批的命令在这条命令缓冲里：随命令缓冲一并丢弃，不能录到已收回的缓冲
    * （d3d12_rt_batch.h）。 */
   d3d12_rt_batch_clear(list->rt_batch);

   /* 录制态进入出错态，此后的录制入口按"忽略"接受，不再往已收回的命令缓冲里
    * 写。不经回调上报：错误标记置上，之后的后端失败也不再报。 */
   if (list->state == D3D12_CMD_LIST_STATE_RECORDING) {
      list->state = D3D12_CMD_LIST_STATE_ERROR;
      list->error_reported = true;
   }
   D3D12_LOG_ONCE("pool destroyed while recording",
                  "pfnDestroyCommandPool: command pool %p was destroyed while "
                  "command list %p was recording: the command list drops its "
                  "command buffer and is %s",
                  (const void *)pool, (void *)list,
                  cmd_list_state_name(list->state));
}

/* ---- 查询（只读，供单测使用） ---------------------------------------------- */

bool
d3d12_cmd_list_is_created(const struct d3d12_cmd_list *list)
{
   return list != NULL && list->magic == D3D12_CMD_LIST_MAGIC;
}

enum d3d12_cmd_list_state
d3d12_cmd_list_state(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return (enum d3d12_cmd_list_state)0;
   return list->state;
}

const struct d3d12_root_heaps *
d3d12_cmd_list_root_heaps(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return &list->root_heaps;
}

const struct d3d12_root_state *
d3d12_cmd_list_root_state(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->root_state;
}

const struct d3d12_root_state *
d3d12_cmd_list_gfx_root_state(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->gfx_root_state;
}

bool
d3d12_cmd_list_is_bundle(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return false;
   return cmd_list_is_bundle(list);
}

struct d3d12_cmd_bundle *
d3d12_cmd_list_bundle_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return cmd_list_is_bundle(list) ? &list->bundle : NULL;
}

/* ---- 渲染目标绑定快照的访问器（D12-RT-BIND） -------------------------------- */

struct d3d12_cmd_rt_targets *
d3d12_cmd_list_rt_targets_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return list->rt_targets;
}

void
d3d12_cmd_list_rt_targets_set(struct d3d12_cmd_list *list,
                              struct d3d12_cmd_rt_targets *targets)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return;
   list->rt_targets = targets;
}

const struct d3d12_cmd_rt_targets *
d3d12_cmd_list_rt_targets(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return list->rt_targets;
}

/* ---- 渲染通道状态的访问器（D12-RT-PASS） ------------------------------------ */

struct d3d12_cmd_pass *
d3d12_cmd_list_pass_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->pass;
}

/* ---- 显式渲染通道状态的访问器（D12-X12-RPASS） ------------------------------ */

struct d3d12_cmd_rpass_state *
d3d12_cmd_list_rpass_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->rpass;
}

const struct d3d12_cmd_rpass_state *
d3d12_cmd_list_rpass(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->rpass;
}

/* ---- 谓词状态（D12-QRY-PRED） ----------------------------------------------- */

struct d3d12_cmd_predicate *
d3d12_cmd_list_predicate_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->predicate;
}

const struct d3d12_cmd_predicate *
d3d12_cmd_list_predicate(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->predicate;
}

void
d3d12_cmd_list_predicate_clear(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return;
   list->predicate.active = false;
   list->predicate.buffer = NULL;
   list->predicate.offset = 0;
}

/* ---- 流输出状态（d3d12_cmd_so.h） ------------------------------------------ */

struct d3d12_cmd_so_state *
d3d12_cmd_list_so_state_rw(D3D12DDI_HCOMMANDLIST hCommandList,
                           struct d3d12_cmd_list **out_list)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);

   if (out_list != NULL)
      *out_list = list;
   if (list == NULL)
      return NULL;
   return list->so;
}

struct d3d12_cmd_so_state *
d3d12_cmd_list_so_state_allocate(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);

   if (list == NULL)
      return NULL;
   if (list->so == NULL) {
      /* calloc 的清零就是初始状态：四个槽未绑定、变换反馈未活动。 */
      list->so = (struct d3d12_cmd_so_state *)calloc(1, sizeof(*list->so));
      if (list->so == NULL)
         return NULL;
   }
   return list->so;
}

/* ---- 遮挡查询的两张表（D12-QRY-OCC） ---------------------------------------- */

struct d3d12_cmd_query_tables *
d3d12_cmd_list_query_tables(D3D12DDI_HCOMMANDLIST hCommandList,
                            struct d3d12_cmd_list **out_list)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);

   if (out_list != NULL)
      *out_list = list;
   if (list == NULL)
      return NULL;
   return &list->query_tables;
}

/* ---- 输入装配状态的访问器（D12-DRAW-DRAW） ---------------------------------- */

struct d3d12_cmd_draw_state *
d3d12_cmd_list_draw_state_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return list->draw_state;
}

void
d3d12_cmd_list_draw_state_set(struct d3d12_cmd_list *list,
                              struct d3d12_cmd_draw_state *state)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return;
   list->draw_state = state;
}

const struct d3d12_cmd_draw_state *
d3d12_cmd_list_draw_state(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return list->draw_state;
}

/* ---- 视频处理硬件段（d3d12_vp_hw.c 调用） ---------------------------------- */

static HRESULT
cmd_list_switch_cmdbuf(D3D12DDI_HCOMMANDLIST hCommandList,
                       struct d3d12_cmd_list *list, void **out_cmdbuf)
{
   void *next_cmdbuf = NULL;
   HRESULT hr;

   *out_cmdbuf = NULL;
   /* 结束当前命令缓冲之前先关掉开着的渲染通道并兑现待清（出错态不再录待清）。 */
   d3d12_cmd_pass_end(&list->pass, hCommandList, list->dev, list->cmdbuf);
   if (list->state == D3D12_CMD_LIST_STATE_RECORDING)
      d3d12_cmd_pass_flush_pending(&list->pass, hCommandList, list->dev,
                                   list->cmdbuf);

   hr = d3d12_cmd_pool_recording_end(list->pool, list->cmdbuf);
   list->cmdbuf_open = false;
   if (FAILED(hr) || list->state != D3D12_CMD_LIST_STATE_RECORDING) {
      HRESULT fail_hr = FAILED(hr) ? hr : E_FAIL;

      d3d12_cmd_list_backend_failed(hCommandList, fail_hr);
      return fail_hr;
   }

   hr = d3d12_cmd_pool_acquire(list->pool, list, &next_cmdbuf);
   if (FAILED(hr)) {
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return hr;
   }

   list->cmdbuf = next_cmdbuf;
   list->cmdbuf_open = true;
   cmd_list_invalidate_cmdbuf_state(list);
   *out_cmdbuf = next_cmdbuf;
   return S_OK;
}

HRESULT
d3d12_cmd_list_vp_hw_seg_begin(D3D12DDI_HCOMMANDLIST hCommandList,
                               enum d3d12_vp_hw_kind kind, const void *proc,
                               const void *rec, size_t bytes,
                               void **out_cmdbuf)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);
   struct d3d12_vp_hw_seg *seg;
   void *fallback_cmdbuf = NULL;
   size_t hdr_bytes;
   HRESULT hr;

   if (out_cmdbuf != NULL)
      *out_cmdbuf = NULL;
   if (list == NULL || cmd_list_is_bundle(list)) {
      D3D12_LOG_ONCE("vp hw seg_begin invalid list",
                     "d3d12: video-hw seg_begin rejected: list %p invalid or "
                     "bundle",
                     hCommandList.pDrvPrivate);
      return E_INVALIDARG;
   }
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING || !list->cmdbuf_open ||
       list->pool == NULL) {
      if (list->state != D3D12_CMD_LIST_STATE_ERROR) {
         D3D12_LOG_ONCE("vp hw seg_begin state",
                        "d3d12: video-hw seg_begin rejected: list %p is %s",
                        (void *)list, cmd_list_state_name(list->state));
      }
      return list->state == D3D12_CMD_LIST_STATE_ERROR ? E_FAIL : E_INVALIDARG;
   }
   if (list->vp_hw_in_fallback) {
      D3D12_LOG_ONCE("vp hw seg_begin nested",
                     "d3d12: video-hw seg_begin rejected: list %p already "
                     "inside a segment",
                     (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return E_INVALIDARG;
   }
   if ((kind != D3D12_VP_HW_RGA3 && kind != D3D12_VP_HW_IEP2) ||
       (bytes != 0u && rec == NULL)) {
      D3D12_LOG_ONCE("vp hw seg_begin args",
                     "d3d12: video-hw seg_begin rejected: kind=%d bytes=%zu",
                     (int)kind, bytes);
      return E_INVALIDARG;
   }

   /* 先从命令池的 CPU 内存区配好段记录、段表与主线命令缓冲数组的扩容空间；
    * 失败时不切当前命令缓冲，按后端失败上报。 */
   hdr_bytes = (sizeof(*seg) + 15u) & ~(size_t)15u;
   if (bytes > SIZE_MAX - hdr_bytes) {
      d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
      return E_OUTOFMEMORY;
   }
   seg = (struct d3d12_vp_hw_seg *)d3d12_cmd_pool_cpu_alloc(
      list->pool, hdr_bytes + bytes, 16u);
   if (seg == NULL) {
      D3D12_LOG_ONCE("vp hw seg alloc failed",
                     "d3d12: video-hw seg_begin: list %p out of pool CPU memory "
                     "(%zu bytes)",
                     (void *)list, hdr_bytes + bytes);
      d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
      return E_OUTOFMEMORY;
   }
   memset(seg, 0, sizeof(*seg));
   seg->kind = kind;
   seg->proc = proc;
   seg->before = list->submit.cmdbuf_count;
   seg->rec_bytes = bytes;
   if (bytes != 0u) {
      void *dst = (uint8_t *)seg + hdr_bytes;

      memcpy(dst, rec, bytes);
      seg->rec = dst;
   }

   if (list->submit.vp_hw_seg_count == list->vp_hw_seg_capacity) {
      uint32_t new_cap =
         list->vp_hw_seg_capacity == 0u ? 4u : list->vp_hw_seg_capacity * 2u;
      const struct d3d12_vp_hw_seg **new_segs;

      if (new_cap <= list->vp_hw_seg_capacity ||
          (size_t)new_cap > SIZE_MAX / sizeof(*new_segs)) {
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return E_OUTOFMEMORY;
      }
      new_segs = (const struct d3d12_vp_hw_seg **)d3d12_cmd_pool_cpu_alloc(
         list->pool, (size_t)new_cap * sizeof(*new_segs), 8u);
      if (new_segs == NULL) {
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return E_OUTOFMEMORY;
      }
      if (list->submit.vp_hw_seg_count != 0u) {
         memcpy(new_segs, list->vp_hw_segs,
                (size_t)list->submit.vp_hw_seg_count * sizeof(*new_segs));
      }
      list->vp_hw_segs = new_segs;
      list->vp_hw_seg_capacity = new_cap;
      list->submit.vp_hw_segs = new_segs;
   }

   /* 从单槽快路径扩容主线数组（至少能容纳 seg_end 即将追加的下一条主线命令缓
    * 冲，避免 seg_end 再走 CPU 内存分配）。 */
   if (list->submit.cmdbuf_count >= list->cmdbuf_capacity) {
      uint32_t new_cap =
         list->cmdbuf_capacity < 4u ? 4u : list->cmdbuf_capacity * 2u;
      void **new_arr;

      if (new_cap <= list->cmdbuf_capacity ||
          (size_t)new_cap > SIZE_MAX / sizeof(*new_arr)) {
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return E_OUTOFMEMORY;
      }
      new_arr = (void **)d3d12_cmd_pool_cpu_alloc(
         list->pool, (size_t)new_cap * sizeof(*new_arr), 8u);
      if (new_arr == NULL) {
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return E_OUTOFMEMORY;
      }
      if (list->submit.cmdbuf_count != 0u) {
         memcpy(new_arr, list->submit.cmdbufs,
                (size_t)list->submit.cmdbuf_count * sizeof(*new_arr));
      }
      list->cmdbuf_array = new_arr;
      list->cmdbuf_capacity = new_cap;
      list->submit.cmdbufs = new_arr;
   }

   hr = cmd_list_switch_cmdbuf(hCommandList, list, &fallback_cmdbuf);
   if (FAILED(hr))
      return hr;

   seg->fallback_cmdbuf = fallback_cmdbuf;
   list->vp_hw_segs[list->submit.vp_hw_seg_count++] = seg;
   list->submit.vp_hw_segs = list->vp_hw_segs;
   list->vp_hw_in_fallback = true;
   if (out_cmdbuf != NULL)
      *out_cmdbuf = fallback_cmdbuf;
   return S_OK;
}

HRESULT
d3d12_cmd_list_vp_hw_seg_end(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);
   void *next_cmdbuf = NULL;
   HRESULT hr;

   if (list == NULL || cmd_list_is_bundle(list)) {
      D3D12_LOG_ONCE("vp hw seg_end invalid list",
                     "d3d12: video-hw seg_end rejected: list %p invalid or "
                     "bundle",
                     hCommandList.pDrvPrivate);
      return E_INVALIDARG;
   }
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING || !list->cmdbuf_open ||
       list->pool == NULL || !list->vp_hw_in_fallback) {
      if (list->state != D3D12_CMD_LIST_STATE_ERROR) {
         D3D12_LOG_ONCE("vp hw seg_end state",
                        "d3d12: video-hw seg_end rejected: list %p state=%s "
                        "in_fallback=%u",
                        (void *)list, cmd_list_state_name(list->state),
                        list->vp_hw_in_fallback ? 1u : 0u);
      }
      return list->state == D3D12_CMD_LIST_STATE_ERROR ? E_FAIL : E_INVALIDARG;
   }

   hr = cmd_list_switch_cmdbuf(hCommandList, list, &next_cmdbuf);
   if (FAILED(hr))
      return hr;

   list->cmdbuf_array[list->submit.cmdbuf_count++] = next_cmdbuf;
   list->submit.cmdbufs = list->cmdbuf_array;
   list->vp_hw_in_fallback = false;
   return S_OK;
}
