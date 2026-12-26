/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VID-D12V
 */

/*
 * 视频命令列表对象的实现（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 本文件实现解码与编码命令列表的建、拆、复位、关闭，以及录制入口共用的六个
 * 入口（d3d12_video_list.h）：录制先导、追加记录、拷贝参数块、取当前伴随段的
 * 命令缓冲、置错误、取队列类型。列表对象以可提交对象
 * （struct d3d12_queue_submittable，d3d12_queue.h）为首成员，魔数取 "VLST"；
 * 命令列表表的复位与关闭入口按魔数分派到本文件，设备核心表的建、拆入口按
 * QueueFlags 分派。
 *
 * 录制的记录不在列表对象里，在命令分配器的 CPU 内存区（
 * d3d12_cmd_pool_cpu_alloc）：每条记录一个头（d3d12_video_cmd.h）加载荷，载荷
 * 按 16 字节对齐。列表只记第一条、最后一条与条数；复位只清这三项与当前伴随段，
 * 不清内存区，因此执行之后、GPU 完成之前可以复位列表，上一次的记录内容保持
 * 有效，直到池复位（与 3D 列表的命令缓冲同一规则）。
 *
 * 伴随段：一段录制里第一次取伴随段的命令缓冲时开一段，上一条记录不是伴随段时
 * 再开一段。开新的一段之前先结束还开着的那一段（同一个池同一时间只供一张列表
 * 录制，命令缓冲的登记因此要成段交接）；关闭时结束仍开着的那一段。命令缓冲
 * 属于池，列表不交还、不释放。
 *
 * 四态与转换表在 d3d12_cmd_rules.h：已建、录制、已关闭、出错。出错态的录制入口
 * 按"忽略"接受、回假，不写原因；关闭在两种状态都进入已关闭态，只有无错关闭置
 * closed。错误每张列表每次录制只经 pfnSetCommandListErrorCb 报一次，原因行以
 * 组织出的原因串作键只写第一次。
 */

#include "d3d12_video_list.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_pool.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_video_aux.h"

/* 原因行的缓冲长度：与其它模块的错误行同一口径。 */
#define D3D12_VIDEO_LIST_REASON_BYTES 256

/* 视频列表对象：字段对模块外不透明。submit 是首成员（提交入口按它读）；
 * first、last、records 是本次录制的记录链；companion 是最后一条伴随段记录的
 * 载荷（上一条记录不是伴随段时清空）；open_cmdbuf 是还没结束的那一段命令
 * 缓冲；pool 只在录制期间非空。 */
struct d3d12_video_list {
   struct d3d12_queue_submittable submit; /* 可提交对象，首成员 */
   uint32_t magic;
   struct d3d12_device *dev;
   enum d3d12_cmd_list_state state;
   D3D12DDI_COMMAND_LIST_FLAGS flags; /* 建立与复位参数记下、忽略 */
   UINT64 id;
   UINT node_mask;
   D3D12DDI_HRTCOMMANDLIST h_rt_command_list; /* 两个错误回调的运行时句柄 */
   struct d3d12_cmd_pool *pool;
   struct d3d12_video_cmd_record *first;
   struct d3d12_video_cmd_record *last;
   uint32_t records;
   struct d3d12_video_cmd_companion *companion;
   void *open_cmdbuf;
   bool error_reported; /* 本次录制是否已经报过错 */
   /* 谓词（pfnSetPredication）：有谓词时其后录的工作命令带这一份快照。快照格是
    * 命令池临时缓冲里的一格 8 字节，SetPredication 录制时分配、由它自己那一小段
    * 伴随段拷入（GPU 写）；执行时工作线程按 predicate_value_va 读那一格。清除
    * 谓词、复位、关闭与池销毁都清空这三项。 */
   bool predicated;
   uint32_t predicate_op;
   uint64_t predicate_value_va;
};

