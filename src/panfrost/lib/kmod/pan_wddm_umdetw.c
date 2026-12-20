/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-INTG-ETW、UMC-KMOD-DEV

/*
 * rk3588gpu-win：D3D 用户态驱动的分配日志（provider
 * Microsoft-Windows-D3DUmdLogging）的 U1——注册计数、开关回调、全进程登记表、
 * 事件 1/2/3 与加锁的 rundown。
 *
 * 依据： 、（U1）、 第 1、8 条；
 * rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"用户态驱动的分配日志""开关回调与并发"
 * "开销与开关"；系统规则 rk3588gpu-win/docs/external/d3d-runtime/README.md"用户态驱动的分配日志"。
 *
 * 三条硬要求（验收要点 1、3、4）
 *   1. 登记表的增删、改标签与 rundown 用同一把锁，事件在锁里写——事件次序与
 *      表内容一致，rundown 期间建删分配不丢事件、不重复。
 *   2. 注册与注销时不持登记表的锁：EventRegister 可能在本线程上同步调开关回调
 *      [推断]，而回调里的 rundown 要拿登记表的锁。
 *   3. provider 没开时写事件的路径只判一个原子标志，不拼负载；登记表一直维护。
 *
 * 本文件是 U1：登记表与事件。挂点（建、导入、释放分配，标签 → Semantic）
 * 在 kmod 侧由  接上（pan_wddm_kmod.c），前端注册注销留给 ；
 * 本文件不知道 BO、标签与 D3D 资源，只按调用方给的六个字段写事件。
 */

#ifdef _WIN32

#include <assert.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

/* 实现要用三个 ETW 入口，头里只对定义了这个宏的 TU 声明（见头注） */
#define PAN_UMDETW_IMPL
#include "pan_wddm_umdetw.h"

/* ABI 镜像的尺寸：两个结构在 x86 与 x64 上都必须与 SDK 一致，否则 EventWrite
 * 收到的是错位的参数。 */
static_assert(sizeof(struct pan_umdetw_event_desc) == 16,
              "EVENT_DESCRIPTOR 是 16 字节（字段与 SDK 一致时的自然布局）");
static_assert(sizeof(struct pan_umdetw_data_desc) == 16,
              "EVENT_DATA_DESCRIPTOR 是 16 字节（Ptr 8 + Size 4 + Reserved 4）");
static_assert(sizeof(struct pan_umdetw_guid) == 16, "GUID 是 16 字节");

/* provider GUID a688ee40-d8d9-4736-b6f9-6b74935ba3b1
 * [SDK: um/umdetw.h；同一值见 um/umdprovider.h]。
 * 系统没装这个 provider 的 manifest，按 GUID 采集、按 40 字节负载自己解
 * [rk3588gpu-win/docs/external/d3d-runtime/README.md"要求与 provider"]。 */
static const struct pan_umdetw_guid umdetw_provider_guid = {
   .d1 = PAN_UMDETW_GUID_D1,
   .d2 = PAN_UMDETW_GUID_D2,
   .d3 = PAN_UMDETW_GUID_D3,
   .d4 = PAN_UMDETW_GUID_D4,
};

/* 三个事件描述符 = [SDK: um/umdetw.h] 的 MapAllocationEvent /
 * RundownAllocationEvent / UnmapAllocationEvent，字段顺序
 * Id、Version、Channel、Level、Opcode、Task、Keyword：
 *   版本 0、通道 0x10 [SDK: um/umdetw.h]、级别 0、
 *   任务 1 = MapAllocation [SDK: um/umdetw.h]、
 *   关键字 0x8000000000000001 = 通道位 [SDK: um/umdetw.h]
 *   | MAPPING_KEYWORD 0x1 [SDK: um/umdetw.h]、
 *   opcode 1 = Start、3 = DC_Start、2 = Stop */
static const struct pan_umdetw_event_desc umdetw_desc_map = {
   PAN_UMDETW_EVENT_MAP, 0x0, PAN_UMDETW_CHANNEL, 0x0, PAN_UMDETW_OPCODE_START,
   PAN_UMDETW_TASK_MAP, PAN_UMDETW_EVENT_KEYWORD,
};

