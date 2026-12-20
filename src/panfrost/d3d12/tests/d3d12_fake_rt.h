/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 模拟的 D3D12 运行时，只供单测（模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）：一张适配器回调表、两张
 * 设备回调表（D3DDDI_DEVICECALLBACKS 与 0062 版核心层回调）、按次序的调用记录、
 * 私有信息的预设应答，以及从 OpenAdapter12 走到 CloseAdapter 的辅助函数。
 * 单线程用，不加锁。
 */
// 文档：D12-TEST-UNIT

#ifndef D3D12_FAKE_RT_H
#define D3D12_FAKE_RT_H

#include "d3d12_adapter.h"
#include "d3d12_asd_ddi.h"

/* 主仓库 driver/ 的共享契约头：私有信息应答头 RKG_QAI_PRIV_HDR 与载荷
 * struct rkgpu_version 按原样构造（模块文档
 * rk3588gpu-win/docs/kmd/uapi/adapter-private-info/）。 */
#include "rk3588gpu_uapi.h"
#include "rk3588gpu_wddm.h"

/* 一条回调记录：按调用次序存，用例结束时比对。设备回调记返回给驱动的值
 * （无返回值的回调记传入的 HRESULT），size 只对私有信息回调有意义。 */
struct d3d12_fake_rt_record {
   const char *name;  /* 回调名，例如 "pfnQueryAdapterInfoCb" */
   HRESULT hr;        /* 回调的返回值或收到的 HRESULT */
   unsigned int size; /* 驱动请求的 PrivateDriverDataSize */
};

/* 一条核心层分配记录：pfnAllocateCb 与 pfnDeallocateCb 每次调用记一条，装下
 * 运行时传入的结构里的关键字段与回调交回的分配句柄。用例据此核对前端调了哪
 * 一个、传了什么、拆分配时释放的是不是分配回来的那个句柄。
 *
 * 私有数据有两级：资源一级是 D3D12DDICB_ALLOCATE_0022 的 pPrivateDriverData，
 * 每条分配一级是 D3D12DDI_ALLOCATION_INFO_0022 的 pPrivateDriverData。内核驱动
 * 建分配时只读每条分配一级的 RKG_ALLOC_PRIV2，两级的长度因此分开记。 */
struct d3d12_fake_rt_allocation {
   const char *name;          /* "pfnAllocateCb" 或 "pfnDeallocateCb" */
   HRESULT hr;                /* 回调的返回值：预设值，或核对不合格时的
                               * E_INVALIDARG */
   HANDLE resource;           /* Allocate 的 hResource；Deallocate 的 hResource */
   UINT num_allocations;      /* Allocate 与 Deallocate 的 NumAllocations */
   UINT private_size;         /* Allocate 资源一级的 PrivateDriverDataSize */
   UINT info_private_size;    /* Allocate 第 0 条分配的 PrivateDriverDataSize */
   UINT64 info_size;          /* Allocate 第 0 条分配私有数据里的 Size；私有
                               * 数据不够 RKG_ALLOC_PRIV2 时为 0 */
   UINT info_priv_flags;      /* Allocate 第 0 条分配私有数据里的
                               * Base.Flags（RKG_ALLOC_PRIV_F_*）；不够时为 0 */
   const char *reject_reason; /* Allocate 被核对拒绝时的原因，取内核驱动拒绝行
                               * 的原因短语；没有被拒绝时为 NULL */
   UINT reject_index;         /* 被拒绝的是第几条分配 */
   D3DKMT_HANDLE allocation;  /* Allocate 回填的第一个 hAllocation；
                               * Deallocate 释放的第一个句柄 */
   D3D12DDI_ALLOCATION_INFO_FLAGS_0022 info_flags;
   UINT priority;
   D3D12DDI_DEALLOCATE_FLAGS_0022 deallocate_flags;
};

/* 分配记录的条数上限：超出只计数、不再记录。 */
#define D3D12_FAKE_RT_ALLOCATIONS 16

/* 一条驻留或逐出记录：核心层 pfnMakeResidentCb 与 pfnEvictCb 每次调用记一条，
 * 装下运行时传入的分页队列、分配句柄数组、旗标与回调交回的分页栅栏值。用例据
 * 此核对前端换了哪些分配、去的去重、分页队列是哪一项，以及输出的栅栏值。 */
#define D3D12_FAKE_RT_RESIDENT_ALLOCATIONS 8
#define D3D12_FAKE_RT_RESIDENCY_CALLS 32

struct d3d12_fake_rt_residency {
   const char *name;          /* "pfnMakeResidentCb"、"pfnEvictCb"、
                               * "pfnOfferAllocationsCb" 或
                               * "pfnReclaimAllocations2Cb" */
   HRESULT hr;
   void *paging_queue;        /* 分页队列句柄的取值；逐出与让出没有这一项，记 NULL */
   UINT num_allocations;
   D3DKMT_HANDLE allocations[D3D12_FAKE_RT_RESIDENT_ALLOCATIONS];
   UINT flags;                /* 旗标的整份取值 */
   UINT priority;             /* 让出的优先级；驻留与逐出记 0 */
   UINT h_paging_queue;       /* D3DDDI_MAKERESIDENT.hPagingQueue 的取值 */
   int priority_list_null;    /* D3DDDI_MAKERESIDENT.PriorityList 为空回 1 */
   int discarded_null;        /* 收回传入的 pDiscarded 为空回 1 */
   UINT64 paging_fence_value; /* 回调交给驱动的 PagingFenceValue */
   UINT64 num_bytes_to_trim;  /* 驻留与逐出的 NumBytesToTrim */
};