/* 日志行里的状态名。 */
static const char *
video_list_state_name(enum d3d12_cmd_list_state state)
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
static struct d3d12_video_list *
video_list_from_handle(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_video_list *list =
      (struct d3d12_video_list *)hCommandList.pDrvPrivate;

   return list != NULL && list->magic == D3D12_VIDEO_LIST_MAGIC ? list : NULL;
}

/* 句柄指向的私有内存开头的魔数，写进"没有建出"一行；私有内存为空时写 0。 */
static unsigned
video_list_magic_of(D3D12DDI_HCOMMANDLIST hCommandList)
{
   const struct d3d12_video_list *list =
      (const struct d3d12_video_list *)hCommandList.pDrvPrivate;

   return list != NULL ? (unsigned)list->magic : 0;
}

/* 经核心层回调把列表的错误交给运行时（pfnSetCommandListErrorCb，
 * D3D12DDI_HRTCOMMANDLIST 加 HRESULT）。回调缺失时只写一行原因。 */
static void
video_list_report_error(const struct d3d12_video_list *list, HRESULT hr)
{
   if (list->dev->um_callbacks.pfnSetCommandListErrorCb != NULL)
      list->dev->um_callbacks.pfnSetCommandListErrorCb(
         list->h_rt_command_list, hr);
   else
      D3D12_LOG_ONCE("no pfnSetCommandListErrorCb",
                     "pfnSetCommandListErrorCb: cannot report HRESULT 0x%08lx "
                     "for video command list %p: the core layer callback table "
                     "has no pfnSetCommandListErrorCb",
                     (unsigned long)hr, (const void *)list);
}

/* 建列表时选表：表句柄取自适配器的只读查询（三张视频命令列表表各记在
 * struct d3d12_ddi_tables_state 里）。句柄为空时不调回调、写一行原因。 */
static void
video_list_set_ddi_table(struct d3d12_video_list *list,
                         D3D12DDI_HRTCOMMANDLIST hRTCommandList)
{
   D3D12DDI_HRTTABLE table = d3d12_adapter_video_list_table(
      list->dev->adapter, d3d12_queue_flags_type(list->submit.queue_flags));

   if (table.handle != NULL) {
      if (list->dev->um_callbacks.pfnSetCommandListDDITableCb != NULL) {
         list->dev->um_callbacks.pfnSetCommandListDDITableCb(hRTCommandList,
                                                            table);
         d3d12_log_verbose("pfnCreateCommandList: video command list %p: DDI "
                           "table %p set via pfnSetCommandListDDITableCb",
                           (void *)list, table.handle);
      } else {
         D3D12_LOG_ONCE("no pfnSetCommandListDDITableCb",
                        "pfnCreateCommandList: cannot set the DDI table %p for "
                        "video command list %p: the core layer callback table "
                        "has no pfnSetCommandListDDITableCb",
                        table.handle, (void *)list);
      }
   } else {
      D3D12_LOG_ONCE("no video command list table handle",
                     "pfnCreateCommandList: the adapter %p has no command list "
                     "table handle for QueueFlags 0x%x, "
                     "pfnSetCommandListDDITableCb is not called for video "
                     "command list %p", list->dev->adapter,
                     (unsigned)list->submit.queue_flags, (void *)list);
   }
}

SIZE_T
d3d12_video_list_private_size(void)
{
   return sizeof(struct d3d12_video_list);
}