static const struct pan_umdetw_event_desc umdetw_desc_rundown = {
   PAN_UMDETW_EVENT_RUNDOWN, 0x0, PAN_UMDETW_CHANNEL, 0x0,
   PAN_UMDETW_OPCODE_DC_START, PAN_UMDETW_TASK_MAP, PAN_UMDETW_EVENT_KEYWORD,
};

static const struct pan_umdetw_event_desc umdetw_desc_unmap = {
   PAN_UMDETW_EVENT_UNMAP, 0x0, PAN_UMDETW_CHANNEL, 0x0, PAN_UMDETW_OPCODE_STOP,
   PAN_UMDETW_TASK_MAP, PAN_UMDETW_EVENT_KEYWORD,
};

/* 全进程一份（DLL 的静态数据）。Vulkan 驱动与 OpenGL 库是别的 DLL，有各自的
 * 全局变量、从不注册，所以它们的 map/unmap 在这里只登记不写事件。 */
static struct {
   /* 登记表锁：建、删、改标签、rundown 都拿它，事件也在锁里写 */
   simple_mtx_t lock;

   struct pan_wddm_umdetw_rec *head;  /* 现存映射（记录本体在 kmod 的 BO 里） */
   uint32_t live;

   /* 开关标志：没开时写事件的路径只判它 [ ] */
   bool enabled;

   /* ETW 注册句柄，0 = 没注册。由 EventRegister 直接填（见 register），
    * 8 字节对齐的存取在三个架构上不撕裂 [推断]。 */
   uint64_t reg_handle;

   /* EventWrite 失败的记账：同一个原因只写第一次，之后只计数，避免重复行占满
    * [process.md ]。累计条数在下次成功或注销时结算一行，带上 h_dxg。 */
   bool write_fail_logged;
   uint32_t write_fail_count;
   uint64_t write_fail_h_dxg;  /* 最近一次失败事件的分配句柄，供结算行打印 */
} umdetw = { .lock = SIMPLE_MTX_INITIALIZER };

/* 注册计数。与 umdetw.lock 分开：注册与注销期间不能持登记表的锁（EventRegister
 * 可能同步调开关回调，回调里的 rundown 要拿 umdetw.lock）。 */
static struct {
   simple_mtx_t lock;
   uint32_t count;
} umdetw_reg = { .lock = SIMPLE_MTX_INITIALIZER };

/*
 * 结算累计的 EventWrite 失败条数：有一条以上待结算时写一行（首行标志重新打开，
 * 下次再失败还能写一次首行），然后清零。恢复与注销时各调一次，别的时候不写。
 */
static void
umdetw_flush_write_fail(void)
{
   uint32_t n = p_atomic_xchg(&umdetw.write_fail_count, 0);
   uint64_t h_dxg = umdetw.write_fail_h_dxg;

   if (n == 0)
      return;

   p_atomic_set(&umdetw.write_fail_logged, false);
   mesa_loge("pan_wddm_umdetw: %u allocation events lost so far (h_dxg=0x%llx)",
             n, (unsigned long long)h_dxg);
}

/*
 * 写一个事件。负载 40 字节 = 六个数据描述符 8+8+8+8+4+4，字段顺序按
 * rk3588gpu-win/docs/external/d3d-runtime/README.md"事件"的负载表；写法与
 * umdprovider.h 的 LogMapAllocation 相同（采集文件里得到同一段字节）。
 * reg_handle 为 0 时不写。
 */