/* ---- 着色器缓存的回调（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/） --
 * 运行时交来的两个回调（表类型 10 的 D3D12DDI_SHADERCACHE_CALLBACKS_0021）：
 * 取值的第一次调用只报长度（pValue 为空、*pValueLen 是出参），第二次填空缓冲
 * （*pValueLen 入参是容量、出参是实际长度）；存值一次交来键与值。假运行时给一
 * 份按字节记的进程内缓存：按键的字节查找，命中时把值填回去；没有这个键时按
 * 运行时的回答回 DXGI_ERROR_NOT_FOUND（开发板实测 0x887A0002），长度不动；
 * 每次调用记一条（回调名、返回码、16 字节预置哈希、键长、长度与是否只问长度），
 * 键与长度的核对都按调用方给的取值的原样。
 *
 * 用例可设三处失败与两处改坏：
 *   - 取值回调与存值回调各可设返回一个失败码；
 *   - 第二次取值报出的长度可加上一个偏移（模拟两次之间大小变了，报截断时取负）；
 *   - 已存的值可按字节改坏（翻一位）或截短末尾若干个字节。
 * 假运行时只按字节比对键，不认识键的格式；键长与值长超过固定的槽大小时存值回
 * E_INVALIDARG（用例据此发现槽太小）。 */
#define D3D12_FAKE_RT_CACHE_KEY_BYTES 2048u
#define D3D12_FAKE_RT_CACHE_VALUE_BYTES 8192u
#define D3D12_FAKE_RT_CACHE_ENTRIES 64u
#define D3D12_FAKE_RT_CACHE_CALLS 128
#define D3D12_FAKE_RT_BGP_QUEUE_INIT 256u

/* 核心层 pfnQueueBackgroundProcessingWorkCb 的行为档位：
 *   - RUN_NOW（默认）：记录调用后直接在当前线程调执行回调并返回 S_OK；
 *   - DEFER：入队列，等待用例调 run_next/run_all/cancel_all 逐条驱动；
 *   - CANCEL_NOW：返回前直接在当前线程调取消回调并返回 S_OK；
 *   - FAIL：直接返回预设失败码（默认 E_OUTOFMEMORY），不调两个回调；
 *   - THREAD：入后台工作线程队列，严格 FIFO 执行，可 wait drain 或关停。 */
enum d3d12_fake_rt_bgp_mode {
   D3D12_FAKE_RT_BGP_RUN_NOW = 0,
   D3D12_FAKE_RT_BGP_DEFER = 1,
   D3D12_FAKE_RT_BGP_CANCEL_NOW = 2,
   D3D12_FAKE_RT_BGP_FAIL = 3,
   D3D12_FAKE_RT_BGP_THREAD = 4,
};

struct d3d12_fake_rt_bgp_item {
   PFND3D12DDI_UMD_CALLBACK_METHOD callback;
   PFND3D12DDI_UMD_CALLBACK_METHOD cancel;
   void *context;
};

/* 一条核心层 pfnQueueBackgroundProcessingWorkCb 排队调用记录：按调用次序动态
 * 存放，记录传入的 hRTDevice 句柄、pfnCancel 是否非空与本次调用的返回值。 */
struct d3d12_fake_rt_bgp_queue_call {
   void *h_rt_device; /* hRTDevice.handle 的原值 */
   int has_cancel;    /* pfnCancel != NULL */
   HRESULT hr;        /* pfnQueueBackgroundProcessingWorkCb 的返回值 */
};

/* 一条缓存回调记录：按调用次序存。槽号是命中的存储项下标，没有命中时为 -1。 */
struct d3d12_fake_rt_cache_call {
   const char *name; /* "pfnShaderCacheGetValueCb"、
                      * "pfnShaderCacheStoreValueCb" 或
                      * "pfnShaderCacheUnusedValueCb" */
   HRESULT hr;       /* 回调的返回值 */
   D3D12DDI_SHADERCACHE_HASH hash; /* pPrecomputedHash 的原值 */
   SIZE_T key_len;   /* KeyLen 的原值 */
   unsigned char key[D3D12_FAKE_RT_CACHE_KEY_BYTES]; /* 键的完整副本 */
   SIZE_T capacity;  /* 取值：进去时 *pValueLen（容量）；存值：ValueLen */
   SIZE_T value_len; /* 取值：出参 *pValueLen（实际交回的长度）；存值：ValueLen */
   SIZE_T metadata_len; /* 0118：元数据值交回或存入的长度 */
   void *rt_object;     /* 运行时管线状态句柄的原值：0021 的回调收到句柄本身，
                         * 0118 的回调收到 hRTObject.Handle */
   D3D12DDI_HANDLETYPE rt_object_type; /* 0118 的 hRTObject.Type；0021 的回调
                                       * 不收类型，记 0 */
   int probe_only;   /* 取值时 pValue 为空（只问长度） */
   int found;        /* 取值找到了存储项 */
   int slot;         /* 命中的存储项下标；没有时为 -1 */
};

/* 一项进程内的缓存值。键与值按原字节存，键长与值长按原值记。0118 版一个键存
 * 两份值：value 是目标代码，value2 是编译器元数据（0021 版只有 value）。 */
struct d3d12_fake_rt_cache_entry {
   int used;
   SIZE_T key_len;
   unsigned char key[D3D12_FAKE_RT_CACHE_KEY_BYTES];
   SIZE_T value_len;
   unsigned char value[D3D12_FAKE_RT_CACHE_VALUE_BYTES];
   SIZE_T value2_len;
   unsigned char value2[D3D12_FAKE_RT_CACHE_VALUE_BYTES];
};