HRESULT
d3d12_video_list_create(D3D12DDI_HDEVICE hDevice,
                        const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *pArgs,
                        D3D12DDI_HCOMMANDLIST hCommandList,
                        D3D12DDI_HRTCOMMANDLIST hRTCommandList)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_video_list *list;
   struct d3d12_cmd_rules_error err;
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_type;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateCommandList: invalid argument: hDevice is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hCommandList.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null list private memory",
                     "pfnCreateCommandList: invalid argument: "
                     "hCommandList.pDrvPrivate is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   list = (struct d3d12_video_list *)hCommandList.pDrvPrivate;
   /* 先清零：失败路径上运行时可能仍会调 pfnDestroyCommandList，零值让它什么
    * 也不做。 */
   memset(list, 0, sizeof(*list));

   if (!d3d12_cmd_list_desc_valid(pArgs, &err)) {
      D3D12_LOG_ONCE(err.reason,
                     "pfnCreateCommandList: video command list desc rejected: "
                     "%s=%llu (%s), return HRESULT 0x%08lx",
                     err.field, err.value, err.reason, (unsigned long)err.hr);
      return err.hr;
   }

   /* 本对象只接解码与编码：处理列表留在 d3d12_cmd_list.c。分派一侧按同一个
    * 判定选入口，这里再核一次，防止两处的判断走岔。 */
   queue_type = d3d12_queue_flags_type(pArgs->QueueFlags);
   if (queue_type != D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE &&
       queue_type != D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE) {
      D3D12_LOG_ONCE("is not a decode or encode queue",
                     "pfnCreateCommandList: video command list desc rejected: "
                     "QueueFlags=0x%x (is not a video decode or encode queue), "
                     "return E_INVALIDARG (0x80070057)",
                     (unsigned)pArgs->QueueFlags);
      return E_INVALIDARG;
   }

   list->magic = D3D12_VIDEO_LIST_MAGIC;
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
   list->submit.cmdbuf_count = 0;
   list->submit.cmdbufs = NULL;

   video_list_set_ddi_table(list, hRTCommandList);

   /* 建成行按队列类型各写第一次：运行时给两类视频列表的 QueueFlags 原值留在
    * 日志里。 */
   d3d12_log_first("pfnCreateCommandList",
                   d3d12_queue_created_key(pArgs->QueueFlags),
                   "pfnCreateCommandList: video command list %p created: type "
                   "%u, queue flags 0x%x, flags 0x%x, node mask 0x%x, id %llu",
                   (void *)list, (unsigned)pArgs->Type,
                   (unsigned)pArgs->QueueFlags,
                   (unsigned)pArgs->CommandListFlags, pArgs->NodeMask,
                   (unsigned long long)pArgs->ID);
   return S_OK;
}

void
d3d12_video_list_destroy(D3D12DDI_HDEVICE hDevice,
                         D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_video_list *list = video_list_from_handle(hCommandList);

   (void)hDevice;
   if (list == NULL) {
      D3D12_LOG_ONCE("video command list not created",
                     "pfnDestroyCommandList: video command list %p was not "
                     "created (magic 0x%08x), the command list is not destroyed",
                     hCommandList.pDrvPrivate, video_list_magic_of(hCommandList));
      return;
   }

   /* 还在录制中时解除目标池的登记；命令缓冲不交还（留在池的"已用"链表，由
    * 池复位或池销毁收尾）。记录留在池的 CPU 内存区，由池复位回收。 */
   if (list->pool != NULL)
      d3d12_cmd_pool_release_recording_video(list->pool, list);

   d3d12_log_first("pfnDestroyCommandList", "video destroyed",
                   "pfnDestroyCommandList: video command list %p destroyed: %u "
                   "record(s) kept in the command pool's CPU memory",
                   (void *)list, list->records);

   /* 已 Close 且未提交的视频列表销毁：池的已 Close 未提交计数减掉自己这一份
    * （池销毁过时经注册表查不到，不碰悬空指针，只清标志）。 */
   if (list->submit.pool_closed_counted) {
      if (list->submit.pool != NULL)
         d3d12_cmd_pool_closed_drop(list->submit.pool,
                                    list->submit.pool_reset_gen);
      list->submit.pool_closed_counted = false;
   }
   list->magic = 0;
   list->state = (enum d3d12_cmd_list_state)0;
   list->pool = NULL;
   list->submit.pool = NULL;
   list->submit.pool_reset_gen = 0u;
   list->first = NULL;
   list->last = NULL;
   list->records = 0;
   list->companion = NULL;
   list->open_cmdbuf = NULL;
   list->submit.cmdbuf_count = 0;
   list->submit.cmdbufs = NULL;
   list->submit.closed = false;
}

