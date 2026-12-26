/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-LIST
 */

/*
 * 命令列表对象的生命周期与根参数入口（模块文档 rk3588gpu-win/docs/d3d12/commands/command-lists/）。
 *
 * 本文件实现命令列表的三个设备核心表项与命令列表表的二十一项：关闭、复位、设管线
 * 状态、设标记、设受保护资源会话、计算根参数九项与图形根参数七项。录制入口共用的
 * 解析、出错上报、列表内容的访问器与视频处理硬件段在 d3d12_cmd_list_state.c；对象
 * 本身（struct d3d12_cmd_list）与钩子表在私有头 d3d12_cmd_list_state.h，只有这两个
 * 文件包含它。设渲染目标（下标 48）的实现在 d3d12_cmd_rt.c，设谓词（下标 23）在
 * d3d12_cmd_predicate.c，两者都经状态层的访问器取对象内嵌的状态。
 * 列表对象就地构造在运行时给的私有内存里，以可提交对象
 * （struct d3d12_queue_submittable，d3d12_queue.h）为首成员：D12-QUE 的提交
 * 入口把句柄的 pDrvPrivate 直接当作可提交对象读，closed 为假或 cmdbufs 与条
 * 数不符的列表整批拒绝。
 *
 * 钩子表：状态层对录制模块（渲染通道、显式通道、光追构建、命令包与绘制）的调用
 * 不点名，经列表对象上的 struct d3d12_cmd_list_hooks 走（结束通道、兑现待清、通道
 * 与显式通道复位、清待建批、命令包出错、图形状态置脏七项）。表的实例在本文件，
 * pfnCreateCommandList 清零对象之后、写魔数之前装进 list->hooks：核心文件（命令
 * 池、谓词、内部着色器、标记、队列、视频处理等）经状态层取列表时，不再经它把录制
 * 模块拉进同一个调用环。本文件自己的生命周期函数照旧点名调各录制模块的复位与收尾。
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
 * 的设置函数，参数校验与写原因都在那一侧；设管线状态（下标 29）存句
 * 柄并把图形状态置脏（d3d12_cmd_draw.h）；输入装配三项（下标 24、45、46，
 * 实现在 d3d12_cmd_draw.c）把换算后的取值存进输入装配的状态；两者与
 * SetDescriptorHeaps 共用只存状态的先导 d3d12_cmd_list_bind_target（在
 * d3d12_cmd_list_state.c），ClearRootArguments 为计算与图形绑定点共用，后者清两份
 * 根参数状态。复位成功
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
 * 重新录制。复位阶段的失败经 d3d12_cmd_list_report_error、关闭中的后端失败经
 * d3d12_cmd_list_enter_error 上报（两者在 d3d12_cmd_list_state.c）。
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
 * 关闭在录全屏障之前结束开着的渲染通道，复位视为已关。
 *
 * 待建批（RK_D3D12_RT_BATCH 为 1 时的光追构建，d3d12_rt_batch.h）：列表持有一
 * 份（第一次追加时经 d3d12_cmd_list_rt_batch_rw 按需堆分配）。Close 在结束通道与
 * 兑现待清之后、全屏障之前冲刷（冲刷在 d3d12_cmd_list_state.c），Reset 丢弃，
 * 销毁时释放；别的写命令缓冲的入口在交出列表之前冲刷、池销毁时丢弃，见状态层。
 *
 * ETW 标记（d3d12_marker.h，模块文档 integration/etw-markers/）：带
 * ENABLE_MARKERS 的直接列表在建成与每次复位时按判定按需建自己的时间戳查询池与
 * 历史缓冲（进入录制时清计数并写开始时间戳），pfnSetMarker 记低位并写时间戳，
 * 关闭时写结束时间戳并一次拷进历史缓冲，销毁时按相反次序拆除。不带标记的列表
 * 与判定为关时逐字节与改动前相同。标记数据经 d3d12_cmd_list_marker_view（在
 * d3d12_cmd_list_state.c）交给提交入口。
 */

#include "d3d12_cmd_list_state.h"

#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_backend.h"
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
#include "d3d12_queue.h"
#include "d3d12_rt_batch.h"
#include "d3d12_video_list.h"

/* 钩子表的实例（struct d3d12_cmd_list_hooks，d3d12_cmd_list_state.h）：状态层经
 * list->hooks 调到的录制模块函数。d3d12_cmd_list_create 装进每张建出的 3D 列表。 */