/* 一条核心层 pfnSetErrorCb 记录：驱动报给运行时的错误码，按调用次序存。着色器
 * 与管线状态无法创建时经这个回调报错（没有返回值的 DDI 入口），用例据此核对
 * 拒绝的码。条数上限 D3D12_FAKE_RT_ERRORS，超出只计数。 */
#define D3D12_FAKE_RT_ERRORS 16

/* 一条命令列表回调记录：pfnSetCommandListDDITableCb（建命令列表时选表）与
 * pfnSetCommandListErrorCb（列表的错误回报）每次调用记一条。命令列表句柄是
 * 运行时不透明的值，用例借放可分辨的哨兵，回调里按指针原值比对；表句柄只在
 * 选表回调里有取值，错误回调里为 NULL。条数上限
 * D3D12_FAKE_RT_CMDLIST_CBS，超出只计数。 */
#define D3D12_FAKE_RT_CMDLIST_CBS 16

struct d3d12_fake_rt_cmdlist_cb {
   void *command_list; /* HRTCOMMANDLIST.handle 的原值 */
   void *table;        /* 选表回调的 HRTTABLE.handle；错误回调为 NULL */
   HRESULT hr;         /* 错误回调收到的 HRESULT；选表回调为 S_OK */
};

/* 内核回调表（D3DDDI_DEVICECALLBACKS）里分页队列与驻留三项的记录：
 * pfnCreatePagingQueueCb、pfnDestroyPagingQueueCb 与 pfnMakeResidentCb 每次调用
 * 记一条。命令列表为历史缓冲建资源时经这三项驻留（模块文档
 * integration/etw-markers/）：驱动自有分页队列建一次、驻留每块历史缓冲一次、
 * 拆设备时销毁分页队列。条数上限 D3D12_FAKE_RT_KT_CALLS，超出只计数。 */
#define D3D12_FAKE_RT_KT_CALLS 16
#define D3D12_FAKE_RT_KT_ALLOCATIONS 4

/* 建分页队列交回的两个哨兵句柄：都不为 0，与假运行时记下的分配句柄
 * （0x40000740 起）区分得开。 */
#define D3D12_FAKE_RT_PAGING_QUEUE 0x7001u
#define D3D12_FAKE_RT_PAGING_QUEUE_SYNC 0x7002u

struct d3d12_fake_rt_kt_call {
   const char *name;        /* "pfnCreatePagingQueueCb"、
                            * "pfnDestroyPagingQueueCb" 或 "pfnMakeResidentCb" */
   HRESULT hr;              /* 回调的返回值 */
   D3DKMT_HANDLE paging_queue; /* 建：交回的句柄；销毁与驻留：收到的句柄 */
   UINT priority;           /* 建：D3DDDICB_CREATEPAGINGQUEUE.Priority */
   UINT num_allocations;    /* 驻留：D3DDDI_MAKERESIDENT.NumAllocations */
   D3DKMT_HANDLE allocations[D3D12_FAKE_RT_KT_ALLOCATIONS]; /* 驻留：前几项 */
   UINT flags;              /* 驻留：D3DDDI_MAKERESIDENT.Flags.Value */
};