void
d3d12_video_list_reset(D3D12DDI_HCOMMANDLIST hCommandList,
                       const D3D12DDIARG_RESETCOMMANDLIST_0040 *pArgs)
{
   struct d3d12_video_list *list = video_list_from_handle(hCommandList);
   const struct d3d12_cmd_recorder *recorder;
   struct d3d12_cmd_pool *pool;
   struct d3d12_cmd_rules_error err;
   enum d3d12_cmd_list_state next;

   if (list == NULL) {
      D3D12_LOG_ONCE("video command list not created",
                     "pfnResetCommandList: video command list %p was not "
                     "created (magic 0x%08x), the reset is rejected",
                     hCommandList.pDrvPrivate, video_list_magic_of(hCommandList));
      return;
   }

   /* 转换表与 3D 列表相同：只在已建与已关闭态复位。录制中（录制态与出错态）
    * 的复位被拒，经回调报 E_FAIL。 */
   if (!d3d12_cmd_list_transition(list->state, D3D12_CMD_LIST_EVENT_RESET,
                                  &next)) {
      D3D12_LOG_ONCE("reset rejected by state",
                     "pfnResetCommandList: video command list %p is %s, the "
                     "reset is rejected, report HRESULT 0x%08lx",
                     (void *)list, video_list_state_name(list->state),
                     (unsigned long)E_FAIL);
      video_list_report_error(list, E_FAIL);
      return;
   }

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null reset desc",
                     "pfnResetCommandList: invalid argument: pArgs is NULL, the "
                     "reset is rejected");
      video_list_report_error(list, E_INVALIDARG);
      return;
   }

   /* 录制器：句柄为空或对象没有建出，取不到目标池，同一行原因。 */
   recorder = (const struct d3d12_cmd_recorder *)
      pArgs->hDrvCommandRecorder.pDrvPrivate;
   if (!d3d12_cmd_recorder_is_created(recorder)) {
      D3D12_LOG_ONCE("reset recorder not created",
                     "pfnResetCommandList: video command list %p: command "
                     "recorder %p was not created, the reset is rejected",
                     (void *)list, (void *)recorder);
      video_list_report_error(list, E_INVALIDARG);
      return;
   }
   pool = d3d12_cmd_recorder_target_pool(recorder);
   if (pool == NULL) {
      D3D12_LOG_ONCE("recorder has no target pool",
                     "pfnResetCommandList: video command list %p: command "
                     "recorder %p has no target command pool, the reset is "
                     "rejected", (void *)list, (const void *)recorder);
      video_list_report_error(list, E_INVALIDARG);
      return;
   }

   /* 复位参数只查 CommandListFlags；录制器与列表的 QueueFlags 不作比对（与 3D
    * 列表相同，两边原值写进复位成功行）。 */
   if (!d3d12_cmd_list_reset_valid(pArgs, &err)) {
      D3D12_LOG_ONCE(err.reason,
                     "pfnResetCommandList: video command list %p: reset desc "
                     "rejected: %s=%llu (%s), the reset is rejected",
                     (void *)list, err.field, err.value, err.reason);
      video_list_report_error(list, err.hr);
      return;
   }

   /* 旧列表已 Close 且未提交：这次复位把旧内容作废，池的已 Close 未提交计数
    * 减掉自己这一份（B2；用旧池与旧世代）。 */
   if (list->submit.pool_closed_counted) {
      if (list->submit.pool != NULL)
         d3d12_cmd_pool_closed_drop(list->submit.pool,
                                    list->submit.pool_reset_gen);
      list->submit.pool_closed_counted = false;
   }
   /* 新的录制从内存区的当前位置开始：不清池的 CPU 内存区，上一次的记录保持有
    * 效（池复位之前不回收）。复位不取命令缓冲：伴随段在第一次取用时开。 */
   list->pool = pool;
   list->submit.pool = pool;
   list->submit.pool_reset_gen = d3d12_cmd_pool_reset_generation(pool);
   list->first = NULL;
   list->last = NULL;
   list->records = 0;
   list->companion = NULL;
   list->open_cmdbuf = NULL;
   list->submit.closed = false;
   list->submit.query_heap_count = 0;
   list->error_reported = false;
   list->predicated = false;
   list->predicate_op = 0u;
   list->predicate_value_va = 0u;
   list->flags = pArgs->CommandListFlags;
   list->state = next;

   d3d12_log_first("pfnResetCommandList",
                   d3d12_queue_created_key(list->submit.queue_flags),
                   "pfnResetCommandList: video command list %p: recording, "
                   "command pool %p holds the records, recorder QueueFlags=0x%x, "
                   "command list QueueFlags=0x%x",
                   (void *)list, (void *)pool,
                   (unsigned)d3d12_cmd_recorder_queue_flags(recorder),
                   (unsigned)list->submit.queue_flags);
}