static const struct d3d12_cmd_list_hooks cmd_list_hooks = {
   .pass_end = d3d12_cmd_pass_end,
   .pass_flush_pending = d3d12_cmd_pass_flush_pending,
   .pass_reset = d3d12_cmd_pass_reset,
   .rpass_reset = d3d12_cmd_rpass_reset,
   .rt_batch_clear = d3d12_rt_batch_clear,
   .bundle_fail = d3d12_cmd_bundle_fail,
   .draw_dirty_graphics = d3d12_cmd_draw_dirty_graphics,
};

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

   /* 钩子表（d3d12_cmd_list_state.h）在写魔数之前装上：魔数置上之后状态层的调用
    * 点就可能走到这张列表。 */
   list->hooks = &cmd_list_hooks;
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
   /* 已 Close 且未提交的列表销毁：池的已 Close 未提交计数减掉自己这一份（池
    * 销毁过时经注册表查不到，不碰悬空指针，只清标志）。 */
   if (list->submit.pool_closed_counted) {
      if (list->submit.pool != NULL)
         d3d12_cmd_pool_closed_drop(list->submit.pool,
                                    list->submit.pool_reset_gen);
      list->submit.pool_closed_counted = false;
   }
   list->pool = NULL;
   list->cmdbuf = NULL;
   list->submit.pool = NULL;
   list->submit.pool_reset_gen = 0u;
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
      d3d12_cmd_list_report_error(list, E_FAIL);
      return;
   }

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null reset desc",
                     "pfnResetCommandList: invalid argument: pArgs is NULL, "
                     "the reset is rejected");
      d3d12_cmd_list_report_error(list, E_INVALIDARG);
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
         d3d12_cmd_list_report_error(list, err.hr);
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
      d3d12_cmd_list_report_error(list, E_INVALIDARG);
      return;
   }
   pool = d3d12_cmd_recorder_target_pool(recorder);
   if (pool == NULL) {
      D3D12_LOG_ONCE("recorder has no target pool",
                     "pfnResetCommandList: command list %p: command recorder "
                     "%p has no target command pool, the reset is rejected",
                     (void *)list, (const void *)recorder);
      d3d12_cmd_list_report_error(list, E_INVALIDARG);
      return;
   }

   /* 复位参数：只查 CommandListFlags（d3d12_cmd_rules.h）。录制器与列表的
    * QueueFlags 不作比对，两边的原值写进复位成功行。 */
   if (!d3d12_cmd_list_reset_valid(pArgs, &err)) {
      D3D12_LOG_ONCE(err.reason,
                     "pfnResetCommandList: command list %p: reset desc "
                     "rejected: %s=%llu (%s), the reset is rejected",
                     (void *)list, err.field, err.value, err.reason);
      d3d12_cmd_list_report_error(list, err.hr);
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
      d3d12_cmd_list_report_error(list, hr);
      return;
   }

   /* 旧列表已 Close 且未提交：这次复位把旧内容作废，池的已 Close 未提交计数
    * 减掉自己这一份（B2；用旧池与旧的录制世代，下面换成新取用的池与新世代）。 */
   if (list->submit.pool_closed_counted) {
      if (list->submit.pool != NULL)
         d3d12_cmd_pool_closed_drop(list->submit.pool,
                                    list->submit.pool_reset_gen);
      list->submit.pool_closed_counted = false;
   }
   /* 旧命令缓冲不交还：留在池的"已用"链表，等池复位回收。新命令缓冲里没有
    * 绑定：派发的重绑记账清空，下一次派发重新绑管线状态的编译结果。 */
   list->pool = pool;
   /* 提交入口的可提交对象记下池与录制时池的复位世代号（Close 不清）：队列在
    * 提交成功处按池把最后提交点记上，池复位与销毁据此判断 GPU 是否已读完；
    * 池复位过之后再提交这张旧列表时提交入口按世代不符整批拒绝。 */
   list->submit.pool = pool;
   list->submit.pool_reset_gen = d3d12_cmd_pool_reset_generation(pool);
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
            d3d12_cmd_list_enter_error(list, hr);
      }

      if (list->state == D3D12_CMD_LIST_STATE_RECORDING) {
         bool have_barrier = list->dev->backend != NULL &&
                             list->dev->backend->cmd->cmd_barrier != NULL;

         /* 关闭前的全局屏障：源 ALL_COMMANDS 与
          * MEMORY_WRITE；目的 ALL_COMMANDS|HOST 与
          * MEMORY_READ|MEMORY_WRITE|HOST_READ。失败进入出错态，命令缓冲仍
          * 结束，closed 保持假。 */
         hr = have_barrier
                 ? list->dev->backend->cmd->cmd_barrier(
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
            d3d12_cmd_list_enter_error(list, hr);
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
         d3d12_cmd_list_enter_error(list, hr);
   }

   /* 命令缓冲已随池收回（cmdbuf_open 为假）的关闭同样不留待清：上面没有兑
    * 现到的路径在这里丢掉，已兑现或已丢弃的表已空，这是空操作。 */
   d3d12_cmd_pass_drop_pending(&list->pass);

   /* 离开录制：无错时置 closed（提交据此接受）；出错时 closed 保持假，提交
    * 据此整批拒绝，之后仍然复位、重新录制。 */
   if (list->state == D3D12_CMD_LIST_STATE_RECORDING) {
      list->submit.closed = true;
      /* 已 Close 未提交：给所属池的计数加一（B2；池复位/销毁的计数原因用，成功
       * 提交或复位/销毁列表时减掉）。Bundle 列表不取池，submit.pool 为空跳过。 */
      if (list->submit.pool != NULL) {
         d3d12_cmd_pool_closed_add(list->submit.pool);
         list->submit.pool_closed_counted = true;
      }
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

/* ---- 命令列表表的九项：计算根参数 ------------------------------------------ */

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

/* ---- 待建批的可写指针（构建入口取用，d3d12_cmd_rtas.c） --------------------- */

struct d3d12_rt_batch *
d3d12_cmd_list_rt_batch_rw(struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   if (list->rt_batch == NULL)
      list->rt_batch = d3d12_rt_batch_create();
   return list->rt_batch;
}