struct d3d12_fake_rt {
   D3DDDI_ADAPTERCALLBACKS cbs;             /* 装进 D3D12DDIARG_OPENADAPTER */
   D3DDDI_DEVICECALLBACKS kt_cbs;           /* 模拟的内核回调（D3D10/11 同款） */
   D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 um_cbs; /* 核心层回调，与 0110 配对 */
   D3D12DDI_ADAPTERFUNCS funcs;             /* OpenAdapter12 成功后回填的驱动函数表 */
   struct d3d12_fake_rt_record recs[256];   /* 适配器与设备回调共用的记录 */
   int n_recs;
   HRESULT errors[D3D12_FAKE_RT_ERRORS];    /* pfnSetErrorCb 收到的错误码 */
   int n_errors;                            /* 回调次数（含超出上限的调用） */
   struct d3d12_fake_rt_cmdlist_cb
      cmdlists[D3D12_FAKE_RT_CMDLIST_CBS]; /* 两个命令列表回调的记录 */
   int n_cmdlists;                         /* 记录条数（含超出上限的调用） */
   struct d3d12_fake_rt_allocation allocs[D3D12_FAKE_RT_ALLOCATIONS];
   int n_allocs;      /* 分配记录条数（含超出上限的调用） */
   struct d3d12_fake_rt_residency residency[D3D12_FAKE_RT_RESIDENCY_CALLS];
   int n_residency;   /* 驻留与逐出记录条数（含超出上限的调用） */
   struct d3d12_fake_rt_kt_call kt_calls[D3D12_FAKE_RT_KT_CALLS];
   int n_kt_calls;    /* 内核分页队列与驻留三项的记录条数（含超出上限的调用） */
   HRESULT kt_paging_queue_hr; /* pfnCreatePagingQueueCb 的预设返回值 */
   HRESULT kt_make_resident_hr; /* pfnMakeResidentCb 的预设返回值 */
   /* 保护 dev_calls / recs、着色器缓存表与后台排队队列的并发读写。锁只在内部
    * 短暂持有，调用用户回调（callback/cancel）前必须先放锁。 */
   SRWLOCK lock;
   CONDITION_VARIABLE bgp_cv;
   CONDITION_VARIABLE bgp_idle_cv;
   enum d3d12_fake_rt_bgp_mode bgp_mode;
   HRESULT bgp_fail_hr;
   struct d3d12_fake_rt_bgp_item *bgp_queue;
   unsigned bgp_cap;
   unsigned bgp_head;
   unsigned bgp_count;
   unsigned bgp_in_flight;
   int bgp_stop;
   HANDLE bgp_thread;
   struct d3d12_fake_rt_bgp_queue_call *bgp_queue_calls;
   int bgp_queue_calls_cap;
   int n_bgp_queue_calls;
   /* 着色器缓存的存储项与调用记录按动态数组按需分配，避免放大调用栈上的
    * struct d3d12_fake_rt；另有几个预设：两个回调的返回值与第二次取值偏移。 */
   struct d3d12_fake_rt_cache_entry *cache_entries;
   unsigned cache_entries_cap;
   unsigned cache_entries_next;
   struct d3d12_fake_rt_cache_call *cache_calls;
   int cache_calls_cap;
   int n_cache_calls;   /* 缓存回调的调用条数（含记录总数） */
   int n_cache_stores;  /* 存值回调的调用条数（含失败的调用） */
   int n_cache_unused;  /* 0118 未用回调的调用条数 */
   HRESULT cache_get_hr;   /* pfnShaderCacheGetValueCb 的预设返回值 */
   HRESULT cache_get_fetch_hr; /* 取值回调第二次调用（带缓冲）的预设返回值；默认
                                * S_OK，用来模拟"键在、取值失败" */
   HRESULT cache_store_hr; /* pfnShaderCacheStoreValueCb 的预设返回值 */
   int cache_len_shift;    /* 第二次取值时报出的长度加这个值（0 表示不加） */
   HRESULT qai_hr;    /* pfnQueryAdapterInfoCb 的预设返回值 */
   unsigned int qai_size; /* 预设应答拷给驱动的字节数 */
   unsigned char qai_data[RKG_QAI_PRIV_PAYLOAD_OFFSET +
                          RKG_QAI_VERSION_BYTES]; /* 预设应答原文 */
   HRESULT dev_hr;    /* 有返回值的设备回调的预设返回值 */
   HRESULT um_alloc_hr;      /* 核心层 pfnAllocateCb 的预设返回值 */
   HRESULT um_deallocate_hr; /* 核心层 pfnDeallocateCb 的预设返回值 */
   HRESULT um_make_resident_hr; /* 核心层 pfnMakeResidentCb 的预设返回值 */
   HRESULT um_evict_hr;         /* 核心层 pfnEvictCb 的预设返回值 */
   HRESULT um_offer_hr;         /* 核心层 pfnOfferAllocationsCb 的预设返回值 */
   HRESULT um_reclaim_hr;       /* 核心层 pfnReclaimAllocations2Cb 的预设返回值 */
   UINT64 um_paging_fence_value; /* 驻留回调交给驱动的分页栅栏值 */
   UINT64 um_num_bytes_to_trim;  /* 两个回调写出的要 trim 的字节数 */
   UINT64 um_reclaim_fence_value; /* 收回回调交给驱动的分页栅栏值 */
   /* 收回回调逐分配写出的丢弃结果：索引按去重后的分配次序。 */
   BOOL um_reclaim_discarded[D3D12_FAKE_RT_RESIDENT_ALLOCATIONS];
   D3DKMT_HANDLE next_allocation; /* 下一条核心层分配句柄；递增开关打开时使用 */
   int increment_allocations; /* 非 0：句柄按调用次序递增。0：每次交回同一个句柄。
                               * 缺省为非 0。 */
   int dev_calls;     /* 设备回调的调用次数（不含适配器回调） */
   /* 建设备时用的版本：缺省值 0 表示开发板实测的 Interface=0xC0050、
    * Version=0x006E0000；用例可写表里没有的档或别的 Interface，核建设备的
    * 拒绝（与 d3d12_fake_rt_walk 的建设备同一口径）。 */
   UINT create_interface;
   UINT create_version;
};

/* 初始化：装好三张回调表，设备回调的预设返回值取 S_OK，私有信息应答取现行
 * 内核的应答（set_qai_board，带开发板实测的硬件事实）。 */
void
d3d12_fake_rt_init(struct d3d12_fake_rt *rt);

/* 设私有信息的预设：回调返回 hr；成功时把 data 的前 size 字节拷进驱动的输出
 * 缓冲（超过缓冲按缓冲截断），失败时不拷（与真实运行时一致）。 */
void
d3d12_fake_rt_set_qai(struct d3d12_fake_rt *rt, HRESULT hr, const void *data,
                      unsigned int size);

/* 只带 struct rkgpu_version 的旧内核的应答，开发板实测（应答头
 * magic=0x514B4752 version=1 type=1 payload=152；载荷按共享契约头与内核实现
 * driver/engine.c 的 RkgIo_VERSION 取值构造）。回应答字节数（20 + 152）。 */
unsigned int
d3d12_fake_rt_build_qai_v1(void *out);

/* 现行内核对 188 字节缓冲的应答：前 172 字节同上，PayloadSize 168，载荷末尾是
 * 硬件事实 struct rkgpu_adapter_hw——GPU 号 0xa8670005 与核掩码 0x50005（开发板
 * 实测的寄存器值），flags 0x3（RKGPU_ADAPTER_HW_F_VALID | _LUID，启动设备之后
 * 内核报的取值）。回应答字节数（20 + 168）。 */
unsigned int
d3d12_fake_rt_build_qai_board(void *out);

void
d3d12_fake_rt_set_qai_board(struct d3d12_fake_rt *rt);