void
d3d12_video_list_close(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_video_list *list = video_list_from_handle(hCommandList);
   enum d3d12_cmd_list_state next;
   bool clean;
   HRESULT hr;

   if (list == NULL) {
      D3D12_LOG_ONCE("video command list not created",
                     "pfnCloseCommandList: video command list %p was not "
                     "created (magic 0x%08x), the close is rejected",
                     hCommandList.pDrvPrivate, video_list_magic_of(hCommandList));
      return;
   }

   /* 转换表：录制态与出错态关闭。已建与已关闭的关闭被拒并写一行原因。 */
   if (!d3d12_cmd_list_transition(list->state, D3D12_CMD_LIST_EVENT_CLOSE,
                                  &next)) {
      D3D12_LOG_ONCE("close rejected by state",
                     "pfnCloseCommandList: video command list %p is %s, the "
                     "close is rejected", (void *)list,
                     video_list_state_name(list->state));
      return;
   }
   clean = list->state == D3D12_CMD_LIST_STATE_RECORDING;

   /* 结束仍开着的那一段伴随段命令缓冲。失败时这次录制算出错：closed 保持假，
    * 错误只报一次。 */
   if (list->open_cmdbuf != NULL) {
      hr = d3d12_cmd_pool_recording_end(list->pool, list->open_cmdbuf);
      list->open_cmdbuf = NULL;
      if (FAILED(hr)) {
         clean = false;
         D3D12_LOG_ONCE("companion command buffer end failed",
                        "pfnCloseCommandList: video command list %p: the "
                        "companion command buffer was not ended, the recording "
                        "is in error: HRESULT 0x%08lx", (void *)list,
                        (unsigned long)hr);
         if (!list->error_reported) {
            list->error_reported = true;
            video_list_report_error(list, hr);
         }
      }
   }

   list->submit.closed = clean;
   /* 已 Close 未提交：给所属池的计数加一（B2；成功提交或复位/销毁列表时减掉）。 */
   if (clean && list->submit.pool != NULL) {
      d3d12_cmd_pool_closed_add(list->submit.pool);
      list->submit.pool_closed_counted = true;
   }
   list->state = next;
   /* 关闭之后不再录制：谓词随本次录制结束，下一次复位从没有谓词开始。 */
   list->predicated = false;
   list->predicate_op = 0u;
   list->predicate_value_va = 0u;

   d3d12_log_first("pfnCloseCommandList", "video closed",
                   "pfnCloseCommandList: video command list %p closed: %u "
                   "record(s), closed %s", (void *)list, list->records,
                   clean ? "true" : "false");
}