static void
umdetw_write(uint64_t reg_handle, const struct pan_umdetw_event_desc *desc,
             uint64_t h_d3d, uint64_t h_dxg, uint64_t offset, uint64_t size,
             uint32_t usage, uint32_t semantic)
{
   struct pan_umdetw_data_desc data[6] = {
      { (uint64_t)(uintptr_t)&h_d3d, 8, 0 },
      { (uint64_t)(uintptr_t)&h_dxg, 8, 0 },
      { (uint64_t)(uintptr_t)&offset, 8, 0 },
      { (uint64_t)(uintptr_t)&size, 8, 0 },
      { (uint64_t)(uintptr_t)&usage, 4, 0 },
      { (uint64_t)(uintptr_t)&semantic, 4, 0 },
   };
   uint32_t err;

   static_assert(sizeof(data) / sizeof(data[0]) == 6, "负载是六个字段");
   static_assert(8 + 8 + 8 + 8 + 4 + 4 == PAN_UMDETW_PAYLOAD_SIZE,
                 "负载总长 40 字节");

   err = EventWrite(reg_handle, desc, 6, data);
   if (err != 0) {
      /* 同一个原因只写第一次，之后只计数，避免重复行占满 [process.md ] */
      umdetw.write_fail_h_dxg = h_dxg;
      p_atomic_inc(&umdetw.write_fail_count);
      if (!p_atomic_xchg(&umdetw.write_fail_logged, true))
         mesa_loge("pan_wddm_umdetw: EventWrite failed (h_dxg=0x%llx event=%u "
                   "err=%u), allocation events are dropped",
                   (unsigned long long)h_dxg, desc->id, err);
      return;
   }

   /* 从失败里恢复：把还挂着的累计条数结算一行，再清首行标志 */
   umdetw_flush_write_fail();
}

/* 现在要不要写真事件：一个原子标志加注册句柄。调用方持 umdetw.lock。 */
static bool
umdetw_should_write(void)
{
   return p_atomic_read(&umdetw.enabled) && umdetw.reg_handle != 0;
}

/*
 * 开关回调（PENABLECALLBACK）。开与关只改一个原子标志；CAPTURE_STATE 做 rundown。
 * 不用全局的"在 rundown 中"标志：rundown 走自己的描述符直接写事件 2
 * [rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"开关回调与并发"]。
 */
static void PAN_UMDETW_API
umdetw_enable_callback(const struct pan_umdetw_guid *source_id, uint32_t is_enabled,
                       uint8_t level, uint64_t match_any_keyword,
                       uint64_t match_all_keyword, const void *filter_data,
                       void *callback_context)
{
   (void)source_id;
   (void)level;              /* 事件的级别恒 0（LogAlways），任何会话级别都收 */
   (void)match_all_keyword;  /* 事件的 Keyword 恒 通道位|0x1，EventWrite 自己再过滤 */
   (void)filter_data;
   (void)callback_context;

   switch (is_enabled) {
   case PAN_UMDETW_CONTROL_DISABLE_PROVIDER:
      p_atomic_set(&umdetw.enabled, false);
      break;

   case PAN_UMDETW_CONTROL_ENABLE_PROVIDER:
      /* 只有会话的关键字含 MAPPING_KEYWORD、或者会话没设关键字时才置位：
       * 无关会话（不含 0x1 的那些）不该让驱动去拼负载。 */
      p_atomic_set(&umdetw.enabled, match_any_keyword == 0 ||
                                       (match_any_keyword & PAN_UMDETW_KEYWORD_MAPPING));
      break;

   case PAN_UMDETW_CONTROL_CAPTURE_STATE:
      pan_wddm_umdetw_rundown();
      break;

   default:
      /* ETW 以后可能加别的控制码，不动状态 */
      break;
   }
}

void
pan_wddm_umdetw_register(void)
{
   uint32_t err;

   simple_mtx_lock(&umdetw_reg.lock);
   umdetw_reg.count++;
   if (umdetw_reg.count != 1) {
      simple_mtx_unlock(&umdetw_reg.lock);
      return;
   }

   /* 句柄直接交给 ETW 填（umdprovider.h 同写法）注册期间同步到达的
    * 开关回调要靠它写事件，注册返回后再补填会漏掉那一批。
    *
    * 不持 umdetw.lock（见 umdetw_reg 的注释）。也不调 EventSetInformation：
    * provider traits 的格式在本地 WDK/SDK 里查不到（evntprov.h 只说
    * "参考 MSDN"），微软自己的 UMDEtwRegister 也只调 EventRegister
    * （umdprovider.h）系统没装这个 provider 的 manifest，采集与解码
    * 都按 GUID 与固定负载走，traits 用不上。 */
   err = EventRegister(&umdetw_provider_guid, umdetw_enable_callback, NULL,
                       &umdetw.reg_handle);
   if (err != 0) {
      umdetw.reg_handle = 0;
      mesa_loge("pan_wddm_umdetw: EventRegister failed "
                "(provider=a688ee40-d8d9-4736-b6f9-6b74935ba3b1 err=%u), "
                "allocation events are off", err);
   }

   simple_mtx_unlock(&umdetw_reg.lock);
}