/* 设备回调的预设返回值：pfnAllocateCb、pfnDeallocateCb 原样返回它。 */
void
d3d12_fake_rt_set_device_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 核心层两个分配回调的预设返回值：pfnAllocateCb 与 pfnDeallocateCb 分别原样
 * 返回它们。失败时回调不填输出（不交回分配句柄），与真实运行时一致。
 *
 * pfnAllocateCb 的预设值为成功时，回调照内核驱动建分配的规则核对参数（主仓库
 * driver/alloc.c 的 RkgDxgkCreateAllocation 与 RkgAllocParsePriv），不合格回
 * E_INVALIDARG、不交回句柄，原因记进分配记录的 reject_reason：
 *   - NumAllocations 不为 0 而 pAllocationInfo 为空；
 *   - 逐条分配：私有数据指针为空或长度小于 RKG_ALLOC_PRIV；Magic 不是
 *     RKG_ALLOC_PRIV_MAGIC；Version 为 1；Version 不是 2 或长度小于
 *     RKG_ALLOC_PRIV2；Size 为 0 或按 4 KiB 取整会回绕；Alignment 不是 0 也不是
 *     不小于 4 KiB 的 2 的幂；Reserved 不为 0。
 * 资源一级的私有数据不参与核对：内核驱动只在共享表面上读它。预设值为失败时
 * 不核对，原样返回预设值。 */
void
d3d12_fake_rt_set_core_alloc_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 分配句柄是否按调用次序递增。on 非 0 时从 0x40000740 起每次加 1（缺省）。
 * on 为 0 时每次成功都交回 0x40000740。 */
void
d3d12_fake_rt_set_increment_allocation_handles(struct d3d12_fake_rt *rt, int on);

void
d3d12_fake_rt_set_core_deallocate_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 核心层驻留与逐出回调的预设返回值：pfnMakeResidentCb 与 pfnEvictCb 分别原样
 * 返回它们。 */
void
d3d12_fake_rt_set_core_make_resident_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 内核回调表的分页队列与驻留两项：pfnCreatePagingQueueCb 与
 * pfnMakeResidentCb 分别原样返回它们（默认都是 S_OK）。失败时建分页队列不交回
 * 句柄，驻留不写分页栅栏值。 */
void
d3d12_fake_rt_set_kt_paging_queue_hr(struct d3d12_fake_rt *rt, HRESULT hr);

void
d3d12_fake_rt_set_kt_make_resident_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 内核分页队列与驻留三项（建分页队列、拆分页队列、驻留）的调用条数与第 i 条
 * 记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_rt_kt_call_count(const struct d3d12_fake_rt *rt);

const struct d3d12_fake_rt_kt_call *
d3d12_fake_rt_kt_call(const struct d3d12_fake_rt *rt, int i);

void
d3d12_fake_rt_set_core_evict_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 核心层让出与收回回调的预设返回值：pfnOfferAllocationsCb 与
 * pfnReclaimAllocations2Cb 分别原样返回它们。失败时收回回调不写 pDiscarded 与
 * 分页栅栏值，与运行时的做法一致。 */
void
d3d12_fake_rt_set_core_offer_hr(struct d3d12_fake_rt *rt, HRESULT hr);

void
d3d12_fake_rt_set_core_reclaim_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 核心层收回回调交给驱动的分页栅栏值。默认 0；用例在每次调用前设成要核对的取值。 */
void
d3d12_fake_rt_set_core_reclaim_fence(struct d3d12_fake_rt *rt, UINT64 value);

/* 核心层收回回调写进第 index 个分配（去重后的次序）的丢弃结果。默认全为 FALSE。 */
void
d3d12_fake_rt_set_reclaim_discarded(struct d3d12_fake_rt *rt, UINT index,
                                    BOOL discarded);

/* 核心层驻留回调交给驱动的分页栅栏值与两个回调写出的 NumBytesToTrim。默认都是
 * 0；用例在每次调用前设成要核对的取值。 */
void
d3d12_fake_rt_set_core_paging_fence(struct d3d12_fake_rt *rt, UINT64 value);

void
d3d12_fake_rt_set_core_num_bytes_to_trim(struct d3d12_fake_rt *rt,
                                         UINT64 value);

/* 核心层分配回调的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的
 * 调用。 */
int
d3d12_fake_rt_allocation_count(const struct d3d12_fake_rt *rt);

const struct d3d12_fake_rt_allocation *
d3d12_fake_rt_allocation(const struct d3d12_fake_rt *rt, int i);

/* 驻留与逐出回调的调用条数与第 i 条记录；越界返回 NULL。 */
int
d3d12_fake_rt_residency_count(const struct d3d12_fake_rt *rt);

const struct d3d12_fake_rt_residency *
d3d12_fake_rt_residency(const struct d3d12_fake_rt *rt, int i);

/* 装出一份运行时交来的着色器缓存回调表（表类型 10）：
 * pfnShaderCacheGetValueCb 与 pfnShaderCacheStoreValueCb 指向假运行时的实现，
 * 两者都经 hRTDevice 取回 rt，因此设备的 hRTDevice.handle 要放 rt。 */
void
d3d12_fake_rt_get_shader_cache_callbacks(
   struct d3d12_fake_rt *rt, D3D12DDI_SHADERCACHE_CALLBACKS_0021 *out);

/* 装出一份 0118 版的回调表（表类型 10 的 24 字节版）：两个取值与存值回调换成
 * 0114 的原型（hRTObject 加两份值），另有未用回调。三项都指向假运行时的实现，
 * 并把收到的 hRTObject（Handle 与 Type）记进调用记录。 */