void
d3d12_video_list_pool_destroyed(void *video_list, const struct d3d12_cmd_pool *pool)
{
   struct d3d12_video_list *list = video_list;

   if (list == NULL || list->magic != D3D12_VIDEO_LIST_MAGIC) {
      D3D12_LOG_ONCE("pool destroyed for a video list not created",
                     "pfnDestroyCommandPool: command pool %p was recording for "
                     "video command list %p, which was not created, nothing is "
                     "cleared", (const void *)pool, video_list);
      return;
   }

   /* 命令缓冲与记录随池一并收回：列表丢掉池、命令缓冲与记录链的指针，可提交
    * 对象不再可以提交。开着的伴随段一并作废。池销毁之后列表的记录不可再取：
    * 记录与参数块在池的 CPU 内存区里，已随池释放，留下的记录指针会指向已释放
    * 的内存。 */
   list->pool = NULL;
   list->submit.pool = NULL;
   list->submit.pool_reset_gen = 0u;
   list->submit.pool_closed_counted = false;
   list->first = NULL;
   list->last = NULL;
   list->records = 0;
   list->companion = NULL;
   list->open_cmdbuf = NULL;
   list->submit.closed = false;
   list->predicated = false;
   list->predicate_op = 0u;
   list->predicate_value_va = 0u;

   /* 录制态进入出错态，此后的录制入口按"忽略"接受。不经回调上报：错误标记
    * 置上，之后的后端失败也不再报。 */
   if (list->state == D3D12_CMD_LIST_STATE_RECORDING) {
      list->state = D3D12_CMD_LIST_STATE_ERROR;
      list->error_reported = true;
   }
   D3D12_LOG_ONCE("pool destroyed while recording",
                  "pfnDestroyCommandPool: command pool %p was destroyed while "
                  "video command list %p was recording: the list drops its "
                  "command buffer and is %s", (const void *)pool, video_list,
                  video_list_state_name(list->state));
}

int
d3d12_video_list_record(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                        struct d3d12_video_list **out)
{
   struct d3d12_video_list *list = video_list_from_handle(hCommandList);
   const char *name = entry != NULL ? entry : "record";

   if (out != NULL)
      *out = NULL;
   if (list == NULL) {
      D3D12_LOG_ONCE(name,
                     "%s: video command list %p was not created (magic 0x%08x), "
                     "the call is rejected", name, hCommandList.pDrvPrivate,
                     video_list_magic_of(hCommandList));
      return 0;
   }

   /* 出错态按"忽略"接受：回假、不写原因（这一次录制已经报过错）。 */
   if (list->state == D3D12_CMD_LIST_STATE_ERROR)
      return 0;
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING) {
      D3D12_LOG_ONCE(name, "%s: video command list %p is %s, the call is "
                     "rejected", name, (void *)list,
                     video_list_state_name(list->state));
      return 0;
   }

   if (out != NULL)
      *out = list;
   return 1;
}

void *
d3d12_video_list_append(struct d3d12_video_list *list,
                        enum d3d12_video_cmd_kind kind, size_t bytes)
{
   struct d3d12_video_cmd_record *record;
   size_t total;

   if (list == NULL || list->magic != D3D12_VIDEO_LIST_MAGIC)
      return NULL;
   /* 出错态的录制入口按"忽略"接受：回空、不再报；已建与已关闭的同样回空。 */
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING)
      return NULL;

   if (bytes > SIZE_MAX - D3D12_VIDEO_CMD_PREFIX_BYTES) {
      d3d12_video_list_fail(list, E_OUTOFMEMORY,
                            "video command list %p: a %llu byte record of kind "
                            "%d does not fit the host allocator", (void *)list,
                            (unsigned long long)bytes, (int)kind);
      return NULL;
   }
   total = D3D12_VIDEO_CMD_PREFIX_BYTES + bytes;

   record = d3d12_cmd_pool_cpu_alloc(list->pool, total,
                                     D3D12_VIDEO_CMD_ALIGN);
   if (record == NULL) {
      d3d12_video_list_fail(list, E_OUTOFMEMORY,
                            "video command list %p: no CPU memory for a %llu "
                            "byte record of kind %d", (void *)list,
                            (unsigned long long)bytes, (int)kind);
      return NULL;
   }

   record->kind = kind;
   record->bytes = bytes;
   record->next = NULL;
   if (list->last != NULL)
      list->last->next = record;
   else
      list->first = record;
   list->last = record;
   list->records++;
   if (kind != D3D12_VIDEO_CMD_COMPANION)
      list->companion = NULL;

   return d3d12_video_cmd_payload(record);
}