void
pan_wddm_umdetw_unregister(void)
{
   uint64_t handle;
   uint32_t err;

   simple_mtx_lock(&umdetw_reg.lock);
   if (umdetw_reg.count == 0) {
      simple_mtx_unlock(&umdetw_reg.lock);
      mesa_loge("pan_wddm_umdetw: unregister without a matching register");
      return;
   }

   umdetw_reg.count--;
   if (umdetw_reg.count != 0) {
      simple_mtx_unlock(&umdetw_reg.lock);
      return;
   }

   /* 在表锁里关开关、把句柄取走并置 0：写事件的路径（建、删、改标签、rundown）
    * 都在同一把锁里读它并立刻 EventWrite，所以出了这一段不会有线程拿着旧句柄去
    * 写——注销后的 EventWrite 不会再落到已注销的句柄上。EventUnregister 在外
    * 面调，不违反"注销不持表锁"。 */
   simple_mtx_lock(&umdetw.lock);
   p_atomic_set(&umdetw.enabled, false);
   handle = umdetw.reg_handle;
   umdetw.reg_handle = 0;
   simple_mtx_unlock(&umdetw.lock);

   /* 不持 umdetw.lock：EventUnregister 要等正在运行的开关回调（rundown 持表锁）
    * 结束 [推断]，持着它就是互等。它返回后不会再有回调。 */
   if (handle != 0) {
      err = EventUnregister(handle);
      if (err != 0)
         mesa_loge("pan_wddm_umdetw: EventUnregister failed (err=%u)", err);
   }

   /* 注销时把累计的写失败结算一行（带最近一次的 h_dxg） */
   umdetw_flush_write_fail();

   simple_mtx_unlock(&umdetw_reg.lock);
}

uint32_t
pan_wddm_umdetw_register_count(void)
{
   uint32_t count;

   simple_mtx_lock(&umdetw_reg.lock);
   count = umdetw_reg.count;
   simple_mtx_unlock(&umdetw_reg.lock);

   return count;
}

bool
pan_wddm_umdetw_enabled(void)
{
   return p_atomic_read(&umdetw.enabled);
}

uint32_t
pan_wddm_umdetw_live_count(void)
{
   uint32_t live;

   simple_mtx_lock(&umdetw.lock);
   live = umdetw.live;
   simple_mtx_unlock(&umdetw.lock);

   return live;
}

void
pan_wddm_umdetw_rec_init(struct pan_wddm_umdetw_rec *rec)
{
   memset(rec, 0, sizeof(*rec));
}

void
pan_wddm_umdetw_map(struct pan_wddm_umdetw_rec *rec, uint64_t h_d3d,
                    uint64_t h_dxg, uint64_t offset, uint64_t size,
                    uint32_t usage, uint32_t semantic)
{
   assert(rec != NULL);
   assert(!rec->linked);

   simple_mtx_lock(&umdetw.lock);

   rec->h_d3d = h_d3d;
   rec->h_dxg = h_dxg;
   rec->offset = offset;
   rec->size = size;
   rec->usage = usage;
   rec->semantic = semantic;

   /* 头插：记录到释放时才摘，链表次序不影响语义（rundown 只要求每条打一次） */
   rec->next = umdetw.head;
   if (rec->next != NULL)
      rec->next->pprev = &rec->next;
   rec->pprev = &umdetw.head;
   umdetw.head = rec;
   rec->linked = true;
   umdetw.live++;

   /* 只在锁里判一个原子标志，没开就不拼负载 */
   if (umdetw_should_write())
      umdetw_write(umdetw.reg_handle, &umdetw_desc_map, h_d3d, h_dxg, offset,
                   size, usage, semantic);

   simple_mtx_unlock(&umdetw.lock);
}