void
d3d12_fake_rt_get_shader_cache_callbacks_0118(
   struct d3d12_fake_rt *rt, D3D12DDI_SHADERCACHE_CALLBACKS_0118 *out);

/* 0118 未用回调的调用条数与第 i 条记录（键的副本与第一次取值相同时用例可比）；
 * 越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_rt_cache_unused_count(const struct d3d12_fake_rt *rt);

const struct d3d12_fake_rt_cache_call *
d3d12_fake_rt_cache_unused_call(const struct d3d12_fake_rt *rt, int i);

/* 把第 slot 个存储项的元数据值（0118 的第二份值）的第 offset 个字节按位取反。 */
void
d3d12_fake_rt_cache_flip_metadata_byte(struct d3d12_fake_rt *rt, unsigned slot,
                                       size_t offset);

/* 两个缓存回调的预设返回值；默认都是 S_OK。取值回调返回失败时按未命中处理，
 * 存值回调返回失败时按"没存进去"处理（两者都不改变已存的值）。 */
void
d3d12_fake_rt_set_cache_get_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 取值回调第二次调用（带缓冲的那次）的预设返回值；默认 S_OK。设为失败码时第一次
 * （空指针问长度）仍按缓存里的值回答，用来模拟"键在、取值失败"。 */
void
d3d12_fake_rt_set_cache_get_fetch_hr(struct d3d12_fake_rt *rt, HRESULT hr);

void
d3d12_fake_rt_set_cache_store_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 第二次取值时报出的长度加 shift（可以为负，模拟回调报截断）：驱动看到的出参
 * 与第一次问到的容量不同，应按未命中处理。0 恢复原值。 */
void
d3d12_fake_rt_set_cache_len_shift(struct d3d12_fake_rt *rt, int shift);

/* 把第 slot 个存储项（0 起，已存的值按 slot 下标取）的第 offset 个值字节按位取
 * 反、或砍掉末尾 bytes 个字节；slot 没有存储项或 offset 越界时不动作。 */
void
d3d12_fake_rt_cache_flip_value_byte(struct d3d12_fake_rt *rt, unsigned slot,
                                    size_t offset);

void
d3d12_fake_rt_cache_truncate_value(struct d3d12_fake_rt *rt, unsigned slot,
                                   size_t bytes);

/* 清空缓存存储项与调用记录（不动预设返回值与长度偏移）。 */
void
d3d12_fake_rt_cache_clear(struct d3d12_fake_rt *rt);

/* 缓存回调的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_rt_cache_call_count(const struct d3d12_fake_rt *rt);

const struct d3d12_fake_rt_cache_call *
d3d12_fake_rt_cache_call(const struct d3d12_fake_rt *rt, int i);

/* 已存存储项的条数（used 的项数）与第 slot 个存储项；slot 越界或没有存值时
 * 返回 NULL。 */
int
d3d12_fake_rt_cache_entry_count(const struct d3d12_fake_rt *rt);

const struct d3d12_fake_rt_cache_entry *
d3d12_fake_rt_cache_entry(const struct d3d12_fake_rt *rt, unsigned slot);

/* 设备回调的调用次数；建设备期间应为 0。 */
int
d3d12_fake_rt_device_calls(const struct d3d12_fake_rt *rt);

/* 核心层后台排队回调（pfnQueueBackgroundProcessingWorkCb）的开关与行为控制：
 * set_bgp_cb_enabled 设 0 可把 um_cbs.pfnQueueBackgroundProcessingWorkCb 置空；
 * set_bgp_mode 切换 RUN_NOW / DEFER / CANCEL_NOW / FAIL / THREAD 五档；
 * set_bgp_fail_hr 设 FAIL 档返回码（默认 E_OUTOFMEMORY）。 */
void
d3d12_fake_rt_set_bgp_cb_enabled(struct d3d12_fake_rt *rt, int enabled);

void
d3d12_fake_rt_set_bgp_mode(struct d3d12_fake_rt *rt,
                           enum d3d12_fake_rt_bgp_mode mode);

void
d3d12_fake_rt_set_bgp_fail_hr(struct d3d12_fake_rt *rt, HRESULT hr);

/* 查询 DEFER / THREAD 队列中尚未取出执行或取消的项数。 */
int
d3d12_fake_rt_bgp_pending_count(const struct d3d12_fake_rt *rt);

/* 查询 pfnQueueBackgroundProcessingWorkCb 的调用条数与第 i 条记录；越界返回
 * NULL。 */
int
d3d12_fake_rt_bgp_queue_count(const struct d3d12_fake_rt *rt);

const struct d3d12_fake_rt_bgp_queue_call *
d3d12_fake_rt_bgp_queue_call(const struct d3d12_fake_rt *rt, int i);

/* DEFER 档下按 FIFO 取下一条或全部执行，或按 FIFO 全部取消（调 pfnCancel）。 */
void
d3d12_fake_rt_bgp_run_next(struct d3d12_fake_rt *rt);

void
d3d12_fake_rt_bgp_run_all(struct d3d12_fake_rt *rt);

void
d3d12_fake_rt_bgp_cancel_all(struct d3d12_fake_rt *rt);

/* THREAD 档下等待队列空且无执行中工作项；shutdown 通知退出并等待线程结束、
 * 释放队列缓冲；cleanup 另释放着色器缓存的动态缓冲。 */
void
d3d12_fake_rt_bgp_drain(struct d3d12_fake_rt *rt);

void
d3d12_fake_rt_bgp_shutdown(struct d3d12_fake_rt *rt);