void *
d3d12_video_list_copy(struct d3d12_video_list *list, const void *src,
                      size_t bytes)
{
   void *copy;

   if (list == NULL || list->magic != D3D12_VIDEO_LIST_MAGIC)
      return NULL;
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING)
      return NULL;
   if (bytes == 0)
      return NULL;

   copy = d3d12_cmd_pool_cpu_alloc(list->pool, bytes, D3D12_VIDEO_CMD_ALIGN);
   if (copy == NULL) {
      d3d12_video_list_fail(list, E_OUTOFMEMORY,
                            "video command list %p: no CPU memory for a %llu "
                            "byte parameter block", (void *)list,
                            (unsigned long long)bytes);
      return NULL;
   }
   memcpy(copy, src, bytes);
   return copy;
}

bool
d3d12_video_list_companion_is_open(const struct d3d12_video_list *list)
{
   return list != NULL && list->magic == D3D12_VIDEO_LIST_MAGIC &&
          list->state == D3D12_CMD_LIST_STATE_RECORDING &&
          list->last != NULL &&
          list->last->kind == D3D12_VIDEO_CMD_COMPANION &&
          list->companion != NULL &&
          list->companion->count < D3D12_VIDEO_CMD_COMPANION_CMDBUFS &&
          list->companion->count > 0;
}

void *
d3d12_video_list_companion_cmdbuf(struct d3d12_video_list *list)
{
   struct d3d12_video_cmd_companion *companion;
   void *cmdbuf = NULL;
   HRESULT hr;

   if (list == NULL || list->magic != D3D12_VIDEO_LIST_MAGIC)
      return NULL;
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING)
      return NULL;

   /* 上一条记录是伴随段时沿用它的命令缓冲。 */
   if (list->last != NULL && list->last->kind == D3D12_VIDEO_CMD_COMPANION &&
       list->companion != NULL &&
       list->companion->count < D3D12_VIDEO_CMD_COMPANION_CMDBUFS &&
       list->companion->count > 0)
      return list->companion->cmdbufs[list->companion->count - 1];

   /* 开新的一段之前先结束还开着的那一段：同一个池同一时间只供一张列表录制。 */
   if (list->open_cmdbuf != NULL) {
      hr = d3d12_cmd_pool_recording_end(list->pool, list->open_cmdbuf);
      list->open_cmdbuf = NULL;
      if (FAILED(hr)) {
         d3d12_video_list_fail(list, hr,
                               "video command list %p: the open companion "
                               "command buffer was not ended", (void *)list);
         return NULL;
      }
   }

   if (list->pool == NULL) {
      d3d12_video_list_fail(list, E_FAIL,
                            "video command list %p: no target command pool for "
                            "the companion segment", (void *)list);
      return NULL;
   }

   hr = d3d12_cmd_pool_acquire_video(list->pool, list, &cmdbuf);
   if (FAILED(hr)) {
      d3d12_video_list_fail(list, hr,
                            "video command list %p: the command pool did not "
                            "serve a companion command buffer", (void *)list);
      return NULL;
   }

   companion = d3d12_video_list_append(list, D3D12_VIDEO_CMD_COMPANION,
                                       sizeof(*companion));
   if (companion == NULL) {
      /* 记录追加失败时这一段用不上：结束刚取到的命令缓冲。 */
      d3d12_cmd_pool_recording_end(list->pool, cmdbuf);
      return NULL;
   }
   companion->count = 1;
   companion->cmdbufs[0] = cmdbuf;
   list->companion = companion;
   list->open_cmdbuf = cmdbuf;

   d3d12_log_verbose("d3d12_video_list_companion_cmdbuf: video command list %p: "
                     "companion segment %p opened with command buffer %p",
                     (void *)list, (void *)companion, cmdbuf);
   return cmdbuf;
}