uint64_t
pan_wddm_umdetw_rec_owner(const struct pan_wddm_umdetw_rec *rec)
{
   uint64_t owner;

   simple_mtx_lock(&umdetw.lock);
   owner = rec->linked ? rec->h_d3d : 0;
   simple_mtx_unlock(&umdetw.lock);

   return owner;
}

void
pan_wddm_umdetw_unmap(struct pan_wddm_umdetw_rec *rec)
{
   assert(rec != NULL);

   simple_mtx_lock(&umdetw.lock);
   if (!rec->linked) {
      simple_mtx_unlock(&umdetw.lock);
      return;
   }

   /* 解除映射传与建立时相同的参数 [rk3588gpu-win/docs/external/d3d-runtime/README.md"事件"；
    *  UMDEtwLogUnmapAllocation]：值就在记录里 */
   if (umdetw_should_write())
      umdetw_write(umdetw.reg_handle, &umdetw_desc_unmap, rec->h_d3d, rec->h_dxg,
                   rec->offset, rec->size, rec->usage, rec->semantic);

   *rec->pprev = rec->next;
   if (rec->next != NULL)
      rec->next->pprev = rec->pprev;
   rec->next = NULL;
   rec->pprev = NULL;
   rec->linked = false;
   umdetw.live--;

   simple_mtx_unlock(&umdetw.lock);
}

void
pan_wddm_umdetw_relabel(struct pan_wddm_umdetw_rec *rec, uint64_t h_d3d,
                        uint32_t usage, uint32_t semantic)
{
   bool log;

   assert(rec != NULL);

   simple_mtx_lock(&umdetw.lock);
   if (!rec->linked) {
      simple_mtx_unlock(&umdetw.lock);
      return;
   }

   /* 没变化就不打（改标签的时机很多，重复的值不该产生事件对） */
   if (rec->h_d3d == h_d3d && rec->usage == usage && rec->semantic == semantic) {
      simple_mtx_unlock(&umdetw.lock);
      return;
   }

   /* 开关状态在锁里取一次：旧值的事件 3 与新值的事件 1 要么都写要么都不写 */
   log = umdetw_should_write();
   if (log)
      umdetw_write(umdetw.reg_handle, &umdetw_desc_unmap, rec->h_d3d, rec->h_dxg,
                   rec->offset, rec->size, rec->usage, rec->semantic);

   rec->h_d3d = h_d3d;
   rec->usage = usage;
   rec->semantic = semantic;

   if (log)
      umdetw_write(umdetw.reg_handle, &umdetw_desc_map, rec->h_d3d, rec->h_dxg,
                   rec->offset, rec->size, rec->usage, rec->semantic);

   simple_mtx_unlock(&umdetw.lock);
}

void
pan_wddm_umdetw_rundown(void)
{
   struct pan_wddm_umdetw_rec *rec;
   uint64_t handle;

   simple_mtx_lock(&umdetw.lock);

   /* 持锁走完整张表：期间的建、删、改标签都要等，所以每条现存记录恰好打一次
    * 事件 2，不多不少。
    *
    * 不看开关标志：CAPTURE_STATE 只在有会话要求时报状态，umdprovider.h
    * 在 rundown 期间也临时把 Enabled 置真，效果相同。没有注册句柄就无从写。 */
   handle = umdetw.reg_handle;
   if (handle != 0) {
      for (rec = umdetw.head; rec != NULL; rec = rec->next) {
         umdetw_write(handle, &umdetw_desc_rundown, rec->h_d3d, rec->h_dxg,
                      rec->offset, rec->size, rec->usage, rec->semantic);
      }
   }

   simple_mtx_unlock(&umdetw.lock);
}

#endif /* _WIN32 */