void
d3d12_fake_rt_cleanup(struct d3d12_fake_rt *rt);

/* 核心层 pfnSetErrorCb 的调用条数与第 i 条的错误码；越界返回 0。条数含超出记录
 * 上限的调用。 */
int
d3d12_fake_rt_error_count(const struct d3d12_fake_rt *rt);

HRESULT
d3d12_fake_rt_error(const struct d3d12_fake_rt *rt, int i);

/* 两个命令列表回调（pfnSetCommandListDDITableCb 与 pfnSetCommandListErrorCb）
 * 的记录条数与第 i 条；越界返回 NULL。条数含超出记录上限的调用。驱动传给回调
 * 的运行时命令列表句柄按原值记进 command_list，用例借放哨兵后按指针比对。 */
int
d3d12_fake_rt_cmdlist_count(const struct d3d12_fake_rt *rt);

const struct d3d12_fake_rt_cmdlist_cb *
d3d12_fake_rt_cmdlist(const struct d3d12_fake_rt *rt, int i);

/* 清空调用记录（适配器与设备回调一起），不动预设应答与预设返回值。 */
void
d3d12_fake_rt_reset_records(struct d3d12_fake_rt *rt);

/* 打开适配器：填 D3D12DDIARG_OPENADAPTER 并调 OpenAdapter12。args 由调用方
 * 提供；成功后 args->pAdapterFuncs（rt->funcs）与 args->hAdapter 已回填。
 * 运行时句柄借放 rt 自己（回调经首参取回，与真实 UMD 传 hRTAdapter 一致）。 */
HRESULT
d3d12_fake_rt_open(struct d3d12_fake_rt *rt, D3D12DDIARG_OPENADAPTER *args);

int
d3d12_fake_rt_record_count(const struct d3d12_fake_rt *rt);

const struct d3d12_fake_rt_record *
d3d12_fake_rt_record(const struct d3d12_fake_rt *rt, int i);

/* 按装载与建设备的次序走一遍前端，从 OpenAdapter12 到 CloseAdapter（开发板实测
 * 的次序）：
 * pfnGetCaps（1074，DataSize=8）→ pfnGetSupportedVersions（先问个数再取数组）→
 * pfnCalcPrivateDeviceSize 与 pfnCreateDevice → pfnGetCaps 11 类（1006、1077、
 * 1078、1079、1080、1081、1013、1087、1088、1004，1012 两次：先问个数再取数组）
 * → pfnGetOptionalDDITables → pfnFillDDITable 填设备核心、命令列表、命令队列与
 * 扩展特性四张表 → 调扩展特性 0096 的 pfnGetSupportedExtendedFeatures（运行时
 * 填完 27 号表立即调用）→ pfnGetCaps（1005、1062、1067）→ 设备核心表的
 * pfnQueryNodeMap（1 个物理适配器，数组 1 项）→ pfnGetCaps（1002、1003、1059、
 * 1082）→ pfnDestroyDevice → pfnCloseAdapter。核心级这一路没有 1007，也没有
 * DXGI 表；运行时没有再要别的桩。
 *
 * 入参取开发板实测值：能力查询的类型与大小（1074 的 8 字节、1006 的 124 字节、
 * 1077 的 4、1078 的 16、1079 的 8、1080 的 4、1081 的 4、1013 的 4、1087 的 4、
 * 1088 的 4、1004 的 64、1012 的 16、1005/1062/1067/1059 的 4、1002/1003 的
 * 20、1082 的 16），建设备的 Interface=0xC0050、Version=0x6E0000、Flags=0，填表
 * 的表大小（设备核心 992、命令列表 600、命令队列 56、扩展特性 32 字节）。
 * pfnCalcPrivateDeviceSize 在开发板日志里没有行（成功不写日志），保留这一次调
 * 用：运行时分配私有内存需要大小。
 *
 * create_loops 是建设的设备数：第一个设备走完整次序（取表之后的能力查询、
 * pfnQueryNodeMap 都在建设备与销毁之间），其余设备只建拆。close_before_destroy
 * 非 0 时，走完取表之后的次序先关适配器再销毁设备，模拟运行时的另一种次序。
 * 设备私有内存按 pfnCalcPrivateDeviceSize 的返回值用堆分配，销毁后释放，与运行
 * 时给驱动私有内存的做法一致。 */
#define D3D12_FAKE_RT_CORE_CAPS_COUNT 11
#define D3D12_FAKE_RT_CORE_POST_COUNT 7