void
d3d12_video_list_fail(struct d3d12_video_list *list, HRESULT hr,
                      const char *fmt, ...)
{
   enum d3d12_cmd_list_state next;
   char reason[D3D12_VIDEO_LIST_REASON_BYTES];
   va_list args;

   if (list == NULL || list->magic != D3D12_VIDEO_LIST_MAGIC)
      return;
   if (!d3d12_cmd_list_transition(list->state, D3D12_CMD_LIST_EVENT_FAIL, &next))
      return;
   list->state = next;

   va_start(args, fmt);
   vsnprintf(reason, sizeof(reason), fmt, args);
   va_end(args);

   if (list->error_reported)
      return;
   list->error_reported = true;
   D3D12_LOG_ONCE(reason,
                  "pfnSetCommandListErrorCb: video command list %p entered the "
                  "error state: %s, HRESULT 0x%08lx, closed stays false",
                  (void *)list, reason, (unsigned long)hr);
   video_list_report_error(list, hr);
}

D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_video_list_queue_type(const struct d3d12_video_list *list)
{
   if (!d3d12_video_list_is_created(list))
      return (D3D12DDI_COMMAND_QUEUE_FLAGS)0;
   /* 只回那一个视频位：运行时给的 QueueFlags 可以附带计算、复制位（解码位加
    * 计算位是 0x16），调用方按 == 与队列的类型比对，回原值会拒掉合法列表。
    * 口径与 d3d12_queue_flags_same_type 相同。 */
   return d3d12_queue_flags_type(list->submit.queue_flags);
}

struct d3d12_device *
d3d12_video_list_device(const struct d3d12_video_list *list)
{
   return d3d12_video_list_is_created(list) ? list->dev : NULL;
}

struct d3d12_cmd_pool *
d3d12_video_list_pool(const struct d3d12_video_list *list)
{
   return d3d12_video_list_is_created(list) ? list->pool : NULL;
}

void
d3d12_video_list_set_predicate(struct d3d12_video_list *list, uint32_t op,
                               uint64_t value_va)
{
   if (!d3d12_video_list_is_created(list))
      return;
   list->predicated = true;
   list->predicate_op = op;
   list->predicate_value_va = value_va;
}

void
d3d12_video_list_clear_predicate(struct d3d12_video_list *list)
{
   if (!d3d12_video_list_is_created(list))
      return;
   list->predicated = false;
   list->predicate_op = 0u;
   list->predicate_value_va = 0u;
}

void
d3d12_video_list_predicate(const struct d3d12_video_list *list,
                           struct d3d12_video_predicate_snapshot *out)
{
   if (out == NULL)
      return;
   memset(out, 0, sizeof(*out));
   if (!d3d12_video_list_is_created(list) || !list->predicated)
      return;
   out->active = 1u;
   out->op = list->predicate_op;
   out->value_va = list->predicate_value_va;
}

bool
d3d12_video_list_is_created(const struct d3d12_video_list *list)
{
   return list != NULL && list->magic == D3D12_VIDEO_LIST_MAGIC;
}

struct d3d12_queue_submittable *
d3d12_video_list_submittable(struct d3d12_video_list *list)
{
   if (!d3d12_video_list_is_created(list))
      return NULL;
   return &list->submit;
}

enum d3d12_cmd_list_state
d3d12_video_list_state(const struct d3d12_video_list *list)
{
   if (!d3d12_video_list_is_created(list))
      return (enum d3d12_cmd_list_state)0;
   return list->state;
}

const struct d3d12_video_cmd_record *
d3d12_video_list_first_record(const struct d3d12_video_list *list)
{
   if (!d3d12_video_list_is_created(list))
      return NULL;
   return list->first;
}

uint32_t
d3d12_video_list_record_count(const struct d3d12_video_list *list)
{
   if (!d3d12_video_list_is_created(list))
      return 0;
   return list->records;
}

bool
d3d12_video_list_handle_is_video(D3D12DDI_HCOMMANDLIST hCommandList)
{
   const struct d3d12_video_list *list =
      (const struct d3d12_video_list *)hCommandList.pDrvPrivate;

   return list != NULL && list->magic == D3D12_VIDEO_LIST_MAGIC;
}