struct d3d12_fake_rt_walk {
   HRESULT open_adapter;
   HRESULT get_caps_pipeline;  /* Type = 1074，DataSize = 8 */
   UINT pipeline_level;        /* 1074 回答的 MaximumDriverSupportedFeatureLevel */
   HRESULT get_versions_count; /* 第 1 次：数组 NULL，问个数 */
   UINT32 version_count;       /* 第 1 次回填的个数 */
   HRESULT get_versions_fetch; /* 第 2 次：取数组（长度 16） */
   UINT64 version_fetched;     /* 第 2 次取回的版本值（报告表的最后一项） */
   SIZE_T calc_device_size;
   HRESULT create_device;      /* 第一个设备（开发板实测的入参） */
   long live_after_create;     /* 第一个建出后的存活设备数 */
   HRESULT get_caps_after_create[D3D12_FAKE_RT_CORE_CAPS_COUNT];
   D3D12DDICAPS_TYPE caps_type_after_create[D3D12_FAKE_RT_CORE_CAPS_COUNT];
   HRESULT get_optional_tables;
   HRESULT fill_device_core;        /* 设备核心表，0109 版大小（表类型 0） */
   HRESULT fill_command_list;       /* 命令列表表，表号 0 */
   HRESULT fill_command_queue;      /* 命令队列表，0001 版大小 */
   HRESULT fill_extended_features;  /* 表类型 27，扩展特性 0096 */
   HRESULT call_extended_features;  /* 0096 的 pfnGetSupportedExtendedFeatures */
   HRESULT get_caps_post_table[D3D12_FAKE_RT_CORE_POST_COUNT];
   D3D12DDICAPS_TYPE caps_type_post_table[D3D12_FAKE_RT_CORE_POST_COUNT];
   HRESULT query_node_map;     /* 设备核心表的 pfnQueryNodeMap */
   UINT node_map_count;        /* 实参：1（开发板实测的物理适配器个数） */
   UINT node_map_value;        /* 写出的 pMap[0]：0（节点 0） */
   UINT create_loops;          /* 请求的建设备次数 */
   UINT create_ok;             /* 建出的次数 */
   HRESULT create_first_fail;  /* 第一次失败的返回值；全成功时为 S_OK */
   long live_after;            /* 走完后的存活设备数 */
   HRESULT close_adapter;
};

void
d3d12_fake_rt_walk(struct d3d12_fake_rt *rt, UINT create_loops,
                   int close_before_destroy, struct d3d12_fake_rt_walk *out);

/* 通用级加只计算这条路的次序（开发板实测）：pfnGetCaps
 * （1074）→ pfnGetSupportedVersions → pfnCreateDevice → pfnGetCaps（1006、1077、
 * 1078、1079、1080、1081、1013、1087、1088）→ pfnGetOptionalDDITables →
 * pfnFillDDITable 填设备核心、命令列表、命令队列与扩展特性四张表 → 调扩展特性
 * 0096 的 pfnGetSupportedExtendedFeatures → pfnGetCaps（1005）→ 设备核心表的
 * pfnCheckFormatSupport（通用级多调一次，输出按"不支持"写出 0）→ pfnGetCaps
 * （1062、1067）→ pfnQueryNodeMap → pfnGetCaps（1002、1003、1059、1082）→
 * pfnDestroyDevice → pfnCloseAdapter。只计算这条路上运行时没有要 DXGI 表，也
 * 没有再查 1004 与 1012；建设备之前只查 1074。
 *
 * 入参取开发板实测值，与 d3d12_fake_rt_walk 同一口径。 */
#define D3D12_FAKE_RT_GENERIC_CAPS_COUNT 9

struct d3d12_fake_rt_walk_generic {
   HRESULT open_adapter;
   HRESULT get_caps_pipeline;  /* Type = 1074，DataSize = 8 */
   UINT pipeline_level;        /* 1074 回答的 MaximumDriverSupportedFeatureLevel */
   HRESULT get_versions_count; /* 第 1 次：数组 NULL，问个数 */
   UINT32 version_count;       /* 第 1 次回填的个数 */
   HRESULT get_versions_fetch; /* 第 2 次：取数组 */
   UINT64 version_fetched;     /* 第 2 次取回的版本值（报告表的最后一项） */
   HRESULT create_device;
   long live_after_create;
   HRESULT get_caps_after_create[D3D12_FAKE_RT_GENERIC_CAPS_COUNT];
   D3D12DDICAPS_TYPE caps_type_after_create[D3D12_FAKE_RT_GENERIC_CAPS_COUNT];
   HRESULT get_optional_tables;
   HRESULT fill_device_core;        /* 表类型 0 */
   HRESULT fill_command_list;       /* 表类型 1 */
   HRESULT fill_command_queue;      /* 表类型 2 */
   HRESULT fill_extended_features;  /* 表类型 27，扩展特性 0096 */
   HRESULT call_extended_features;  /* 0096 的 pfnGetSupportedExtendedFeatures */
   HRESULT get_caps_after_1005;     /* Type = 1005，DataSize = 4 */
   HRESULT check_format_support;    /* 设备核心表的 pfnCheckFormatSupport */
   UINT check_format_flags;         /* 写出的支持位：0（不支持） */
   HRESULT get_caps_post_table[D3D12_FAKE_RT_CORE_POST_COUNT - 1];
   D3D12DDICAPS_TYPE caps_type_post_table[D3D12_FAKE_RT_CORE_POST_COUNT - 1];
   HRESULT query_node_map;          /* 设备核心表的 pfnQueryNodeMap */
   UINT node_map_count;             /* 实参：1 */
   UINT node_map_value;             /* 写出的 pMap[0]：0 */
   long live_after;
   HRESULT close_adapter;
};

void
d3d12_fake_rt_walk_generic(struct d3d12_fake_rt *rt,
                           struct d3d12_fake_rt_walk_generic *out);

/* 供根签名等用例建出的设备：静态采样器集合要经设备的按架构函数表编码，并经后
 * 端表建外部集合（PC 上没有适配器，用假运行时与调用方装好的后端表走五步）。
 * 首次调用建出设备对象（假运行时与设备对象都在本文件里），其后返回同一台；
 * 建出之前调用方先 d3d12_fake_backend_install() 装假表，并按需要
 * d3d12_fake_backend_set_writable_mapping(1) 打开可写映射。建设备失败时返回
 * NULL 并写一行原因。d3d12_fake_rt_test_device_release 拆掉设备对象；没有建出
 * 时不动作。 */
struct d3d12_device *
d3d12_fake_rt_test_device(void);

void
d3d12_fake_rt_test_device_release(void);

#endif /* D3D12_FAKE_RT_H */
